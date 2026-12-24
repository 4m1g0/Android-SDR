// Mode S message layer: CRC-24, repair of one bit, fields and CPR positions.  Bit 0 of a message is the MSB of byte 0.
// References: ICAO Annex 10 vol. IV, DO-260B, "The 1090 MHz Riddle" (J. Sun).
#include <array>

#include "adsb.h"

namespace sdr::adsb {

static std::array<uint32_t, 256> crcTable() {
    std::array<uint32_t, 256> t{};
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i << 16;
        for (int k = 0; k < 8; ++k) c = c & 0x800000 ? (c << 1) ^ 0xFFF409 : c << 1;
        t[i] = c & 0xFFFFFF;
    }
    return t;
}

uint32_t remainder(const uint8_t* msg, int bytes) {
    static const std::array<uint32_t, 256> table = crcTable();
    uint32_t r = 0;
    for (int i = 0; i < bytes - 3; ++i) r = ((r << 8) & 0xFFFFFF) ^ table[((r >> 16) ^ msg[i]) & 0xFF];
    return r ^ static_cast<uint32_t>(msg[bytes - 3] << 16 | msg[bytes - 2] << 8 | msg[bytes - 1]);
}

bool validDf(int df) {
    return df == 0 || df == 4 || df == 5 || df == 11 || df == 16 || df == 17 || df == 18 || df == 20 || df == 21;
}

bool repairBit(uint8_t* msg) {
    static const std::array<uint32_t, 112> syndromes = [] {
        std::array<uint32_t, 112> s{};
        for (int i = 0; i < 112; ++i) {
            uint8_t m[14] = {};
            m[i >> 3] = static_cast<uint8_t>(0x80 >> (i & 7));
            s[i] = remainder(m, 14);
        }
        return s;
    }();
    const uint32_t r = remainder(msg, 14);
    for (int i = 0; i < 112; ++i)
        if (syndromes[i] == r) {
            msg[i >> 3] ^= static_cast<uint8_t>(0x80 >> (i & 7));
            return true;
        }
    return false;
}

// ------------------------------------------------------------------ fields

// 13-bit altitude / identity field, bits MSB first: C1 A1 C2 A2 C4 A4 X B1 D1 B2 D2 B4 D4
struct Id13 {
    int v;
    int bit(int i) const { return (v >> (12 - i)) & 1; }
    int a() const { return bit(5) * 4 + bit(3) * 2 + bit(1); }
    int b() const { return bit(11) * 4 + bit(9) * 2 + bit(7); }
    int c() const { return bit(4) * 4 + bit(2) * 2 + bit(0); }
    int d() const { return bit(12) * 4 + bit(10) * 2 + bit(8); }
};

static std::optional<int> altitude13(const uint8_t* m) {
    if (m[3] & 0x40) return {};                                         // metric: not supported
    if (m[3] & 0x10) return (((m[2] & 0x1F) << 6) | ((m[3] & 0x80) >> 2) | ((m[3] & 0x20) >> 1) | (m[3] & 0x0F)) * 25 - 1000;
    const Id13 v{(m[2] & 0x1F) << 8 | m[3]};                            // Gillham code (Mode C), steps of 100 ft
    if (v.bit(8) || !v.c()) return {};
    int g = v.bit(10) << 7 | v.bit(12) << 6 | v.bit(1) << 5 | v.bit(3) << 4 | v.bit(5) << 3 | v.bit(7) << 2 | v.bit(9) << 1 | v.bit(11), n500 = 0;
    for (; g; g >>= 1) n500 ^= g;
    static const int kC[8] = {0, 1, 3, 2, 5, 0, 4, 0};                  // C1 C2 C4 -> 1..5
    int n100 = kC[v.bit(0) << 2 | v.bit(2) << 1 | v.bit(4)];
    if (!n100) return {};
    if (n500 & 1) n100 = 6 - n100;
    const int alt = n500 * 500 + n100 * 100 - 1300;
    if (alt < -1200 || alt > 126700) return {};
    return alt;
}

