// Parametric antenna designs and the station calculator: port of websdr/apps/antennas/designs.py and station.py (web-sdr, GPL-3.0-or-later).
// The sources of the design rules are named in docs/antennas.md of web-sdr.
#pragma once
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "antenna_mom.h"

namespace sdr::antenna {

struct Dim {
    std::string label;
    std::optional<double> metres;
    std::string note, text;                         // text: a value that is not a length
};
struct Polyline {
    std::vector<Vec3> pts;
    std::string cls;                                // boom, metal, substrate, feed, wire
};
struct Mark {                                       // dimension line
    Vec3 a, b;
    std::string text;
};
struct Text {
    Vec3 at;
    std::string text;
};
struct Estimate {                                   // results of closed formulas; impedance 50 ohm
    double q = 0, gain = 0, eff = 1;                // q = 0: wide band
    std::function<double(double, double)> pattern;  // (theta, phi) -> linear gain
};
struct Feed {
    std::vector<cd> v;                              // voltages at the ports
    cd i;                                           // input current for 1 V
};

struct Design {
    std::vector<Dim> dims;
    std::vector<Wire> wires;
    std::vector<Port> ports{{0, 1}};
    std::function<Feed(const std::vector<cd>& y, double f)> excite;         // empty: one port
    std::string pol = "linear", view = "yz";
    std::vector<Mark> marks;
    std::vector<Text> texts;
    std::vector<Polyline> extra;                    // drawn, not simulated
    std::vector<std::string> notes, warnings;
    bool screen = false;                            // a metal plane at z = 0 is part of the design
    bool rotate = false;                            // stand it up: y -> z
    bool coil = false;                              // a series coil at the feed cancels the reactance
    double spanLo = 0.88, spanHi = 1.12, seg = 1 / 30.0;
    std::optional<Estimate> est;
    std::optional<std::pair<double, double>> band;  // known by construction, Hz

    void dim(const std::string& label, double metres, const std::string& note = "") { dims.push_back({label, metres, note, ""}); }
    void info(const std::string& label, const std::string& note, const std::string& text) { dims.push_back({label, std::nullopt, note, text}); }
};

struct Params {
    std::map<std::string, double> num;
    std::map<std::string, std::string> choice;
    double n(const char* k) const { return num.at(k); }
    const std::string& c(const char* k) const { return choice.at(k); }
    double trim() const {
        const auto it = num.find("trim");
        return it == num.end() || !(it->second > 0) ? 1.0 : it->second;
    }
};

struct Spec {
    std::string name, label;
    char kind = 'n';                                // n: number, i: whole number, c: choice
    std::optional<double> def;                      // empty: automatic
    double lo = 0, hi = 0;
    std::string unit;
    double step = 0;                                // 0: none
    std::string help;
    std::vector<std::string> options;               // the first one is the default unless `choice` says another
    std::string choice;
};
enum class Tune { No, Length, Tap };
struct Type {
    std::string id, title;
    Design (*make)(const Params&, double lam, double f);
    std::vector<Spec> params;
    Tune tune;
    bool estimate;
};
struct Preset {
    const char *id, *title;
    double f, lo, hi;
    const char *pol, *cover;                        // V / H / R (right-hand circular) / any; horizon / sky / both
};
struct Coax {
    std::string name;
    double z, vf, mm, k1, k2;                       // impedance, velocity factor, diameter of the braid; dB/100 m = k1 sqrt(MHz) + k2 MHz
    std::string source;
};

using Fields = std::map<std::string, std::string>;

const std::vector<Type>& types();
const Type* findType(const std::string& id);
const std::vector<Preset>& presets();
double conductivity(const std::string& material);
std::string format(const char* f, ...) __attribute__((format(printf, 1, 2)));
double roundTo(double v, int decimals);             // of the decimal number, as Python does
bool parseNumber(const std::string& s, double& v);
Fields parseFields(const std::string& lines);       // "name=value\n"
// Checked parameters with the blank ones filled in; their names go to `automatic`.  Throws Error.
Params normalise(const Type& t, double f, const Fields& given, std::vector<std::string>& automatic);
double sameReactance(double length, double dRef, double d);                 // all in wavelengths

const std::vector<Coax>& cables();
double coaxDb(const Coax& c, double metres, double f);
std::string stationInfo();                          // members "coax", "connectors", "noise", "station" of infoJson()

}  // namespace sdr::antenna
