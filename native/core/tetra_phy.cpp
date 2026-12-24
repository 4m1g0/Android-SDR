#include "tetra_phy.h"

#include <algorithm>
#include <numeric>

namespace sdr::tetra {

static const char* const kTraining[3] = {
    "11000001100111001110100111000001100111",      // synchronisation
    "1101000011101001110100",                      // normal 1 (full-slot burst)
    "0111101001000011011110",                      // normal 2 (split-slot burst)
};
static const float kThreshold[3] = {0.80f, 0.90f, 0.90f};
// Position (in dibits) of the training sequence from the start of the 510-bit burst
constexpr int kStsOffset = 107, kNtsOffsetTmo = 122, kNtsOffsetDmo = 115;

static std::vector<float> rrcTaps() {
    constexpr double beta = 0.35;
    constexpr int n = 8 * kSps;
    std::vector<double> h(n + 1);
    double sum = 0;
    for (int i = 0; i <= n; ++i) {
        const double x = static_cast<double>(i - n / 2) / kSps;
        if (i == n / 2) h[i] = 1 - beta + 4 * beta / kPi;      // |x| = 1 / (4 beta) never happens with 4 samples per symbol
        else h[i] = (std::sin(kPi * x * (1 - beta)) + 4 * beta * x * std::cos(kPi * x * (1 + beta))) / (kPi * x * (1 - (4 * beta * x) * (4 * beta * x)));
        sum += h[i] * h[i];
    }
    std::vector<float> f(n + 1);
    for (int i = 0; i <= n; ++i) f[i] = static_cast<float>(h[i] / std::sqrt(sum));
    return f;
}

bool Frontend::configure(double fs, double offsetHz) {
    const int64_t rate = std::llround(fs);
    fs_ = 0;
    if (rate < 2 * kWorkRate || rate > 100000000) return false;
    const int64_t g = std::gcd<int64_t>(rate, kWorkRate), up = kWorkRate / g, down = rate / g;
    if (up > 64) return false;
    fs_ = static_cast<double>(rate);
    offset_ = offsetHz;
    ratio_ = static_cast<double>(down) / static_cast<double>(up);
    // The RRC filter follows: only what would alias into the channel (72 kHz - 13.5) has to be gone here.
    rs_ = Resampler<cf>(lowpassTaps(fs_ * static_cast<double>(up), 14500, 57500, 75), static_cast<int>(up), static_cast<int>(down));
    rrc_ = rrcTaps();
    rrcBuf_.assign(rrc_.size() - 1, cf{});
    phase_ = 0;
    n_ = 0;
    pendingAt_ = -1;
    buildTable();
    return true;
}

void Frontend::buildTable() {
    table_.resize(kChunk);
    for (size_t i = 0; i < kChunk; ++i) {
        const double a = -2 * kPi * offset_ / fs_ * static_cast<double>(i);
        table_[i] = cf(static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a)));
    }
}

int64_t Frontend::retune(double deltaHz, int64_t sample72) {
    pendingHz_ = deltaHz;
    const double at = static_cast<double>(sample72) * ratio_ + 4 * kMaxPiece;       // later than anything that is already mixed
    pendingAt_ = (static_cast<int64_t>(at) / static_cast<int64_t>(kChunk) + 1) * static_cast<int64_t>(kChunk);
    return static_cast<int64_t>(static_cast<double>(pendingAt_) / ratio_);
}

size_t Frontend::process(const cf* iq, size_t n, std::vector<cf>& out) {
    out.clear();
    n = std::min(n, kMaxPiece);
    mixed_.resize(n);
    for (size_t i = 0; i < n;) {
        const size_t k = static_cast<size_t>(n_ % static_cast<int64_t>(kChunk)), m = std::min(n - i, kChunk - k);
        if (!k && n_ && pendingAt_ >= 0 && n_ >= pendingAt_) {
            offset_ += pendingHz_;
            pendingAt_ = -1;
            buildTable();
        }
        const float c = static_cast<float>(std::cos(2 * kPi * phase_)), s = static_cast<float>(std::sin(2 * kPi * phase_));
        const float* x = reinterpret_cast<const float*>(iq + i);
        const float* t = reinterpret_cast<const float*>(&table_[k]);
        float* y = reinterpret_cast<float*>(&mixed_[i]);
        for (size_t j = 0; j < m; ++j) {
            const float wr = t[2 * j] * c - t[2 * j + 1] * s, wi = t[2 * j] * s + t[2 * j + 1] * c;
            y[2 * j] = x[2 * j] * wr - x[2 * j + 1] * wi;
            y[2 * j + 1] = x[2 * j] * wi + x[2 * j + 1] * wr;
        }
        i += m;
        n_ += static_cast<int64_t>(m);
        if (k + m == kChunk) phase_ = std::fmod(phase_ - offset_ / fs_ * static_cast<double>(kChunk), 1.0);
    }
    rs_.process(mixed_.data(), n, dec_);
    const size_t h = rrc_.size() - 1;
    rrcBuf_.insert(rrcBuf_.end(), dec_.begin(), dec_.end());
    out.resize(dec_.size());
    for (size_t j = 0; j < out.size(); ++j) {      // the taps are symmetric
        const float* x = reinterpret_cast<const float*>(&rrcBuf_[j]);
        float re = 0, im = 0;
        for (size_t t = 0; t <= h; ++t) {
            re += rrc_[t] * x[2 * t];
            im += rrc_[t] * x[2 * t + 1];
        }
        out[j] = cf(re, im);
    }
    rrcBuf_.erase(rrcBuf_.begin(), rrcBuf_.end() - static_cast<std::ptrdiff_t>(h));
    return n;
}

