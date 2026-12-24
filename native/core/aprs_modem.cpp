// AFSK 1200 modem (Bell 202: 1200 Hz mark, 2200 Hz space): narrow FM receiver, two correlators, and for each variant the soft symbol
// |mark| - gain * |space|, a digital PLL on its zero crossings, NRZI and HDLC.  The gain compensates the pre-emphasis of the radios.
#include "aprs.h"

namespace sdr::aprs {

constexpr double kBaud = 1200, kMark = 1200, kSpace = 2200, kPllGain = 0.30, kDedupS = 1.0;
constexpr int kTonePeriod = 240;                    // samples in which both tones are periodic
constexpr int kWindow[2] = {40, 28};                // integration: 1 and 0.7 bits
constexpr struct { float gain; int window; } kVariant[Afsk::kVariants] = {{1.0f, 0}, {0.6f, 0}, {1.7f, 0}, {1.0f, 1}};
constexpr size_t kMinFrame = 18, kMaxFrame = 400;   // bytes with the check
constexpr double kAfcMaxHz = 3500, kAfcGain = 0.12, kMarginDb = 6;
constexpr size_t kNoiseBlocks = 20 * Chain::kBlocksPerSec;

// ------------------------------------------------------------------ HDLC

static unsigned crc16(const std::string& d, size_t n) {                 // CRC-16/X.25
    unsigned c = 0xFFFF;
    for (size_t i = 0; i < n; ++i) {
        c ^= static_cast<uint8_t>(d[i]);
        for (int k = 0; k < 8; ++k) c = c & 1 ? c >> 1 ^ 0x8408 : c >> 1;
    }
    return c ^ 0xFFFF;
}

void Hdlc::feed(bool one, std::vector<std::string>& out) {
    if (one) {
        if (++ones_ >= 7) {                                             // abort
            in_ = false;
            ones_ = 7;
        } else if (in_) {
            bits_.push_back(1);
        }
        return;
    }
    if (ones_ == 6) {                                                   // flag: its first seven bits are in the buffer
        const size_t n = in_ && bits_.size() >= 7 ? bits_.size() - 7 : 0;
        if (n % 8 == 0 && n >= 8 * kMinFrame && n <= 8 * kMaxFrame) {
            std::string d(n / 8, '\0');
            for (size_t i = 0; i < n; ++i) d[i / 8] = static_cast<char>(d[i / 8] | bits_[i] << i % 8);
            const size_t m = d.size() - 2;
            if (crc16(d, m) == (static_cast<uint8_t>(d[m]) | static_cast<unsigned>(static_cast<uint8_t>(d[m + 1])) << 8)) {
                d.resize(m);
                out.push_back(std::move(d));
            } else {
                ++badFcs;
            }
        }
        in_ = true;
        bits_.clear();
    } else if (ones_ < 5 && in_) {                                      // after five ones a zero is stuffing
        bits_.push_back(0);
        if (bits_.size() > 8 * (kMaxFrame + 2)) in_ = false;
    }
    ones_ = 0;
}

// ------------------------------------------------------------------ AFSK

static std::vector<double> bandpass(int n, double lo, double hi, double fs) {      // Hamming window, gain 1 in the middle
    std::vector<double> h(n);
    double sum = 0;
    for (int i = 0; i < n; ++i) {
        const double t = i - (n - 1) / 2.0, a = 2 * kPi * t / fs;
        const double s = std::fabs(t) < 1e-9 ? 2 * (hi - lo) / fs : (std::sin(a * hi) - std::sin(a * lo)) / (kPi * t);
        h[i] = s * (0.54 - 0.46 * std::cos(2 * kPi * i / (n - 1)));
        sum += h[i] * std::cos(a * (lo + hi) / 2);
    }
    for (double& v : h) v /= sum;
    return h;
}

Afsk::Afsk() : pre_(bandpass(301, 800, 2700, kAudioRate), 1, 1) {
    for (int k = 0; k < 4; ++k) {
        for (int i = 0; i < kTonePeriod; ++i) {
            const double a = 2 * kPi * (k < 2 ? kMark : kSpace) * i / kAudioRate;
            tone_[k].push_back(static_cast<float>(k & 1 ? std::sin(a) : std::cos(a)));
        }
        mix_[k].assign(kWindow[0], 0.f);
    }
}

void Afsk::Channel::run(const std::vector<float>& s, std::vector<std::string>& out) {
    const int n = static_cast<int>(s.size());
    constexpr double step = kBaud / kAudioRate;
    const auto at = [&](int64_t i) { return i < n0 ? prev : s[static_cast<size_t>(std::min<int64_t>(i - n0, n - 1))]; };
    // Takes the symbols between tLast and t and returns the bit phase at t.
    const auto advance = [&](double t) {
        const double end = phase + (t - tLast) * step;
        for (int m = static_cast<int>(std::floor(phase - 0.5)) + 1, e = static_cast<int>(std::floor(end - 0.5)); m <= e; ++m) {
            const bool v = at(std::llrint(tLast + (0.5 + m - phase) / step)) >= 0;
            hdlc.feed(v == sym, out);
            sym = v;
        }
        return end;
    };
    float a = prev;
    for (int i = 0; i < n; ++i) {
        const float b = s[i];
        if ((a >= 0) != (b >= 0)) {
            const double t = std::max(tLast, static_cast<double>(n0 - 1 + i) + static_cast<double>(a) / (static_cast<double>(a) - b));
            double p = advance(t);
            p -= kPllGain * (p - std::nearbyint(p));
            phase = p - std::floor(p);
            tLast = t;
        }
        a = b;
    }
    const double end = static_cast<double>(n0 + n - 1);
    if (end > tLast) {
        const double p = advance(end);
        phase = p - std::floor(p);
        tLast = end;
    }
    n0 += n;
    prev = a;
}

void Afsk::process(const std::vector<float>& audio, std::vector<Frame>& out) {
    const size_t n = audio.size();
    if (!n) return;
    pre_.process(audio.data(), n, x_);
    constexpr size_t hist = kWindow[0];
    for (int k = 0; k < 4; ++k) {
        std::vector<float>& m = mix_[k];
        m.resize(hist + n);
        size_t j = static_cast<size_t>(n_ % kTonePeriod);
        for (size_t i = 0; i < n; ++i) {
            m[hist + i] = x_[i] * tone_[k][j];
            if (++j == kTonePeriod) j = 0;
        }
    }
    n_ += static_cast<int64_t>(n);
    for (int w = 0; w < 2; ++w)
        for (int tone = 0; tone < 2; ++tone) {
            const float *c = mix_[2 * tone].data() + hist, *s = mix_[2 * tone + 1].data() + hist;
            const int len = kWindow[w];
            double re = 0, im = 0;                                      // moving sums; from scratch in every block, so no error builds up
            for (int i = -len; i < 0; ++i) re += c[i], im += s[i];
            std::vector<float>& mag = mag_[2 * w + tone];
            mag.resize(n);
            for (int i = 0; i < static_cast<int>(n); ++i) {
                re += static_cast<double>(c[i]) - c[i - len];
                im += static_cast<double>(s[i]) - s[i - len];
                mag[i] = static_cast<float>(std::sqrt(re * re + im * im) / len);
            }
        }
    for (std::vector<float>& m : mix_) {
        std::copy(m.end() - hist, m.end(), m.begin());
        m.resize(hist);
    }
    const double now = static_cast<double>(n_) / kAudioRate;
    while (!recent_.empty() && now - recent_.front().second >= kDedupS) recent_.pop_front();
    s_.resize(n);
    for (int v = 0; v < kVariants; ++v) {
        const std::vector<float>&mark = mag_[2 * kVariant[v].window], &space = mag_[2 * kVariant[v].window + 1];
        for (size_t i = 0; i < n; ++i) s_[i] = mark[i] - kVariant[v].gain * space[i];
        frames_.clear();
        ch_[v].run(s_, frames_);
        for (std::string& f : frames_) {
            ++decoded[v];
            bool dup = false;
            for (const auto& r : recent_) dup |= r.first == f;
            recent_.emplace_back(f, now);
            if (!dup) out.push_back({std::move(f), static_cast<char>('A' + v)});
        }
    }
}

// ------------------------------------------------------------------ FM channel

Chain::Chain(double sampleRate, double offsetHz, double bandwidthHz) : fs_(sampleRate), offset_(offsetHz), bw_(bandwidthHz) {
    const int m = std::max(1, static_cast<int>(fs_ / std::max(96000.0, 2.5 * bw_)));
    fs1_ = fs_ / m;
    dec_ = Resampler<cf>(lowpassTaps(fs_, bw_ / 2, std::max(fs1_ - bw_ / 2, bw_ * 0.6)), 1, m);
    filter_ = Resampler<cf>(lowpassTaps(fs1_, bw_ * 0.475, bw_ * 0.675, 50), 1, 1);
    int64_t up = static_cast<int64_t>(kAudioRate) * m, down = std::llround(fs_);
    for (int64_t a = up, b = down; ; ) {
        if (!b) {
            up /= a;
            down /= a;
            break;
        }
        std::swap(a, b);
        b %= a;
    }
    const double stop = std::min(0.7 * bw_, 22000.0);
    rs_ = Resampler<float>(lowpassTaps(fs1_ * static_cast<double>(up), std::min(0.4 * bw_, stop * 0.8), stop), static_cast<int>(up), static_cast<int>(down));
    rsLow_ = Resampler<float>(lowpassTaps(kAudioRate, 3400, 4600), 1, kAudioRate / 8000);
}

void Chain::mix(const cf* iq, size_t n) {
    constexpr size_t kChunk = 256;
    const double hz = offset_ + afcHz, w = -2 * kPi * hz / fs_;
    if (hz != tableHz_) {
        tableHz_ = hz;
        table_.resize(kChunk);
        for (size_t i = 0; i < kChunk; ++i) table_[i] = cf(static_cast<float>(std::cos(w * static_cast<double>(i))), static_cast<float>(std::sin(w * static_cast<double>(i))));
    }
    mixed_.resize(n);
    for (size_t a = 0; a < n; a += kChunk) {
        const double p = phase_ + w * static_cast<double>(a);
        const float c = static_cast<float>(std::cos(p)), s = static_cast<float>(std::sin(p));
        for (size_t i = a, e = std::min(n, a + kChunk); i < e; ++i) {
            const cf t = table_[i - a];
            const float re = t.real() * c - t.imag() * s, im = t.real() * s + t.imag() * c;
            mixed_[i] = cf(iq[i].real() * re - iq[i].imag() * im, iq[i].real() * im + iq[i].imag() * re);
        }
    }
    phase_ = std::fmod(phase_ + w * static_cast<double>(n), 2 * kPi);
}

void Chain::process(const cf* iq, size_t n, std::vector<Frame>& frames, std::vector<float>& audio8k) {
    mix(iq, n);
    dec_.process(mixed_.data(), n, wide_);
    filter_.process(wide_.data(), wide_.size(), chan_);
    if (chan_.empty()) return;
    double power = 0, sum = 0;
    const double full = bw_ / 2.5;                                      // Hz of an audio level of 0.9
    const float k = static_cast<float>(0.9 * fs1_ / (2 * kPi * full));
    base_.resize(chan_.size());
    for (size_t i = 0; i < chan_.size(); ++i) {
        const cf a = chan_[i], b = prev_;
        base_[i] = k * std::atan2(a.imag() * b.real() - a.real() * b.imag(), a.real() * b.real() + a.imag() * b.imag());
        power += std::norm(a);
        prev_ = a;
    }
    levelDb = 10 * std::log10(power / static_cast<double>(chan_.size()) + 1e-13);
    if (levelDb > -125) {                                               // lost samples are not a noise level
        levels_.push_back(levelDb);
        if (levels_.size() > kNoiseBlocks) levels_.pop_front();
        noiseDb = *std::min_element(levels_.begin(), levels_.end());
    }
    carrier = levelDb > noiseDb + kMarginDb;
    rs_.process(base_.data(), base_.size(), audio_);
    if (audio_.empty()) return;
    for (float v : audio_) sum += v;
    if (carrier) afcHz = std::clamp(afcHz + kAfcGain * sum / static_cast<double>(audio_.size()) / 0.9 * full, -kAfcMaxHz, kAfcMaxHz);
    afsk.process(audio_, frames);

    rsLow_.process(audio_.data(), audio_.size(), low_);
    if (carrier || open_) {                                             // one block more at the end, that fades out
        const float m = static_cast<float>(low_.size());
        for (size_t i = 0; i < low_.size(); ++i) {
            const float x = static_cast<float>(i) / m, g = !carrier ? 1 - x : !open_ ? std::min(1.f, 10 * x) : 1.f;
            audio8k.push_back(std::clamp(low_[i] * g, -1.f, 1.f));
        }
    }
    open_ = carrier;
}

}  // namespace sdr::aprs
