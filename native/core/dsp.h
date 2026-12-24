// DSP kernels of the receiver: ports of websdr/apps/fm/dsp.py (web-sdr, GPL-3.0-or-later).
// No Android dependencies, so the same code is built on the PC and compared with the Python original.
#pragma once
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace sdr {

using cf = std::complex<float>;
constexpr double kPi = 3.14159265358979323846;
constexpr int kAudioRate = 48000;

std::vector<double> firwinKaiser(int n, double cutoff, double beta, double fs);
std::vector<double> lowpassTaps(double fs, double passHz, double stopHz, double atten = 60.0, int maxTaps = 4001);

// Stateful polyphase resampler (up / down).  The output grid stays aligned whatever the block sizes are.
template <class T>
class Resampler {
public:
    Resampler() = default;
    Resampler(const std::vector<double>& taps, int up, int down);
    void process(const T* x, size_t n, std::vector<T>& out);
    double delay() const { return delay_; }        // group delay in input samples

private:
    int up_ = 1, down_ = 1, len_ = 0;              // len_: taps per phase
    size_t hist_ = 0;
    double delay_ = 0;
    std::vector<float> phases_;                    // up_ rows of len_ taps, time reversed
    std::vector<T> buf_;
};

class Fft {
public:
    explicit Fft(int n);                           // power of two
    void forward(cf* x) const;                     // in place
    int size() const { return n_; }

private:
    int n_;
    std::vector<int> rev_;
    std::vector<cf> tw_;
};

// Averaged Hann spectrum in dBFS, FFT-shifted (index n/2 is the centre).
class Spectrum {
public:
    explicit Spectrum(int nbins, float smoothing = 0.5f, int maxSegments = 48);
    const std::vector<float>& process(const cf* iq, size_t n);
    void reset() { valid_ = false; }

private:
    Fft fft_;
    float smoothing_;
    int maxSegments_;
    double norm_ = 0;
    bool valid_ = false;
    std::vector<float> window_, db_;
    std::vector<double> psd_;
    std::vector<cf> seg_;
};

enum class Mode { WFM = 0, NFM = 1, AM = 2, USB = 3, LSB = 4 };
double defaultBandwidth(Mode m);

// VFO inside the captured band -> interleaved stereo float audio at 48 kHz.
class Demodulator {
public:
    Demodulator(double sampleRate, Mode mode, double offsetHz = 0, double bandwidthHz = 0);
    // Rebuilds the filters and resets their state.  sharp: a narrower channel filter (not in WFM), for weak signals next to others.
    void configure(Mode mode, double bandwidthHz, bool sharp = false);
    void setOffset(double hz) { offset_ = hz; }
    void setSquelch(bool on, double db) { squelchOn_ = on; squelchDb_ = db; }
    void setDeemphasis(double us) { deemphUs_ = us; }
    void process(const cf* iq, size_t n, std::vector<float>& stereoOut);

    double levelDb() const { return levelDb_; }
    bool stereo() const { return stereo_; }
    bool squelchOpen() const { return squelchOpen_; }
    Mode mode() const { return mode_; }
    double bandwidth() const { return bw_; }
    const std::vector<float>& multiplex() const { return base_; }      // WFM: what the last block carried, 1.0 = 75 kHz
    double multiplexRate() const { return fs1_; }

private:
    void mix(const cf* iq, size_t n);
    void discriminate(double fullScaleHz);
    void wfm(std::vector<float>& out);
    void am();
    void ssb();
    void agc();
    void gate(std::vector<float>& a, int channels);

    double fs_, offset_, bw_ = 0, squelchDb_ = -60, deemphUs_ = 50;
    Mode mode_;
    bool squelchOn_ = false, squelchOpen_ = true, stereo_ = false;
    double levelDb_ = -130, hold_ = 0, phase_ = 0, fs1_ = 0;
    float gateGain_ = 1;
    int m1_ = 1;
    bool sharp_ = false;
    Resampler<cf> dec1_, dec2_, rsPilot_;
    Resampler<float> rsMono_, rsDiff_;
    std::vector<cf> mixed_, wide_, chan_, pilotIn_, pilotOut_, ssbHist_, ssbTaps_;
    std::vector<float> base_, audio_, diffIn_, diff_, amPre_;
    std::vector<double> psi_, pilotT_, pilotP_;
    cf prev_{1, 0};
    bool dcValid_ = false;
    double dc_ = 0, amA_ = 0;
    double deL_ = 0, deR_ = 0;
    float stGain_ = 0;
    int64_t n1_ = 0, kp_ = 0;
    int mp_ = 1;
    double pilotAmp_ = 0, lastT_ = 0, lastP_ = 0;
    bool pilotValid_ = false;
    size_t ssbSkip_ = 0;
    double agcGain_ = -1;
};

}  // namespace sdr
