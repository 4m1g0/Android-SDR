#include "sat_orbit.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "json.h"

namespace sdr::sat {

namespace {

constexpr double kTwoPi = 6.283185307179586476925, kDeg = kTwoPi / 360;
constexpr double kRe = 6378.135, kMu = 398600.8;                                        // WGS-72
constexpr double kJ2 = 0.001082616, kJ3 = -0.00000253881, kJ4 = -0.00000165597, kJ3oJ2 = kJ3 / kJ2;
const double kXke = 60.0 / std::sqrt(kRe * kRe * kRe / kMu);
constexpr double kA84 = 6378.137, kF84 = 1.0 / 298.257223563, kE2 = kF84 * (2.0 - kF84);
constexpr double kOmegaEarth = 7.2921150e-5;                                            // rad/s

double wrap(double a, double m) {                   // 0 <= result < m
    a = std::fmod(a, m);
    return a < 0 ? a + m : a;
}

double sq(double x) { return x * x; }

// ------------------------------------------------------------------ TLE

std::string strip(const std::string& s) {
    const size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

bool number(const std::string& field, double& v) {  // the whole field is a decimal number
    const std::string s = strip(field);
    if (s.empty() || s.find_first_not_of("0123456789.+-") != std::string::npos) return false;
    char* end;
    v = std::strtod(s.c_str(), &end);
    return *end == 0 && s.find_first_of("0123456789") != std::string::npos;
}

bool integer(const std::string& field, int& v) {
    double d;
    if (!number(field, d) || field.find('.') != std::string::npos) return false;
    v = static_cast<int>(d);
    return true;
}

bool exponent(const std::string& field, double& v) {        // " 28098-4" = 0.28098e-4
    const std::string t = strip(field);
    v = 0;
    if (t.empty()) return true;
    if (t.size() < 2) return false;
    std::string m = t.substr(0, t.size() - 2);
    int e;
    if (!integer(t.substr(t.size() - 2), e)) return false;
    const double sign = !m.empty() && m[0] == '-' ? -1 : 1;
    m.erase(0, m.find_first_not_of("+-") == std::string::npos ? m.size() : m.find_first_not_of("+-"));
    m = strip(m);
    if (!number("0." + (m.empty() ? "0" : m), v)) return false;
    v *= sign * std::pow(10.0, e);
    return true;
}

bool checksum(const std::string& l) {
    int s = 0;
    for (int i = 0; i < 68; ++i) s += l[i] >= '0' && l[i] <= '9' ? l[i] - '0' : l[i] == '-';
    return l[68] == '0' + s % 10;
}

double yearStart(int y) {                           // Unix time of 1 January
    const int p = y - 1;
    return 86400.0 * (365 * (y - 1970) + (p / 4 - p / 100 + p / 400) - (1969 / 4 - 1969 / 100 + 1969 / 400));
}

bool parseSet(const std::string& l1, const std::string& l2, const std::string& name, Elements& e) {
    if (l1.size() < 69 || l2.size() < 69 || !checksum(l1) || !checksum(l2)) return false;
    int cat2, yy;
    double day, inc, node, argp, ma, rev;
    if (!integer(l1.substr(2, 5), e.catnr) || !integer(l2.substr(2, 5), cat2) || e.catnr != cat2 || !integer(l1.substr(18, 2), yy) ||
        !number(l1.substr(20, 12), day) || !exponent(l1.substr(53, 8), e.bstar) || !number(l2.substr(8, 8), inc) ||
        !number(l2.substr(17, 8), node) || !number("0." + strip(l2.substr(26, 7)), e.ecc) || !number(l2.substr(34, 8), argp) ||
        !number(l2.substr(43, 8), ma) || !number(l2.substr(52, 11), rev))
        return false;
    e.epoch = yearStart(yy < 57 ? 2000 + yy : 1900 + yy) + (day - 1) * 86400;
    e.incl = inc * kDeg;
    e.node = node * kDeg;
    e.argp = argp * kDeg;
    e.ma = ma * kDeg;
    e.n = rev * kTwoPi / 1440;
    e.name = strip(name);
    if (e.name.empty()) e.name = std::to_string(e.catnr);
    return true;
}

bool starts(const std::string& s, const char* two) { return s.size() > 1 && s[0] == two[0] && s[1] == two[1]; }

// ------------------------------------------------------------------ frames

double gmst(double unix) {                          // radians, UT1 = UTC
    const double d = (unix - 946728000.0) / 86400, t = d / 36525;
    return wrap(280.46061837 + 360.98564736629 * d + 0.000387933 * t * t - t * t * t / 38710000, 360) * kDeg;
}

Vec3 toEcef(double latDeg, double lonDeg, double altKm) {
    const double la = latDeg * kDeg, lo = lonDeg * kDeg, sl = std::sin(la), cl = std::cos(la);
    const double n = kA84 / std::sqrt(1 - kE2 * sl * sl);
    return {(n + altKm) * cl * std::cos(lo), (n + altKm) * cl * std::sin(lo), (n * (1 - kE2) + altKm) * sl};
}

Geodetic toGeodetic(const Vec3& r) {
    const double p = std::hypot(r.x, r.y);
    double lat = std::atan2(r.z, p * (1 - kE2));
    for (int i = 0; i < 8; ++i) {
        const double sl = std::sin(lat), n = kA84 / std::sqrt(1 - kE2 * sl * sl), next = std::atan2(r.z + kE2 * n * sl, p);
        const bool done = std::fabs(next - lat) < 1e-12;
        lat = next;
        if (done) break;
    }
    const double sl = std::sin(lat), cl = std::cos(lat), n = kA84 / std::sqrt(1 - kE2 * sl * sl);
    const double alt = std::fabs(cl) > 1e-9 ? p / cl - n : std::fabs(r.z) / std::fabs(sl) - n * (1 - kE2);
    return {lat / kDeg, std::atan2(r.y, r.x) / kDeg, alt};
}

}  // namespace

std::vector<Elements> parseTle(const std::string& text) {
    std::vector<std::string> lines;
    for (size_t a = 0; a < text.size();) {
        const size_t b = std::min(text.find_first_of("\r\n", a), text.size());
        std::string l = text.substr(a, b - a);
        l.erase(l.find_last_not_of(" \t") + 1);
        if (!l.empty()) lines.push_back(l);
        a = b + 1;
    }
    std::vector<Elements> out;
    for (size_t i = 0; i < lines.size();) {
        size_t at = i;
        std::string name;
        if (!(starts(lines[i], "1 ") && i + 1 < lines.size() && starts(lines[i + 1], "2 "))) {
            if (!(i + 2 < lines.size() && starts(lines[i + 1], "1 ") && starts(lines[i + 2], "2 "))) {
                ++i;
                continue;
            }
            name = starts(lines[i], "0 ") ? lines[i].substr(2) : lines[i];
            at = i + 1;
        }
        Elements e;
        if (parseSet(lines[at], lines[at + 1], name, e)) out.push_back(e);
        i = at + 2;
    }
    return out;
}

// ------------------------------------------------------------------ SGP4

Sgp4::Sgp4(const Elements& el) : el_(el) {
    const double ecco = el.ecc;
    if (!(ecco >= 0 && ecco < 1 && el.n > 0)) return;
    const double x2o3 = 2.0 / 3;
    // Kozai -> Brouwer mean motion
    const double eccsq = ecco * ecco, omeosq = 1 - eccsq, rteosq = std::sqrt(omeosq), cosio = std::cos(el.incl), cosio2 = cosio * cosio;
    const double ak = std::pow(kXke / el.n, x2o3), d1 = 0.75 * kJ2 * (3 * cosio2 - 1) / (rteosq * omeosq);
    double del = d1 / (ak * ak);
    const double adel = ak * (1 - del * del - del * (1.0 / 3 + 134 * del * del / 81));
    del = d1 / (adel * adel);
    const double no = no_ = el.n / (1 + del), ao = std::pow(kXke / no, x2o3), sinio = std::sin(el.incl), po = ao * omeosq;
    const double con42 = 1 - 5 * cosio2, con41 = con41_ = -con42 - cosio2 - cosio2, posq = po * po, rp = ao * (1 - ecco);
    if (!(kTwoPi / no < 225)) return;
    simple_ = rp < 220 / kRe + 1;
    double sfour = 78 / kRe + 1, qzms24 = sq(sq((120.0 - 78) / kRe));
    const double perige = (rp - 1) * kRe;
    if (perige < 156) {
        sfour = perige < 98 ? 20 : perige - 78;
        qzms24 = sq(sq((120 - sfour) / kRe));
        sfour = sfour / kRe + 1;
    }
    const double pinvsq = 1 / posq, tsi = 1 / (ao - sfour), eta = eta_ = ao * ecco * tsi, etasq = eta * eta, eeta = ecco * eta;
    const double psisq = std::fabs(1 - etasq), coef = qzms24 * sq(sq(tsi)), coef1 = coef / std::pow(psisq, 3.5);
    const double cc2 = coef1 * no * (ao * (1 + 1.5 * etasq + eeta * (4 + etasq)) + 0.375 * kJ2 * tsi / psisq * con41 * (8 + 3 * etasq * (8 + etasq)));
    const double cc1 = cc1_ = el.bstar * cc2, cc3 = ecco > 1e-4 ? -2 * coef * tsi * kJ3oJ2 * no * sinio / ecco : 0;
    const double x1mth2 = x1mth2_ = 1 - cosio2;
    cc4_ = 2 * no * coef1 * ao * omeosq *
           (eta * (2 + 0.5 * etasq) + ecco * (0.5 + 2 * etasq) -
            kJ2 * tsi / (ao * psisq) * (-3 * con41 * (1 - 2 * eeta + etasq * (1.5 - 0.5 * eeta)) +
                                        0.75 * x1mth2 * (2 * etasq - eeta * (1 + etasq)) * std::cos(2 * el.argp)));
    cc5_ = 2 * coef1 * ao * omeosq * (1 + 2.75 * (etasq + eeta) + eeta * etasq);
    const double cosio4 = cosio2 * cosio2, temp1 = 1.5 * kJ2 * pinvsq * no, temp2 = 0.5 * temp1 * kJ2 * pinvsq;
    const double temp3 = -0.46875 * kJ4 * pinvsq * pinvsq * no;
    mdot_ = no + 0.5 * temp1 * rteosq * con41 + 0.0625 * temp2 * rteosq * (13 - 78 * cosio2 + 137 * cosio4);
    argpdot_ = -0.5 * temp1 * con42 + 0.0625 * temp2 * (7 - 114 * cosio2 + 395 * cosio4) + temp3 * (3 - 36 * cosio2 + 49 * cosio4);
    const double xhdot1 = -temp1 * cosio;
    nodedot_ = xhdot1 + (0.5 * temp2 * (4 - 19 * cosio2) + 2 * temp3 * (3 - 7 * cosio2)) * cosio;
    omgcof_ = el.bstar * cc3 * std::cos(el.argp);
    xmcof_ = ecco > 1e-4 ? -x2o3 * coef * el.bstar / eeta : 0;
    nodecf_ = 3.5 * omeosq * xhdot1 * cc1;
    t2cof_ = 1.5 * cc1;
    xlcof_ = -0.25 * kJ3oJ2 * sinio * (3 + 5 * cosio) / (std::fabs(cosio + 1) > 1.5e-12 ? 1 + cosio : 1.5e-12);
    aycof_ = -0.5 * kJ3oJ2 * sinio;
    const double dm = 1 + eta * std::cos(el.ma);
    delmo_ = dm * dm * dm;
    sinmao_ = std::sin(el.ma);
    x7thm1_ = 7 * cosio2 - 1;
    if (!simple_) {
        const double cc1sq = cc1 * cc1;
        d2_ = 4 * ao * tsi * cc1sq;
        const double temp = d2_ * tsi * cc1 / 3;
        d3_ = (17 * ao + sfour) * temp;
        d4_ = 0.5 * temp * ao * tsi * (221 * ao + 31 * sfour) * cc1;
        t3cof_ = d2_ + 2 * cc1sq;
        t4cof_ = 0.25 * (3 * d3_ + cc1 * (12 * d2_ + 10 * cc1sq));
        t5cof_ = 0.2 * (3 * d4_ + 12 * cc1 * d3_ + 6 * d2_ * d2_ + 15 * cc1sq * (2 * d2_ + cc1sq));
    }
    ok_ = true;
}

bool Sgp4::propagate(double t, Vec3& r, Vec3& v) const {
    if (!ok_) return false;
    const double xmdf = el_.ma + mdot_ * t, argpdf = el_.argp + argpdot_ * t, t2 = t * t;
    double argpm = argpdf, mm = xmdf, nodem = el_.node + nodedot_ * t + nodecf_ * t2;
    double tempa = 1 - cc1_ * t, tempe = el_.bstar * cc4_ * t, templ = t2cof_ * t2;
    if (!simple_) {
        const double dm = 1 + eta_ * std::cos(xmdf), temp = omgcof_ * t + xmcof_ * (dm * dm * dm - delmo_), t3 = t2 * t, t4 = t3 * t;
        mm = xmdf + temp;
        argpm = argpdf - temp;
        tempa -= d2_ * t2 + d3_ * t3 + d4_ * t4;
        tempe += el_.bstar * cc5_ * (std::sin(mm) - sinmao_);
        templ += t3cof_ * t3 + t4 * (t4cof_ + t * t5cof_);
    }
    const double am = std::pow(kXke / no_, 2.0 / 3) * tempa * tempa;
    double em = el_.ecc - tempe;
    if (!(em < 1 && em >= -0.001 && am >= 0.95 && am < 1e6)) return false;
    const double nm = kXke / std::pow(am, 1.5);
    em = std::max(em, 1e-6);
    mm += no_ * templ;
    double xlm = mm + argpm + nodem;
    nodem = wrap(nodem, kTwoPi);
    argpm = wrap(argpm, kTwoPi);
    xlm = wrap(xlm, kTwoPi);
    mm = wrap(xlm - argpm - nodem, kTwoPi);
    const double sinip = std::sin(el_.incl), cosip = std::cos(el_.incl), axnl = em * std::cos(argpm), lt = 1 / (am * (1 - em * em));
    const double aynl = em * std::sin(argpm) + lt * aycof_, xl = mm + argpm + nodem + lt * xlcof_ * axnl, u = wrap(xl - nodem, kTwoPi);
    double eo1 = u;
    for (int i = 0; i < 10; ++i) {                  // Kepler's equation
        const double s = std::sin(eo1), c = std::cos(eo1);
        const double step = std::clamp((u - aynl * c + axnl * s - eo1) / (1 - c * axnl - s * aynl), -0.95, 0.95);
        eo1 += step;
        if (std::fabs(step) < 1e-12) break;
    }
    const double se = std::sin(eo1), ce = std::cos(eo1), ecose = axnl * ce + aynl * se, esine = axnl * se - aynl * ce;
    const double el2 = axnl * axnl + aynl * aynl, pl = am * (1 - el2);
    if (!(pl > 0)) return false;
    const double rl = am * (1 - ecose), rdotl = std::sqrt(am) * esine / rl, rvdotl = std::sqrt(pl) / rl, betal = std::sqrt(1 - el2);
    const double et = esine / (1 + betal), sinu = am / rl * (se - aynl - axnl * et), cosu = am / rl * (ce - axnl + aynl * et);
    const double sin2u = 2 * cosu * sinu, cos2u = 1 - 2 * sinu * sinu, temp1 = 0.5 * kJ2 / pl, temp2 = temp1 / pl;
    const double mrt = rl * (1 - 1.5 * temp2 * betal * con41_) + 0.5 * temp1 * x1mth2_ * cos2u;
    if (!(mrt >= 1)) return false;
    const double su = std::atan2(sinu, cosu) - 0.25 * temp2 * x7thm1_ * sin2u, xnode = nodem + 1.5 * temp2 * cosip * sin2u;
    const double xinc = el_.incl + 1.5 * temp2 * cosip * sinip * cos2u, mvt = rdotl - nm * temp1 * x1mth2_ * sin2u / kXke;
    const double rvdot = rvdotl + nm * temp1 * (x1mth2_ * cos2u + 1.5 * con41_) / kXke;
    const double ss = std::sin(su), cs = std::cos(su), sn = std::sin(xnode), cn = std::cos(xnode), si = std::sin(xinc), ci = std::cos(xinc);
    const Vec3 a{-sn * ci * ss + cn * cs, cn * ci * ss + sn * cs, si * ss}, b{-sn * ci * cs - cn * ss, cn * ci * cs - sn * ss, si * cs};
    const double mr = mrt * kRe, vk = kRe * kXke / 60;
    r = {mr * a.x, mr * a.y, mr * a.z};
    v = {(mvt * a.x + rvdot * b.x) * vk, (mvt * a.y + rvdot * b.y) * vk, (mvt * a.z + rvdot * b.z) * vk};
    return true;
}

// ------------------------------------------------------------------ geometry

Observer::Observer(double lat, double lon, double altM) : ok_(lat >= -90 && lat <= 90 && lon >= -180 && lon <= 360 && std::fabs(altM) < 1e5) {
    if (!ok_) return;
    pos_ = toEcef(lat, lon, altM / 1000);
    const double sl = std::sin(lat * kDeg), cl = std::cos(lat * kDeg), so = std::sin(lon * kDeg), co = std::cos(lon * kDeg);
    south_ = {sl * co, sl * so, -cl};
    east_ = {-so, co, 0};
    up_ = {cl * co, cl * so, sl};
}

static double dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

Look Observer::look(const Vec3& r, const Vec3& v) const {
    const Vec3 d{r.x - pos_.x, r.y - pos_.y, r.z - pos_.z};
    const double range = std::sqrt(dot(d, d));
    return {wrap(std::atan2(dot(east_, d), -dot(south_, d)), kTwoPi) / kDeg, std::asin(std::clamp(dot(up_, d) / range, -1.0, 1.0)) / kDeg, range,
            dot(d, v) / range};
}

bool Satellite::ecef(double unix, Vec3& r, Vec3& v) const {
    Vec3 p, q;
    if (!prop_.propagate((unix - el_.epoch) / 60, p, q)) return false;
    const double g = gmst(unix), c = std::cos(g), s = std::sin(g);
    r = {c * p.x + s * p.y, -s * p.x + c * p.y, p.z};
    v = {c * q.x + s * q.y + kOmegaEarth * r.y, -s * q.x + c * q.y - kOmegaEarth * r.x, q.z};
    return true;
}

bool Satellite::look(const Observer& obs, double unix, Look& out) const {
    Vec3 r, v;
    if (!ecef(unix, r, v)) return false;
    out = obs.look(r, v);
    return true;
}

bool Satellite::subpoint(double unix, Geodetic& out) const {
    Vec3 r, v;
    if (!ecef(unix, r, v)) return false;
    out = toGeodetic(r);
    return true;
}

// ------------------------------------------------------------------ passes

namespace {

struct Scan {
    const Satellite& sat;
    const Observer& obs;
    bool failed = false;
    Look at(double t) {
        Look l;
        if (!sat.look(obs, t, l)) failed = true;
        return l;
    }
    double crossing(double lo, double hi, bool rising) {
        for (int i = 0; i < 30 && hi - lo >= 0.05; ++i) {
            const double mid = 0.5 * (lo + hi);
            ((at(mid).el >= 0) == rising ? hi : lo) = mid;
        }
        return 0.5 * (lo + hi);
    }
    double peak(double a, double b) {               // golden section: one maximum per pass
        constexpr double g = 0.6180339887498949;
        double c = b - g * (b - a), d = a + g * (b - a), fc = at(c).el, fd = at(d).el;
        for (int i = 0; i < 40 && b - a >= 0.2; ++i) {
            if (fc > fd) {
                b = d, d = c, fd = fc;
                fc = at(c = b - g * (b - a)).el;
            } else {
                a = c, c = d, fc = fd;
                fd = at(d = a + g * (b - a)).el;
            }
        }
        return 0.5 * (a + b);
    }
};

}  // namespace

bool predictPasses(const Satellite& sat, const Observer& obs, double from, double hours, double minEl, std::vector<Pass>& out) {
    Scan s{sat, obs};
    const double end = from + hours * 3600;
    double t = from, el = s.at(t).el;
    bool up = el >= 0, inProgress = up;
    double aos = from;
    while (t < end && !s.failed) {
        const double t2 = std::min(t + 30, end), el2 = s.at(t2).el;
        if (!up && el2 >= 0 && el < 0) {
            aos = s.crossing(t, t2, true);
            up = true;
            inProgress = false;
        } else if (up && ((el2 < 0 && el >= 0) || t2 >= end)) {
            Pass p;
            p.aos = aos;
            p.los = el2 < 0 ? s.crossing(t, t2, false) : end;
            p.tca = s.peak(p.aos, p.los);
            const Look top = s.at(p.tca);
            p.maxEl = top.el;
            p.tcaAz = top.az;
            p.aosAz = s.at(p.aos).az;
            p.losAz = s.at(p.los).az;
            p.inProgress = inProgress;
            if (p.maxEl >= minEl) out.push_back(p);
            up = inProgress = false;
        }
        t = t2;
        el = el2;
    }
    return !s.failed;
}

// ------------------------------------------------------------------ catalogue (status checked in December 2026)

namespace {

struct Known {
    int catnr;
    const char *name, *label;
    double freq;
    const char *freqs, *decoder;
    int bw;
    const char *status, *group;
    bool enabled;
    const char* note;
};

const char kMeteorNote[] = "LRPT (QPSK, 72 ksym/s). Transmits on 137.1 or 137.9 MHz and has been moved between them: check and override.";
const char kNoaaNote[] = "Decommissioned in 2025; APT may be silent or intermittent.";
const Known kCatalog[] = {
    {57166, "METEOR-M2 3", "Meteor-M2-3", 137.9e6, "[137100000,137900000]", "lrpt", 150000, "active", "weather", true, kMeteorNote},
    {59051, "METEOR-M2 4", "Meteor-M2-4", 137.1e6, "[137100000,137900000]", "lrpt", 150000, "active", "weather", true, kMeteorNote},
    {25544, "ISS (ZARYA)", "ISS", 145.8e6, "[145800000]", "sstv", 16000, "events", "stations", true,
     "Amateur SSTV (usually PD120 or PD180) on 145.800 MHz NFM, only during special ARISS events. Silent otherwise."},
    {33591, "NOAA 19", "NOAA-19", 137.1e6, "[137100000]", "apt", 40000, "decommissioned", "weather", false,
     "Decommissioned in 2025; its APT signal may still be radiated as data of opportunity but is unreliable and unconfirmed. May be silent."},
    {28654, "NOAA 18", "NOAA-18", 137.9125e6, "[137912500]", "apt", 40000, "decommissioned", "weather", false, kNoaaNote},
    {25338, "NOAA 15", "NOAA-15", 137.62e6, "[137620000]", "apt", 40000, "decommissioned", "weather", false, kNoaaNote},
};

const char* antennaHint(double freq, double maxEl) {
    if (freq < 140e6) {                             // right-hand circular polarisation
        if (maxEl >= 60) return "High pass: a V-dipole has a weak spot overhead; a QFH or turnstile keeps full signal. Best image quality.";
        if (maxEl >= 35) return "Good pass: V-dipole (120 deg, horizontal, spread N-S) or QFH should give a clean image.";
        if (maxEl >= 20) return "Medium-low pass: clear horizon needed; image will be noisy at the edges.";
        return "Low pass: only with a clear horizon and a QFH/preamp; expect a short, noisy image.";
    }
    if (maxEl >= 50) return "High pass: a vertical whip or J-pole is enough; Doppler is fastest at closest approach.";
    if (maxEl >= 20) return "Medium pass: vertical or quarter-wave antenna with a clear view; Doppler tracking matters.";
    return "Low pass: weak and short; a directional 2 m Yagi helps.";
}

void append(std::string& list, const std::string& item) {
    if (list.size() > 1) list += ',';
    list += item;
}

std::string row(double t, double a, double b, int decimals) {
    return "[" + Json::number(t, 1) + "," + Json::number(a, decimals) + "," + Json::number(b, decimals) + "]";
}

bool sane(double unix) { return unix > -1e10 && unix < 1e11; }

}  // namespace

std::string catalogJson() {
    std::string list = "[";
    for (const Known& k : kCatalog) {
        const std::string status = k.status;
        append(list, Json().add("catnr", k.catnr).add("name", k.name).add("label", k.label).add("freq_hz", k.freq, 0).raw("freqs_hz", k.freqs)
                         .add("decoder", k.decoder).add("bw_hz", k.bw).add("status", k.status)
                         .add("status_text", status == "active" ? "active" : status == "events" ? "SSTV only during special events"
                                                                                               : "decommissioned (2025), may be silent")
                         .add("group", k.group).add("enabled", k.enabled).add("note", k.note).str());
    }
    return Json().raw("satellites", list + "]").str();
}

std::string passesJson(const std::string& tleText, double lat, double lon, double altM, double fromUnix, double hours, double minElevation) {
    const Observer obs(lat, lon, altM);
    if (!obs.ok() || !sane(fromUnix)) return Json().raw("passes", "[]").add("error", "position or time out of range").str();
    hours = std::clamp(hours, 0.0, 240.0);
    std::vector<std::pair<double, std::string>> all;
    for (const Elements& el : parseTle(tleText)) {
        const Satellite sat(el);
        std::vector<Pass> passes;
        if (!sat.ok() || !predictPasses(sat, obs, fromUnix, hours, minElevation, passes)) continue;
        for (const Pass& p : passes) {
            constexpr int kPoints = 48;
            std::string track = "[";
            for (int i = 0; i < kPoints; ++i) {
                const double t = p.aos + (p.los - p.aos) * i / (kPoints - 1);
                Look l;
                if (sat.look(obs, t, l)) append(track, row(t, l.az, l.el, 2));
            }
            Json j;
            j.add("catnr", el.catnr).add("name", el.name).add("aos", p.aos, 2).add("los", p.los, 2).add("tca", p.tca, 2).add("max_el", p.maxEl, 2)
                .add("aos_az", p.aosAz, 2).add("los_az", p.losAz, 2).add("tca_az", p.tcaAz, 2).add("duration", p.los - p.aos, 1)
                .add("in_progress", p.inProgress).add("epoch", el.epoch, 0);
            for (const Known& k : kCatalog)
                if (k.catnr == el.catnr) j.add("hint", antennaHint(k.freq, p.maxEl));
            all.emplace_back(p.aos, j.raw("track", track + "]").str());
        }
    }
    std::stable_sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::string list = "[";
    for (const auto& p : all) append(list, p.second);
    return Json().raw("passes", list + "]").str();
}

std::string liveJson(const std::string& tleText, double lat, double lon, double altM, double unix) {
    const Observer obs(lat, lon, altM);
    if (!obs.ok() || !sane(unix)) return Json().raw("sats", "[]").add("error", "position or time out of range").str();
    std::string list = "[";
    for (const Elements& el : parseTle(tleText)) {
        const Satellite sat(el);
        Look l;
        Geodetic g;
        if (!sat.look(obs, unix, l) || !sat.subpoint(unix, g)) continue;
        append(list, Json().add("catnr", el.catnr).add("name", el.name).add("az", l.az, 3).add("el", l.el, 3).add("range_km", l.range, 3)
                         .add("range_rate", l.rate, 6).add("lat", g.lat, 4).add("lon", g.lon, 4).add("alt_km", g.alt, 2).add("epoch", el.epoch, 0).str());
    }
    return Json().raw("sats", list + "]").str();
}

std::string groundTrackJson(const std::string& tleText, int catnr, double fromUnix, double toUnix, double stepS, const Observer* obs) {
    std::string list = "[";
    if (sane(fromUnix) && sane(toUnix))
        for (const Elements& el : parseTle(tleText)) {
            if (el.catnr != catnr) continue;
            const Satellite sat(el);
            const double step = std::max(stepS, 1.0);
            Geodetic g;
            for (int i = 0; i < 2000 && fromUnix + i * step <= toUnix + 1e-6 && sat.subpoint(fromUnix + i * step, g); ++i) {
                std::string r = row(fromUnix + i * step, g.lat, g.lon, 4);
                Look l;
                if (obs && obs->ok() && sat.look(*obs, fromUnix + i * step, l))
                    r = r.substr(0, r.size() - 1) + "," + Json::number(l.az, 2) + "," + Json::number(l.el, 2) + "," + Json::number(l.range, 1) + "," + Json::number(l.rate, 5) + "]";
                append(list, r);
            }
            break;
        }
    return Json().raw("track", list + "]").str();
}

}  // namespace sdr::sat
