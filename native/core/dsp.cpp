#include "dsp.h"

#include <numeric>

namespace sdr {

// ------------------------------------------------------------------ filters

static double besselI0(double x) {
    double sum = 1, term = 1;
    for (int k = 1; k < 200; ++k) {
        term *= (x / (2 * k)) * (x / (2 * k));
        sum += term;
        if (term < sum * 1e-17) break;
    }
    return sum;
}

std::vector<double> firwinKaiser(int n, double cutoff, double beta, double fs) {
    std::vector<double> h(n);
    const double fc = cutoff / (fs / 2), mid = (n - 1) / 2.0, i0b = besselI0(beta);
    double sum = 0;
    for (int i = 0; i < n; ++i) {
        const double t = i - mid, a = kPi * fc * t;
        const double r = mid > 0 ? t / mid : 0;
        const double w = besselI0(beta * std::sqrt(std::max(0.0, 1 - r * r))) / i0b;
        h[i] = fc * (std::fabs(t) < 1e-12 ? 1.0 : std::sin(a) / a) * w;
        sum += h[i];
    }
    for (double& v : h) v /= sum;
    return h;
}

std::vector<double> lowpassTaps(double fs, double passHz, double stopHz, double atten, int maxTaps) {
    stopHz = std::min(stopHz, fs / 2 * 0.98);
    passHz = std::min(passHz, stopHz * 0.9);
    const double width = (stopHz - passHz) / (fs / 2);
    int n = static_cast<int>(std::ceil((atten - 7.95) / 2.285 / (kPi * width) + 1));
    const double beta = atten > 50 ? 0.1102 * (atten - 8.7)
                      : atten > 21 ? 0.5842 * std::pow(atten - 21, 0.4) + 0.07886 * (atten - 21) : 0.0;
    n = std::min(std::max(n, 15), maxTaps) | 1;
    return firwinKaiser(n, (passHz + stopHz) / 2, beta, fs);
}

template <class T>
Resampler<T>::Resampler(const std::vector<double>& taps, int up, int down) : up_(up), down_(down) {
    const int n = static_cast<int>(taps.size());
    len_ = (n + up - 1) / up;
    hist_ = static_cast<size_t>((len_ + down - 1) / down) * down;
    delay_ = (n - 1) / 2.0 / up;
    phases_.assign(static_cast<size_t>(up) * len_, 0.f);
    for (int i = 0; i < n; ++i) phases_[static_cast<size_t>(i % up) * len_ + (len_ - 1 - i / up)] = static_cast<float>(taps[i] * up);
    buf_.assign(hist_, T{});
}

static inline float dot(const float* h, const float* x, int n) {
    float s = 0;
    for (int i = 0; i < n; ++i) s += h[i] * x[i];
    return s;
}

static inline cf dot(const float* h, const cf* x, int n) {
    const float* p = reinterpret_cast<const float*>(x);
    float re = 0, im = 0;
    for (int i = 0; i < n; ++i) {
        re += h[i] * p[2 * i];
        im += h[i] * p[2 * i + 1];
    }
    return {re, im};
}

template <class T>
void Resampler<T>::process(const T* x, size_t n, std::vector<T>& out) {
    buf_.insert(buf_.end(), x, x + n);
    const size_t use = (buf_.size() - hist_) / down_ * down_, count = use / down_ * up_;
    out.resize(count);
    for (size_t j = 0; j < count; ++j) {
        const size_t pos = j * down_, k = hist_ + pos / up_, ph = pos % up_;       // newest input sample of this output
        out[j] = dot(&phases_[ph * len_], &buf_[k + 1 - len_], len_);
    }
    buf_.erase(buf_.begin(), buf_.begin() + static_cast<std::ptrdiff_t>(use));
}

template class Resampler<float>;
template class Resampler<cf>;

// ---------------------------------------------------------------------- FFT

Fft::Fft(int n) : n_(n), rev_(n), tw_(n / 2) {
    int bits = 0;
    while ((1 << bits) < n) ++bits;
    for (int i = 0; i < n; ++i) {
        int r = 0;
        for (int b = 0; b < bits; ++b) r |= ((i >> b) & 1) << (bits - 1 - b);
        rev_[i] = r;
    }
    for (int i = 0; i < n / 2; ++i) tw_[i] = cf(static_cast<float>(std::cos(2 * kPi * i / n)), static_cast<float>(-std::sin(2 * kPi * i / n)));
}

void Fft::forward(cf* x) const {
    for (int i = 0; i < n_; ++i)
        if (i < rev_[i]) std::swap(x[i], x[rev_[i]]);
    for (int half = 1; half < n_; half *= 2) {
        const int step = n_ / (2 * half);
        for (int a = 0; a < n_; a += 2 * half)
            for (int k = 0; k < half; ++k) {
                const cf w = tw_[k * step], u = x[a + k], v = x[a + k + half];
                const cf t(v.real() * w.real() - v.imag() * w.imag(), v.real() * w.imag() + v.imag() * w.real());
                x[a + k] = u + t;
                x[a + k + half] = u - t;
            }
    }
}

Spectrum::Spectrum(int nbins, float smoothing, int maxSegments)
    : fft_(nbins), smoothing_(smoothing), maxSegments_(maxSegments), window_(nbins), db_(nbins, -130.f), psd_(nbins), seg_(nbins) {
    double sum = 0;
    for (int i = 0; i < nbins; ++i) sum += window_[i] = static_cast<float>(0.5 - 0.5 * std::cos(2 * kPi * i / nbins));
    norm_ = sum * sum;
}

const std::vector<float>& Spectrum::process(const cf* iq, size_t n) {
    const int nb = fft_.size(), total = static_cast<int>(n / nb), used = std::min(total, maxSegments_);
    if (!used) return db_;
    std::fill(psd_.begin(), psd_.end(), 0.0);
    for (int s = 0; s < used; ++s) {
        const int idx = used == total || used < 2 ? s : static_cast<int>(static_cast<double>(s) * (total - 1) / (used - 1));
        const cf* x = iq + static_cast<size_t>(idx) * nb;
        for (int i = 0; i < nb; ++i) seg_[i] = x[i] * window_[i];
        fft_.forward(seg_.data());
        for (int i = 0; i < nb; ++i) psd_[i] += std::norm(seg_[i]);
    }
    for (int i = 0; i < nb; ++i) {
        const float db = static_cast<float>(10 * std::log10(psd_[(i + nb / 2) % nb] / used / norm_ + 1e-20));
        db_[i] = valid_ ? smoothing_ * db_[i] + (1 - smoothing_) * db : db;
    }
    valid_ = true;
    return db_;
}

// -------------------------------------------------------------- demodulator

constexpr double kPilotHz = 19000, kWfmDeviation = 75000, kSsbLowCut = 300;
constexpr int kSsbTaps = 255;

double defaultBandwidth(Mode m) {
    switch (m) {
        case Mode::WFM: return 200000;
        case Mode::NFM: return 12500;
        case Mode::AM: return 10000;
        default: return 2400;
    }
}

static double toDb(double p) { return 10 * std::log10(p + 1e-13); }

static double meanPower(const std::vector<cf>& x) {
    double s = 0;
    for (const cf& v : x) s += std::norm(v);
    return x.empty() ? 0 : s / static_cast<double>(x.size());
}

Demodulator::Demodulator(double sampleRate, Mode mode, double offsetHz, double bandwidthHz) : fs_(sampleRate), offset_(offsetHz), mode_(mode) {
    configure(mode, bandwidthHz);
}

void Demodulator::configure(Mode mode, double bandwidthHz, bool sharp) {
    mode_ = mode;
    bw_ = bandwidthHz > 0 ? bandwidthHz : defaultBandwidth(mode);
    const bool wide = mode == Mode::WFM, isSsb = mode == Mode::USB || mode == Mode::LSB;
    const double target = wide ? std::max(1.25 * bw_, 192000.0) : std::max(96000.0, 2.5 * bw_);
    m1_ = std::max(1, static_cast<int>(fs_ / target));
    fs1_ = fs_ / m1_;
    const double pass1 = isSsb ? bw_ * 1.1 + 200 : bw_ / 2;
    dec1_ = Resampler<cf>(lowpassTaps(fs_, pass1, std::max(fs1_ - pass1, pass1 * 1.2)), 1, m1_);
    sharp_ = sharp && !wide;
    if (sharp_) dec2_ = Resampler<cf>(lowpassTaps(fs1_, 0.5 * bw_, 0.5 * bw_ + 5000, 50), 1, 1);
    prev_ = cf(1, 0);
    dcValid_ = false;
    amPre_.clear();
    amA_ = 1 - std::exp(-1 / (fs1_ * 0.3));
    gateGain_ = 1;
    stGain_ = 0;
    stereo_ = false;
    n1_ = kp_ = 0;
    pilotAmp_ = 0;
    pilotValid_ = false;
    deL_ = deR_ = 0;
    agcGain_ = -1;

    const int64_t num = static_cast<int64_t>(kAudioRate) * m1_, den = std::llround(fs_), g = std::gcd(num, den);
    const int up = static_cast<int>(num / g), down = static_cast<int>(den / g);
    if (isSsb) {
        const double sign = mode == Mode::USB ? 1 : -1, half = std::max(50.0, (bw_ - kSsbLowCut) / 2);
        const auto lp = firwinKaiser(kSsbTaps, half, 7.0, fs1_);
        ssbTaps_.resize(kSsbTaps);
        for (int i = 0; i < kSsbTaps; ++i) {
            const double a = 2 * kPi * sign * (half + kSsbLowCut) * (i - kSsbTaps / 2) / fs1_;
            ssbTaps_[i] = cf(static_cast<float>(lp[i] * std::cos(a)), static_cast<float>(lp[i] * std::sin(a)));
        }
        ssbHist_.assign(kSsbTaps - 1, cf{});
        ssbSkip_ = kSsbTaps / 2;
        rsMono_ = Resampler<float>(lowpassTaps(fs1_ * up, bw_ > 8000 ? 0.45 * kAudioRate : 4500.0, 0.5 * kAudioRate), up, down);
    } else if (wide) {
        const auto h = lowpassTaps(fs1_ * up, 15000, 19500, 55);
        rsMono_ = Resampler<float>(h, up, down);
        rsDiff_ = Resampler<float>(h, up, down);
        mp_ = std::max(1, static_cast<int>(fs1_ / 4000));
        rsPilot_ = Resampler<cf>(lowpassTaps(fs1_, 300, fs1_ / mp_ - 300, 50), 1, mp_);
    } else {
        const double pa = 0.4 * bw_, sa = std::min(0.7 * bw_, 22000.0);
        rsMono_ = Resampler<float>(lowpassTaps(fs1_ * up, std::min(pa, sa * 0.8), sa), up, down);
    }
}

void Demodulator::mix(const cf* iq, size_t n) {
    mixed_.resize(n);
    if (offset_ == 0) {
        std::copy(iq, iq + n, mixed_.begin());
        return;
    }
    const double w = -2 * kPi * offset_ / fs_;
    constexpr size_t kChunk = 512;                 // the oscillator restarts from an exact phase this often
    const double cw = std::cos(w), sw = std::sin(w);
    for (size_t a = 0; a < n; a += kChunk) {
        double re = std::cos(phase_ + w * static_cast<double>(a)), im = std::sin(phase_ + w * static_cast<double>(a));
        for (size_t i = a, e = std::min(n, a + kChunk); i < e; ++i) {
            const float c = static_cast<float>(re), s = static_cast<float>(im), xr = iq[i].real(), xi = iq[i].imag();
            mixed_[i] = cf(xr * c - xi * s, xr * s + xi * c);
            const double t = re * cw - im * sw;
            im = re * sw + im * cw;
            re = t;
        }
    }
    phase_ = std::fmod(phase_ + w * static_cast<double>(n), 2 * kPi);
}

void Demodulator::discriminate(double fullScaleHz) {
    const float k = static_cast<float>(fs1_ / (2 * kPi * fullScaleHz));
    base_.resize(chan_.size());
    for (size_t i = 0; i < chan_.size(); ++i) {
        const cf a = chan_[i], b = prev_;
        base_[i] = k * std::atan2(a.imag() * b.real() - a.real() * b.imag(), a.real() * b.real() + a.imag() * b.imag());
        prev_ = a;
    }
}

void Demodulator::gate(std::vector<float>& a, int channels) {
    const size_t n = a.size() / channels;
    float target = 1;
    if (!squelchOn_) {
        squelchOpen_ = true;
    } else {
        if (levelDb_ > squelchDb_ - (squelchOpen_ ? 2 : 0)) {
            squelchOpen_ = true;
            hold_ = 0.15;
        } else if (hold_ > 0) {
            hold_ -= static_cast<double>(n) / kAudioRate;
        } else {
            squelchOpen_ = false;
        }
        target = squelchOpen_ ? 1.f : 0.f;
    }
    if (target == 1 && gateGain_ == 1) return;
    for (size_t i = 0; i < n; ++i) {
        const float g = gateGain_ + (target - gateGain_) * (n > 1 ? static_cast<float>(i) / static_cast<float>(n - 1) : 1.f);
        for (int c = 0; c < channels; ++c) a[i * channels + c] *= g;
    }
    if (n) gateGain_ = target;
}

void Demodulator::process(const cf* iq, size_t n, std::vector<float>& out) {
    mix(iq, n);
    dec1_.process(mixed_.data(), n, sharp_ ? wide_ : chan_);
    if (sharp_) dec2_.process(wide_.data(), wide_.size(), chan_);
    if (!chan_.empty()) levelDb_ = toDb(meanPower(chan_));
    if (mode_ == Mode::WFM) {
        wfm(out);
        return;
    }
    if (mode_ == Mode::NFM) {
        discriminate(bw_ / 2.5);
        rsMono_.process(base_.data(), base_.size(), audio_);
        for (float& v : audio_) v *= 0.9f;
    } else if (mode_ == Mode::AM) {
        am();
    } else {
        ssb();
    }
    gate(audio_, 1);
    out.resize(audio_.size() * 2);
    for (size_t i = 0; i < audio_.size(); ++i) out[2 * i] = out[2 * i + 1] = audio_[i];
}

void Demodulator::am() {
    base_.clear();
    base_.swap(amPre_);
    for (const cf& v : chan_) base_.push_back(std::abs(v));
    if (!dcValid_) {                               // wait for enough samples to seed the carrier estimate
        if (base_.size() < 4096) {
            amPre_.swap(base_);
            audio_.clear();
            return;
        }
        dc_ = std::accumulate(base_.begin(), base_.begin() + 4096, 0.0) / 4096;
        dcValid_ = true;
    }
    for (float& v : base_) {
        dc_ += amA_ * (v - dc_);
        v = static_cast<float>((v - dc_) / (dc_ + 1e-9));
    }
    rsMono_.process(base_.data(), base_.size(), audio_);
}

void Demodulator::ssb() {
    audio_.clear();
    if (chan_.empty()) return;
    ssbHist_.insert(ssbHist_.end(), chan_.begin(), chan_.end());
    base_.clear();
    double power = 0;
    for (size_t i = 0; i < chan_.size(); ++i) {
        const cf* x = &ssbHist_[i];
        float re = 0, im = 0;
        for (int t = 0; t < kSsbTaps; ++t) {
            const cf h = ssbTaps_[kSsbTaps - 1 - t];
            re += x[t].real() * h.real() - x[t].imag() * h.imag();
            im += x[t].real() * h.imag() + x[t].imag() * h.real();
        }
        if (ssbSkip_) {                            // group delay of the FIR
            --ssbSkip_;
            continue;
        }
        base_.push_back(re);
        power += re * re + im * im;
    }
    ssbHist_.erase(ssbHist_.begin(), ssbHist_.end() - (kSsbTaps - 1));
    if (base_.empty()) return;
    levelDb_ = toDb(power / static_cast<double>(base_.size()));      // power of the selected sideband only
    rsMono_.process(base_.data(), base_.size(), audio_);
    agc();
}

void Demodulator::agc() {
    const size_t n = audio_.size();
    if (!n) return;
    float peak = 0;
    for (float v : audio_) peak = std::max(peak, std::fabs(v));
    const double target = std::min(2000.0, 0.5 / (peak + 1e-9)), g0 = agcGain_ < 0 ? target : agcGain_;
    const double g1 = target < g0 ? target : g0 + (target - g0) * (1 - std::exp(-static_cast<double>(n) / kAudioRate));
    for (size_t i = 0; i < n; ++i) audio_[i] *= static_cast<float>(g0 + (g1 - g0) * (n > 1 ? static_cast<double>(i) / static_cast<double>(n - 1) : 1.0));
    agcGain_ = g1;
}

void Demodulator::wfm(std::vector<float>& out) {
    discriminate(kWfmDeviation);
    const size_t n = base_.size();
    // Pilot: mix 19 kHz down, narrow low-pass, phase estimate interpolated back to every sample.
    psi_.resize(n);
    pilotIn_.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const double cycles = static_cast<double>(n1_ + static_cast<int64_t>(i)) * kPilotHz / fs1_;
        psi_[i] = 2 * kPi * (cycles - std::floor(cycles));
        const float p = static_cast<float>(psi_[i]);
        pilotIn_[i] = cf(base_[i] * std::cos(p), -base_[i] * std::sin(p));
    }
    rsPilot_.process(pilotIn_.data(), n, pilotOut_);
    pilotT_.clear();
    pilotP_.clear();
    if (pilotValid_) {
        pilotT_.push_back(lastT_);
        pilotP_.push_back(lastP_);
    }
    if (!pilotOut_.empty()) {
        double amp = 0;
        for (const cf& v : pilotOut_) {
            amp += std::abs(v);
            double ph = std::arg(v);
            if (!pilotP_.empty()) ph += 2 * kPi * std::round((pilotP_.back() - ph) / (2 * kPi));
            pilotT_.push_back(static_cast<double>(kp_++) * mp_ - rsPilot_.delay());
            pilotP_.push_back(ph);
        }
        amp = 2 * amp / static_cast<double>(pilotOut_.size());
        pilotAmp_ = pilotAmp_ == 0 ? amp : 0.7 * pilotAmp_ + 0.3 * amp;
        lastT_ = pilotT_.back();
        lastP_ = std::remainder(pilotP_.back(), 2 * kPi);
        pilotValid_ = true;
    }
    diffIn_.resize(n);
    size_t k = 0;
    for (size_t i = 0; i < n; ++i) {
        double phi = 0;
        if (!pilotT_.empty()) {
            const double t = static_cast<double>(n1_ + static_cast<int64_t>(i));
            while (k + 1 < pilotT_.size() && pilotT_[k + 1] <= t) ++k;
            phi = pilotP_[k];
            if (t > pilotT_[k] && k + 1 < pilotT_.size()) phi += (pilotP_[k + 1] - pilotP_[k]) * (t - pilotT_[k]) / (pilotT_[k + 1] - pilotT_[k]);
        }
        diffIn_[i] = base_[i] * static_cast<float>(-2 * std::sin(2 * (psi_[i] + phi)));
    }
    n1_ += static_cast<int64_t>(n);
    rsMono_.process(base_.data(), n, audio_);
    rsDiff_.process(diffIn_.data(), n, diff_);
    stereo_ = pilotAmp_ > (stereo_ ? 0.02 : 0.04);
    const float target = stereo_ ? 1.f : 0.f, kk = 1 / 0.9f;
    const size_t m = audio_.size();
    const double a = deemphUs_ > 0 ? 1 - std::exp(-1 / (kAudioRate * deemphUs_ * 1e-6)) : 1;
    out.resize(2 * m);
    for (size_t i = 0; i < m; ++i) {
        const float g = stGain_ + (target - stGain_) * (m > 1 ? static_cast<float>(i) / static_cast<float>(m - 1) : 0.f);
        const float mid = audio_[i] * (1 + g * (kk - 1)), side = diff_[i] * g * kk;
        deL_ += a * (mid + side - deL_);
        deR_ += a * (mid - side - deR_);
        out[2 * i] = static_cast<float>(deL_) * 0.8f;
        out[2 * i + 1] = static_cast<float>(deR_) * 0.8f;
    }
    if (m) stGain_ = target;
    gate(out, 2);
}

}  // namespace sdr