BurstFinder::BurstFinder() {
    for (int k = 0; k < 3; ++k)
        for (const char* p = kTraining[k]; *p; p += 2) {
            const double mag = p[1] == '1' ? 3 * kPi / 4 : kPi / 4, a = p[0] == '1' ? -mag : mag;     // 00:+45 01:+135 11:-135 10:-45
            tpl_[k].push_back(cf(static_cast<float>(std::cos(a)), static_cast<float>(-std::sin(a))));
        }
}

void BurstFinder::reset(int64_t position) {
    buf_.clear();
    step_.clear();
    cands_.clear();
    taken_.clear();
    bufStart_ = done_ = position;
}

void BurstFinder::correlate(size_t i) {
    Candidate best{0, 0, Burst::Sts, {}};
    for (int k = 0; k < 3; ++k) {
        float re = 0, im = 0;
        const std::vector<cf>& t = tpl_[k];
        for (size_t j = 0; j < t.size(); ++j) {
            const cf a = step_[i + j * kSps];
            re += a.real() * t[j].real() - a.imag() * t[j].imag();
            im += a.real() * t[j].imag() + a.imag() * t[j].real();
        }
        const float m = std::sqrt(re * re + im * im) / static_cast<float>(t.size());
        if (m > kThreshold[k] && m > best.metric) best = {bufStart_ + static_cast<int64_t>(i), m, static_cast<Burst::Kind>(k), cf(re, im)};
    }
    if (best.metric > 0) cands_.push_back(best);
}

// Greedy choice of the best candidates, at least kSpacing apart: one is final when it is the best of its neighbourhood and nothing that is
// still to come can be in it.
void BurstFinder::resolve(int64_t known) {
    for (bool again = true; again && !cands_.empty();) {
        again = false;
        for (size_t i = 0; i < cands_.size() && cands_[i].t + kSpacing <= known; ++i) {
            const Candidate c = cands_[i];
            size_t a = i, b = i + 1;
            bool best = true;
            for (; a > 0 && c.t - cands_[a - 1].t < kSpacing; --a) best = best && cands_[a - 1].metric < c.metric;
            for (; b < cands_.size() && cands_[b].t - c.t < kSpacing; ++b) best = best && cands_[b].metric <= c.metric;
            // A long chain of growing candidates (not a TETRA signal) must not wait for ever.
            if (!best && c.t + 3 * kBurstSamples > known) continue;
            if (best) {
                auto at = std::upper_bound(taken_.begin(), taken_.end(), c.t, [](int64_t t, const Candidate& x) { return t < x.t; });
                taken_.insert(at, c);
                cands_.erase(cands_.begin() + static_cast<std::ptrdiff_t>(a), cands_.begin() + static_cast<std::ptrdiff_t>(b));
            } else {
                cands_.erase(cands_.begin() + static_cast<std::ptrdiff_t>(i));
            }
            again = true;
            break;
        }
    }
}

void BurstFinder::feed(const std::vector<cf>& samples) {
    buf_.insert(buf_.end(), samples.begin(), samples.end());
    for (size_t i = step_.size(); i + kSps < buf_.size(); ++i) {
        const cf a = buf_[i + kSps], b = buf_[i];
        const float re = a.real() * b.real() + a.imag() * b.imag(), im = a.imag() * b.real() - a.real() * b.imag();
        const float k = 1 / std::sqrt(re * re + im * im + 1e-30f);
        step_.push_back(cf(re * k, im * k));
    }
    const int64_t end = bufStart_ + static_cast<int64_t>(step_.size()) - static_cast<int64_t>((tpl_[0].size() - 1) * kSps);
    while (done_ < end) {
        correlate(static_cast<size_t>(done_ - bufStart_));
        if (++done_ % kGrid == 0) resolve(done_);
    }
    if (buf_.size() > 2 * kKeep) {
        const size_t drop = buf_.size() - kKeep;
        buf_.erase(buf_.begin(), buf_.begin() + static_cast<std::ptrdiff_t>(drop));
        step_.erase(step_.begin(), step_.begin() + static_cast<std::ptrdiff_t>(std::min(drop, step_.size())));
        bufStart_ += static_cast<int64_t>(drop);
    }
}

bool BurstFinder::next(Burst& b, bool dmo) {
    while (!taken_.empty()) {
        const Candidate c = taken_.front();
        if (!cands_.empty() && cands_.front().t < c.t) return false;                // an earlier one is still open
        const int offset = c.kind == Burst::Sts ? kStsOffset : dmo ? kNtsOffsetDmo : kNtsOffsetTmo;
        const int64_t start = c.t - offset * kSps, i0 = start - bufStart_;
        if (i0 + kBurstSamples > static_cast<int64_t>(step_.size())) return false;
        taken_.pop_front();
        if (i0 < 0) continue;                      // before the first sample
        const float mag = 1 / (std::abs(c.corr) + 1e-20f);
        const cf derot(c.corr.real() * mag, -c.corr.imag() * mag);
        b.kind = c.kind;
        b.start = start;
        b.quality = c.metric;
        b.freqErrorHz = std::atan2(c.corr.imag(), c.corr.real()) * kSymbolRate / (2 * kPi);
        b.bits.resize(2 * kBurstSymbols);
        for (int k = 0; k < kBurstSymbols; ++k) {
            const cf s = step_[static_cast<size_t>(i0) + static_cast<size_t>(k) * kSps];
            const float re = s.real() * derot.real() - s.imag() * derot.imag(), im = s.real() * derot.imag() + s.imag() * derot.real();
            b.bits[2 * static_cast<size_t>(k)] = im < 0;
            b.bits[2 * static_cast<size_t>(k) + 1] = re < 0;
        }
        return true;
    }
    return false;
}

}  // namespace sdr::tetra
