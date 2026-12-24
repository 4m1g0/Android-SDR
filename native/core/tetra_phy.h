// TETRA physical layer: IQ -> 72 kHz matched filter -> pi/4-DQPSK bursts located by their training sequences.
// Port of tetra_sdr/phy.py, but streaming: the result does not depend on the size of the blocks.
#pragma once
#include <deque>
#include <vector>

#include "dsp.h"
#include "tetra_coding.h"

namespace sdr::tetra {

constexpr int kSymbolRate = 18000, kSps = 4, kWorkRate = kSymbolRate * kSps;
constexpr int kBurstSymbols = 255, kBurstSamples = kBurstSymbols * kSps;

// Channel selection.  Works at any integer rate whose ratio to 72 kHz is reasonable (1.024, 1.8, 2.048, 2.4 MS/s ...).
class Frontend {
public:
    static constexpr size_t kChunk = 512;           // the oscillator restarts here, counted from the first sample
    static constexpr size_t kMaxPiece = 4096;
    bool configure(double fs, double offsetHz);     // false: unsupported rate
    // Consumes up to kMaxPiece samples, returns how many; out: the new samples at 72 kHz.
    size_t process(const cf* iq, size_t n, std::vector<cf>& out);
    // Changes the oscillator by deltaHz some time after `sample72` (position in the output), whatever the block sizes are.
    // Returns the position in the output where the change is.
    int64_t retune(double deltaHz, int64_t sample72);

private:
    void buildTable();
    double fs_ = 0, offset_ = 0, phase_ = 0, pendingHz_ = 0;    // phase_: cycles at the start of the chunk
    double ratio_ = 1;                              // input samples per output sample
    int64_t n_ = 0, pendingAt_ = -1;
    std::vector<cf> table_, mixed_, dec_, rrcBuf_;
    std::vector<float> rrc_;
    Resampler<cf> rs_;
};

struct Burst {
    enum Kind { Sts, Nts1, Nts2 } kind = Sts;
    int64_t start = 0;                              // sample (72 kHz) of the first dibit of the 510-bit burst
    Bits bits;                                      // 510
    float quality = 0;                              // correlation with the training sequence, 0..1
    double freqErrorHz = 0;
};

class BurstFinder {
public:
    BurstFinder();
    void reset(int64_t position);                   // position: of the next sample
    void feed(const std::vector<cf>& samples);
    bool next(Burst& b, bool dmo);                  // bursts in time order; dmo: position of the normal training sequences
    int64_t position() const { return bufStart_ + static_cast<int64_t>(buf_.size()); }

private:
    static constexpr int kSpacing = 100 * kSps;     // two training sequences cannot be closer than this
    static constexpr int kGrid = 128;               // decisions are taken every kGrid samples
    static constexpr size_t kKeep = 8 * kBurstSamples;
    struct Candidate {
        int64_t t;
        float metric;
        Burst::Kind kind;
        cf corr;
    };
    void correlate(size_t i);
    void resolve(int64_t known);
    std::vector<cf> buf_, step_;                    // samples; step_[i]: unit phasor of the phase step from i to i + kSps
    int64_t bufStart_ = 0, done_ = 0;               // done_: positions already correlated
    std::deque<Candidate> cands_, taken_;
    std::vector<cf> tpl_[3];                        // conjugated
};

}  // namespace sdr::tetra