static std::optional<double> surfaceSpeed(int mov) {
    static const struct { int lo, hi; double step, base; } kTable[] = {
        {2, 8, 0.125, 0.125}, {9, 12, 0.25, 1}, {13, 38, 0.5, 2}, {39, 93, 1, 15}, {94, 108, 2, 70}, {109, 123, 5, 100}, {124, 124, 0, 175}};
    if (mov == 1) return 0.0;
    for (const auto& e : kTable)
        if (mov >= e.lo && mov <= e.hi) return e.base + (mov - e.lo) * e.step;
    return {};
}

static void cprFields(const uint8_t* me, Frame& f) {
    f.odd = me[2] & 4;
    f.latCpr = (me[2] & 3) << 15 | me[3] << 7 | me[4] >> 1;
    f.lonCpr = (me[4] & 1) << 16 | me[5] << 8 | me[6];
}

static void extendedSquitter(const uint8_t* me, Frame& f) {
    const int tc = me[0] >> 3, sub = me[0] & 7;
    if (tc >= 1 && tc <= 4) {
        static const char kChars[] = "#ABCDEFGHIJKLMNOPQRSTUVWXYZ#####_###############0123456789######";
        uint64_t bits = 0;
        for (int i = 1; i < 7; ++i) bits = bits << 8 | me[i];
        for (int i = 0; i < 8; ++i) {
            const char c = kChars[(bits >> (42 - 6 * i)) & 63];
            if (c != '#') f.callsign += c == '_' ? ' ' : c;
        }
        f.callsign.erase(0, std::min(f.callsign.find_first_not_of(' '), f.callsign.size()));
        f.callsign.erase(f.callsign.find_last_not_of(' ') + 1);
        f.kind = Kind::Ident;
        f.category = {"DCBA"[tc - 1], static_cast<char>('0' + sub)};
    } else if (tc >= 5 && tc <= 8) {
        f.kind = Kind::Surface;
        f.gs = surfaceSpeed((me[0] & 7) << 4 | me[1] >> 4);
        if (me[1] & 8) f.track = ((me[1] & 7) << 4 | me[2] >> 4) * 360.0 / 128;
        cprFields(me, f);
    } else if ((tc >= 9 && tc <= 18) || (tc >= 20 && tc <= 22)) {
        const int ac = me[1] << 4 | me[2] >> 4;
        f.kind = Kind::Position;
        if (tc > 18) {
            if (ac) f.alt = static_cast<int>(std::lround(ac * 3.28084));    // metres above the ellipsoid
        } else if (ac & 0x10) {
            f.alt = ((ac & 0xFE0) >> 1 | (ac & 0xF)) * 25 - 1000;
        }
        cprFields(me, f);
    } else if (tc == 19) {
        f.kind = Kind::Velocity;
        const int vr = (me[4] & 7) << 6 | me[5] >> 2;
        if (vr) f.vrate = (vr - 1) * (me[4] & 8 ? -64 : 64);
        const int ew = (me[1] & 3) << 8 | me[2], ns = (me[3] & 0x7F) << 3 | me[4] >> 5;
        if ((sub == 1 || sub == 2) && ew && ns) {
            const double x = (ew - 1) * (me[1] & 4 ? -1 : 1), y = (ns - 1) * (me[3] & 0x80 ? -1 : 1);
            f.gs = std::sqrt(x * x + y * y) * (sub == 2 ? 4 : 1);
            f.track = wrap360(degrees(std::atan2(x, y)));
        } else if ((sub == 3 || sub == 4) && me[1] & 4) {
            f.track = ew * 360.0 / 1024;                                // heading
        }
    } else if (tc == 28 && sub == 1) {
        f.kind = Kind::Status;
        f.emergency = me[1] >> 5;
    }
}

void decodeFields(Frame& f) {
    switch (f.df) {
        case 11: f.kind = Kind::AllCall; break;
        case 0: case 4: case 16: case 20:
            f.kind = Kind::Altitude;
            f.alt = altitude13(f.msg);
            break;
        case 5: case 21: {
            const Id13 v{(f.msg[2] & 0x1F) << 8 | f.msg[3]};
            f.kind = Kind::Squawk;
            for (int d : {v.a(), v.b(), v.c(), v.d()}) f.squawk += static_cast<char>('0' + d);
            break;
        }
        default: extendedSquitter(f.msg + 4, f);
    }
}

