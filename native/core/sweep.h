// Spectrum analyzer: port of websdr/apps/sweep/{dsp,classify}.py (web-sdr, GPL-3.0-or-later).
#pragma once
#include <map>
#include <string>
#include <vector>

#include "dsp.h"

namespace sdr {

double gammaQuantileRatio(double q, double shape);         // quantile q of a gamma distribution divided by its mean
double effectiveAverages(size_t samples, int fftSize);     // of a 50 % overlap Hann periodogram
size_t dwellSamples(double fs, int fftSize, double dwellMs, int minSegments = 2);

struct SweepPlan {
    SweepPlan(double startHz, double stopHz, double binHz, double fs, bool dcCover = false, int maxBins = 200000);
    double start, bin;
    int fftSize, nbins, usable, hop, steps;
    int firstBin(int step) const { return step * hop; }
    double centre(int step) const { return start + (firstBin(step) + usable / 2) * bin; }
};

// Averaged Hann periodogram (50 % overlap), DC removed, FFT-shifted, in dBFS.
class StepAnalyzer {
public:
    StepAnalyzer(int fftSize, int usableBins);
    const std::vector<float>& spectrum(const cf* iq, size_t n);        // n >= fftSize
    std::vector<float> process(const cf* iq, size_t n);                // the usable bins, with the DC spike interpolated
    int lo() const { return lo_; }
    int usable() const { return usable_; }
    int size() const { return fft_.size(); }

private:
    Fft fft_;
    int usable_, lo_;
    double norm_ = 0;
    std::vector<float> window_, db_;
    std::vector<double> psd_;
    std::vector<cf> seg_;
};

class NoiseFloor {
public:
    explicit NoiseFloor(double averages);
    void update(const std::vector<float>& db, const std::vector<uint8_t>* active);
    float floorDb(size_t i) const { return t_[i] + bias_; }
    bool ready() const { return !t_.empty(); }

private:
    double ratioQ_, ratioMed_;
    float bias_;
    int n_ = 0;
    std::vector<float> t_;
};

struct Suggestion {
    std::string app, mode, label;      // app: fm, tetra, dmr, ais, adsb, or empty if none can open it; label: key of a text of the interface
    double score;
};
std::vector<Suggestion> suggest(double freqHz, double bwHz, double duty = -1);         // best first; duty in %, < 0 = unknown

struct SweepSignal {
    int id = 0, hits = 0, firstSweep = 0, lastSweep = -1;
    double freq = 0, bw = 0, peak = 0, max = 0, snr = 0, firstSeen = 0, lastSeen = 0;
    bool confirmed = false;
};

class ActivityTracker {
public:
    ActivityTracker(double startHz, double binHz, double thresholdDb = 8) : start_(startHz), bin_(binHz), threshold_(thresholdDb) {}
    void setThreshold(double db) { threshold_ = db; }
    // Joins the pieces of the FM broadcast stations, whose spectrum has holes in a short measurement.
    void joinBroadcast(bool on) { broadcast_ = on; }
    void update(const std::vector<float>& db, const NoiseFloor& floor, double now);
    const std::vector<uint8_t>& active() const { return active_; }
    const std::map<int, SweepSignal>& signals() const { return sig_; }
    int sweeps() const { return sweeps_; }
    double duty(const SweepSignal& s) const { return 100.0 * s.hits / (sweeps_ - s.firstSweep + 1); }
    bool isActive(const SweepSignal& s) const { return sweeps_ - s.lastSweep < 2; }

private:
    double start_, bin_, threshold_;
    bool broadcast_ = false;
    int sweeps_ = 0, next_ = 1;
    std::vector<uint8_t> active_;
    std::map<int, SweepSignal> sig_;
};

}  // namespace sdr
