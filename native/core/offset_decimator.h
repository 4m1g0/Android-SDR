// For radios that have a spike at the frequency they are tuned to and do not go down to the rates of the applications (HackRF): the radio
// takes `factor` times the samples, tuned a quarter of its rate away.  This brings the band back to the centre, filters it and decimates.
#pragma once
#include "dsp.h"

namespace sdr {

class OffsetDecimator {
public:
    OffsetDecimator() = default;
    // Of 4, 8, 12...: the first one that gives at least minRate.
    OffsetDecimator(int rate, double minRate) : factor(4) {
        while (static_cast<double>(rate) * factor < minRate) factor += 4;
        hardwareRate = static_cast<double>(rate) * factor;
        offset = hardwareRate / 4;
        bandwidth = 2 * (offset + rate / 2.0);
        // Two steps are cheaper than one: first a short filter down to twice the rate, then the sharp one.
        first_ = Resampler<cf>(lowpassTaps(hardwareRate, 0.55 * rate, 1.45 * rate, 65), 1, factor / 2);
        second_ = Resampler<cf>(lowpassTaps(2.0 * rate, 0.45 * rate, 0.55 * rate, 65), 1, 2);
    }

    // above: the radio is tuned above the band, not below.  Takes n * factor samples (I, Q) and gives n.
    void process(const int8_t* x, size_t n, bool above, cf* out) {
        const size_t m = n * static_cast<size_t>(factor);
        wide_.resize(m);
        const float k = 1 / 128.0f, s = above ? -k : k;
        float* w = reinterpret_cast<float*>(wide_.data());
        for (size_t i = 0; i < 2 * m; i += 8) {              // times 1, -j, -1, j
            w[i] = k * x[i];
            w[i + 1] = k * x[i + 1];
            w[i + 2] = s * x[i + 3];
            w[i + 3] = -s * x[i + 2];
            w[i + 4] = -k * x[i + 4];
            w[i + 5] = -k * x[i + 5];
            w[i + 6] = -s * x[i + 7];
            w[i + 7] = s * x[i + 6];
        }
        first_.process(wide_.data(), m, half_);
        second_.process(half_.data(), half_.size(), narrow_);
        std::copy_n(narrow_.begin(), std::min(n, narrow_.size()), out);
    }

    int factor = 4;
    double hardwareRate = 0, offset = 0, bandwidth = 0;      // bandwidth: what the analogue filter must let through

private:
    Resampler<cf> first_, second_;
    std::vector<cf> wide_, half_, narrow_;
};

}  // namespace sdr
