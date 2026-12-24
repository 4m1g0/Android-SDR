// From a design to numbers: impedance, SWR over frequency, gain, patterns, matching advice, tuning and suitability.  Port of
// websdr/apps/antennas/analyse.py (web-sdr, GPL-3.0-or-later).
#include "antenna.h"

#include <algorithm>
#include <array>
#include <cmath>

#include "antenna_designs.h"
#include "json.h"

namespace sdr::antenna {

constexpr int kSweepPoints = 17, kCurvePoints = 97; // simulated; the curve between them is a rational fit
constexpr int kStep = 3, kCut = 360 / kStep;        // degrees between pattern points
constexpr double kDeg = kPiD / 180;
constexpr const char* kOhm = "Ω";

static double swr(cd z, double z0) {
    const double g = std::sqrt(std::norm(z - z0) / std::max(std::norm(z + z0), 1e-30));
    return (1 + g) / std::max(1 - g, 1e-4);
}
static double dB(double x) { return 10 * std::log10(std::max(x, 1e-6)); }

// ------------------------------------------------------------------ rational fit

// Right singular vector of the smallest singular value of a (rows x n, by columns): one-sided Jacobi.
static std::vector<cd> smallestVector(std::vector<std::vector<cd>> a) {
    const size_t n = a.size();
    std::vector<std::vector<cd>> v(n, std::vector<cd>(n));
    for (size_t i = 0; i < n; ++i) v[i][i] = 1;
    const auto power = [](const std::vector<cd>& x) {
        double s = 0;
        for (const cd& e : x) s += std::norm(e);
        return s;
    };
    for (int sweep = 0; sweep < 60; ++sweep) {
        bool done = true;
        for (size_t p = 0; p + 1 < n; ++p) {
            for (size_t q = p + 1; q < n; ++q) {
                cd g = 0;
                for (size_t i = 0; i < a[p].size(); ++i) g += std::conj(a[p][i]) * a[q][i];
                const double pp = power(a[p]), qq = power(a[q]), m = std::sqrt(std::norm(g));
                if (!(m > 1e-15 * std::sqrt(pp * qq)) || !(m > 1e-290)) continue;
                done = false;
                const double zeta = (qq - pp) / (2 * m), t = (zeta >= 0 ? 1 : -1) / (std::fabs(zeta) + std::sqrt(1 + zeta * zeta));
                const double c = 1 / std::sqrt(1 + t * t);
                const cd s = c * t * g / m;
                for (auto* w : {&a, &v}) {
                    for (size_t i = 0; i < (*w)[p].size(); ++i) {
                        const cd x = (*w)[p][i], y = (*w)[q][i];
                        (*w)[p][i] = c * x - std::conj(s) * y;
                        (*w)[q][i] = s * x + c * y;
                    }
                }
            }
        }
        if (done) break;
    }
    size_t best = 0;
    for (size_t i = 1; i < n; ++i)
        if (power(a[i]) < power(a[best])) best = i;
    return v[best];
}

// Values at xx of a rational fit of the samples y(x): AAA algorithm (Nakatsukasa, Sete and Trefethen, 2018).  An impedance is a smooth
// function with a few poles, so this follows narrow resonances that fall between samples.
static std::vector<cd> rational(std::vector<double> x, const std::vector<cd>& y, std::vector<double> xx) {
    const size_t n = x.size();
    const double mid = (x[0] + x[n - 1]) / 2, half = (x[n - 1] - x[0]) / 2;
    for (double& v : x) v = (v - mid) / half;
    for (double& v : xx) v = (v - mid) / half;
    std::vector<char> left(n, 1);
    std::vector<size_t> sup;
    std::vector<cd> w, fit(n);
    cd mean = 0;
    double top = 0;
    for (const cd& v : y) {
        mean += v / static_cast<double>(n);
        top = std::max(top, std::abs(v));
    }
    std::fill(fit.begin(), fit.end(), mean);
    const auto eval = [&](double at) {
        cd num = 0, den = 0;
        for (size_t j = 0; j < sup.size(); ++j) {
            const cd c = w[j] / (at - x[sup[j]]);
            num += c * y[sup[j]];
            den += c;
        }
        return std::norm(den) > 1e-300 ? num / den : mean;
    };
    for (size_t it = 0; it < n / 2; ++it) {
        size_t k = 0;
        double worst = -1;
        for (size_t i = 0; i < n; ++i)
            if (left[i] && std::abs(y[i] - fit[i]) > worst) worst = std::abs(y[i] - fit[i]), k = i;
        sup.push_back(k);
        left[k] = 0;
        std::vector<std::vector<cd>> a(sup.size());
        for (size_t j = 0; j < sup.size(); ++j)
            for (size_t i = 0; i < n; ++i)
                if (left[i]) a[j].push_back((y[i] - y[sup[j]]) / (x[i] - x[sup[j]]));
        w = smallestVector(std::move(a));
        double err = 0;
        for (size_t i = 0; i < n; ++i) {
            fit[i] = left[i] ? eval(x[i]) : y[i];
            err = std::max(err, std::abs(y[i] - fit[i]));
        }
        if (err < 1e-5 * top) break;
    }
    std::vector<cd> out;
    for (double v : xx) {
        const auto hit = std::find_if(sup.begin(), sup.end(), [&](size_t s) { return std::fabs(v - x[s]) < 1e-12; });
        out.push_back(hit != sup.end() ? y[*hit] : eval(v));
    }
    return out;
}

// ------------------------------------------------------------------ model

// A design plus its thin-wire model, placed as the user asked (height, vertical mounting).
struct Model {
    struct State {
        cd z;                                       // input impedance
        std::vector<cd> cur;
        double wires, input;                        // power accepted by the wires, and at the input (with the loss of the lines)
    };
    double f, lam, lift = 0, coil = 0;              // coil: henries that cancel the reactance at f
    Design D;
    std::unique_ptr<Wires> w;

