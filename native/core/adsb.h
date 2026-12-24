// ADS-B / Mode S at 1090 MHz: port of websdr/apps/adsb (web-sdr, GPL-3.0-or-later).  The application uses makeAdsbDecoder().
#pragma once
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "adsb_geo.h"
#include "decoder.h"

namespace sdr::adsb {

constexpr int kRate = 2000000;                      // one microsecond = two samples

// ------------------------------------------------------------------ message layer (adsb_modes.cpp)

enum class Kind { Other, AllCall, Altitude, Squawk, Ident, Position, Surface, Velocity, Status };

struct Frame {
    uint8_t msg[14] = {};
    int bytes = 0, df = 0, corrected = 0;           // corrected: repaired bits
    uint32_t icao = 0;
    Kind kind = Kind::Other;
    std::optional<int> alt, vrate;                  // ft, ft/min
    std::optional<double> gs, track;                // knots, degrees
    std::string callsign, category, squawk;
    bool odd = false;                               // CPR format
    int latCpr = 0, lonCpr = 0, emergency = 0;
    double t = 0, rssi = 0;                         // Unix time of the start, dBFS
};

uint32_t remainder(const uint8_t* msg, int bytes);  // CRC-24 syndrome, or the address of the DFs with address parity
bool validDf(int df);
inline int frameBytes(int df) { return df >= 16 ? 14 : 7; }

// Checks and decodes f.msg (14 bytes given, only 7 used by the short formats).  known(address): it has been heard recently.
template <class Known>
bool decodeFrame(Frame& f, Known known);
bool repairBit(uint8_t* msg);                       // one wrong bit of a 14-byte message
void decodeFields(Frame& f);

int cprNl(double lat);
std::optional<LatLon> cprGlobal(int latE, int lonE, int latO, int lonO, bool oddLatest);
LatLon cprLocal(int lat, int lon, bool odd, LatLon ref);
std::optional<LatLon> cprSurface(int latE, int lonE, int latO, int lonO, bool oddLatest, LatLon ref);

template <class Known>
bool decodeFrame(Frame& f, Known known) {
    f.df = f.msg[0] >> 3;
    if (!validDf(f.df)) return false;
    f.bytes = frameBytes(f.df);
    const uint32_t r = remainder(f.msg, f.bytes);
    auto addr = [&] { return static_cast<uint32_t>(f.msg[1] << 16 | f.msg[2] << 8 | f.msg[3]); };
    if (f.df == 17 || f.df == 18) {
        if (r) {
            if (!repairBit(f.msg) || !known(addr())) return false;      // repaired and unknown: probably noise
            f.corrected = 1;
        }
        f.icao = addr();
    } else if (f.df == 11) {
        if (r >= 80 || (r && !known(addr()))) return false;             // r: interrogator code
        f.icao = addr();
    } else {
        if (!known(r)) return false;
        f.icao = r;
    }
    decodeFields(f);
    return true;
}

// ------------------------------------------------------------------ receiver

class Receiver {
public:
    Receiver();
    void reset();                                   // new signal; keeps the counters and the known addresses
    void process(const cf* iq, size_t n, double now, std::vector<Frame>& out);

    int64_t candidates = 0, good = 0, bad = 0, corrected = 0;
    std::map<int, int64_t> df;                      // frames per downlink format
    double noise = 0;                               // median magnitude

private:
    struct Candidate {
        int start;
        bool half;
        float level;
    };
    void window(const cf* x, double t0, std::vector<Frame>& out);
    void detect(const float* m, bool half);
    bool known(uint32_t addr, double t) const;
    void learn(uint32_t addr, double t);

    std::vector<cf> buf_;
    std::vector<float> interp_, raw_, half_, sorted_;
    std::vector<uint8_t> mask_;
    std::vector<Candidate> cand_;
    int64_t base_ = 0, skip_ = 0;                   // absolute index of buf_[0]; samples used by accepted frames
    std::unordered_map<uint32_t, double> known_;
};

// ------------------------------------------------------------------ tracker

struct Aircraft {
    struct Cpr {
        int lat = 0, lon = 0;
        double t = 0;
    };
    double last = 0, posT = 0;
    std::string callsign, squawk, category, emergency;
    std::optional<int> alt, vrate;
    std::optional<double> gs, track, rssi, dist, bearing;
    std::optional<LatLon> pos;
    std::optional<Cpr> even, odd;
    bool surface = false;
    int64_t messages = 0;
};

class Tracker {
public:
    void setHome(const std::optional<LatLon>& home);
    void ingest(const Frame& f, std::vector<std::string>& alerts);
    std::string snapshot(double now, const Receiver& rx, bool outOfSpan);

private:
    void position(Aircraft& a, const Frame& f, bool surface);
    void updateGeo(uint32_t icao, Aircraft& a);

    std::optional<LatLon> home_;
    std::map<uint32_t, Aircraft> aircraft_;
    std::deque<double> positions_, times_;          // of the last minute / 10 s
    double maxRange_ = 0;
    uint32_t maxRangeIcao_ = 0;
    int64_t messages_ = 0, global_ = 0, local_ = 0, rejected_ = 0;
};

}  // namespace sdr::adsb
