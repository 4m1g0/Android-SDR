// AIS modem (ITU-R M.1371): GMSK 9600 bit/s, NRZI, HDLC framing, for both channels at once.
// Decimation to ~128 kS/s, and for each channel mixing and resampling to 48 kS/s (5 samples per symbol).  Bursts are found by correlating
// the one-symbol differential signal with the end of the training sequence and the start flag: a carrier offset only turns the
// correlation, so there is no frequency search.  Each candidate gets a coherent demodulation: matched filter (first Laurent pulse), timing
// and frequency from the squared symbols, phase tracking; if the CRC fails, a one-symbol differential decision on the same samples.
#include <numeric>

#include "ais.h"

namespace sdr::ais {

constexpr int kBaud = 9600, kSps = 5, kChanRate = kBaud * kSps;
constexpr double kMidHz = 162.0e6, kChanHz[2] = {161.975e6, 162.025e6}, kHalfSpan = 40e3;
constexpr double kBt = 0.4;
const std::string kFlag = "01111110", kSync = "0101010101010101" + kFlag;       // last 16 bits of the training sequence + start flag
constexpr int kSpan = 24 + 1200, kLengths[] = {24 + 240, 24 + 500, kSpan};               // symbols: one slot, two slots, the longest message
constexpr int kEdge = 3 * kSps;                     // samples around a burst for the filters
constexpr int kGuard = 8;                           // samples around a local maximum
constexpr int kPreroll = kSps + kGuard + 4 * kSps;
constexpr int kTail = kSpan * kSps + 6 * kSps;
constexpr double kDetect = 0.48;                    // correlation threshold (0..1)
constexpr double kMinLine = 0.18;                   // strength of the line of the squared symbols: 0.4 for a clean burst
constexpr double kMinQuality = 0.45;                // part of the power that the decoded message explains
constexpr int kMinLen = 40, kMaxLen = 1064;         // message bits, without CRC
constexpr int kRows = 2 * kSps + 1, kMfLen = 2 * kEdge + 1;     // timing hypotheses (steps of 0.1 symbol), taps of the matched filter
constexpr int kFft = 512, kLines = 80;              // +-750 Hz

// ------------------------------------------------------------------ bits

// Bits after the start flag -> message ('' if wrong) and whether an end flag was found.
static std::pair<std::string, bool> deframe(const std::string& bits, size_t from) {
    const size_t end = bits.find("111111", from);
    if (end == std::string::npos || end == from) return {"", false};
    std::string raw;                                                    // in transmission order, unstuffed
    int ones = 0;
    for (size_t i = from; i + 1 < end; ++i) {
        const bool one = bits[i] == '1';
        if (!(ones == 5 && !one)) raw += bits[i];
        ones = one ? ones + 1 : 0;
    }
    const int n = static_cast<int>(raw.size()) - 16;
    if (n % 8 || n < kMinLen || n > kMaxLen) return {"", true};
    unsigned crc = 0xFFFF, rx = 0;
    for (int i = 0; i < n; ++i) crc = ((crc << 1) ^ (((crc >> 15) ^ static_cast<unsigned>(raw[i] - '0')) & 1 ? 0x1021 : 0)) & 0xFFFF;
    for (int i = n; i < n + 16; ++i) rx = rx << 1 | static_cast<unsigned>(raw[i] - '0');
    if ((crc ^ 0xFFFF) != rx) return {"", true};
    std::string msg(n, '0');
    for (int i = 0; i < n; ++i) msg[i] = raw[(i & ~7) + 7 - (i & 7)];   // each byte is sent least significant bit first
    return {msg, true};
}

// ------------------------------------------------------------------ waveforms

static std::vector<double> gauss(int sps) {
    std::vector<double> g;
    double sum = 0;
    for (int i = -2 * sps; i <= 2 * sps; ++i) {
        const double a = kPi * kBt * i / sps;
        g.push_back(std::exp(-2 * a * a / std::log(2.0)));
        sum += g.back();
    }
    for (double& v : g) v /= sum;
    return g;
}

// Phase (rad) at 5 samples per symbol of a sequence of levels +-1.
static std::vector<double> gmskPhase(const std::vector<int>& levels) {
    static const std::vector<double> g = gauss(kSps);
    const int n = static_cast<int>(levels.size()) * kSps, r = 2 * kSps;
    std::vector<double> ph(n);
    double sum = 0;
    for (int i = 0; i < n; ++i) {
        for (int k = -r; k <= r; ++k) sum += g[k + r] * levels[std::clamp(i + k, 0, n - 1) / kSps];
        ph[i] = sum * (kPi / 2 / kSps);
    }
    return ph;
}

// Main pulse of the Laurent (PAM) decomposition of GMSK at 10 samples per symbol, unit energy.
static std::vector<double> laurentPulse() {
    constexpr int sps = 2 * kSps, span = 4, len = span * sps;
    const std::vector<double> g = gauss(sps);
    std::vector<double> q{0};
    for (int i = 0; i < len; ++i) {
        double f = 0;
        for (int k = -2 * sps; k <= 2 * sps; ++k)
            if (i + k >= 3 * sps / 2 && i + k < 5 * sps / 2) f += g[k + 2 * sps];
        q.push_back(q.back() + f);
    }
    std::vector<double> s(2 * len + 1 + len, 0.0), c;
    for (int i = 0; i <= 2 * len; ++i) s[i] = std::sin(kPi / 2 * (i <= len ? q[i] / q[len] : 1 - q[i - len] / q[len]));
    double e = 0;
    for (int i = 0; i <= (span + 1) * sps; ++i) {
        double p = 1;
        for (int k = 0; k < span; ++k) p *= s[i + k * sps];
        c.push_back(p);
        e += p * p;
    }
    for (double& v : c) v /= std::sqrt(e);
    return c;
}

static std::vector<float> hann(int n) {                                 // without the zeros of the ends, unit sum
    std::vector<float> w(n);
    for (int i = 0; i < n; ++i) w[i] = static_cast<float>((1 - std::cos(2 * kPi * (i + 1) / (n + 1))) / (n + 1));
    return w;
}

// Point i of the convolution of x with the odd symmetric window w, zeros outside.
static cf smoothAt(const cf* x, int n, const std::vector<float>& w, int i) {
    const int r = static_cast<int>(w.size()) / 2, lo = std::max(0, i - r), hi = std::min(n - 1, i + r);
    float re = 0, im = 0;
    for (int k = lo; k <= hi; ++k) {
        re += x[k].real() * w[k - i + r];
        im += x[k].imag() * w[k - i + r];
    }
    return {re, im};
}

// ------------------------------------------------------------------ one channel at 48 kS/s

ChannelDecoder::ChannelDecoder() : smooth_(hann(27)), long_(hann(24 * kSps + 1)), short_(hann(7)), fft_(kFft) {
    std::vector<int> levels;
    int level = 1;
    for (char c : "0" + kSync) levels.push_back(level = c == '0' ? -level : level);
    const std::vector<double> ph = gmskPhase(levels);
    for (size_t i = kSps; i < ph.size(); ++i) {                         // symbol 0 of kSync starts at the first sample
        tr_.push_back(static_cast<float>(std::cos(ph[i] - ph[i - kSps])));
        ti_.push_back(static_cast<float>(std::sin(ph[i] - ph[i - kSps])));
    }
    norm_ = static_cast<double>(tr_.size());
    const std::vector<double> pulse = laurentPulse();
    const int len = static_cast<int>(pulse.size());
    mf_.assign(kRows * kMfLen, 0.f);
    for (int row = 0; row < kRows; ++row)
        for (int t = 0; t < kMfLen; ++t) {
            const int j = row - kSps + len / 2 - 2 * (t - kEdge);
            if (j >= 0 && j < len) mf_[row * kMfLen + t] = static_cast<float>(pulse[j]);
        }
    buf_.assign(kPreroll, cf());
    t0_ = -kPreroll;
}

void ChannelDecoder::process(const std::vector<cf>& x, std::vector<Burst>& out) {
    buf_.insert(buf_.end(), x.begin(), x.end());
    const size_t piece = kChanRate / 100;
    for (size_t a = 0; a + piece <= x.size(); a += piece) {
        double p = 0;
        for (size_t i = a; i < a + piece; ++i) p += std::norm(x[i]);
        power_.push_back(p / static_cast<double>(piece));
        if (power_.size() > 500) power_.pop_front();
    }
    const int first = kPreroll, last = static_cast<int>(buf_.size()) - kTail;      // candidates: first <= i < last
    if (last <= first) return;
    detect(first, last);
    std::sort(peaks_.begin(), peaks_.end(), [](const Peak& a, const Peak& b) { return a.rho != b.rho ? a.rho > b.rho : a.at > b.at; });

    struct Done {
        int from, to;
        double rho;                                                     // minimum correlation to look there again
    };
    std::vector<Done> done;
    std::vector<int> failed;
    const int64_t skip = skip_;
    const size_t start = out.size();
    for (const Peak& p : peaks_) {
        const int i = p.at;
        if (t0_ + i < skip || std::any_of(done.begin(), done.end(), [&](const Done& d) { return d.from < i && i < d.to && p.rho < d.rho; })) continue;
        const std::optional<Result> r = decode(i, p.freq, p.rho);
        if (!r) {
            done.push_back({i - 24 * kSps, i + 24 * kSps, p.rho - 0.1});
            if (p.rho > 0.75) failed.push_back(i);
            continue;
        }
        const int end = i + r->symbols * kSps;
        done.push_back({i - 24 * kSps, end, 2.0});
        skip_ = std::max(skip_, t0_ + end);
        std::vector<double> pw(power_.begin(), power_.end());           // 20th percentile
        double noise = 1e-15;
        if (!pw.empty()) {
            std::sort(pw.begin(), pw.end());
            const double at = 0.2 * static_cast<double>(pw.size() - 1);
            const size_t k = static_cast<size_t>(at);
            noise += pw[k] + (at - static_cast<double>(k)) * (pw[std::min(k + 1, pw.size() - 1)] - pw[k]);
        }
        Burst b;
        b.bits = r->bits;
        b.at = t0_ + i;
        b.freqHz = r->freqHz;
        b.snrDb = 10 * std::log10(std::max(r->power / noise - 1, 0.01));
        b.levelDb = 10 * std::log10(r->power + 1e-15);
        b.corr = p.rho;
        b.coherent = r->coherent;
        out.push_back(std::move(b));
    }
    for (int i : failed) badCrc += std::none_of(done.begin(), done.end(), [&](const Done& d) { return d.from < i && i < d.to && d.rho > 1; });
    std::sort(out.begin() + static_cast<std::ptrdiff_t>(start), out.end(), [](const Burst& a, const Burst& b) { return a.at < b.at; });
    buf_.erase(buf_.begin(), buf_.begin() + (last - kPreroll));
    t0_ += last - kPreroll;
}

void ChannelDecoder::detect(int first, int last) {
    const int n = static_cast<int>(tr_.size()), a = first - kGuard, count = last + kGuard - a, total = count + n - 1;
    dr_.resize(total);
    di_.resize(total);
    for (int m = 0; m < total; ++m) {
        const cf d = buf_[a + m] * std::conj(buf_[a + m - kSps]);
        dr_[m] = d.real();
        di_[m] = d.imag();
    }
    rho_.resize(count);
    peak_.resize(count);
    double e = 0;
    for (int m = 0; m < n - 1; ++m) e += static_cast<double>(dr_[m]) * dr_[m] + static_cast<double>(di_[m]) * di_[m];
    for (int k = 0; k < count; ++k) {
        const float *x = &dr_[k], *y = &di_[k], *u = tr_.data(), *v = ti_.data();
        float rr = 0, ii = 0, ri = 0, ir = 0;
        for (int j = 0; j < n; ++j) {
            rr += x[j] * u[j];
            ii += y[j] * v[j];
            ri += x[j] * v[j];
            ir += y[j] * u[j];
        }
        const cf up(rr + ii, ir - ri), dn(rr - ii, ir + ri);            // the two polarities of the NRZI signal
        const double x1 = dr_[k + n - 1], y1 = di_[k + n - 1], x0 = x[0], y0 = y[0];
        e += x1 * x1 + y1 * y1;
        peak_[k] = std::norm(up) >= std::norm(dn) ? up : dn;
        rho_[k] = static_cast<float>(std::sqrt(std::norm(peak_[k]) / (std::max(e, 0.0) * norm_ + 1e-30)));
        e -= x0 * x0 + y0 * y0;
    }
    peaks_.clear();
    for (int k = kGuard; k < count - kGuard; ++k) {
        if (rho_[k] < static_cast<float>(kDetect)) continue;
        if (*std::max_element(rho_.begin() + (k - kGuard), rho_.begin() + (k + kGuard + 1)) > rho_[k]) continue;
        peaks_.push_back({rho_[k], std::atan2(peak_[k].imag(), peak_[k].real()) / static_cast<double>(kSps), a + k});
    }
}

// nsym symbols from sample i on (and kEdge around them), the frequency offset f (rad / sample) removed.
void ChannelDecoder::cut(int i, int nsym, double f) {
    const int n = nsym * kSps + 2 * kEdge + 1;
    seg_.resize(n);
    const std::complex<double> step(std::cos(f), -std::sin(f));
    std::complex<double> w(1, 0);
    for (int k = 0; k < n; ++k, w *= step) seg_[k] = buf_[i - kEdge + k] * cf(w);
}

// Matched-filter output at the symbol instants for one timing hypothesis, without the pi/2 rotation per symbol.
void ChannelDecoder::symbols(int nsym, int row, std::vector<cf>& z) const {
    z.resize(nsym);
    const float* h = &mf_[row * kMfLen];
    for (int m = 0; m < nsym; ++m) {
        const float* x = reinterpret_cast<const float*>(&seg_[kSps * (m + 1)]);
        float re = 0, im = 0;
        for (int t = 0; t < kMfLen; ++t) {
            re += x[2 * t] * h[t];
            im += x[2 * t + 1] * h[t];
        }
        switch (m & 3) {
            case 0: z[m] = {re, im}; break;
            case 1: z[m] = {im, -re}; break;
            case 2: z[m] = {-re, -im}; break;
            default: z[m] = {-im, re};
        }
    }
}

std::optional<ChannelDecoder::Result> ChannelDecoder::decode(int i, double f0, double rho) {
    // timing and residual frequency: the strongest line of the squared symbols (GMSK ~ BPSK after the pi/2 derotation)
    constexpr int nt = 128;
    cut(i, nt, f0);
    int row = 0, line = 0;
    float best = -1;
    double power = 0;
    for (int r = 0; r < kRows; ++r) {
        symbols(nt, r, z_);
        spec_.assign(kFft, cf());
        double p = 0;
        for (int m = 0; m < nt; ++m) {
            spec_[m] = z_[m] * z_[m];
            p += std::norm(z_[m]);
        }
        fft_.forward(spec_.data());
        for (int k = -kLines; k <= kLines; ++k) {
            const float v = std::norm(spec_[(k + kFft) % kFft]);
            if (v > best) best = v, row = r, line = k, power = p;
        }
    }
    int attempt0 = 0;
    if (std::sqrt(std::max(best, 0.f)) < kMinLine * power) {
        if (rho < 0.6) return {};                                       // noise
        attempt0 = 1, row = kSps, line = 0;                             // clear start of a burst but no stable phase
    }
    const double w = 2 * kPi * line / kFft / 2;                         // rad / symbol
    std::vector<uint8_t> a;                                             // a[k]: level of symbol k + 1
    std::string bits;
    for (int n : kLengths) {
        cut(i, n, f0 + w / kSps);
        bool flag = false;
        for (int attempt = attempt0; attempt < 2; ++attempt) {
            a.resize(n - 1);
            if (attempt == 0) {                                         // coherent
                symbols(n, row, z_);
                z2_.resize(n);
                for (int m = 0; m < n; ++m) z2_[m] = z_[m] * z_[m];
                double prev = 0, turns = 0;
                float last = 0;
                for (int m = 0; m < n; ++m) {
                    const cf s = smoothAt(z2_.data(), n, smooth_, m);
                    const double ang = std::atan2(s.imag(), s.real());
                    if (m && ang - prev > kPi) turns -= 2 * kPi;
                    if (m && ang - prev < -kPi) turns += 2 * kPi;
                    prev = ang;
                    const double ph = -0.5 * (ang + turns);
                    const float re = z_[m].real() * static_cast<float>(std::cos(ph)) - z_[m].imag() * static_cast<float>(std::sin(ph));
                    if (m) a[m - 1] = re * last > 0;
                    last = re;
                }
            } else {                                                    // no phase reference: one-symbol differential
                const int len = static_cast<int>(seg_.size()), at = kEdge + (row + 1) / 2 - 3;     // (row - 5) / 2 rounded down
                cf prev = smoothAt(seg_.data(), len, short_, at + kSps);
                for (int k = 0; k < n - 1; ++k) {
                    const cf y = smoothAt(seg_.data(), len, short_, at + kSps * (k + 2));
                    a[k] = (y * std::conj(prev)).imag() > 0;
                    prev = y;
                }
            }
            bits.resize(n - 2);
            for (int k = 0; k < n - 2; ++k) bits[k] = a[k + 1] == a[k] ? '1' : '0';                // bit k + 2 of kSync
            size_t p = bits.find(kFlag, 9);
            if (p == std::string::npos || p + kFlag.size() > 27) p = 14;
            auto [payload, found] = deframe(bits, p + 8);
            flag |= found;
            if (payload.empty()) continue;
            const int used = std::min(n, 38 + static_cast<int>(payload.size()));
            const auto [q, pw] = quality(a, row, used);
            if (q < kMinQuality) continue;
            Result res;
            res.bits = std::move(payload);
            res.symbols = used;
            res.freqHz = static_cast<int>(std::lround((f0 * kSps + w) * kBaud / (2 * kPi)));
            res.power = pw;
            res.coherent = attempt == 0;
            return res;
        }
        if (flag) break;
    }
    return {};
}

// Compares the burst with the signal that the decisions stand for: part of the power it explains, and mean power.
std::pair<double, double> ChannelDecoder::quality(const std::vector<uint8_t>& a, int row, int used) const {
    std::vector<int> levels{1};
    for (int k = 0; k < used - 1; ++k) levels.push_back(a[k] ? 1 : -1);
    const std::vector<double> ph = gmskPhase(levels);
    const int n = static_cast<int>(ph.size()), at = kEdge + (row + 1) / 2 - 3, skip = 8 * kSps;
    std::vector<cf> d(n);
    double p = 0, c = 0;
    for (int k = 0; k < n; ++k) {
        d[k] = seg_[at + k] * cf(static_cast<float>(std::cos(ph[k])), static_cast<float>(-std::sin(ph[k])));
        if (k >= skip) p += std::norm(d[k]);
    }
    for (int k = skip; k < n; ++k) c += std::norm(smoothAt(d.data(), n, long_, k));
    return {std::min(1.0, c / (p + 1e-30)), p / (n - skip)};
}

// ------------------------------------------------------------------ both channels

Mixer::Mixer(double f) : table_(1024) {
    for (size_t i = 0; i < table_.size(); ++i) {
        const double a = 2 * kPi * std::remainder(f * static_cast<double>(i), 1.0);
        table_[i] = cf(static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a)));
    }
    step_ = std::remainder(f * static_cast<double>(table_.size()), 1.0);
}