    Model(const Type& t, double freq, const Params& p) : f(freq), lam(kC0 / freq), D(t.make(p, lam, freq)) {
        if (D.est) return;
        std::vector<Wire> wires = D.wires;
        double low = 1e30, total = 0;
        for (Wire& q : wires) {
            for (size_t i = 0; i < q.pts.size(); ++i) {
                q.pts[i] = place(q.pts[i]);
                low = std::min(low, q.pts[i].z);
                if (i) total += std::sqrt(std::pow(q.pts[i].x - q.pts[i - 1].x, 2) + std::pow(q.pts[i].y - q.pts[i - 1].y, 2) + std::pow(q.pts[i].z - q.pts[i - 1].z, 2));
            }
        }
        const auto env = p.choice.find("env"), mat = p.choice.find("material");
        bool ground = D.screen;
        if (!ground && env != p.choice.end() && env->second == "perfect ground") {
            ground = true;
            lift = p.n("height_m") - low;
            if (p.n("height_m") > 12 * lam) throw Error(format("the ground model is limited to heights of 12 wavelengths (%.1f m here)", 12 * lam));
            for (Wire& q : wires)
                for (Vec3& v : q.pts) v.z += lift;
        }
        w = std::make_unique<Wires>(wires, D.ports, std::max(D.seg * lam, total / 170), ground, conductivity(mat == p.choice.end() ? "copper" : mat->second));
        if (D.coil) coil = std::max(0.0, -at(f).z.imag() / (2 * kPiD * f));
    }
    Vec3 place(const Vec3& q) const { return D.rotate ? Vec3{q.x, -q.z, q.y + lift} : Vec3{q.x, q.y, q.z + lift}; }

