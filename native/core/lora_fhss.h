// LR-FHSS, the frequency hopping modulation of LoRaWAN DR8..11 (EU868) and DR5, DR6 (US915): port of lrfhss.py and lrfhss_rx.py of web-sdr
// (docs/lr-fhss.md there explains the signal).  Header x 1..4 (233 ms each), then fragments of 102 ms, each at another frequency, GMSK at 488.28 bit/s.
#pragma once
#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "dsp.h"

namespace sdr::lora::fhss {

using Bytes = std::vector<uint8_t>;
using Bits = std::vector<uint8_t>;

constexpr double kBitRate = 488.28125;              // also the width of a channel in Hz
constexpr int kHeaderBits = 114, kGuardBits = 2, kFragmentBits = 48;
constexpr int kWidths = 10;                         // codes of bandwidth

// ------------------------------------------------------------------ code (lora_fhss_code.cpp)

struct Params {
    int cr = 3;                                     // 0..3: 5/6, 2/3, 1/2, 1/3
    int bw = 2;                                     // code, see widthHz
    int grid = 1;                                   // 0: 25.4 kHz, 1: 3.9 kHz
    int headers = 3;                                // this header and the ones after it
    int hopId = 0;
    bool hopping = true;
    bool valid() const;
    bool sameFrame(const Params& o) const { return cr == o.cr && bw == o.bw && grid == o.grid && hopId == o.hopId && hopping == o.hopping; }
};
double widthHz(int bw);
double gridHz(int grid);
const char* crName(int cr);
const char* dataRate(const Params& p);              // "EU868 DR8", or nullptr

struct Header {
    Params p;
    int length = 0, index = 0;                      // index counts down: 0 is the last one before the data
    Bytes raw;
};
Bits headerBits(const Params& p, int length, int index);
std::optional<Header> decodeHeader(const std::vector<float>& soft);      // 114 values, > 0: more likely a 0

struct Data {
    Bytes payload;
    bool ok = false;
    int rx = 0, calc = 0;                           // CRC
};
std::vector<int> fragments(int length, int cr);     // coded bits of each one
Bits encodeData(const Bytes& payload, int cr);      // in the order they are sent, without the guard bits
Data decodeData(const std::vector<float>& soft, int length, int cr);     // 0 where nothing was received
// Hz from the centre of the channel of the 4 possible headers and of n fragments.  The last header is always number 3.
std::vector<double> hopOffsets(const Params& p, int n);
double airtimeMs(int length, int cr, int headers);

// ------------------------------------------------------------------ receiver (lora_fhss.cpp)

struct Hop {
    bool header = false, ok = false, outside = false;       // outside: not in the capture
    int index = 0, bits = 0;
    double freqHz = 0, tMs = 0, ms = 0;
    std::optional<int> errors;                      // wrong bits that the decoder corrected
    std::optional<double> snrDb;
};
struct Picture {                                    // power, the lowest frequency in the first row; 0 = noise, 255 = 40 dB more
    int rows = 0, cols = 0;
    double t0 = 0, t1 = 0, f0 = 0, f1 = 0;          // ms from the beginning of the frame, Hz
    Bytes v;
};
struct Wave {                                       // a hop bit by bit, 4 values per bit, from the beginning of the first one
    std::vector<int> hz, deg;                       // frequency from the carrier, between samples; phase, from 0 (one more value)
    std::string bits, sent;                         // after the two of guard: received, and the right ones ("" = not known)
    std::vector<float> soft;                        // how sure each one is
};
struct Frame {
    double t = 0, freqHz = 0, centerHz = 0;         // freqHz: the channel that the device must have configured; centerHz: as measured
    Params p;
    int headers = 0, headersOk = 0, length = 0;
    double offsetHz = 0, cfoHz = 0;                 // offset: device offset and frequency error together
    int deviceOffset = 0;
    double snrDb = 0, rssiDb = 0, airMs = 0;        // SNR in 488 Hz
    std::optional<double> clockPpm;
    std::vector<Hop> hops;
    std::string recovery;                           // what had to be done for the CRC to be right
    std::optional<int> corrected;
    Data data;
    Picture picture;
    std::vector<std::optional<Wave>> waves;         // of each hop, if it was received
};

// The channel configured in a device seen around freq: its own offset and the error of both clocks are a few kHz.  One of the known ones, or a
// multiple of 100 kHz, or as measured if there is none so close.
double nominal(double freq, int grid, const std::vector<double>& known);

class Receiver {                                    // of the frames anywhere in the capture
public:
    static bool fits(double sampleRate);            // false: a sample rate that is not supported
    Receiver(double centerHz, double sampleRate);
    ~Receiver();
    void know(const std::vector<double>& channels); // to name them: see nominal
    void process(const cf* iq, size_t n, double now, std::vector<Frame>& out);      // now: time of the end of the block

    struct Active {                                 // a frame being received
        double freqHz = 0, widthHz = 0;
        int done = 0, fragments = 0;
    };
    struct Stats {
        std::vector<Active> active;
        int64_t headers = 0, frames = 0, dropped = 0;
        double noiseDb = -130;
    };
    Stats stats() const;
    // Lines of power between two frequencies since the last call, or with "again" the last ones that are kept: at most 512 values of half a dB from
    // -130 dBFS, 41 lines a second.
    struct Lines {
        std::vector<Bytes> v;
        double low = 0, high = 0;                   // Hz, of the first and last channel
    };
    Lines takeLines(double low, double high, bool again);

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

}  // namespace sdr::lora::fhss
