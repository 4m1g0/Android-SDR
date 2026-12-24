// Great-circle helpers and the receiver position, shared by the ADS-B and AIS trackers.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <string>

#include "dsp.h"

namespace sdr {

struct LatLon {
    double lat = 0, lon = 0;
};

inline double radians(double d) { return d * (kPi / 180); }
inline double degrees(double r) { return r * (180 / kPi); }
inline double wrap360(double d) {
    d = std::fmod(d, 360.0);
    return d < 0 ? d + 360 : d;
}

inline double distanceKm(LatLon a, LatLon b) {
    const double p1 = radians(a.lat), p2 = radians(b.lat), s = std::sin((p2 - p1) / 2), u = std::sin(radians(b.lon - a.lon) / 2);
    return 2 * 6371.0088 * std::asin(std::min(1.0, std::sqrt(std::max(0.0, s * s + std::cos(p1) * std::cos(p2) * u * u))));
}

inline double bearingDeg(LatLon a, LatLon b) {
    const double p1 = radians(a.lat), p2 = radians(b.lat), dl = radians(b.lon - a.lon);
    const double y = std::sin(dl) * std::cos(p2), x = std::cos(p1) * std::sin(p2) - std::sin(p1) * std::cos(p2) * std::cos(dl);
    return wrap360(degrees(std::atan2(y, x)));
}

// "lat,lon" in degrees, or "" for none.  False = invalid, home unchanged.  (Built with -ffast-math: "nan" and "inf" must not get in.)
inline bool parseHome(const std::string& s, std::optional<LatLon>& home) {
    if (s.empty()) {
        home.reset();
        return true;
    }
    if (s.size() > 60 || s.find_first_not_of("0123456789+-., ") != std::string::npos) return false;
    const char* p = s.c_str();
    char* e = nullptr;
    LatLon h;
    h.lat = std::strtod(p, &e);
    if (e == p || *e != ',') return false;
    p = e + 1;
    h.lon = std::strtod(p, &e);
    while (*e == ' ') ++e;
    if (e == p || *e || std::fabs(h.lat) > 90 || std::fabs(h.lon) > 180) return false;
    home = h;
    return true;
}

}  // namespace sdr
