// DMR physical layer: port of websdr/apps/dmr/dsp.py (web-sdr, GPL-3.0-or-later).
// IQ -> channel at 32 kHz -> FM -> matched filter (96 kHz, 20 samples per symbol) -> synchronised bursts of up to two slots.
#pragma once
#include <array>
#include <cstdint>
#include <vector>

#include "dmr_coding.h"
#include "dsp.h"

namespace sdr::dmr {

constexpr int kSps = 20, kFsy = 96000;                      // samples per symbol, samples per second after the matched filter
constexpr int kBurst = 288 * kSps;                          // samples between bursts of one slot (60 ms)
constexpr float kUnitHz = 648.f;                            // deviation of a +-1 symbol (+-3 -> 1944 Hz)

class Demod {
public:
    Demod(double fs, double offsetHz);
    bool valid() const { return valid_; }                   // false: sample rate too low, or channel outside the band
    size_t chunk() const { return chunk_; }                 // input samples per call of process()
    void process(const cf* iq, std::vector<float>& hz);     // appends the demodulated frequency (Hz) at 96 kHz

    float afc = 0;                                          // Hz, set by the framer
    bool locked = false;
    double power = 0;                                       // channel power of the last chunk

private:
    bool valid_ = false;
    int64_t fs_, off_, pos_ = 0;
    size_t chunk_ = 0;
    Resampler<cf> dec_;
    Resampler<float> rrc_;
    std::vector<float> wide_, narrow_, f_, y_;
    std::vector<cf> nco_, mix_, z_, hist_;
    cf last_{1, 0};
    double phase_ = 0;
};

enum Kind { kBS, kMS, kTS1, kTS2, kRC, kKinds };

struct Burst {                                              // one received burst of 132 symbols
    double t = 0;                                           // seconds of signal (first symbol)
    int slot = 0;                                           // 1 or 2
    Kind kind = kBS;
    int voice = -1;                                         // -1 = data / control burst, 0..5 = voice burst A..F
    std::array<float, 132> sym{};                           // soft symbols, +-1 +-3
    std::array<uint8_t, 264> bits{};
    bool sync = false;                                      // carried a sync word
    int cc = -1, dt = -1, lcss = 0;                         // dt: data type of the slot type field
    bool emb = false;                                       // embedded signalling field decoded
    bool sure = false;                                      // not noise: enough bursts of this slot have made sense
    int errs = 0, nbits = 0;                                // bit errors seen in the fields decoded so far, out of this many bits
    float offset = 0, dev = 0, evm = 0;                     // Hz, Hz, rms symbol error in symbol units
    struct CachAt {
        double q;                                           // time in 30 ms slots
        Cach c;
    };
    std::array<CachAt, 2> cach{};
    int ncach = 0;

    std::array<uint8_t, 196> info() const;
};

class Framer {
public:
    explicit Framer(Demod& demod) : dem_(demod), y_(static_cast<size_t>(kBurst), 0.f) {}
    void feed(const std::vector<float>& hz, std::vector<Burst>& out);    // one chunk of the demodulator
    double time() const { return static_cast<double>(scan_) / kFsy; }    // signal time up to which everything has been looked at
    int polarity() const { return pol_; }
    std::vector<int> lost;                                  // slots whose signal has just gone; cleared by the caller

private:
    struct Track {                                          // one time slot being followed
        Kind kind;
        int64_t p;                                          // position of the last sync word
        float o, g;                                         // offset and deviation of a +-1 symbol, Hz
        int serial;
        int vc = -1;                                        // position of the last voice burst in its superframe, -1 = not in voice
        int miss = 0, good = 0, votes = 0;                  // votes of the CACH: > 0 slot 2, < 0 slot 1
        int slot = 0, cc = -1;
    };

    float at(int64_t p) const {
        const int64_t i = p - base_;
        return i >= 0 && i < static_cast<int64_t>(y_.size()) ? y_[static_cast<size_t>(i)] : 0.f;
    }
    void correlate(int64_t a, size_t n);                    // rho_[k * n + i]: sync word k starting at a + i
    void run(std::vector<Burst>& out);
    void expected(int64_t limit, std::vector<Burst>& out);
    void found(int64_t p, Kind kind, int sign, std::vector<Burst>& out);
    void burst(Track& t, int sign, int64_t p, std::vector<Burst>& out);
    void polarity(int evidence);
    bool classify(Track& t, int sign, Burst& b);
    void data(Track& t, Burst& b, uint32_t st, int errs);
    void cach(Track& t, int64_t p, float o, float g, Burst& b, bool good);

    Demod& dem_;
    std::vector<float> y_;
    int64_t base_ = -kBurst, scan_ = 0;                     // absolute index of y_[0], next sync position to look at
    std::vector<Track> tracks_;                             // at most two
    int pol_ = 1, evidence_ = 0, serial_ = 0;
    std::vector<float> rho_, scanRho_, best_, sum_, energy_;
};

}  // namespace sdr::dmr
