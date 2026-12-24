// Channel scanner for one receiver: port of websdr/apps/scanner/{dsp,logic,engine}.py (web-sdr, GPL-3.0-or-later).
#pragma once
#include <cstdio>
#include <optional>
#include <set>

#include "sweep.h"

namespace sdr {

struct Channel {
    int64_t freq = 0;
    Mode mode = Mode::NFM;
    double bw = 12500;
    bool priority = false;
    // SNR is measured over part of the width, so that the edge of a neighbour does not open the channel; SSB is beside its dial.
    double meterBw() const { return std::max(3000.0, 0.7 * bw); }
    double meterShift() const { return (mode == Mode::USB ? 0.5 : mode == Mode::LSB ? -0.5 : 0) * std::min(bw, 3000.0); }
};

struct Window {                                     // channels measured with one tuning
    double center = 0;
    std::vector<Channel> channels;
};
std::vector<Window> planWindows(std::vector<Channel> channels, double fs);

class ChannelMeter {
public:
    explicit ChannelMeter(double fs) : fs_(fs), an_(1024, 768) {}
    size_t windowSamples() const { return dwellSamples(fs_, 1024, 16); }
    void measure(const cf* iq, size_t n, double center, const std::vector<Channel>& ch, std::vector<float>& snr, std::vector<float>& level);

private:
    double fs_;
    StepAnalyzer an_;
    std::vector<std::pair<size_t, double>> ratio_;  // 25th percentile / mean of the noise, per block length
};

// Squelch of one transmission.
class Gate {
public:
    enum State { Open, Hang, End };
    Gate(double now, double closeDb, double hangS, double maxS, double dropDb) : start(now), lastOpen(now), close_(closeDb), hang_(hangS), max_(maxS), drop_(dropDb) {}
    State update(double now, double snr);
    double start, lastOpen;
    bool tooLong = false;

private:
    double close_, hang_, max_, drop_;
    std::optional<double> smooth_;
    double ref_ = -1e9;
    State state_ = Open;
};

std::optional<double> detectCtcss(const std::vector<float>& audio48k);     // needs 3 s

class WavWriter {                                   // 16-bit mono
public:
    WavWriter(const std::string& path, int rate);
    ~WavWriter() { close(); }
    bool ok() const { return f_ != nullptr; }
    void write(const std::vector<int16_t>& x);
    void silence(size_t n) { write(std::vector<int16_t>(n)); }
    void close();
    double seconds() const { return static_cast<double>(n_) / rate_; }

private:
    void header();
    FILE* f_;
    int rate_;
    uint32_t n_ = 0;
};

}  // namespace sdr