void Mixer::process(const cf* x, size_t n, std::vector<cf>& out) {
    out.resize(n);
    for (size_t i = 0; i < n;) {
        const size_t m = std::min(n - i, table_.size() - pos_);
        for (size_t k = 0; k < m; ++k) out[i + k] = x[i + k] * (table_[pos_ + k] * base_);
        i += m;
        pos_ += m;
        if (pos_ < table_.size()) break;
        pos_ = 0;
        phase_ = std::remainder(phase_ + step_, 1.0);
        base_ = cf(static_cast<float>(std::cos(2 * kPi * phase_)), static_cast<float>(std::sin(2 * kPi * phase_)));
    }
}

Receiver::Receiver(double centerHz, double sampleRate) : fs_(sampleRate) {
    const double shift = kMidHz - centerHz;
    if (sampleRate < 85e3 || sampleRate > 20e6 || std::fabs(shift) + kHalfSpan > sampleRate / 2 * 0.95) return;
    const int fs = static_cast<int>(std::lround(sampleRate));
    int d1 = 0, up = 0, down = 0;                                       // fs / d1 * up / down = 48 kS/s, with the smallest up
    for (int d = std::max(1, fs / 120000), lo = std::max(1, fs / 170000); d >= lo; --d) {
        const int g = std::gcd(fs, kChanRate * d), u = kChanRate * d / g;
        if (!d1 || u < up) d1 = d, up = u, down = fs / g;
    }
    if (up > 200) return;
    const double r1 = static_cast<double>(fs) / d1;
    if ((first_ = d1 > 1)) dec_ = Resampler<cf>(lowpassTaps(fs, kHalfSpan, r1 - kHalfSpan), 1, d1);
    if ((shift_ = std::fabs(shift) > 1)) mix_ = Mixer(-shift / fs);
    for (int k = 0; k < 2; ++k) {
        ch_[k].mix = Mixer((kMidHz - kChanHz[k]) / r1);
        ch_[k].rs = Resampler<cf>(lowpassTaps(r1 * up, 7800, 15000), up, down);
    }
    block_ = static_cast<size_t>(d1) * down;
    block_ *= std::max<size_t>(1, static_cast<size_t>(std::lround(fs / 20.0 / static_cast<double>(block_))));
    outOfSpan_ = false;
}

void Receiver::process(const cf* iq, size_t n, double now, std::vector<Burst>& out) {
    if (outOfSpan_) return;
    while (n) {
        const size_t m = std::min(n, block_ - have_);
        const cf* x = iq;
        size_t len = m;
        if (shift_) mix_.process(x, len, a_), x = a_.data();
        if (first_) dec_.process(x, len, b_), x = b_.data(), len = b_.size();
        for (Channel& c : ch_) {
            c.mix.process(x, len, c_);
            c.rs.process(c_.data(), c_.size(), d_);
            c.pending.insert(c.pending.end(), d_.begin(), d_.end());
        }
        iq += m;
        n -= m;
        have_ += m;
        if (have_ < block_) break;
        have_ = 0;
        const size_t start = out.size();
        for (int k = 0; k < 2; ++k) {
            const size_t from = out.size();
            ch_[k].dec.process(ch_[k].pending, out);
            ch_[k].pending.clear();
            for (size_t i = from; i < out.size(); ++i) out[i].ch = "AB"[k];
        }
        for (size_t i = start; i < out.size(); ++i) out[i].t = now - static_cast<double>(n) / fs_;
    }
}

}  // namespace sdr::ais
