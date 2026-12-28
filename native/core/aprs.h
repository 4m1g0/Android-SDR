// APRS: AFSK 1200 on an FM channel, AX.25 UI frames.  Port of websdr/apps/aprs (web-sdr, GPL-3.0-or-later).
// The application uses makeAprsDecoder().
#pragma once
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "adsb_geo.h"
#include "decoder.h"

namespace sdr {
std::unique_ptr<Decoder> makeAprsDecoder();
}

namespace sdr::aprs {

// ------------------------------------------------------------------ modem (aprs_modem.cpp)

// Bit-serial HDLC receiver: NRZI decoded bits -> frames with a correct check, without it.
class Hdlc {
public:
    void feed(bool one, std::vector<std::string>& out);
    int64_t badFcs = 0;                             // frames of a plausible length with a wrong check

private:
    std::vector<uint8_t> bits_;
    int ones_ = 0;
    bool in_ = false;
};

struct Frame {
    std::string data;                               // AX.25 without the check
    char variant = 'A';                             // demodulator that got it first
};

// Four demodulators that differ in the gain of the high tone and in the integration time.  48 kS/s, any block size.
class Afsk {
public:
    static constexpr int kVariants = 4;
    Afsk();
    void process(const std::vector<float>& audio, std::vector<Frame>& out);
    int64_t decoded[kVariants] = {};
    int64_t badFcs() const { return ch_[0].hdlc.badFcs; }

private:
    struct Channel {                                // clock recovery on the zero crossings of the soft symbols
        void run(const std::vector<float>& s, std::vector<std::string>& out);
        Hdlc hdlc;
        int64_t n0 = 0;                             // index of the next sample
        double tLast = -1, phase = 0;               // symbols were taken up to tLast; 0 = bit boundary, 0.5 = sampling point
        float prev = 0;
        bool sym = true;
    } ch_[kVariants];
    Resampler<float> pre_;
    std::vector<float> x_, s_, tone_[4], mix_[4], mag_[4];       // tones: cos, sin of mark and space; magnitudes: 2 windows x 2 tones
    std::vector<std::string> frames_;
    std::deque<std::pair<std::string, double>> recent_;
    int64_t n_ = 0;
};

// One FM channel: IQ -> audio -> frames, with a slow frequency control.  Works on blocks of 50 ms.
class Chain {
public:
    static constexpr int kBlocksPerSec = 20;
    Chain(double sampleRate, double offsetHz, double bandwidthHz);
    void process(const cf* iq, size_t n, std::vector<Frame>& frames, std::vector<float>& audio8k);

    double levelDb = -130, noiseDb = -130, afcHz = 0;
    bool carrier = false;
    Afsk afsk;

private:
    void mix(const cf* iq, size_t n);
    double fs_, fs1_, offset_, bw_, phase_ = 0, tableHz_ = 1e99;
    std::vector<cf> table_, mixed_, wide_, chan_;
    std::vector<float> base_, audio_, low_;
    std::deque<double> levels_;                     // of the last blocks: the lowest is the noise
    Resampler<cf> dec_, filter_;
    Resampler<float> rs_, rsLow_;
    cf prev_{1, 0};
    bool open_ = false;
};

// ------------------------------------------------------------------ frames (aprs_parser.cpp)

struct Digi {
    std::string call;
    bool used = false;                              // it has repeated the packet
};

struct Ax25 {
    std::string src, dst, info;                     // info: raw bytes
    std::vector<Digi> path;
};

struct Field {
    const char* key;
    std::string json;
};

struct Parsed {
    std::string type = "unknown";
    std::optional<LatLon> pos;
    std::string table, code, overlay;               // symbol, UTF-8
    std::string comment;
    std::string object;                             // name of the object or item of this packet
    bool live = true;
    std::vector<Field> fields;                      // the rest, as JSON
    void set(const char* key, const std::string& json);
    const std::string* find(const char* key) const;
    std::string symbol() const { return code.empty() ? "" : table + code; }
    std::string symbolName() const;
    std::string json() const;                       // all of it
};

std::optional<Ax25> parseFrame(const std::string& frame);        // nothing: not a UI frame with valid addresses
std::string pathText(const std::vector<Digi>& path);
std::string monitorText(const Ax25& f);                          // SRC>DST,DIGI*,DIGI:info
Parsed parse(const std::string& dst, const std::string& info);

// ------------------------------------------------------------------ stations (aprs.cpp)

struct Station {
    double first = 0, seen = 0, seenVia = 0, posT = 0;
    int64_t packets = 0, messages = 0, order = 0;
    bool digi = false, igate = false, object = false, killed = false;
    std::string type, dst, path, owner, table, code, overlay, symbolName, comment, status, weather;
    double weatherT = 0;
    std::map<std::string, std::string> fields;      // course, speed, altitude_m ... as JSON
    std::optional<LatLon> pos;
    std::vector<LatLon> track;
};

class Stations {
public:
    void setHome(const std::optional<LatLon>& home) { home_ = home; }
    void update(const Ax25& f, const Parsed& p, double t);
    // One line of APRS-IS, SRC>DST,PATH:info, as bytes. False: not a packet. Its path is text only: those are not stations heard by us.
    bool line(const std::string& tnc2, double t);
    void prune(double oldest);                      // forgets who has not been heard since then
    void clear() { all_.clear(); }
    std::string list(double now) const;             // the last heard first
    size_t size() const { return all_.size(); }
    size_t located() const;

private:
    Station& get(const std::string& call, double t);
    std::map<std::string, Station> all_;
    std::optional<LatLon> home_;
    int64_t order_ = 0;
};

}  // namespace sdr::aprs