// ------------------------------------------------------------------ CPR

int cprNl(double lat) {
    lat = std::fabs(lat);
    if (lat >= 87) return lat > 87 ? 1 : 2;
    const double c = std::cos(radians(lat)), x = 1 - (1 - std::cos(kPi / 30)) / (c * c);
    return std::clamp(static_cast<int>(std::floor(2 * kPi / std::acos(std::clamp(x, -1.0, 1.0)))), 1, 59);
}

static double pmod(double a, double b) { return a - b * std::floor(a / b); }

static double unit(int v) { return v / 131072.0; }

std::optional<LatLon> cprGlobal(int latE, int lonE, int latO, int lonO, bool oddLatest) {
    const double la0 = unit(latE), la1 = unit(latO), lo0 = unit(lonE), lo1 = unit(lonO), j = std::floor(59 * la0 - 60 * la1 + 0.5);
    double rl0 = 6.0 * (pmod(j, 60) + la0), rl1 = 360.0 / 59 * (pmod(j, 59) + la1);
    if (rl0 >= 270) rl0 -= 360;
    if (rl1 >= 270) rl1 -= 360;
    if (std::fabs(rl0) > 90 || std::fabs(rl1) > 90 || cprNl(rl0) != cprNl(rl1)) return {};      // the pair straddles a zone boundary
    const double lat = oddLatest ? rl1 : rl0;
    const int nl = cprNl(lat), ni = std::max(oddLatest ? nl - 1 : nl, 1);
    const double m = std::floor(lo0 * (nl - 1) - lo1 * nl + 0.5), lon = 360.0 / ni * (pmod(m, ni) + (oddLatest ? lo1 : lo0));
    return LatLon{lat, lon >= 180 ? lon - 360 : lon};
}

LatLon cprLocal(int latCpr, int lonCpr, bool odd, LatLon ref) {
    const double la = unit(latCpr), lo = unit(lonCpr), dlat = 360.0 / (odd ? 59 : 60);
    const double lat = dlat * (std::floor(ref.lat / dlat) + std::floor(0.5 + pmod(ref.lat, dlat) / dlat - la) + la);
    const double dlon = 360.0 / std::max(cprNl(lat) - (odd ? 1 : 0), 1);
    const double lon = dlon * (std::floor(ref.lon / dlon) + std::floor(0.5 + pmod(ref.lon, dlon) / dlon - lo) + lo);
    return {lat, lon >= 180 ? lon - 360 : lon < -180 ? lon + 360 : lon};
}

std::optional<LatLon> cprSurface(int latE, int lonE, int latO, int lonO, bool oddLatest, LatLon ref) {
    const double la0 = unit(latE), la1 = unit(latO), lo0 = unit(lonE), lo1 = unit(lonO), j = std::floor(59 * la0 - 60 * la1 + 0.5);
    const double rl0 = 1.5 * (pmod(j, 60) + la0), rl1 = 90.0 / 59 * (pmod(j, 59) + la1);
    if (cprNl(rl0) != cprNl(rl1)) return {};
    LatLon p{oddLatest ? rl1 : rl0, 0};
    const int nl = cprNl(p.lat), ni = std::max(nl - (oddLatest ? 1 : 0), 1);
    const double m = std::floor(lo0 * (nl - 1) - lo1 * nl + 0.5), lon = 90.0 / ni * (pmod(m, ni) + (oddLatest ? lo1 : lo0));
    if (std::fabs(p.lat - 90 - ref.lat) < std::fabs(p.lat - ref.lat)) p.lat -= 90;                // the quadrant closest to the reference
    double best = 1e9;
    for (int k = 0; k < 4; ++k) {
        const double x = pmod(lon + 90 * k + 180, 360) - 180, d = std::fabs(pmod(x - ref.lon + 180, 360) - 180);
        if (d < best) best = d, p.lon = x;
    }
    return p;
}

}  // namespace sdr::adsb
