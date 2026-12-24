// Synthetic receiver: a few FM, NFM and AM stations over noise, paced like a real dongle.
#include <chrono>
#include <cstring>

#include "engine.h"

namespace sdr {
namespace {

struct Station {
    double hz;
    Mode mode;
    float amp;
    bool music;
};
const Station kStations[] = {
    {88.5e6, Mode::WFM, .20f, true},  {91.3e6, Mode::WFM, .12f, false}, {94.0e6, Mode::WFM, .25f, true},  {97.7e6, Mode::WFM, .08f, false},
    {98.9e6, Mode::WFM, .05f, true},  {99.5e6, Mode::WFM, .10f, false}, {100.1e6, Mode::WFM, .22f, true}, {101.6e6, Mode::WFM, .15f, true},
    {104.2e6, Mode::WFM, .10f, false}, {107.0e6, Mode::WFM, .18f, true}, {118.0e6, Mode::AM, .20f, false}, {118.4e6, Mode::AM, .05f, false},
    {145.5e6, Mode::NFM, .20f, false}, {145.7e6, Mode::NFM, .04f, false}, {446.00625e6, Mode::NFM, .10f, false},
};
constexpr int kCount = sizeof(kStations) / sizeof(kStations[0]);
constexpr int kTable = 4096;

float hash01(int64_t k, uint32_t seed) {
    uint32_t x = static_cast<uint32_t>(k) * 2654435761u + seed * 40503u;
    x ^= x >> 15;
    x *= 2246822519u;
    x ^= x >> 13;
    return static_cast<float>(x & 0xffff) / 65535.f;
}

// Audio of a station at time t: notes, or a buzz gated in syllables.
float program(double t, bool music, uint32_t seed) {
    if (music) {
        static const int scale[] = {0, 2, 4, 7, 9, 12, 14, 16};
        const int64_t note = static_cast<int64_t>(t / 0.35);
        const double root = 220 * std::pow(2, scale[static_cast<int>(hash01(note, seed) * 7.99f)] / 12.0), w = 2 * kPi * root * std::fmod(t, 0.35);
        const double env = 0.6 + 0.4 * std::exp(-std::fmod(t, 0.35) * 6);
        return static_cast<float>(0.22 * env * (std::sin(w) + 0.6 * std::sin(1.5 * w) + 0.4 * std::sin(2 * w)));
    }
    const int64_t syl = static_cast<int64_t>(t / 0.22);
    if (hash01(syl, seed) < 0.18f) return 0;
    const double u = std::fmod(t, 0.22), ph = 2 * kPi * (110 + 40 * hash01(syl / 5, seed + 1)) * u;
    const int formant = 4 + static_cast<int>(5 * hash01(syl, seed + 2));
    return static_cast<float>(0.25 * std::sin(kPi * u / 0.22) * (std::sin(ph) + 0.7 * std::sin(2 * ph) + 0.8 * std::sin(formant * ph) + 0.3 * std::sin(3 * ph)));
}

class DemoSource : public Source {
public:
    explicit DemoSource(bool realtime) : realtime_(realtime), sin_(kTable), noise_(1 << 16) {
        for (int i = 0; i < kTable; ++i) sin_[i] = static_cast<float>(std::sin(2 * kPi * i / kTable));
        for (cf& v : noise_) {
            const double r = 0.004 * std::sqrt(-2 * std::log((next() + 1.0) / 4294967297.0)), a = 2 * kPi * next() / 4294967296.0;
            v = cf(static_cast<float>(r * std::cos(a)), static_cast<float>(r * std::sin(a)));
        }
    }

    bool start(double centerHz, int sampleRate, std::string&) override {
        center_ = centerHz;
        rate_ = sampleRate;
        begin_ = std::chrono::steady_clock::now();
        return true;
    }
    void stop() override { stopped_ = true; }
    bool tune(double hz) override {
        center_ = hz;
        return true;
    }
    bool setRate(int r) override {
        rate_ = r;
        pos_ = 0;
        begin_ = std::chrono::steady_clock::now();
        return true;
    }
    void setGain(int) override {}
    std::string name() const override { return "Demo"; }

    bool read(cf* out, size_t n, double* centerHz) override {
        if (stopped_) return false;
        for (size_t i = 0; i < n;) {                                         // noise: random pieces of a table
            const size_t a = next() & 0x7fff, k = std::min<size_t>(n - i, 0x8000);
            std::memcpy(static_cast<void*>(out + i), &noise_[a], k * sizeof(cf));
            i += k;
        }
        const double center = *centerHz = center_;
        for (int s = 0; s < kCount; ++s)
            if (std::fabs(kStations[s].hz - center) < rate_ / 2.0 - 1000) render(s, kStations[s].hz - center, out, n);
        pos_ += static_cast<int64_t>(n);
        if (realtime_) std::this_thread::sleep_until(begin_ + std::chrono::duration<double>(static_cast<double>(pos_) / rate_));
        return !stopped_;
    }

private:
    uint32_t next() {
        rng_ ^= rng_ << 13;
        rng_ ^= rng_ >> 17;
        return rng_ ^= rng_ << 5;
    }

    void render(int s, double offset, cf* out, size_t n) {
        const Station& st = kStations[s];
        const double toPhase = 4294967296.0 / rate_;
        const uint32_t pilotStep = static_cast<uint32_t>(19000 * toPhase);
        const float dev = static_cast<float>((st.mode == Mode::WFM ? 67e3 : 3e3) * toPhase);
        const uint32_t carrier = static_cast<uint32_t>(static_cast<int64_t>(offset * toPhase));
        constexpr int kStep = 32;
        uint32_t ph = phase_[s], pilot = pilot_[s];
        float a = last_[s];
        for (size_t i = 0; i < n; i += kStep) {
            const float b = program(static_cast<double>(pos_ + static_cast<int64_t>(i) + kStep) / rate_, st.music, static_cast<uint32_t>(s + 1));
            const float d = (b - a) / kStep;
            for (size_t j = i; j < std::min(n, i + kStep); ++j) {
                a += d;
                float amp = st.amp;
                if (st.mode == Mode::AM) {
                    amp *= 1 + 0.8f * a;
                    ph += carrier;
                } else {
                    float m = a;
                    if (st.mode == Mode::WFM && st.music) {
                        m += 0.1f * sin_[pilot >> 20];
                        pilot += pilotStep;
                    }
                    ph += carrier + static_cast<uint32_t>(static_cast<int32_t>(dev * m));
                }
                out[j] += cf(amp * sin_[((ph >> 20) + kTable / 4) & (kTable - 1)], amp * sin_[ph >> 20]);
            }
            a = b;
        }
        phase_[s] = ph;
        pilot_[s] = pilot;
        last_[s] = a;
    }

    bool realtime_;
    std::vector<float> sin_;
    std::vector<cf> noise_;
    std::atomic<double> center_{0};
    std::atomic<bool> stopped_{false};
    double rate_ = 0;
    int64_t pos_ = 0;
    std::chrono::steady_clock::time_point begin_;
    uint32_t rng_ = 0x12345678, phase_[kCount] = {}, pilot_[kCount] = {};
    float last_[kCount] = {};
};

}  // namespace

std::unique_ptr<Source> makeDemoSource(bool realtime) { return std::make_unique<DemoSource>(realtime); }

}  // namespace sdr