    State at(double fr) const {
        std::vector<cd> y, cur;
        w->solve(fr, y, cur);
        const size_t n = w->ports();
        const Feed e = D.excite ? D.excite(y, fr) : Feed{{1.0}, y[0]};
        if (!(std::norm(e.i) > 1e-60)) throw Error("the model of this antenna cannot be solved");
        State s;
        s.z = 1.0 / e.i + cd(0, 2 * kPiD * fr * coil);
        s.cur.resize(cur.size() / n);
        for (size_t m = 0; m < s.cur.size(); ++m)
            for (size_t k = 0; k < n; ++k) s.cur[m] += cur[m * n + k] * e.v[k];
        double power = 0;
        for (size_t i = 0; i < n; ++i)
            for (size_t k = 0; k < n; ++k) power += (std::conj(e.v[i]) * y[i * n + k] * e.v[k]).real();
        s.wires = power / 2;
        s.input = e.i.real() / 2;
        return s;
    }
};

// ------------------------------------------------------------------ tuning

using Tuned = std::map<std::string, double>;

static cd impedance(const Type& t, double f, Params p, double trim, double tap = 0) {
    p.num["trim"] = trim;
    if (tap > 0) p.num["tap_pct"] = tap;
    return Model(t, f, p).at(f).z;
}

// Trim for zero reactance (secant).
static Tuned tuneLength(const Type& t, double f, const Params& p) {
    const auto x = [&](double k) { return impedance(t, f, p, k).imag(); };
    double a = p.trim(), fa = x(a), b = std::clamp(a * (fa < 0 ? 1.01 : 0.99), 0.6, 1.5), fb = x(b);
    for (int i = 0; i < 8 && std::fabs(fb) >= 0.2 && fb != fa; ++i) {
        const double step = std::clamp(-fb * (b - a) / (fb - fa), -0.06, 0.06);
        a = b;
        fa = fb;
        b = std::clamp(b + step, 0.6, 1.5);
        fb = x(b);
    }
    if (!(std::fabs(fb) <= 2)) throw Error("no resonance found near this length");
    return {{"trim", roundTo(b, 5)}};
}

// Length and tap of a J-pole for 50 ohm: damped Newton on the reflection coefficient.
static Tuned tuneTap(const Type& t, double f, const Params& p) {
    const auto g = [&](double trim, double tap) {
        const cd z = impedance(t, f, p, trim, tap);
        return (z - 50.0) / (z + 50.0);
    };
    const double start[][2] = {{p.trim(), p.n("tap_pct")}, {1.0, 12.0}, {0.96, 8.0}, {1.02, 20.0}};
    double best = 1e30, trim = 1, tap = 0;
    for (const auto& s : start) {
        double v0 = s[0], v1 = s[1];
        cd e = g(v0, v1);
        for (int i = 0; i < 7 && std::abs(e) >= 0.01; ++i) {
            const cd d0 = (g(v0 + 0.002, v1) - e) / 0.002, d1 = (g(v0, v1 + 0.2) - e) / 0.2;
            const double det = d0.real() * d1.imag() - d1.real() * d0.imag();
            if (!(std::fabs(det) > 1e-30)) break;
            double s0 = (d1.real() * e.imag() - d1.imag() * e.real()) / det, s1 = (d0.imag() * e.real() - d0.real() * e.imag()) / det;
            const double k = std::min({1.0, 0.03 / std::max(std::fabs(s0), 1e-9), 5 / std::max(std::fabs(s1), 1e-9)});
            v0 = std::clamp(v0 + s0 * k, 0.6, 1.5);
            v1 = std::clamp(v1 + s1 * k, 2.0, 60.0);
            e = g(v0, v1);
        }
        if (std::abs(e) < best) best = std::abs(e), trim = v0, tap = v1;
        if (best < 0.05) break;
    }
    if (!(best <= 0.2)) throw Error("no 50 ohm match found with this spacing and diameter");
    return {{"trim", roundTo(trim, 5)}, {"tap_pct", roundTo(tap, 3)}};
}

// ------------------------------------------------------------------ JSON

static std::string list(const std::vector<std::string>& v) {
    std::string o = "[";
    for (const auto& s : v) o += (o.size() > 1 ? "," : "") + s;
    return o + "]";
}
static std::string texts(const std::vector<std::string>& v) {
    std::vector<std::string> q;
    for (const auto& s : v) q.push_back(Json::quote(s));
    return list(q);
}
template <class T, class F>
static std::string numbers(const std::vector<T>& v, int decimals, F f) {
    std::vector<std::string> q;
    for (const T& x : v) q.push_back(Json::number(f(x), decimals));
    return list(q);
}
static std::string num(double v) { return format("%.10g", v); }

// ------------------------------------------------------------------ matching

static std::string matching(cd z, double z0, double f, bool balanced, bool tunable) {
    const double s = swr(z, z0), g = (s - 1) / (s + 1), lam = kC0 / f, w = 2 * kPiD * f, loss = -10 * std::log10(std::max(1 - g * g, 1e-6));
    std::vector<std::string> st;
    if (s <= 1.5) {
        st.push_back("Direct connection is fine.");
    } else {
        if (std::fabs(z.imag()) > 0.25 * z.real()) {
            const std::string part = z.imag() < 0 ? format("%.0f nH", -z.imag() / w * 1e9) : format("%.1f pF", 1e12 / (w * z.imag()));
            const std::string what = format("Cancel the reactance (%+.0f %s) ", z.imag(), kOhm);
            st.push_back(what + (tunable ? "first: use Tune, or " + part + " in series." : "with " + part + " in series."));
        }
        if (swr(z.real(), z0) > 1.3) {
            static const struct { double z; const char* text; } common[] = {{25, "two 50 Ω cables in parallel"}, {37.5, "two 75 Ω cables in parallel"},
                {50, "50 Ω coax"}, {75, "75 Ω coax"}, {93, "RG-62, 93 Ω coax"}, {150, "two 75 Ω cables in series"}};
            const double zc = std::sqrt(z.real() * z0);
            const auto near = std::min_element(std::begin(common), std::end(common), [&](const auto& a, const auto& b) {
                return std::fabs(std::log(a.z / zc)) < std::fabs(std::log(b.z / zc));
            });
            const double got = swr(near->z * near->z / z.real(), z0);
            std::string t = format("Quarter-wave section of %.0f %s: %.0f mm of solid-dielectric coax (velocity factor 0.66) or %.0f mm of foam (0.82).", zc, kOhm,
                                   250 * lam * 0.66, 250 * lam * 0.82);
            if (got < s - 0.1) t += format(" Nearest common one: %s, which gives SWR %.1f.", near->text, got);
            st.push_back(t);
            for (int n : {4, 6, 9}) {
                if (swr(z.real() / n, z0) < std::min(1.6, s - 0.3)) {
                    st.push_back(format("Or a %d:1 balun (SWR %.1f).", n, swr(z.real() / n, z0)));
                    break;
                }
            }
        }
    }
    if (balanced) st.push_back("The antenna is balanced: use a balun or a choke at the feed point.");
    if (s > 1.5)
        st.push_back(format("Left as it is, reception loses about %.1f dB", roundTo(loss, 2)) + (loss < 1.5 ? ": often acceptable for listening." : "."));
    return Json().add("z0", z0, 0).add("swr", s, 2).add("mismatch_db", loss, 2).raw("steps", texts(st)).str();
}

// Turns of an air coil (Wheeler) with about 1/100 of a wavelength of diameter and a pitch of two wire diameters.
static std::string coilHint(double henries, double dMm, double lam) {
    const double dia = std::clamp(lam * 10, 5.0, 25.0), wire = std::min(dMm, 2.0), r = dia / 20;     // cm
    double n = 1;
    for (int i = 0; i < 40; ++i) n = std::sqrt(henries * 1e6 * (9 * r + 10 * std::max(n * 2 * wire / 10, 0.05)) / (0.394 * r * r));
    return format("for example %.1f turns of %g mm wire, Ø %.0f mm, %.0f mm long", n, wire, dia, n * 2 * wire);
}

// ------------------------------------------------------------------ patterns

struct Gains {                                      // linear: total, right-hand and left-hand circular
    std::vector<double> t, r, l;
};
using Pattern = std::function<Gains(const std::vector<double>& theta, const std::vector<double>& phi)>;

struct Cuts {
    double theta, phi, gain, elev, azEl;            // direction and value of the maximum; elevation of the azimuth cut
    Gains el, az;
};

static Cuts cuts(const Pattern& power, bool ground, bool sky) {
    constexpr int nt = 37, np = 72;                 // 5 degree grid
    std::vector<double> th, ph;
    for (int i = 0; i < nt; ++i)
        for (int j = 0; j < np; ++j) th.push_back(5 * i * kDeg), ph.push_back(5 * j * kDeg);
    const std::vector<double> g = power(th, ph).t;
    const double top = *std::max_element(g.begin(), g.end()), lim = top * std::pow(10, -0.015);      // 0.15 dB: numerical and constructive asymmetry
    bool anyUp = false;
    for (int k = 0; k < nt * np; ++k) anyUp = anyUp || (g[k] >= lim && k / np <= 18);
    // among equal directions prefer the zenith for antennas that look up, otherwise the horizon, then azimuth 0
    std::array<double, 3> best{1e9, 0, 0};
    int at = 0;
    for (int k = 0; k < nt * np; ++k) {
        const int i = k / np, j = k % np;
        if (g[k] < lim || (anyUp && i > 18)) continue;
        const std::array<double, 3> key{sky ? 5.0 * i : std::fabs(90 - 5.0 * i), -roundTo(dB(g[k]), 1), static_cast<double>(std::min(j, 72 - j))};
        if (key < best) best = key, at = k;
    }
    Cuts c;
    c.theta = th[at];
    c.phi = ph[at];
    c.gain = g[at];
    std::vector<double> ft, fp;                     // 1 degree grid around it
    for (int a = -4; a <= 4; ++a)
        for (int b = -4; b <= 4; ++b) ft.push_back(std::clamp((5.0 * (at / np) + a) * kDeg, 0.0, kPiD)), fp.push_back((5.0 * (at % np) + b) * kDeg);
    const std::vector<double> fine = power(ft, fp).t;
    const size_t m = std::max_element(fine.begin(), fine.end()) - fine.begin();
    if (fine[m] > top * 1.0005) c.theta = ft[m], c.phi = fp[m], c.gain = fine[m];
    c.gain = std::max(c.gain, top);
    if (c.theta < 1.5 * kDeg) c.theta = c.phi = 0;
    c.elev = 90 - c.theta / kDeg;
    c.azEl = c.elev <= 60 ? c.elev : ground ? 20 : 0;
    std::vector<double> t, p, at2(kCut, (90 - c.azEl) * kDeg), az;
    for (int i = 0; i < kCut; ++i) {
        const double e = i * kStep * kDeg;
        const bool front = i <= kCut / 4 || i >= kCut - kCut / 4;
        t.push_back(std::acos(std::clamp(std::sin(e), -1.0, 1.0)));
        p.push_back(front ? c.phi : c.phi + kPiD);
        az.push_back(e);
    }
    c.el = power(t, p);
    c.az = power(at2, az);
    return c;
}

// Width in degrees between the half-power points around an index of a closed cut.
static std::optional<double> beam(const std::vector<double>& cut, int peak) {
    const int n = static_cast<int>(cut.size());
    const double lim = cut[peak] / 2;
    double w = 0;
    for (int s : {1, -1}) {
        int k = 1;
        while (k <= n / 2 && cut[(peak + s * k + n) % n] >= lim) ++k;
        if (k > n / 2) return std::nullopt;
        const double u = cut[(peak + s * (k - 1) + n) % n], v = cut[(peak + s * k + n) % n];
        w += (k - 1 + (u - lim) / std::max(u - v, 1e-12)) * kStep;
    }
    return w;
}

// ------------------------------------------------------------------ bandwidth

struct Band {
    double lo = 0, hi = 0;
    bool openLo = false, openHi = false;            // it goes on beyond the sweep
};

// Contiguous band around f0 with SWR <= limit.
static std::optional<Band> band(const std::vector<double>& fs, const std::vector<cd>& z, double f0, double z0, double limit) {
    std::vector<double> ff{f0};
    for (int i = 0; i <= 800; ++i) ff.push_back(fs.front() + (fs.back() - fs.front()) * i / 800);
    std::sort(ff.begin(), ff.end());
    const auto ok = [&](size_t i) {
        const size_t k = std::clamp<size_t>(std::upper_bound(fs.begin(), fs.end(), ff[i]) - fs.begin(), 1, fs.size() - 1);
        const double t = std::clamp((ff[i] - fs[k - 1]) / (fs[k] - fs[k - 1]), 0.0, 1.0);
        return swr(z[k - 1] * (1 - t) + z[k] * t, z0) <= limit;
    };
    size_t a = std::lower_bound(ff.begin(), ff.end(), f0) - ff.begin(), b = a;
    if (!ok(a)) return std::nullopt;
    while (a > 0 && ok(a - 1)) --a;
    while (b + 1 < ff.size() && ok(b + 1)) ++b;
    return Band{ff[a], ff[b], a == 0, b + 1 == ff.size()};
}

// ------------------------------------------------------------------ the whole result

struct Cover {
    int el;
    double avg, min, max, rhcp;
};

// Good / fair / poor for a preset, with the reasons.
static std::string suitability(const Preset& s, const std::vector<Cover>& cover, double gain, const std::string& polText, const std::string& pol, bool circ,
                               bool ground, const std::optional<Band>& use) {
    int score = 0;
    std::vector<std::string> why;
    const std::string want = s.pol, where = s.cover;
    if (want == "R") {
        if (pol == "RHCP") {
            why.push_back("Right-hand circular polarisation, like these satellites.");
        } else if (circ) {
            score += 3;
            why.push_back("Wrong hand of circular polarisation: 10-20 dB of loss.");
        } else {
            score += 1;
            why.push_back("Linear polarisation loses 3 dB on circularly polarised satellites.");
        }
    } else if (want == "V") {
        if (circ) {
            score += 1;
            why.push_back("Circular polarisation loses 3 dB on vertical signals.");
        } else if (polText.compare(0, 8, "vertical") != 0) {
            score += 2;
            why.push_back("These signals are vertically polarised: mount it vertically (up to 20 dB of difference in line of sight).");
        } else {
            why.push_back("Vertical polarisation, as these signals use.");
        }
    }
    const auto at = [&](int el) -> const Cover& { return *std::find_if(cover.begin(), cover.end(), [&](const Cover& c) { return c.el == el; }); };
    if (where != "horizon") {
        const auto level = [&](int el) { return want == "R" ? at(el).rhcp : at(el).avg; };
        if (gain > 9.5) {
            score += 1;
            why.push_back("Directional: it has to follow the satellite.");
        } else if (std::min({level(30), level(60), level(90)}) < -8) {
            score += 1;
            why.push_back("It has a deep null in part of the sky.");
        } else {
            why.push_back("Good coverage of the sky.");
        }
    }
    if (where != "sky") {
        const Cover& low = at(ground ? 10 : 0);
        if (low.max < -5) {
            score += 2;
            why.push_back("Little gain toward the horizon.");
        } else if (low.max - low.min > 8) {
            if (where == "horizon") why.push_back("Directional: point it at the station, or choose an omnidirectional type for all directions.");
        } else {
            why.push_back("Receives from all directions around the horizon.");
        }
    }
    if (!use) {
        score += 1;
        why.push_back("Not resonant at the target: tune it.");
    } else if (use->lo > s.lo * 1.0001 || use->hi < s.hi * 0.9999) {
        const bool miss = use->hi - use->lo < 0.4 * (s.hi - s.lo);
        score += miss;
        why.push_back(format("Its usable bandwidth (%.3g MHz) is narrower than the band (%.3g MHz)", (use->hi - use->lo) / 1e6, (s.hi - s.lo) / 1e6) +
                      (miss ? "." : ", with somewhat more loss at the edges."));
    } else {
        why.push_back("Covers the whole band.");
    }
    const char* rating[] = {"good", "fair", "poor"};
    return Json().add("preset", s.title).add("rating", rating[std::min(score, 2)]).raw("reasons", texts(why)).str();
}

// 2D lines in mm for the usual view of the type, and the same lines in 3D as mounted, with the axes of the patterns.
static std::string drawing(const Model& m) {
    const Design& D = m.D;
    const auto flat = [&](const Vec3& q) {
        return "[" + Json::number((D.view == "yz" ? q.y : q.x) * 1000, 2) + "," + Json::number((D.view == "xy" ? q.y : q.z) * 1000, 2) + "]";
    };
    const auto solid = [&](const Vec3& v) {
        const Vec3 q = m.place(v);
        return "[" + Json::number(q.x * 1000, 2) + "," + Json::number(q.y * 1000, 2) + "," + Json::number(q.z * 1000, 2) + "]";
    };
    std::vector<std::string> lines, wires, feeds, feeds3, marks, words;
    const auto line = [&](const std::vector<Vec3>& pts, const std::string& cls, double d) {
        std::vector<std::string> a, b;
        for (const Vec3& q : pts) a.push_back(flat(q)), b.push_back(solid(q));
        lines.push_back(Json().raw("pts", list(a)).add("cls", cls).str());
        Json j;
        j.raw("pts", list(b)).add("cls", cls);
        if (d > 0) j.add("d_mm", d * 1000, 2);
        wires.push_back(j.str());
    };
    for (const Polyline& e : D.extra) line(e.pts, e.cls, 0);
    for (const Wire& w : D.wires) line(w.pts, "wire", 2 * w.r);
    if (!D.est) {
        const Vec3 q = D.wires[D.ports[0].wire].pts[D.ports[0].vertex];
        feeds.push_back(flat(q));
        feeds3.push_back(solid(q));
    }
    for (const Mark& k : D.marks) marks.push_back("[" + flat(k.a) + "," + flat(k.b) + "," + Json::quote(k.text) + "]");
    for (const Text& t : D.texts) words.push_back("[" + flat(t.at) + "," + Json::quote(t.text) + "]");
    return Json().raw("lines", list(lines)).raw("feeds", list(feeds)).raw("marks", list(marks)).raw("texts", list(words))
        .add("view", D.view == "yz" ? "front view" : D.view == "xz" ? "side view" : "top view").raw("wires3d", list(wires)).raw("feeds3d", list(feeds3)).str();
}

static bool oneOf(const std::string& s, std::initializer_list<const char*> l) { return std::find(l.begin(), l.end(), s) != l.end(); }

static std::string analyse(const std::string& kind, double f, const Fields& given, bool wantTune) {
    const Type* type = findType(kind);
    if (!type) throw Error("unknown antenna type");
    if (!finite(f) || f < 1e6 || f > 6e9) throw Error("the frequency must be between 1 MHz and 6 GHz");
    std::vector<std::string> automatic;
    Params p = normalise(*type, f, given, automatic);
    const double lam = kC0 / f;
    Tuned tuned;
    const auto isTuned = [&](const std::string& n) { return tuned.count(n) > 0; };
    if (wantTune || (kind == "yagi" && std::find(automatic.begin(), automatic.end(), "trim") != automatic.end())) {
        if (type->tune == Tune::No) throw Error("this type has no resonant length to tune");
        tuned = type->tune == Tune::Tap ? tuneTap(*type, f, p) : tuneLength(*type, f, p);
        for (const auto& [k, v] : tuned) p.num[k] = v;
        if (wantTune) automatic.erase(std::remove_if(automatic.begin(), automatic.end(), isTuned), automatic.end());
    }
    Model m(*type, f, p);
    Design& D = m.D;
    std::vector<std::string> warnings = D.warnings;
    std::string quality = "null";
    const bool circ = D.pol == "RHCP" || D.pol == "LHCP";
    cd z = 50;
    double eff = 1;
    std::vector<double> fs;
    std::vector<cd> zs;
    Pattern power;
    bool ground = false;
    if (!D.est) {
        const Model::State s = m.at(f);
        z = s.z;
        const double pIn = s.input;
        if (!(z.real() > 0) || !(pIn > 0) || !(s.wires > 0)) throw Error("the model is not valid for these dimensions (wires too close or too thick)");
        std::vector<double> xs;
        std::vector<cd> ys;
        const double lo = f * D.spanLo, hi = f * D.spanHi;
        for (int i = 0; i < kSweepPoints; ++i) {
            xs.push_back(lo + (hi - lo) * i / (kSweepPoints - 1));
            ys.push_back(m.at(xs.back()).z);
        }
        for (int i = 0; i < kCurvePoints; ++i) fs.push_back(lo + (hi - lo) * i / (kCurvePoints - 1));
        zs = rational(xs, ys, fs);
        const double rad = m.w->radiated(s.cur, f), balance = (rad + m.w->lossPower(s.cur, f)) / s.wires;
        eff = rad / pIn;
        quality = Json().add("segments", m.w->segments()).add("power_balance", balance, 4).str();
        if (std::fabs(balance - 1) > 0.03)
            warnings.push_back("The model does not conserve power well here (wires too close or too thick): treat the numbers as rough.");
        power = [&m, f, pIn, cur = s.cur](const std::vector<double>& th, const std::vector<double>& ph) {
            const size_t n = th.size();
            std::vector<cd> et(n), ep(n);
            m.w->far(cur, f, th.data(), ph.data(), n, et.data(), ep.data());
            Gains g{std::vector<double>(n), std::vector<double>(n), std::vector<double>(n)};
            const double k = 4 * kPiD / pIn;
            for (size_t i = 0; i < n; ++i) {
                const cd j(-ep[i].imag(), ep[i].real());
                g.t[i] = k * (std::norm(et[i]) + std::norm(ep[i]));
                g.r[i] = k * std::norm(et[i] + j) / 2;
                g.l[i] = k * std::norm(et[i] - j) / 2;
            }
            return g;
        };
        if (m.coil > 0) D.dims.insert(D.dims.begin() + 1, {"Series coil", std::nullopt, coilHint(m.coil, p.n("d_mm"), lam), format("%.0f nH", m.coil * 1e9)});
        ground = m.w->ground();
    } else {
        const Estimate& e = *D.est;
        eff = e.eff;
        if (e.q > 0) {
            const double half = std::min(0.12, 3 / e.q);
            for (int i = 0; i <= 60; ++i) {
                fs.push_back(f * (1 - half + 2 * half * i / 60));
                const cd u(1, e.q * (fs[i] / f - f / fs[i]));
                zs.push_back(kind == "patch" ? z / u : z * u);
            }
        }
        power = [&e](const std::vector<double>& th, const std::vector<double>& ph) {
            Gains g;
            for (size_t i = 0; i < th.size(); ++i) g.t.push_back(e.pattern(th[i], ph[i]));
            return g;
        };
        ground = kind == "patch";
    }
    const Cuts c = cuts(power, ground, circ || kind == "vdipole" || kind == "patch");
    const double gain = D.est ? D.est->gain : dB(c.gain), azimuth = std::fmod(std::nearbyint(c.phi / kDeg) + 360, 360);
    std::string pol = D.pol == "RHCP" ? "right-hand circular" : D.pol == "LHCP" ? "left-hand circular" : "";
    std::optional<double> axial, frontBack;
    if (!D.est) {
        const Gains g = power({c.theta}, {c.phi});
        const double a = std::sqrt(g.r[0]), b = std::sqrt(g.l[0]);
        if (circ) axial = 20 * std::log10((a + b) / std::max(std::fabs(a - b), 1e-3 * (a + b)));
        const auto mount = p.choice.find("mount");
        const bool vertical = (mount != p.choice.end() && mount->second == "vertical") || oneOf(kind, {"gp", "five8", "jpole", "slimjim", "collinear"});
        if (pol.empty()) pol = vertical ? "vertical" : "horizontal";
    } else if (pol.empty()) {
        pol = kind == "discone" ? "vertical" : kind == "smallloop" ? "vertical (loop standing up)" : "linear";
    }
    if (std::fabs(c.elev) < 30 && !ground) {        // opposite direction, only for antennas that beam along the horizon
        const double fb = gain - dB(power({kPiD - c.theta}, {c.phi + kPiD}).t[0]);
        if (fb > 0.5) frontBack = fb;
    }
    const auto index = [](double deg) { return (static_cast<int>(std::nearbyint(deg / kStep)) % kCut + kCut) % kCut; };
    const std::optional<double> beamEl = beam(c.el.t, index(c.elev)), beamAz = c.elev <= 60 ? beam(c.az.t, index(c.phi / kDeg)) : std::nullopt;

    // bandwidth
    const struct { const char* name; double z0; } refs[] = {{"matched", std::max(1.0, z.real())}, {"50", 50}, {"75", 75}};
    Json bands;
    std::optional<Band> use;
    for (const auto& r : refs) {
        Json one;
        bool any = false;
        for (int lim : {2, 3}) {
            std::optional<Band> b;
            if (!fs.empty()) b = band(fs, zs, f, r.z0, lim);
            if (D.band && lim == 2) b = Band{D.band->first, D.band->second};
            if (!b) continue;
            any = true;
            if (r.name[0] == 'm') use = b;          // the one for SWR 3 if there is one
            one.raw(lim == 2 ? "2" : "3", "[" + Json::number(b->lo, 0) + "," + Json::number(b->hi, 0) + (b->openLo ? ",true" : ",false") + (b->openHi ? ",true]" : ",false]"));
        }
        any ? bands.raw(r.name, one.str()) : bands.null(r.name);
    }
    // gain averaged over azimuth at some elevations: what counts for satellites and for omnidirectional use
    std::vector<Cover> cover;
    std::vector<std::string> coverText;
    for (int el : {0, 10, 30, 60, 90}) {
        std::vector<double> az;
        for (int i = 0; i < 24; ++i) az.push_back(15 * i * kDeg);
        const Gains g = power(std::vector<double>(24, (90 - el) * kDeg), az);
        const auto mean = [](const std::vector<double>& v) {
            double s = 0;
            for (double x : v) s += x / static_cast<double>(v.size());
            return dB(s);
        };
        Cover v{el, mean(g.t), dB(*std::min_element(g.t.begin(), g.t.end())), dB(*std::max_element(g.t.begin(), g.t.end())), 0};
        v.rhcp = g.r.empty() ? v.avg : mean(g.r);
        cover.push_back(v);
        Json j;
        j.add("el", el).add("avg", v.avg, 2).add("min", v.min, 2).add("max", v.max, 2);
        if (!g.r.empty()) j.add("rhcp", v.rhcp, 2);
        coverText.push_back(j.str());
    }
    Json pattern;
    pattern.add("step", kStep).raw("el", numbers(c.el.t, 2, dB)).raw("az", numbers(c.az.t, 2, dB)).add("az_el", c.azEl, 0).add("el_az", azimuth, 0);
    if (circ && !c.el.r.empty()) {
        const bool right = D.pol == "RHCP";
        pattern.raw("el_co", numbers(right ? c.el.r : c.el.l, 2, dB)).raw("el_cx", numbers(right ? c.el.l : c.el.r, 2, dB))
            .raw("az_co", numbers(right ? c.az.r : c.az.l, 2, dB)).raw("az_cx", numbers(right ? c.az.l : c.az.r, 2, dB));
    }
    Json params, tunedText;
    for (const Spec& s : type->params) {
        if (s.kind == 'c') params.add(s.name.c_str(), p.c(s.name.c_str()));
        else if (p.num.count(s.name)) params.raw(s.name.c_str(), num(p.n(s.name.c_str())));
        else params.null(s.name.c_str());
    }
    if (wantTune)
        for (const auto& [k, v] : tuned) tunedText.raw(k.c_str(), num(v));
    std::vector<std::string> dims;
    for (const Dim& d : D.dims) {
        Json j;
        j.add("label", d.label);
        d.metres ? j.add("mm", *d.metres * 1000, lam < 0.5 ? 2 : 1) : j.null("mm");
        j.add("note", d.note);
        d.text.empty() ? j.null("text") : j.add("text", d.text);
        dims.push_back(j.str());
    }
    const bool balanced = oneOf(kind, {"dipole", "vdipole", "folded", "yagi", "moxon", "loop", "turnstile", "qfh", "jpole", "slimjim"});
    const auto maybe = [](Json& j, const char* key, const std::optional<double>& v, int decimals) { v ? j.add(key, *v, decimals) : j.null(key); };
    Json j;
    j.add("type", kind).add("title", type->title).add("freq_hz", f, 0).add("wavelength_mm", lam * 1000, 1).raw("params", params.str()).raw("auto", texts(automatic))
        .raw("tuned", tunedText.str()).add("method", D.est ? "estimate" : "simulated")
        .raw("z", "[" + Json::number(z.real(), 1) + "," + Json::number(z.imag(), 1) + "]").add("gain_dbi", gain, 2).add("efficiency", std::min(eff, 1.0), 4)
        .add("peak_el", c.elev, 0).add("peak_az", azimuth, 0).add("polarisation", pol);
    maybe(j, "axial_ratio_db", axial, 1);
    maybe(j, "front_back_db", frontBack, 1);
    maybe(j, "beam_el", beamEl, 0);
    maybe(j, "beam_az", beamAz, 0);
    if (fs.empty()) {
        j.null("sweep");
    } else {
        const auto same = [](double v) { return v; };
        const auto ratio = [&zs](double z0) { return numbers(zs, 2, [z0](cd v) { return std::min(swr(v, z0), 999.0); }); };
        j.raw("sweep", Json().raw("f", numbers(fs, 0, same)).raw("r", numbers(zs, 2, [](cd v) { return v.real(); }))
                           .raw("x", numbers(zs, 2, [](cd v) { return v.imag(); })).raw("swr50", ratio(50)).raw("swr75", ratio(75)).str());
    }
    j.raw("bands", bands.str());
    use ? j.raw("usable_hz", "[" + Json::number(use->lo, 0) + "," + Json::number(use->hi, 0) + "]") : j.null("usable_hz");
    j.raw("cover", list(coverText)).raw("pattern", pattern.str()).raw("dims", list(dims)).raw("drawing", drawing(m))
        .raw("match", list({matching(z, 50, f, balanced, type->tune != Tune::No), matching(z, 75, f, balanced, type->tune != Tune::No)}))
        .raw("notes", texts(D.notes)).raw("warnings", texts(warnings)).add("ground", ground).raw("quality", quality);
    const auto wanted = given.find("preset");
    const Preset* preset = nullptr;
    for (const Preset& s : presets())
        if (wanted != given.end() && wanted->second == s.id) preset = &s;
    preset ? j.raw("suitability", suitability(*preset, cover, gain, pol, D.pol, circ, ground, use)) : j.null("suitability");
    return j.str();
}

std::string designJson(const std::string& type, double freqHz, const std::string& params, bool tune) {
    try {
        return analyse(type, freqHz, parseFields(params), tune);
    } catch (const std::exception& e) {
        return Json().add("error", e.what()).str();
    }
}

std::string infoJson() {
    std::vector<std::string> kinds, bands;
    for (const Type& t : types()) {
        std::vector<std::string> specs;
        for (const Spec& s : t.params) {
            Json j;
            j.add("name", s.name).add("kind", s.kind == 'c' ? "choice" : s.kind == 'i' ? "int" : "num").add("label", s.label);
            if (s.kind == 'c') {
                j.add("default", s.choice).raw("options", texts(s.options));
            } else {
                s.def ? j.raw("default", num(*s.def)) : j.null("default");
                j.raw("min", num(s.lo)).raw("max", num(s.hi)).add("unit", s.unit);
                s.step > 0 ? j.raw("step", num(s.step)) : j.null("step");
            }
            specs.push_back(j.add("help", s.help).str());
        }
        kinds.push_back(Json().add("id", t.id).add("title", t.title).add("tune", t.tune != Tune::No).add("method", t.estimate ? "estimate" : "simulated")
                            .raw("params", list(specs)).str());
    }
    for (const Preset& p : presets())
        bands.push_back(Json().add("id", p.id).add("title", p.title).add("freq_hz", p.f, 0).add("lo_hz", p.lo, 0).add("hi_hz", p.hi, 0).add("pol", p.pol)
                            .add("cover", p.cover).str());
    return "{\"types\":" + list(kinds) + ",\"presets\":" + list(bands) + "," + stationInfo() + "}";
}

}  // namespace sdr::antenna
