// Parts of the LRPT decoder: port of websdr/apps/sat/lrpt (web-sdr, GPL-3.0-or-later).
#pragma once
#include <array>
#include <map>
#include <memory>
#include <optional>
#include <vector>

#include "dsp.h"

namespace sdr::sat {

// ------------------------------------------------------------------ codes (sat_lrpt_code.cpp)

constexpr int kFrameBytes = 1024, kFrameBits = kFrameBytes * 8, kFrameSoft = 2 * kFrameBits;       // with the 4 bytes of synchronism
constexpr int kVcduBytes = 892, kOverlap = 48;      // kOverlap: bits decoded before and after the frame

// Convolutional code 1/2, K = 7 (171/133).  soft: kFrameSoft + 4 * kOverlap values, positive = 0 -> kFrameBits bits.
void viterbi(const float* soft, std::vector<uint8_t>& bits);
void convolve(const std::vector<uint8_t>& bits, std::vector<uint8_t>& coded);      // from the zero state
// Last 52 coded bits (+1 = 0) of the synchronism 1ACFFC1D, that do not depend on what comes before.
std::array<float, 52> syncPattern(bool nrzm);
constexpr int kPatternAt = 12;                      // from the start of the frame

struct RsResult {
    bool ok = true;
    int corrected = 0, failed = 0;                  // bytes; codewords
};
// Frame of 1024 bytes -> derandomised and corrected with RS(255,223) x 4 in place, after the synchronism.
RsResult decodeFrame(std::vector<uint8_t>& frame);

struct Packet {
    int apid = 0, seq = 0;
    std::vector<uint8_t> data;                      // after the header of 14 bytes
};
// Joins the packets that go across frames.
class PacketAssembler {
public:
    void feed(const uint8_t* vcdu, std::vector<Packet>& out);
    int gaps = 0;

private:
    struct Channel {
        uint32_t counter = 0;
        bool partial = false;
        std::vector<uint8_t> data;
    };
    std::map<int, Channel> channels_;
};

constexpr int kMcus = 14;                           // blocks of 8x8 per packet
// Blocks of a packet, 112 pixels wide -> how many were decoded; bad: the data are wrong from there on.
int decodeSegment(const uint8_t* data, size_t n, int quality, uint8_t (*px)[64], bool& bad);

// ------------------------------------------------------------------ images

constexpr int kWidth = 1568;
class LrptImages {
public:
    using Stripe = std::array<uint8_t, 8 * kWidth>;
    using Channel = std::vector<std::unique_ptr<Stripe>>;
    void add(const Packet& p);
    int rows() const { return rows_; }
    bool full() const { return stripes_ >= kMaxStripes || rows_ >= 16384; }
    const std::map<int, Channel>& channels() const { return ch_; }
    int badPackets = 0;

private:
    static constexpr int kMaxStripes = 3400;        // of 12.5 KB: 43 MB, 22 minutes of three channels
    struct Waiting {
        Packet p;
        int64_t u;
    };
    int64_t unwrap(int seq);
    void place(const Packet& p, int64_t u);
    std::map<int, Channel> ch_;
    int rows_ = 0, stripes_ = 0, last_ = -1;
    int64_t wraps_ = 0, base_ = 0, firstU_ = 0;
    bool based_ = false;
    int stride_ = 0, firstKey_ = -1;                // stride_: packets per stripe, learnt from the first one that repeats
    std::vector<Waiting> waiting_;
};

// ------------------------------------------------------------------ IQ to soft symbols

constexpr int kSps = 4, kLoopBlock = 1024;          // samples per symbol; samples per step of the loops

class Timing {
public:
    Timing(bool oqpsk, const std::vector<double>& mf);
    void reset();
    void feed(const cf* y, int64_t n0, std::vector<float>& re, std::vector<float>& im);     // kLoopBlock samples from the sample n0

private:
    cf at(double pos) const;
    bool oqpsk_, started_ = false;
    double bias_ = 0, pos_ = 0, period_ = kSps;
    int64_t b0_ = 0;
    std::vector<cf> buf_;
};

class LrptFront {
public:
    LrptFront(double fs, double symbolRate);
    bool ok() const { return ok_; }
    void reset();                                   // looks for the carrier again
    void process(const cf* x, size_t n, const bool* wanted, std::vector<float>* re, std::vector<float>* im);        // [0] QPSK, [1] OQPSK
    bool acquired() const { return acquired_; }
    double cfoHz() const { return omega_ * fsWork_ / (2 * kPi); }
    double lock() const { return lock_; }           // 0.09: noise; more than 0.13: there is a carrier
    double levelDb() const { return level_; }

private:
    void acquire();
    double track(const cf* x, cf* out);             // one step of the loop -> error of phase
    bool ok_ = false, acquired_ = false;
    double fsWork_, pow_ = 0, omega_ = 0, theta_ = 0, lock_ = 0, level_ = -130;
    int64_t n_ = 0;
    std::vector<double> mfTaps_;
    Resampler<cf> rs_, mf_;
    Timing timing_[2];
    std::vector<cf> a_, b_, wait_, rot_;
};

}  // namespace sdr::sat
