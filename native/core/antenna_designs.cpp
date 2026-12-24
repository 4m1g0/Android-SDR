// Antenna designs: dimensions, wires for the simulation or closed formulas, and notes.  See antenna_designs.h.
#include "antenna_designs.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <tuple>

namespace sdr::antenna {

constexpr double kDeg = kPiD / 180;

std::string format(const char* f, ...) {
    char b[600];
    va_list v;
    va_start(v, f);
    std::vsnprintf(b, sizeof b, f, v);
    va_end(v);
    return b;
}

double roundTo(double v, int decimals) {
    if (decimals < 0) return std::nearbyint(v / std::pow(10, -decimals)) * std::pow(10, -decimals);
    return std::strtod(format("%.*f", decimals, v).c_str(), nullptr);
}

bool parseNumber(const std::string& s, double& v) {
    if (s.empty() || s.size() > 60 || s.find_first_not_of("0123456789+-.eE") != std::string::npos) return false;
    char* end = nullptr;
    v = std::strtod(s.c_str(), &end);
    return end == s.c_str() + s.size() && finite(v);
}

Fields parseFields(const std::string& lines) {
    Fields out;
    const auto trim = [](std::string s) {
        const size_t a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
        return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
    };
    for (size_t at = 0; at < lines.size();) {
        const size_t end = std::min(lines.find('\n', at), lines.size());
        const std::string line = lines.substr(at, end - at);
        const size_t eq = line.find('=');
        if (eq != std::string::npos) out[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
        at = end + 1;
    }
    return out;
}

double conductivity(const std::string& m) { return m == "aluminium" ? 3.5e7 : m == "brass" ? 1.5e7 : m == "steel" ? 1.4e6 : 5.8e7; }

// Default conductor: 4 mm at VHF, thinner higher up, 2 mm wire on HF.
static double wireMm(double lam) { return lam < 8 ? std::min(4.0, std::max(0.5, roundTo(lam * 1000 * 0.004, 1))) : 2.0; }

static std::string mm(double metres) { return format("%.0f mm", metres * 1000); }

// Results of the small models below: the tuning of a Yagi asks for the same ones again and again.
static double cached(int what, double a, double b, double c, double (*f)(double, double, double)) {
    static std::mutex m;
    static std::map<std::tuple<int, double, double, double>, double> store;
    const auto key = std::make_tuple(what, a, b, c);
    {
        std::lock_guard<std::mutex> l(m);
        const auto it = store.find(key);
        if (it != store.end()) return it->second;
    }
    const double v = f(a, b, c);
    std::lock_guard<std::mutex> l(m);
    if (store.size() > 4096) store.clear();
    return store[key] = v;
}

// Self-reactance of a centre-fed dipole, both in wavelengths.
static double selfX(double length, double d) {
    return cached(0, length, d, 0, [](double len, double dia, double) {
        const Wires w({{{{0, 0, -len / 2}, {0, 0, 0}, {0, 0, len / 2}}, dia / 2}}, {{0, 1}}, std::max(0.026, 2.05 * dia / 2));
        std::vector<cd> y, cur;
        w.solve(kC0, y, cur);
        return (1.0 / y[0]).imag();
    });
}

// Length of an element of diameter d with the reactance of one of `length` and dRef.
double sameReactance(double length, double dRef, double d) {
    return cached(1, length, dRef, d, [](double len, double ref, double dia) {
        const double want = selfX(len, ref);
        double a = len, b = len * 0.985, fa = selfX(a, dia) - want, fb = selfX(b, dia) - want;
        for (int i = 0; i < 6 && std::fabs(fb) >= 0.02 && fa != fb; ++i) {
            const double next = b - fb * (b - a) / (fb - fa);
            a = b;
            fa = fb;
            b = std::clamp(next, 0.3, 0.6);
            fb = selfX(b, dia) - want;
        }
        return b;
    });
}

// ------------------------------------------------------------------ wire antennas

static Design dipole(const Params& p, double lam, double) {
    const double L = 0.475 * lam * p.trim(), cut = L * p.n("vf");
    Design D;
    D.rotate = p.c("mount") == "vertical";
    D.wires = {{{{0, -L / 2, 0}, {0, 0, 0}, {0, L / 2, 0}}, p.n("d_mm") / 2000}};
    D.dim("Total length", cut, "tip to tip, including the feed gap");
    D.dim("Each arm", cut / 2, "cut two");
    D.marks = {{{0, -L / 2, 0}, {0, L / 2, 0}, mm(cut)}, {{0, 0, 0}, {0, L / 2, 0}, mm(cut / 2)}};
    D.notes = {"Feed it at the centre through a 1:1 current balun: a ferrite clamp or 5-6 turns of the coax next to the feed point.",
               "Keep the coax at right angles to the arms for at least a quarter wave.", "Cut a little long and trim both ends equally."};
    return D;
}

static Design vdipole(const Params& p, double lam, double) {
    const double a = p.n("angle") * kDeg / 2, arm = 0.2375 * lam * p.trim(), cut = arm * p.n("vf"), tips = 2 * cut * std::sin(a);
    const Vec3 e1{arm * std::cos(a), arm * std::sin(a), 0}, e2{e1.x, -e1.y, 0};
    const std::string angle = format("%.0f°", p.n("angle"));
    Design D;
    D.view = "xy";
    D.rotate = p.c("mount") == "vertical";
    D.wires = {{{e2, {0, 0, 0}, e1}, p.n("d_mm") / 2000}};
    D.dim("Each arm", cut, "cut two");
    D.info("Angle between the arms", "", angle);
    D.dim("Tip to tip", tips);
    D.marks = {{{0, 0, 0}, e1, mm(cut)}, {e2, e1, mm(tips)}};
    D.texts = {{{0, 0, 0}, angle}};
    D.notes = {"For 137 MHz satellites lay it flat (arms horizontal), with the V pointing north or south and clear sky around it.",
               "Being linear it loses 3 dB on circularly polarised satellites, but it has no null overhead and is very easy to build.",
               "Two rods in a screw terminal block are enough; add a ferrite clamp on the coax."};
    return D;
}

// Vertical radiator over radials or a metal sheet, fed at its base.
static void vertical(const Params& p, double lam, Design& D, double L, double radial) {
    const double r = p.n("d_mm") / 2000, a = p.n("droop") * kDeg;
    D.view = "xz";
    D.wires = {{{{0, 0, 0}, {0, 0, L}}, r}};
    D.ports = {{0, 0}};
    if (p.c("ground") == "metal sheet") {
        D.screen = true;
        D.extra = {{{{-0.3 * lam, 0, 0}, {0.3 * lam, 0, 0}}, "metal"}};
        return;
    }
    const int n = static_cast<int>(p.n("radials"));
    for (int i = 0; i < n; ++i) {
        const double t = 2 * kPiD * i / n;
        D.wires.push_back({{{0, 0, 0}, {radial * std::cos(a) * std::cos(t), radial * std::cos(a) * std::sin(t), -radial * std::sin(a)}}, r});
    }
}

static Design groundPlane(const Params& p, double lam, double) {
    const double L = 0.236 * lam * p.trim(), R = 0.245 * lam, cut = L * p.n("vf"), rc = R * p.n("vf");
    Design D;
    vertical(p, lam, D, L, R);
    D.dim("Radiator", cut, "to the centre pin of the connector");
    D.marks = {{{0, 0, 0}, {0, 0, L}, mm(cut)}};
    if (!D.screen) {
        D.dim("Radials", rc, format("cut %.0f", p.n("radials")));
        D.info("Radial droop", "below the horizontal", format("%.0f°", p.n("droop")));
        D.marks.push_back({D.wires[1].pts[0], D.wires[1].pts[1], mm(rc)});
    }
    D.notes = {"Radials bent down about 45° bring the impedance near 50 ohm; flat ones give about 23 ohm.",
               "A panel connector (SO-239, N) is a handy base: radiator on the pin, radials on the four screws.",
               "Put a ferrite clamp or a few turns of coax right below the radials, or the outside of the coax radiates too."};
    return D;
}

static Design fiveEighth(const Params& p, double lam, double) {
    const double L = p.n("length_wl") * lam, R = 0.25 * lam, cut = L * p.n("vf"), rc = R * p.n("vf");
    Design D;
    D.spanLo = 0.94, D.spanHi = 1.06;
    vertical(p, lam, D, L, R);
    D.dim("Radiator", cut, "above the coil");
    D.marks = {{{0, 0, 0}, {0, 0, L}, mm(cut)}};
    if (!D.screen) {
        D.dim("Radials", rc, format("cut %.0f", p.n("radials")));
        D.marks.push_back({D.wires[1].pts[0], D.wires[1].pts[1], mm(rc)});
    }
    D.coil = true;
    D.notes = {"The radiator is longer than resonance: the series coil at the base cancels its capacitive reactance.",
               "The extra gain toward the horizon needs a large flat ground (car roof); on short radials the lobe rises.",
               "Fine-tune by stretching or squeezing the coil."};
    return D;
}

static Design foldedDipole(const Params& p, double lam, double) {
    const double L = 0.465 * lam * p.trim(), s = p.n("spacing_mm") / 1000, cut = L * p.n("vf");
    Design D;
    D.rotate = p.c("mount") == "vertical";
    D.wires = {{{{0, 0, 0}, {0, L / 2, 0}, {0, L / 2, s}, {0, -L / 2, s}, {0, -L / 2, 0}, {0, 0, 0}}, p.n("d_mm") / 2000}};
    D.ports = {{0, 0}};
    D.dim("Overall length", cut, "outside to outside");
    D.dim("Spacing", s, "centre to centre of the two conductors");
    D.dim("Conductor needed", 2 * cut + 2 * s, "one piece, with the gap in the middle");
    D.marks = {{{0, -L / 2, 0}, {0, L / 2, 0}, mm(cut)}, {{0, L / 2, 0}, {0, L / 2, s}, mm(s)}};
    D.notes = {"About 280-300 ohm: use a 4:1 balun (half-wave coax loop) for 75 ohm, which leaves a fair match on 50 ohm too.",
               "It has more bandwidth than a plain dipole; the middle of the unbroken side may be earthed to the mast.",
               "300 ohm ribbon also works, with the insulation factor of the ribbon (about 0.9)."};
    return D;
}

struct Nbs {
    double gap, gainDbd;
    std::vector<double> parts;                      // reflector and directors, wavelengths
};
static const std::map<int, Nbs>& nbs() {
    static const std::map<int, Nbs> t = {{3, {0.2, 7.1, {0.482, 0.442}}},
                                         {5, {0.2, 9.2, {0.482, 0.428, 0.424, 0.428}}},
                                         {6, {0.25, 10.2, {0.482, 0.428, 0.420, 0.420, 0.428}}},
                                         {12, {0.2, 12.25, {0.482, 0.432, 0.415, 0.407, 0.398, 0.390, 0.390, 0.390, 0.390, 0.398, 0.407}}}};
    return t;
}
constexpr double kWuSpacing[] = {0.2, 0.075, 0.18, 0.215, 0.25, 0.28, 0.30, 0.315, 0.33, 0.345, 0.36, 0.375};
static const char *const kPlasticBoom = "insulated / plastic boom", *const kContact = "through metal boom, in contact";

// Extra element length in metres for a metal boom of that diameter (m).
static double boomCorrection(double boom, double lam, const std::string& mount) {
    if (mount == kPlasticBoom || boom <= 0) return 0;
    const double b = std::min(boom / lam, 0.055), c = 2 * (12.5975 - 114.5 * b) * b * b * lam;
    return mount == kContact ? c : c / 2;
}

static Design yagi(const Params& p, double lam, double) {
    const int n = static_cast<int>(p.n("elements"));
    const double r = p.n("d_mm") / 2000, d = p.n("d_mm") / 1000 / lam;
    std::string rule = p.c("rule");
    const auto it = nbs().find(n);
    if (rule == "auto") rule = it != nbs().end() ? "NBS" : "DL6WU";
    if (rule == "NBS" && it == nbs().end()) throw Error("the NBS tables cover 3, 5, 6 and 12 elements: choose one of those or the DL6WU rule");
    std::vector<double> pos{0.0}, parts;
    double ref = 0.002;
    if (rule == "NBS") {
        parts = it->second.parts;
        for (int i = 0; i < n - 1; ++i) pos.push_back(0.2 + it->second.gap * i);
        ref = 0.0085;
    } else {
        parts = {0.482};
        for (int j = 1; j < n - 1; ++j) parts.push_back(-3e-6 * j * j * j + 2e-4 * j * j - 0.0049 * j + 0.4595);
        for (int i = 0; i < n - 1; ++i) pos.push_back(pos.back() + kWuSpacing[i]);
    }
    // reflector: slope of figure 9 of the NBS note (thick inductive elements have no equal-reactance length); directors: same reactance
    const double dr = std::max(roundTo(d, 5), 1e-5);
    std::vector<double> lens{0.482 - 0.0093 * std::log10(d / 0.0085), sameReactance(0.458, 0.0085, dr) * p.trim()};
    for (size_t i = 1; i < parts.size(); ++i) lens.push_back(sameReactance(roundTo(parts[i], 5), ref, dr));
    const double corr = boomCorrection(p.n("boom_mm") / 1000, lam, p.c("boom"));
    Design D;
    D.view = "xy";
    D.rotate = p.c("mount") == "vertical";
    D.spanLo = 0.92, D.spanHi = 1.08;
    D.seg = n < 8 ? 1 / 26.0 : 1 / 19.0;
    for (int i = 0; i < n; ++i) {
        const double x = pos[i] * lam, l = lens[i] * lam, cut = l * p.n("vf") + (i != 1 ? corr : 0);
        D.wires.push_back({{{x, -l / 2, 0}, {x, 0, 0}, {x, l / 2, 0}}, r});
        D.dim(i == 0 ? "Reflector" : i == 1 ? "Driven element" : format("Director %d", i - 1), cut, i ? mm(x) + " from the reflector" : "at 0 mm");
        D.texts.push_back({{x, l / 2, 0}, (i == 0 ? "R" : i == 1 ? "E" : format("D%d", i - 1)) + format(" %.0f", cut * 1000)});
        if (i && n <= 8)
            D.marks.push_back({{pos[i - 1] * lam, -0.27 * lam, 0}, {x, -0.27 * lam, 0}, format("%.0f", (x - pos[i - 1] * lam) * 1000)});
    }
    D.ports = {{1, 1}};
    const double end = pos.back() * lam;
    D.extra = {{{{0, 0, 0}, {end, 0, 0}}, "boom"}};
    D.marks.push_back({{0, -0.33 * lam, 0}, {end, -0.33 * lam, 0}, mm(end)});
    D.dim("Boom", end, "between the outer elements; add a few cm at each end");
    if (corr > 0 || corr < 0) D.dim("Boom correction", corr, "already added to the reflector and the directors");
    D.info("Rule", "", rule + (rule == "NBS" ? format(", published gain %.2f dBi", it->second.gainDbd + 2.15) : ""));
    D.notes = {"The reflector goes at the back; the antenna receives best from the side of the directors.",
               "The driven element must be insulated from a metal boom and split at the centre (or use a folded dipole of about the same length).",
               format("Cutting tolerance: about ±%.1f mm for the directors.", 3 * lam)};
    if (rule == "DL6WU" && n < 10)
        D.notes.push_back("The DL6WU family is meant for 10 elements or more; shorter ones work, with a worse front-to-back ratio.");
    if (d < 0.001) D.warnings.push_back("The elements are thinner than the published curves cover (0.001 wavelengths).");
    if (p.c("boom") != kPlasticBoom && p.n("boom_mm") / 1000 / lam > 0.055)
        D.warnings.push_back("The boom is too thick for the correction formula (more than 0.055 wavelengths): use insulated elements above the boom.");
    return D;
}

static Design moxon(const Params& p, double lam, double) {
    const double r = p.n("d_mm") / 2000, k = p.trim(), x = std::log10(p.n("d_mm") / 1000 / lam), v = p.n("vf");
    const double A = (-0.0008571428571 * x * x - 0.009571428571 * x + 0.3398571429) * lam * k;
    const double B = (-0.002142857143 * x * x - 0.02035714286 * x + 0.008285714286) * lam * k;
    const double C = (0.001809523381 * x * x + 0.01780952381 * x + 0.05164285714) * lam, T = (0.001 * x + 0.07178571429) * lam * k;
    const double E = B + C + T, y = A / 2;
    const auto mark = [](const char* name, double m) { return format("%s %.0f", name, m * 1000); };
    Design D;
    D.view = "xy";
    D.rotate = p.c("mount") == "vertical";
    D.wires = {{{{E - B, -y, 0}, {E, -y, 0}, {E, 0, 0}, {E, y, 0}, {E - B, y, 0}}, r}, {{{T, -y, 0}, {0, -y, 0}, {0, y, 0}, {T, y, 0}}, r}};
    D.ports = {{0, 2}};
    D.dim("A: width", A * v, "of both elements");
    D.dim("B: driven element tails", B * v, "bent toward the reflector");
    D.dim("C: gap between the tips", C, "critical: fix it with a plastic tube");
    D.dim("D: reflector tails", T * v);
    D.dim("E: depth", (B + T) * v + C);
    D.dim("Driven element wire", (A + 2 * B) * v, "split at the centre");
    D.dim("Reflector wire", (A + 2 * T) * v);
    D.marks = {{{E, -y, 0}, {E, y, 0}, mark("A", A * v)}, {{E, y, 0}, {E - B, y, 0}, mark("B", B * v)},
               {{E - B, y, 0}, {T, y, 0}, mark("C", C)}, {{T, y, 0}, {0, y, 0}, mark("D", T * v)}};
    D.extra = {{{{0, 0, 0}, {E, 0, 0}}, "boom"}};
    D.notes = {"Direct 50 ohm feed at the centre of the driven element, with a 1:1 choke.",
               "Very good front-to-back ratio in a small size; no metal boom correction is needed on a plastic or wooden frame.",
               "Vertical mounting suits FM voice, AIS and TETRA; the pattern is then a wide cardioid in azimuth."};
    if (x < -6 || x > -2) D.warnings.push_back("The wire diameter is outside the range of the Moxon formulas (1e-6 to 1e-2 wavelengths).");
    return D;
}

static Design jStub(const Params& p, double lam, bool slim) {
    const double r = p.n("d_mm") / 2000, s = p.n("spacing_mm") / 1000, stub = 0.24 * lam, tap = p.n("tap_pct") / 100 * stub, v = p.n("vf");
    const double H = stub + 0.514 * lam * p.trim(), g = std::max(0.012 * lam, 4 * r), side = s + 0.02 * lam;
    Design D;
    D.spanLo = 0.94, D.spanHi = 1.06;
    D.seg = 1 / 26.0;
    std::vector<Vec3> w{{0, s, stub}, {0, s, tap}, {0, s, 0}, {0, 0, 0}, {0, 0, tap}, {0, 0, H}};
    if (slim) w.insert(w.end(), {{0, s, H}, {0, s, stub + g}});
    D.wires = {{w, r}, {{{0, 0, tap}, {0, s / 2, tap}, {0, s, tap}}, r}};
    D.ports = {{1, 1}};
    D.dim("Total height", H * v);
    D.dim("Stub", stub * v, "short side, from the bottom");
    if (slim) D.dim("Gap above the stub", g);
    D.dim("Tap", tap * v, "feed point, from the bottom");
    D.dim("Spacing", s, "centre to centre");
    D.marks = {{{0, 0, 0}, {0, 0, H}, mm(H * v)}, {{0, s, 0}, {0, s, stub}, mm(stub * v)}, {{0, side, 0}, {0, side, tap}, "tap " + mm(tap * v)}};
    return D;
}

static Design jpole(const Params& p, double lam, double) {
    Design D = jStub(p, lam, false);
    D.notes = {"Coax centre to the long side, shield to the stub side, both at the tap height; the bottom may be earthed.",
               "“Tune” finds the length and the tap for 50 ohm. When building, slide the tap for the lowest SWR.",
               "Needs a choke below the feed point: without it the coax becomes part of the antenna."};
    return D;
}

static Design slimJim(const Params& p, double lam, double) {
    Design D = jStub(p, lam, true);
    D.notes = {"A J-pole with a folded half-wave radiator; often made of 300 or 450 ohm ribbon (set the insulation factor to about 0.9).",
               "In free space the model gives practically the gain of a J-pole or a dipole, not the 6 dB sometimes claimed.",
               "“Tune” finds the length and the tap for 50 ohm. Add a choke below the feed point."};
    return D;
}

// Solves (Y + N) v = 1 A into port 0 and scales it to 1 V there.
static Feed feedNetwork(std::vector<cd> y, const std::vector<cd>& net, int n) {
    for (size_t i = 0; i < y.size(); ++i) y[i] += net[i];
    Feed r;
    r.v.assign(n, 0);
    r.v[0] = 1;
    if (!solveLinear(y, n, r.v, 1) || !(std::abs(r.v[0]) > 1e-30)) throw Error("the model of this antenna cannot be solved");
    r.i = 1.0 / r.v[0];
    for (cd& v : r.v) v *= r.i;
    return r;
}

static Design collinear(const Params& p, double lam, double f) {
    const int n = static_cast<int>(p.n("sections"));
    const Coax& cable = *std::find_if(cables().begin(), cables().end(), [&](const Coax& c) { return c.name == p.c("coax"); });
    const double sec = cable.vf * lam / 2, whip = 0.2375 * lam, H = 2 * whip + sec * n;
    std::vector<double> z{0.0, whip};
    for (int i = 0; i < n; ++i) z.push_back(whip + sec * (i + 1));
    z.push_back(H);
    Design D;
    D.view = "xz";
    D.spanLo = 0.95, D.spanHi = 1.05;
    D.seg = 1 / 22.0;
    D.wires = {{{}, cable.mm / 2000}};
    for (double x : z) D.wires[0].pts.push_back({0, 0, x});
    D.ports.clear();
    for (int i = 0; i <= n; ++i) D.ports.push_back({0, i + 1});
    // every joint is linked to the next by one crossed section of coax
    D.excite = [n, sec, f, lam, &cable](const std::vector<cd>& y, double fr) {
        const cd g(coaxDb(cable, 1, fr) / 8.686, 2 * kPiD / (lam * cable.vf) * fr / f), a = std::exp(g * sec), b = 1.0 / a;
        const cd sh = (a - b) / 2.0, y11 = (a + b) / 2.0 / (cable.z * sh), y12 = 1.0 / (cable.z * sh);        // +y12: crossed
        const int m = n + 1;
        std::vector<cd> net(static_cast<size_t>(m) * m);
        for (int i = 0; i < n; ++i) {
            net[i * m + i] += y11;
            net[(i + 1) * m + i + 1] += y11;
            net[i * m + i + 1] += y12;
            net[(i + 1) * m + i] += y12;
        }
        return feedNetwork(y, net, m);
    };
    D.dim("Coax sections", sec, format("cut %d, electrical half waves (shield to shield)", n));
    D.dim("Top whip", whip, "quarter wave, on the centre of the last section");
    D.dim("Bottom sleeve", whip, "quarter-wave tube over the feed coax, or a ferrite choke at this distance");
    D.dim("Total height", H);
    D.info("Cable", "", cable.name + format(", %g ohm, velocity factor %g", cable.z, cable.vf));
    D.marks = {{{0, 0, z[1]}, {0, 0, z[2]}, mm(sec)}, {{0, 0, z[z.size() - 2]}, {0, 0, H}, mm(whip)}, {{0, 0, 0}, {0, 0, z[1]}, mm(whip)},
               {{-0.35 * lam, 0, 0}, {-0.35 * lam, 0, H}, mm(H)}};
    for (size_t i = 1; i + 1 < z.size(); ++i) D.texts.push_back({{0, 0, z[i]}, "×"});
    D.notes = {"At each joint (×) the centre conductor of one section goes to the shield of the next and the other way round.",
               "Measure the velocity factor of your cable: 2 % of error in the sections spoils the pattern.",
               "Put it inside a PVC or fibreglass tube; the plastic lowers the frequency slightly.",
               "The model includes the outside of the shields, the sections as crossed lossy lines and an ideal choke below the sleeve."};
    return D;
}

static Design turnstile(const Params& p, double lam, double f) {
    const double r = p.n("d_mm") / 2000, L = 0.475 * lam * p.trim(), h = p.n("spacing_wl") * lam, zc = p.n("phasing_ohm"), v = p.n("vf");
    const double off = std::max(5 * r, 0.004 * lam), Lr = 0.5 * lam;
    const std::string &refl = p.c("reflector"), &hand = p.c("hand");
    const bool rods = refl == "crossed rods", none = refl == "none";
    const double base = none ? 0 : h, sign = hand == "RHCP" ? -1 : 1;
    Design D;
    D.pol = hand;
    D.screen = refl == "metal screen";
    D.wires = {{{{0, -L / 2, base}, {0, 0, base}, {0, L / 2, base}}, r}, {{{-L / 2, 0, base + off}, {0, 0, base + off}, {L / 2, 0, base + off}}, r}};
    D.ports = {{0, 1}, {1, 1}};
    if (rods) {
        D.wires.push_back({{{0, -Lr / 2, 0}, {0, Lr / 2, 0}}, r});
        D.wires.push_back({{{-Lr / 2, 0, off}, {Lr / 2, 0, off}}, r});
    }
    if (D.screen) D.extra = {{{{0, -0.35 * lam, 0}, {0, 0.35 * lam, 0}}, "metal"}};
    // the second dipole hangs from the first through a quarter-wave line; its connection sense selects the hand
    D.excite = [f, zc, sign](const std::vector<cd>& y, double fr) {
        const double t = kPiD / 2 * fr / f;
        const cd y11(0, -std::cos(t) / (zc * std::sin(t))), y12(0, sign / (zc * std::sin(t)));
        return feedNetwork(y, {y11, y12, y12, y11}, 2);
    };
    D.dim("Dipoles", L * v, "cut two pairs of arms of half this");
    if (!none) D.dim("Height over the reflector", h);
    if (rods) D.dim("Reflector rods", Lr * v, "cut two");
    if (D.screen) D.dim("Screen", 0.8 * lam, "minimum width");
    D.dim("Phasing line", 0.25 * lam * 0.66, format("quarter wave of %.0f ohm coax with velocity factor 0.66 (0.82 for foam: %.0f mm)", zc, 205 * lam));
    D.marks = {{{0, -L / 2, base}, {0, L / 2, base}, mm(L * v)}};
    if (!none) D.marks.push_back({{0, 0.26 * lam, 0}, {0, 0.26 * lam, base}, mm(h)});
    D.notes = {"Two crossed dipoles, the second one fed 90° later through the phasing line: circular polarisation upward.",
               "Swapping the two wires of one dipole reverses the sense. Weather satellites are RHCP.",
               "3/8 of a wave over the reflector gives a wide lobe; 1/4 concentrates it overhead.",
               "Two dipoles in parallel give a low impedance; the model includes the phasing line without loss."};
    return D;
}

// Compensated wavelength against the wire diameter in mm at 137.5 MHz.
constexpr double kQfh[] = {1.045, 1.053, 1.060, 1.064, 1.068, 1.070, 1.070, 1.071, 1.071, 1.070, 1.070, 1.070, 1.070, 1.069, 1.069, 1.068, 1.067};

static Design qfh(const Params& p, double lam, double) {
    const double r = p.n("d_mm") / 2000, n = p.n("turns"), ratio = p.n("ratio"), v = p.n("vf");
    const double dia137 = std::clamp(p.n("d_mm") * 2.1803 / lam, 0.0, 15.0);
    const int at = static_cast<int>(dia137);
    const double lc = lam * (kQfh[at] + (kQfh[at + 1] - kQfh[at]) * (dia137 - at)) * p.trim(), hand = p.c("hand") == "RHCP" ? 1 : -1;
    Design D;
    D.pol = p.c("hand");
    D.seg = 1 / 22.0;
    D.spanLo = 0.94, D.spanHi = 1.06;
    D.ports = {{0, 0}, {1, 0}};
    double top = 0, dia[2], ht[2], tot[2], side[2];
    for (int i = 0; i < 2; ++i) {
        tot[i] = lc * (i ? 0.975 : 1.026);
        dia[i] = tot[i] / 2 / (1 + std::sqrt(1 / (ratio * ratio) + n * kPiD * n * kPiD));
        ht[i] = dia[i] / ratio;
        side[i] = std::hypot(ht[i], n * kPiD * dia[i]);
        if (!i) top = ht[0];
        const double zt = top - i * std::max(5 * r, 0.003 * lam);
        const int steps = std::max(8, static_cast<int>(28 * n));
        // Left-hand screw for RHCP; with the feed senses below the model puts the wanted lobe upward.
        std::vector<Vec3> down;
        for (int j = 0; j <= steps; ++j) {
            const double t = static_cast<double>(j) / steps, a = i * kPiD / 2 + hand * 2 * kPiD * n * t;
            down.push_back({dia[i] / 2 * std::cos(a), dia[i] / 2 * std::sin(a), zt - ht[i] * t});
        }
        Wire w;
        w.r = r;
        w.pts.push_back({0, 0, zt});
        w.pts.insert(w.pts.end(), down.begin(), down.end());
        for (auto q = down.rbegin(); q != down.rend(); ++q) w.pts.push_back({-q->x, -q->y, q->z});
        w.pts.push_back({0, 0, zt});
        D.wires.push_back(std::move(w));
    }
    D.excite = [hand](const std::vector<cd>& y, double) { return Feed{{1.0, -hand}, y[0] - hand * (y[1] + y[2]) + y[3]}; };
    D.dim("Large loop: width", dia[0] * v, "horizontal tubes, centre to centre");
    D.dim("Large loop: height", ht[0] * v);
    D.dim("Large loop: conductor", tot[0] * v, "total; each helical arm " + mm(side[0] * v));
    D.dim("Small loop: width", dia[1] * v);
    D.dim("Small loop: height", ht[1] * v);
    D.dim("Small loop: conductor", tot[1] * v, "total; each helical arm " + mm(side[1] * v));
    D.info("Twist", "from the top to the bottom", format("%.0f°", 360 * n));
    const double x = dia[0] / 2 + 0.04 * lam, z = -0.03 * lam;
    D.marks = {{{0, x, 0}, {0, x, ht[0]}, mm(ht[0] * v)}, {{0, -dia[0] / 2, z}, {0, dia[0] / 2, z}, "Ø " + mm(dia[0] * v)}};
    D.extra = {{{{0, 0, 0}, {0, 0, top}}, "boom"}};
    D.notes = {"Self-phasing: the large loop is inductive and the small one capacitive, which gives the 90° between them.",
               "Bring the coax up inside the mast and make the infinite balun: 4-5 turns of coax at the top or a ferrite.",
               "At the top the two halves of the feed each join one arm of the large loop and one of the small loop.",
               std::string("Seen from above, the arms turn ") + (hand > 0 ? "counter-clockwise" : "clockwise") +
                   " going down. A reversed twist gives the opposite polarisation: check this before drilling."};
    return D;
}

static Design helix(const Params& p, double lam, double) {
    const double r = p.n("d_mm") / 2000, cl = p.n("circ_wl") * lam, R = cl / 2 / kPiD, pitch = cl * std::tan(p.n("pitch") * kDeg);
    const int n = static_cast<int>(p.n("turns"));
    const double hand = p.c("hand") == "RHCP" ? 1 : -1, z0 = std::max(0.02 * lam, 4 * r), H = z0 + pitch * n, g = 0.4 * lam;
    Design D;
    D.pol = p.c("hand");
    D.screen = true;
    D.spanLo = 0.86, D.spanHi = 1.16;
    D.seg = 1 / 9.0;
    Wire w;
    w.r = r;
    w.pts.push_back({R, 0, 0});
    for (int i = 0; i <= 12 * n; ++i) {
        const double x = i / 12.0;
        w.pts.push_back({R * std::cos(2 * kPiD * x), hand * R * std::sin(2 * kPiD * x), z0 + pitch * x});
    }
    D.wires = {w};
    D.ports = {{0, 0}};
    D.dim("Diameter", 2 * R, "centre to centre of the wire");
    D.dim("Turn spacing", pitch);
    D.dim("Length", H, format("%d turns", n));
    D.dim("Wire needed", n * std::hypot(cl, pitch) * p.n("vf"));
    D.dim("Reflector", 0.8 * lam, "minimum diameter of the plate or mesh");
    D.extra = {{{{0, -g, 0}, {0, g, 0}}, "metal"}, {{{0, 0, 0}, {0, 0, H}}, "boom"}};
    const double up = H + 0.05 * lam, x = R + 0.1 * lam;
    D.marks = {{{0, -R, up}, {0, R, up}, "Ø " + mm(2 * R)}, {{0, x, 0}, {0, x, H}, mm(H)}};
    D.notes = {"Points along its axis (up in the pattern); wind it like a normal right-hand screw for RHCP.",
               "Match it to 50 ohm with a quarter-wave section, or a flat strip on the first quarter turn close to the plate.",
               "The model uses an infinite reflector; with a real 0.8 wave plate there is some radiation backward."};
    if (p.n("circ_wl") < 0.75 || p.n("circ_wl") > 1.33 || p.n("pitch") < 11 || p.n("pitch") > 15)
        D.warnings.push_back("Outside the axial-mode range of Kraus (circumference 0.75-1.33 wavelengths, pitch 11-15 degrees).");
    return D;
}

static Design loop(const Params& p, double lam, double) {
    const double P = 1.09 * lam * p.trim(), v = p.n("vf");
    const std::string& shape = p.c("shape");
    Design D;
    std::vector<Vec3> q;
    const char* name = "Side";
    double val;
    if (shape == "square") {
        const double s = val = P / 4;
        q = {{0, 0, 0}, {0, s / 2, 0}, {0, s / 2, s}, {0, -s / 2, s}, {0, -s / 2, 0}, {0, 0, 0}};
        D.marks = {{q[1], q[2], mm(s * v)}};
    } else if (shape == "diamond") {
        val = P / 4;
        const double s = val / std::sqrt(2);
        q = {{0, 0, 0}, {0, s, s}, {0, 0, 2 * s}, {0, -s, s}, {0, 0, 0}};
        D.marks = {{q[0], q[1], mm(val * v)}};
    } else if (shape == "triangle") {
        const double s = val = P / 3;
        q = {{0, 0, 0}, {0, s / 2, 0}, {0, 0, s * std::sqrt(3) / 2}, {0, -s / 2, 0}, {0, 0, 0}};
        D.marks = {{q[1], q[2], mm(s * v)}};
    } else {
        const double R = P / 2 / kPiD;
        for (int i = 0; i <= 32; ++i) {
            const double a = kPiD * (i / 16.0 - 0.5);
            q.push_back({0, R * std::cos(a), R + R * std::sin(a)});
        }
        name = "Diameter";
        val = 2 * R;
        D.marks = {{{0, -R, R}, {0, R, R}, "Ø " + mm(2 * R * v)}};
    }
    D.wires = {{q, p.n("d_mm") / 2000}};
    D.ports = {{0, 0}};
    D.rotate = p.c("mount") == "vertical";
    D.dim("Conductor length", P * v, "whole loop");
    D.dim(name, val * v);
    D.notes = {"Receives best through the loop (front and back), about 1 dB more than a dipole.",
               "Fed at the bottom or the top it is horizontally polarised, at a side vertically.",
               "About 110-130 ohm: a quarter-wave section of 75 ohm coax takes it to 50 ohm."};
    return D;
}

// ------------------------------------------------------------------ formulas only

static Design smallLoop(const Params& p, double lam, double f) {
    const double a = p.n("loop_mm") / 2000, r = p.n("d_mm") / 2000, w = 2 * kPiD * f;
    if (2 * kPiD * a > 0.3 * lam) throw Error("the loop is not small at this frequency: its diameter must stay below " + mm(0.3 * lam / kPiD));
    if (r > a / 4) throw Error("the conductor is too thick for this loop");
    const double area = kPiD * a * a / (lam * lam), rr = 31171 * area * area, rl = std::sqrt(w * kMu0 / 2 / conductivity(p.c("material"))) * a / r;
    const double ind = kMu0 * a * (std::log(8 * a / r) - 2), q = w * ind / (rr + rl), eff = rr / (rr + rl), cap = 1 / (w * w * ind);
    Design D;
    Polyline big{{}, "wire"}, small{{}, "feed"};
    for (int i = 0; i <= 48; ++i) {
        const double x = 2 * kPiD * i / 48;
        if (i && i < 48) big.pts.push_back({0, a * std::sin(x), a - a * std::cos(x)});
        small.pts.push_back({0, a / 5 * std::sin(x), 0.25 * a + a / 5 - a / 5 * std::cos(x)});
    }
    D.extra = {big, small};
    D.dim("Loop diameter", 2 * a);
    D.dim("Conductor length", 2 * kPiD * a);
    D.dim("Coupling loop diameter", 2 * a / 5, "fed by the coax, opposite the capacitor");
    D.info("Tuning capacitor", "with low loss (air)", format("%.1f pF", cap * 1e12));
    D.info("Inductance", "", format("%.0f nH", ind * 1e9));
    D.info("Q", "copper loss only", format("%.0f", q));
    D.marks = {{{0, -a, a}, {0, a, a}, "Ø " + mm(2 * a)}};
    D.est = Estimate{q, 1.76 + 10 * std::log10(eff), eff, [eff](double th, double ph) {
        const double x = std::sin(th) * std::cos(ph);
        return 1.5 * eff * (1 - x * x);
    }};
    D.notes = {"Below about 30 MHz external noise dominates, so a low efficiency hardly matters for reception; the deep nulls help "
               "to reject a local noise source.",
               "It must be retuned with the capacitor for every frequency; the size of the coupling loop sets the match.",
               "Capacitor, solder joints and nearby objects lower the efficiency further."};
    return D;
}

static Design discone(const Params& p, double lam, double f) {
    // lowest frequency = the target; 60 degree cone
    const double slant = 0.25 * lam, base = slant, disc = 0.7 * base, top = std::max(p.n("d_mm") / 1000 * 2, 0.02 * slant), gap = 0.3 * top;
    const double h = slant * std::cos(kPiD / 6);
    Design D;
    D.band = {f, 8 * f};
    D.extra = {{{{0, -base / 2, 0}, {0, -top / 2, h}, {0, top / 2, h}, {0, base / 2, 0}}, "wire"}, {{{0, -disc / 2, h + gap}, {0, disc / 2, h + gap}}, "wire"}};
    D.dim("Cone rods (slant)", slant, "8 or more, 60° cone");
    D.dim("Cone base diameter", base);
    D.dim("Disc diameter", disc, "8 or more radial rods, or sheet");
    D.dim("Cone top diameter", top);
    D.dim("Gap disc to cone", gap);
    D.marks = {{{0, base / 2, 0}, {0, top / 2, h}, mm(slant)}, {{0, -base / 2, 0}, {0, base / 2, 0}, "Ø " + mm(base)},
               {{0, -disc / 2, h + gap}, {0, disc / 2, h + gap}, "Ø " + mm(disc)}};
    D.est = Estimate{0, 2.0, 1.0, [](double th, double) {
        const double x = std::cos(kPiD / 2 * std::cos(th)) / std::max(std::sin(th), 1e-6);
        return std::pow(10, 0.2) * std::max(x * x, 1e-4);
    }};
    D.notes = {"The target frequency is the lowest one it covers; up to about 8 times that the SWR stays below 2-2.5.",
               "Coax centre to the disc, shield to the cone. No balun is needed.",
               "Wide band means no selectivity: strong FM broadcast signals reach the receiver at full strength, so consider a filter.",
               "Above about 3 times the lowest frequency the lobe tilts below or above the horizon."};
    return D;
}

static Design patch(const Params& p, double lam, double f) {
    const double er = p.n("er"), h = p.n("h_mm") / 1000, tand = p.n("tan_d"), k0 = 2 * kPiD / lam;
    if (h > 0.05 * lam) throw Error(format("substrate too thick for the patch formulas (limit %.1f mm here)", 50 * lam));
    const std::string& shape = p.c("shape");
    const bool circ = shape != "linear";
    const auto permittivity = [&](double w) { return (er + 1) / 2 + (er - 1) / 2 / std::sqrt(1 + 12 * h / w); };
    const auto length = [&](double w) {
        const double e = permittivity(w), dl = 0.412 * h * (e + 0.3) * (w / h + 0.264) / ((e - 0.258) * (w / h + 0.8));
        return lam / 2 / std::sqrt(e) - 2 * dl;
    };
    double W = lam / 2 * std::sqrt(2 / (er + 1));
    if (circ)                                       // square patch: W = L
        for (int i = 0; i < 12; ++i) W = length(W);
    const double L = length(W), Le = lam / 2 / std::sqrt(permittivity(W));
    double g1 = 0, g12 = 0;                         // conductance of a slot, and between the two
    const double dx = (kPiD - 2e-6) / 720;
    for (int i = 0; i <= 720; ++i) {
        const double x = 1e-6 + dx * i, c = std::cos(x), si = std::sin(x), q = std::fabs(c) < 1e-9 ? k0 * W / 2 : std::sin(k0 * W / 2 * c) / c;
        const double s = q * q * si * si * si;
        double j0 = 0;
        for (int j = 0; j < 60; ++j) j0 += std::cos(k0 * L * si * std::sin(kPiD * (j / 60.0 + 1 / 120.0)));
        g1 += s;
        g12 += s * j0 / 60;
    }
    const double rin = 1 / (2 * (g1 + g12) * dx / (120 * kPiD * kPiD)), inset = L / kPiD * std::acos(std::sqrt(std::min(1.0, 50 / rin)));
    const auto raw = [=](double th, double ph) {    // two radiating slots over a ground plane; the resonant length lies along y
        const double ux = std::sin(th) * std::cos(ph), uy = std::sin(th) * std::sin(ph), a = kPiD * W * ux / lam;
        const double sinc = std::fabs(a) < 1e-9 ? 1 : std::sin(a) / a, c = std::cos(k0 * Le / 2 * uy);
        return std::cos(th) > -1e-9 ? std::max(sinc * sinc * c * c * (1 - ux * ux), 1e-5) : 1e-5;
    };
    std::vector<double> ct, w;
    legendre(40, ct, w);
    double sum = 0;
    for (int i = 0; i < 40; ++i)
        for (int j = 0; j < 72; ++j) sum += w[i] / 2 * raw(std::acos((ct[i] + 1) / 2), j * 2 * kPiD / 72);
    const double direct = 4 * kPiD / (sum * 2 * kPiD / 72);
    const double bw = er > 1.05 ? 3.77 * (er - 1) / (er * er) * W / L * h / lam : 1.4 * W / L * h / lam;        // SWR 2, lossless
    const double qr = 1 / (std::sqrt(2) * std::max(bw, 1e-5)), qd = 1 / std::max(tand, 1e-6), qc = h * std::sqrt(kPiD * f * kMu0 * 5.8e7);
    const double q = 1 / (1 / qr + 1 / qd + 1 / qc), eff = q / qr;
    Design D;
    D.view = "xy";
    D.pol = shape;
    const double gx = std::max(1.6 * W, W + 6 * h), gy = std::max(1.6 * L, L + 6 * h);
    const auto box = [](double x, double y) { return std::vector<Vec3>{{-x / 2, -y / 2, 0}, {x / 2, -y / 2, 0}, {x / 2, y / 2, 0}, {-x / 2, y / 2, 0}, {-x / 2, -y / 2, 0}}; };
    D.dim("Patch length", L, "resonant side");
    D.dim("Patch width", W);
    D.extra = {{box(gx, gy), "substrate"}};
    if (circ) {
        const double c = L / std::sqrt(2 * q);      // each corner: area S/(4Q)
        const double sx = shape == "RHCP" ? 1 : -1; // fed on the bottom edge: the pair of cut corners selects the sense
        D.extra.push_back({{{sx * (-W / 2 + c), -L / 2, 0}, {sx * W / 2, -L / 2, 0}, {sx * W / 2, L / 2 - c, 0}, {sx * (W / 2 - c), L / 2, 0}, {-sx * W / 2, L / 2, 0},
                            {-sx * W / 2, -L / 2 + c, 0}, {sx * (-W / 2 + c), -L / 2, 0}}, "wire"});
        D.dim("Truncated corners", c, "cut two opposite corners at 45°, this long on each side");
    } else {
        D.extra.push_back({box(W, L), "wire"});
    }
    D.extra.push_back({{{0, -gy / 2, 0}, {0, -L / 2 + inset, 0}}, "feed"});
    D.dim("Feed point from the edge", inset, "for 50 ohm, on the centre line");
    D.dim("Ground plane", gx, format("minimum; by %.1f mm", gy * 1000));
    D.info("Edge resistance", "", format("%.0f ohm", rin));
    D.marks = {{{W / 2, -L / 2, 0}, {W / 2, L / 2, 0}, format("%.1f mm", L * 1000)}, {{-W / 2, L / 2, 0}, {W / 2, L / 2, 0}, format("%.1f mm", W * 1000)}};
    D.est = Estimate{q, 10 * std::log10(direct * eff), eff, [=](double th, double ph) { return direct * eff * raw(th, ph); }};
    D.notes = {"FR-4 is lossy and its permittivity varies by several per cent between batches: make a first one to measure and rescale.",
               "Low-loss laminate (Rogers, PTFE) or air spacing gives far more gain and bandwidth.",
               "Points up in the pattern. For GNSS a ready-made active ceramic patch is cheaper; this one is good for learning."};
    if (q > 60) D.warnings.push_back("Very narrow: small errors of size or permittivity move it out of the band. Use a thicker substrate.");
    return D;
}

// ------------------------------------------------------------------ parameters

static Spec num(const char* name, const char* label, std::optional<double> def, double lo, double hi, const char* unit = "", double step = 0, const char* help = "") {
    return {name, label, 'n', def, lo, hi, unit, step, help, {}, ""};
}
static Spec whole(const char* name, const char* label, double def, double lo, double hi, const char* help = "") {
    return {name, label, 'i', def, lo, hi, "", 1, help, {}, ""};
}
static Spec choice(const char* name, const char* label, const char* def, std::vector<std::string> options, const char* help = "") {
    return {name, label, 'c', std::nullopt, 0, 0, "", 0, help, std::move(options), def};
}

const std::vector<Type>& types() {
    static const std::vector<Type> all = [] {
        const std::optional<double> blank;
        const Spec d = num("d_mm", "Conductor diameter", blank, 0.05, 60, "mm", 0.1, "Blank: a usual size for the band");
        const Spec vf = num("vf", "Insulation factor", 1.0, 0.8, 1.0, "", 0.01, "Bare wire 1.00; PVC-insulated wire about 0.95-0.98");
        const Spec mat = choice("material", "Material", "copper", {"copper", "aluminium", "brass", "steel"});
        const Spec trim = num("trim", "Length trim", blank, 0.6, 1.5, "×", 0.001, "Multiplies the resonant length. “Tune” fills it in");
        const Spec env = choice("env", "Surroundings", "free space", {"free space", "perfect ground"},
                                "Perfect ground: a flat, perfectly conducting plane under the antenna");
        const Spec height = num("height_m", "Height above ground", 2.0, 0.01, 100, "m", 0.1, "Only with perfect ground (to the lowest part of the antenna)");
        const Spec mount = choice("mount", "Mounted", "horizontal", {"horizontal", "vertical"});
        const Spec hand = choice("hand", "Polarisation", "RHCP", {"RHCP", "LHCP"});
        const Spec spacing = num("spacing_mm", "Spacing", blank, 3, 200, "mm", 1);
        const auto base = [](const char* def) {
            return choice("ground", "Base", def, {"radials", "metal sheet"}, "Metal sheet: a large plate or car roof");
        };
        const auto wire = [&](std::vector<Spec> v) {
            v.insert(v.end(), {d, vf, mat, trim, env, height});
            return v;
        };
        std::vector<std::string> coax;
        for (const Coax& c : cables()) coax.push_back(c.name);
        return std::vector<Type>{
            {"dipole", "Half-wave dipole", dipole, wire({mount}), Tune::Length, false},
            {"vdipole", "V-dipole", vdipole, wire({num("angle", "Angle between arms", 120, 60, 180, "°", 5), mount}), Tune::Length, false},
            {"gp", "Quarter-wave ground plane", groundPlane,
             wire({base("radials"), whole("radials", "Radials", 4, 3, 8), num("droop", "Radial droop", 45, 0, 70, "°", 5)}), Tune::Length, false},
            {"five8", "5/8 wave vertical", fiveEighth,
             {base("metal sheet"), num("length_wl", "Radiator", 0.625, 0.55, 0.65, "λ", 0.005), whole("radials", "Radials", 4, 3, 8),
              num("droop", "Radial droop", 0, 0, 60, "°", 5), d, vf, mat, env, height}, Tune::No, false},
            {"jpole", "J-pole", jpole, wire({num("tap_pct", "Tap height", 6.5, 2, 60, "% of stub", 0.5), spacing}), Tune::Tap, false},
            {"slimjim", "Slim jim", slimJim, wire({num("tap_pct", "Tap height", 10.5, 2, 60, "% of stub", 0.5), spacing}), Tune::Tap, false},
            {"collinear", "Coaxial collinear", collinear,
             {whole("sections", "Half-wave sections", 6, 1, 12), choice("coax", "Coax", "RG-58", coax), mat, env, height}, Tune::No, false},
            {"folded", "Folded dipole", foldedDipole, wire({spacing, mount}), Tune::Length, false},
            {"yagi", "Yagi", yagi,
             wire({whole("elements", "Elements", 5, 3, 12), choice("rule", "Design rule", "auto", {"auto", "NBS", "DL6WU"}, "NBS: 3, 5, 6 or 12 elements"),
                   choice("boom", "Element mounting", kPlasticBoom, {kPlasticBoom, "through metal boom, insulated", kContact}),
                   num("boom_mm", "Boom diameter", 20, 2, 100, "mm", 1), mount}), Tune::Length, false},
            {"moxon", "Moxon rectangle", moxon, wire({mount}), Tune::Length, false},
            {"qfh", "QFH (quadrifilar helix)", qfh,
             wire({num("ratio", "Width / height", 0.44, 0.25, 0.7, "", 0.01, "Lower values give better coverage near the horizon"),
                   num("turns", "Turns", 0.5, 0.25, 1, "", 0.25), hand}), Tune::Length, false},
            {"turnstile", "Turnstile with reflector", turnstile,
             wire({choice("reflector", "Reflector", "crossed rods", {"crossed rods", "metal screen", "none"}),
                   num("spacing_wl", "Height over reflector", 0.375, 0.1, 0.6, "λ", 0.005), num("phasing_ohm", "Phasing line", 75, 35, 100, "Ω", 1), hand}),
             Tune::Length, false},
            {"helix", "Axial-mode helix", helix,
             {whole("turns", "Turns", 7, 3, 12), num("circ_wl", "Circumference", 1.15, 0.7, 1.4, "λ", 0.01), num("pitch", "Pitch angle", 13, 8, 18, "°", 0.5),
              hand, d, vf, mat}, Tune::No, false},
            {"loop", "Full-wave loop", loop,
             wire({choice("shape", "Shape", "square", {"square", "diamond", "triangle", "circle"}),
                   choice("mount", "Polarisation", "horizontal", {"horizontal", "vertical"})}), Tune::Length, false},
            {"discone", "Discone", discone, {d}, Tune::No, true},
            {"patch", "Patch", patch,
             {choice("shape", "Polarisation", "RHCP", {"linear", "RHCP", "LHCP"}, "Circular: square patch with two truncated corners"),
              num("er", "Relative permittivity", 4.4, 1, 12, "", 0.05, "FR-4 about 4.4, RO4350 3.66, PTFE 2.2, air 1"),
              num("h_mm", "Substrate thickness", blank, 0.2, 30, "mm", 0.1),
              num("tan_d", "Loss tangent", 0.018, 0, 0.1, "", 0.001, "FR-4 about 0.018, RO4350 0.004")}, Tune::No, true},
            {"smallloop", "Small magnetic loop", smallLoop, {num("loop_mm", "Loop diameter", blank, 20, 3000, "mm", 10), d, mat}, Tune::No, true},
        };
    }();
    return all;
}

const Type* findType(const std::string& id) {
    for (const Type& t : types())
        if (t.id == id) return &t;
    return nullptr;
}

const std::vector<Preset>& presets() {
    static const std::vector<Preset> all = {
        {"fm", "FM broadcast", 98e6, 87.5e6, 108e6, "any", "horizon"}, {"air", "Airband", 127e6, 118e6, 137e6, "V", "horizon"},
        {"meteor", "NOAA / Meteor satellites 137", 137.5e6, 137e6, 138e6, "R", "sky"}, {"2m", "2 m amateur band", 145e6, 144e6, 146e6, "V", "horizon"},
        {"aprs", "APRS 144.8", 144.8e6, 144.75e6, 144.85e6, "V", "horizon"}, {"iss", "ISS / amateur satellites 145.8", 145.8e6, 145.79e6, 146e6, "any", "sky"},
        {"ais", "AIS 162", 162e6, 161.95e6, 162.05e6, "V", "horizon"}, {"tetra", "TETRA 380-400", 390e6, 380e6, 400e6, "V", "horizon"},
        {"sonde", "Radiosondes 403", 403e6, 400e6, 406e6, "V", "both"}, {"ism433", "ISM 433", 433.92e6, 433.05e6, 434.79e6, "any", "horizon"},
        {"70cm", "70 cm amateur band", 435e6, 430e6, 440e6, "V", "horizon"}, {"pmr", "PMR446", 446.1e6, 446e6, 446.2e6, "V", "horizon"},
        {"lora868", "LoRa / ISM 868", 868e6, 863e6, 870e6, "V", "horizon"}, {"lora915", "LoRa / ISM 915", 915e6, 902e6, 928e6, "V", "horizon"},
        {"adsb", "ADS-B 1090", 1090e6, 1089e6, 1091e6, "V", "horizon"}, {"gps", "GNSS L1", 1575.42e6, 1573e6, 1578e6, "R", "sky"}};
    return all;
}

Params normalise(const Type& t, double f, const Fields& given, std::vector<std::string>& automatic) {
    const double lam = kC0 / f;
    const auto text = [&](const std::string& k) {
        const auto it = given.find(k);
        return it == given.end() ? std::string() : it->second;
    };
    Params out;
    for (const Spec& s : t.params) {
        const std::string v = text(s.name);
        double x = s.def.value_or(0);
        if (v.empty()) {
            automatic.push_back(s.name);
            if (s.kind == 'c') {
                out.choice[s.name] = s.choice;
                continue;
            }
            if (s.name == "d_mm") {
                x = wireMm(lam);
            } else if (s.name == "spacing_mm") {
                double d;
                if (!parseNumber(text("d_mm"), d)) d = wireMm(lam);
                x = std::max(3.0, roundTo(std::min(50.0, std::max(lam * 1000 * 0.012, 6 * d)), 1));
            } else if (s.name == "h_mm") {
                x = std::min(30.0, f > 1.2e9 ? 1.6 : roundTo(1.6 * 1.2e9 / f, 1));
            } else if (s.name == "loop_mm") {
                x = std::clamp(roundTo(lam * 1000 * 0.05, -1), 20.0, 3000.0);
            } else if (!s.def) {
                continue;                           // trim: stays blank
            }
        } else if (s.kind == 'c') {
            if (std::find(s.options.begin(), s.options.end(), v) == s.options.end()) throw Error(s.label + ": choose one of the options");
            out.choice[s.name] = v;
            continue;
        } else {
            if (!parseNumber(v, x)) throw Error(s.label + " must be a number");
            if (x < s.lo || x > s.hi) throw Error(s.label + format(" must be between %g and %g", s.lo, s.hi) + (s.unit.empty() ? "" : " " + s.unit));
            if (s.kind == 'i' && std::fabs(x - std::nearbyint(x)) > 0) throw Error(s.label + " must be a whole number");
        }
        out.num[s.name] = x;
    }
    const auto d = out.num.find("d_mm"), gap = out.num.find("spacing_mm");
    if (d != out.num.end() && !t.estimate) {
        const bool close = t.id == "jpole" || t.id == "slimjim" || t.id == "qfh" || t.id == "helix" || t.id == "folded" || t.id == "turnstile";
        const double lim = close ? 0.012 : 0.02;
        if (d->second / 1000 > lim * lam) throw Error(format("conductor too thick for this antenna at this frequency (limit %.1f mm)", lim * lam * 1000));
    }
    if (gap != out.num.end()) {
        if (gap->second < 3 * d->second) throw Error("the spacing must be at least 3 conductor diameters");
        if (gap->second / 1000 > 0.06 * lam) throw Error(format("the spacing is too large for a transmission line (limit %.0f mm)", 60 * lam));
    }
    return out;
}

}  // namespace sdr::antenna
