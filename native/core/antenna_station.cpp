// Receiving station arithmetic: cable and connector loss, noise figure of the chain (Friis) and path loss.  Port of
// websdr/apps/antennas/station.py, that names the sources of the tables (nominal values: real cables differ by 10-20 %).
#include <algorithm>
#include <cmath>

#include "antenna.h"
#include "antenna_designs.h"
#include "json.h"

namespace sdr::antenna {

constexpr double kT0 = 290.0, kFt100 = 100 / 30.48;                         // dB per 100 ft -> dB per 100 m

struct Point {
    double mhz, db;
};

// Least squares of the relative error of k1 sqrt(f) + k2 f, both >= 0.
static std::pair<double, double> fit(const std::vector<Point>& pts, double scale) {
    double aa = 0, ab = 0, bb = 0, a1 = 0, b1 = 0;
    for (const Point& p : pts) {
        const double y = p.db * scale, a = std::sqrt(p.mhz) / y, b = p.mhz / y;
        aa += a * a, ab += a * b, bb += b * b, a1 += a, b1 += b;
    }
    const double det = aa * bb - ab * ab, k1 = (a1 * bb - b1 * ab) / det, k2 = (b1 * aa - a1 * ab) / det;
    if (k1 >= 0 && k2 >= 0) return {k1, k2};
    return k1 > k2 ? std::make_pair(a1 / aa, 0.0) : std::make_pair(0.0, b1 / bb);
}

const std::vector<Coax>& cables() {
    static const std::vector<Coax> all = [] {
        std::vector<Coax> v;
        const auto table = [&](const char* name, double z, double vf, double mm, std::vector<Point> pts, double scale, const char* source) {
            const auto [k1, k2] = fit(pts, scale);
            v.push_back({name, z, vf, mm, k1, k2, source});
        };
        const auto lmr = [&](const char* name, double vf, double mm, double k1, double k2) {
            v.push_back({name, 50, vf, mm, k1 * kFt100, k2 * kFt100, "Times Microwave"});
        };
        const char *w4rp = "W4RP chart", *sv1bsx = "SV1BSX table";
        table("RG-174", 50, 0.66, 1.9, {{100, 8.9}, {400, 17.3}, {900, 27.9}}, kFt100, w4rp);
        table("RG-316", 50, 0.695, 2.0, {{100, 8.3}, {400, 17.5}, {1000, 29.0}}, kFt100, "Belden 83284");
        table("RG-58", 50, 0.66, 3.5, {{150, 6.2}, {450, 10.6}, {900, 16.5}}, kFt100, w4rp);
        table("RG-213", 50, 0.66, 8.1, {{150, 2.8}, {450, 5.2}, {900, 8.0}}, kFt100, w4rp);
        table("RG-6 (75 ohm)", 75, 0.82, 5.0, {{100, 2.0}, {400, 4.3}, {900, 6.0}}, kFt100, w4rp);
        table("RG-11 (75 ohm)", 75, 0.82, 8.0, {{100, 1.6}, {400, 3.5}, {900, 5.4}}, kFt100, w4rp);
        lmr("LMR-100A", 0.66, 2.1, 0.709140, 0.001740);
        lmr("LMR-195", 0.80, 3.5, 0.356860, 0.000470);
        lmr("LMR-200", 0.83, 3.7, 0.320900, 0.000330);
        lmr("LMR-240", 0.84, 4.5, 0.242080, 0.000330);
        lmr("LMR-400", 0.85, 8.1, 0.122290, 0.000260);
        lmr("LMR-600", 0.87, 12.4, 0.075550, 0.000260);
        table("H-155", 50, 0.79, 4.4, {{144, 11.2}, {432, 19.8}, {1296, 34.9}}, 1, sv1bsx);
        table("Aircell 7", 50, 0.83, 5.7, {{144, 7.9}, {432, 14.1}, {1296, 26.1}}, 1, sv1bsx);
        table("Ecoflex 10", 50, 0.86, 8.0, {{144, 4.8}, {432, 8.9}, {1296, 16.5}}, 1, sv1bsx);
        table("Ecoflex 15", 50, 0.86, 12.0, {{144, 3.4}, {432, 6.1}, {1296, 11.4}}, 1, sv1bsx);
        table("Aircom Plus", 50, 0.85, 8.2, {{144, 4.5}, {432, 8.2}, {1296, 14.5}}, 1, sv1bsx);
        table("LDF4-50 (1/2 in)", 50, 0.88, 14.0, {{150, 0.85}, {450, 1.5}, {915, 2.2}}, kFt100, w4rp);
        return v;
    }();
    return all;
}

double coaxDb(const Coax& c, double metres, double f) {
    const double mhz = f / 1e6;
    return (c.k1 * std::sqrt(mhz) + c.k2 * mhz) * metres / 100;
}

// Loss in dB at 1 GHz, scaled with sqrt(f): rule of thumb for clean, well-fitted connectors.
static const struct { const char* name; double db; } kConnectors[] = {
    {"none", 0.0}, {"N", 0.05}, {"SMA", 0.05}, {"BNC", 0.1}, {"TNC", 0.08}, {"F", 0.15}, {"MCX", 0.1}, {"PL-259 / SO-239", 0.3}};
// Man-made noise of ITU-R P.372: c - d log10(MHz)
static const struct { const char* name; double c, d; } kNoise[] = {{"city", 76.8, 27.7}, {"residential", 72.5, 27.7}, {"rural", 67.2, 27.7}, {"quiet rural", 53.6, 28.6}};

static const struct { const char *name, *label, *unit; double def, lo, hi; } kFields[] = {
    {"freq_hz", "Frequency", "Hz", 144e6, 1e6, 6e9}, {"length_m", "Length", "m", 10, 0, 500}, {"connectors", "Connectors", "", 2, 0, 20},
    {"lna_gain_db", "Amplifier gain", "dB", 20, 0, 60}, {"lna_nf_db", "Amplifier noise figure", "dB", 1, 0, 20},
    {"rx_nf_db", "Receiver noise figure", "dB", 6, 0, 40}, {"pre_loss_db", "Filter or jumper at the antenna", "dB", 0, 0, 30},
    {"antenna_gain_dbi", "Antenna gain", "dBi", 2.15, -40, 40}, {"bandwidth_hz", "Bandwidth", "Hz", 12500, 1, 2e7},
    {"distance_km", "Distance", "km", 20, 0.001, 4e5}, {"height_m", "Your antenna height", "m", 10, 0, 1e4},
    {"remote_height_m", "Height of the station heard", "m", 2, 0, 4e7}, {"remote_w", "Its transmitter power", "W", 1, 0, 1e6},
    {"snr_db", "Signal-to-noise needed", "dB", 10, -30, 60}};

static std::string list(const std::vector<std::string>& v) {
    std::string o = "[";
    for (const auto& s : v) o += (o.size() > 1 ? "," : "") + s;
    return o + "]";
}

std::string stationInfo() {
    std::vector<std::string> coax, conn, noise, fields;
    for (const Coax& c : cables()) coax.push_back(Json().add("name", c.name).add("z", c.z, 0).add("vf", c.vf, 3).add("source", c.source).str());
    for (const auto& c : kConnectors) conn.push_back(Json::quote(c.name));
    for (const auto& n : kNoise) noise.push_back(Json::quote(n.name));
    const auto pick = [&](const char* name, const char* label, const char* def, const std::vector<std::string>& options) {
        fields.push_back(Json().add("name", name).add("kind", "choice").add("label", label).add("default", def).raw("options", list(options)).str());
    };
    std::vector<std::string> names;
    for (const Coax& c : cables()) names.push_back(Json::quote(c.name));
    pick("coax", "Cable", "RG-58", names);
    pick("connector", "Connector type", "SMA", conn);
    pick("noise", "Surroundings", "residential", noise);
    for (const auto& s : kFields)
        fields.push_back(Json().add("name", s.name).add("kind", "num").add("label", s.label).add("unit", s.unit).raw("default", format("%.10g", s.def))
                             .raw("min", format("%.10g", s.lo)).raw("max", format("%.10g", s.hi)).str());
    return "\"coax\":" + list(coax) + ",\"connectors\":" + list(conn) + ",\"noise\":" + list(noise) + ",\"station\":" + list(fields);
}

static double value(const Fields& r, const char* key) {
    const auto& s = *std::find_if(std::begin(kFields), std::end(kFields), [&](const auto& x) { return std::string(x.name) == key; });
    const auto it = r.find(key);
    if (it == r.end() || it->second.empty()) return s.def;
    double v;
    if (!parseNumber(it->second, v)) throw Error(std::string(key) + " must be a number");
    if (v < s.lo || v > s.hi) throw Error(key + format(" must be between %g and %g", s.lo, s.hi));
    return v;
}

template <class T>
static const T& choose(const Fields& r, const char* key, const char* def, const T* from, size_t n) {
    const auto it = r.find(key);
    const std::string want = it == r.end() || it->second.empty() ? def : it->second;
    for (size_t i = 0; i < n; ++i)
        if (from[i].name == want) return from[i];
    throw Error(std::string("unknown ") + key);
}

static double power(double db) { return std::pow(10, db / 10); }

struct Stage {
    double gain, nf;                                // dB
};
// Friis, from the antenna on -> total gain and noise figure in dB
static Stage cascade(const std::vector<Stage>& stages) {
    double g = 1, f = 1;
    for (const Stage& s : stages) {
        f += (power(s.nf) - 1) / g;
        g *= power(s.gain);
    }
    return {10 * std::log10(g), 10 * std::log10(f)};
}

static double freeSpaceDb(double metres, double f) { return 20 * std::log10(4 * kPiD * metres * f / kC0); }

static std::string station(const Fields& r) {
    const double f = value(r, "freq_hz");
    const Coax& cable = choose(r, "coax", "RG-58", cables().data(), cables().size());
    const double length = value(r, "length_m");
    const auto& conn = choose(r, "connector", "SMA", kConnectors, std::size(kConnectors));
    const int count = static_cast<int>(value(r, "connectors"));
    const Stage lna{value(r, "lna_gain_db"), value(r, "lna_nf_db")}, rx{0, value(r, "rx_nf_db")};
    const double pre = value(r, "pre_loss_db"), antenna = value(r, "antenna_gain_dbi"), bw = value(r, "bandwidth_hz");
    const auto& env = choose(r, "noise", "residential", kNoise, std::size(kNoise));
    const double d = value(r, "distance_km"), h1 = value(r, "height_m"), h2 = value(r, "remote_height_m"), txW = value(r, "remote_w"), need = value(r, "snr_db");

    const double cableDb = coaxDb(cable, length, f), connDb = conn.db * std::sqrt(f / 1e9) * count, lineDb = cableDb + connDb;
    const Stage filter{-pre, pre}, line{-lineDb, lineDb};
    // external noise: man-made, galactic and about 100 K of ground and sky
    const double lf = std::log10(f / 1e6), ta = kT0 * (power(env.c - env.d * lf) + power(52 - 23 * lf)) + 100;
    const struct { const char* name; std::vector<Stage> stages; } chains[] = {{"no amplifier", {filter, line, rx}},
        {"amplifier at the antenna", {filter, lna, line, rx}}, {"amplifier at the receiver", {filter, line, lna, rx}}};

    const double loss = freeSpaceDb(d * 1000, f), horizon = 4.12 * (std::sqrt(h1) + std::sqrt(h2)), bp = 4 * kPiD * h1 * h2 * f / kC0;
    const bool space = h2 > 5e4;                    // a satellite: the horizon formula and two-ray do not apply
    // smooth ground: free space to the breakpoint, 40 log d beyond it
    const double tworay = d * 1000 <= bp || std::min(h1, h2) < 1e-6 ? loss : 40 * std::log10(d * 1000) - 20 * std::log10(h1 * h2);
    const double received = txW > 0 ? 10 * std::log10(txW * 1000) - (space ? loss : std::max(loss, tworay)) + antenna : 0;

    double temp[3];
    std::vector<std::string> out;
    for (int i = 0; i < 3; ++i) {
        const Stage s = cascade(chains[i].stages);
        temp[i] = ta + kT0 * (power(s.nf) - 1);
        const double floor = 10 * std::log10(1.380649e-23 * temp[i] * bw * 1000);
        Json j;
        j.add("name", chains[i].name).add("gain_db", s.gain, 3).add("nf_db", s.nf, 3).add("t_sys_k", temp[i], 2).add("floor_dbm", floor, 3)
            .add("loss_vs_ideal_db", 10 * std::log10(temp[i] / ta), 3);
        if (txW > 0) j.add("snr_db", received - floor, 3).add("margin_db", received - floor - need, 3);
        out.push_back(j.str());
    }
    const double gain = 10 * std::log10(temp[0] / std::min({temp[0], temp[1], temp[2]}));
    std::string advice;
    if (gain < 1) {
        advice = format("An amplifier would improve the signal-to-noise ratio by only %.1f dB: external noise already dominates here.", gain);
    } else {
        const double mast = 10 * std::log10(temp[2] / temp[1]);
        advice = format("An amplifier improves the signal-to-noise ratio by up to %.1f dB", gain);
        advice += mast >= 0.3 ? format("; at the antenna it is %.1f dB better than at the receiver.", mast) : "; here it makes little difference where it goes.";
    }
    if (lna.gain > 25 + lineDb) advice += " This much gain overloads most SDR receivers near strong transmitters: put a band filter before it.";

    Json link;
    link.add("fspl_db", loss, 3);
    space ? link.null("horizon_km") : link.add("horizon_km", horizon, 3);
    link.add("beyond_horizon", !space && d > horizon);
    space ? link.null("two_ray_db") : link.add("two_ray_db", tworay, 3);
    space ? link.null("breakpoint_km") : link.add("breakpoint_km", bp / 1000, 4);
    if (txW > 0) link.add("received_dbm", received, 3);
    const double freqs[] = {50e6, 144e6, 433e6, 868e6, 1090e6, 1575.42e6};
    std::vector<std::string> fs, rows;
    for (double x : freqs) fs.push_back(Json::number(x, 0));
    for (const Coax& c : cables()) {
        std::vector<std::string> db;
        for (double x : freqs) db.push_back(Json::number(coaxDb(c, 100, x), 3));
        rows.push_back(Json().add("name", c.name).add("z", c.z, 0).add("vf", c.vf, 3).add("source", c.source).add("here_db", coaxDb(c, length, f), 3)
                           .raw("db_100m", list(db)).str());
    }
    return Json().add("freq_hz", f, 0).add("coax", cable.name).add("length_m", length, 3).add("coax_db", cableDb, 4).add("connectors_db", connDb, 4)
        .add("line_db", lineDb, 4).add("delivered_pct", 100 * power(-lineDb), 3).raw("chains", list(out)).add("advice", advice).add("t_ant_k", ta, 2)
        .add("noise_extrapolated", f > 250e6).raw("link", link.str())
        .raw("table", Json().raw("freqs", list(fs)).raw("rows", list(rows)).str()).str();
}

std::string stationJson(const std::string& params) {
    try {
        return station(parseFields(params));
    } catch (const std::exception& e) {
        return Json().add("error", e.what()).str();
    }
}

}  // namespace sdr::antenna
