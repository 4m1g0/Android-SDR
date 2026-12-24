// Signal processing of the radiosondes: mixed-radix FFT, filter bank, carrier finder, FSK burst receiver, AFSK receiver of the iMet-4.
#include <algorithm>

#include "sonde.h"

#ifdef __clang__                                    // the arrays of a stage never overlap
#define SONDE_NO_ALIAS _Pragma("clang loop vectorize(assume_safety)")
#else
#define SONDE_NO_ALIAS _Pragma("GCC ivdep")
#endif

namespace sdr::sonde {

constexpr double kBaseRate = 48000;
constexpr int kFine = 16;                           // FFT bins per bin of the finder (750 Hz)
constexpr double kFinderSeconds = 1.5, kThresholdDb = 3, kLimit = 0.46;

static inline cf mul(cf a, cf b) { return {a.real() * b.real() - a.imag() * b.imag(), a.real() * b.imag() + a.imag() * b.real()}; }
static cf unit(double angle) { return {static_cast<float>(std::cos(angle)), static_cast<float>(std::sin(angle))}; }

// ------------------------------------------------------------------ FFT (Stockham)

constexpr int kStagger = 272;                       // the four arrays must not fall on the same lines of the cache

MixedFft::MixedFft(int n) : n_(n), tw_(n) {
    int m = n;
    for (int r : {4, 5, 2, 3})
        while (m % r == 0) {
            radix_.push_back(r);
            m /= r;
        }
    for (int r = 7; m > 1; r += 2)
        while (m % r == 0) {
            radix_.push_back(r);
            m /= r;
        }
    for (int i = 0; i < n; ++i) tw_[i] = unit(-2 * kPi * i / n);
    for (int k = 0; k < 6 && n % 4 == 0; ++k)
        for (int p = 0; p < n / 4; ++p) first_[k].push_back(k & 1 ? tw_[(k / 2 + 1) * p].imag() : tw_[(k / 2 + 1) * p].real());
    buf_.resize(4 * static_cast<size_t>(n + kStagger));
}

struct Split {                                      // real and imaginary parts apart: the loops vectorise without shuffles
    float *re, *im;
    Split operator+(size_t i) const { return {re + i, im + i}; }
};

// First stage: radix 4, one butterfly per column.
static void stageFirst(Split x, Split y, const std::vector<float>* tw, int m) {
    constexpr int kBlock = 64;
    float o[8][kBlock];
    for (int p0 = 0; p0 < m; p0 += kBlock) {
        const int n = std::min(kBlock, m - p0);
        const Split a = x + p0, b = a + m, c = b + m, d = c + m;
        const float *r1 = &tw[0][p0], *i1 = &tw[1][p0], *r2 = &tw[2][p0], *i2 = &tw[3][p0], *r3 = &tw[4][p0], *i3 = &tw[5][p0];
        for (int p = 0; p < n; ++p) {
            const float ar = a.re[p] + c.re[p], ai = a.im[p] + c.im[p], br = a.re[p] - c.re[p], bi = a.im[p] - c.im[p];
            const float cr = b.re[p] + d.re[p], ci = b.im[p] + d.im[p], dr = b.re[p] - d.re[p], di = b.im[p] - d.im[p];
            const float ur = br + di, ui = bi - dr, vr = ar - cr, vi = ai - ci, wr = br - di, wi = bi + dr;
            o[0][p] = ar + cr;
            o[1][p] = ai + ci;
            o[2][p] = ur * r1[p] - ui * i1[p];
            o[3][p] = ur * i1[p] + ui * r1[p];
            o[4][p] = vr * r2[p] - vi * i2[p];
            o[5][p] = vr * i2[p] + vi * r2[p];
            o[6][p] = wr * r3[p] - wi * i3[p];
            o[7][p] = wr * i3[p] + wi * r3[p];
        }
        for (int part = 0; part < 2; ++part) {
            float* out = (part ? y.im : y.re) + 4 * p0;
            const float *o0 = o[part], *o1 = o[2 + part], *o2 = o[4 + part], *o3 = o[6 + part];
            SONDE_NO_ALIAS
            for (int p = 0; p < n; ++p) {
                out[4 * p] = o0[p];
                out[4 * p + 1] = o1[p];
                out[4 * p + 2] = o2[p];
                out[4 * p + 3] = o3[p];
            }
        }
    }
}

// The others: m butterflies with s interleaved transforms each.
static void stage4(Split x, Split y, const cf* tw, int m, int s) {
    const size_t ms = static_cast<size_t>(m) * s;
    for (int p = 0; p < m; ++p) {
        const float r1 = tw[p * s].real(), i1 = tw[p * s].imag(), r2 = tw[2 * p * s].real(), i2 = tw[2 * p * s].imag(), r3 = tw[3 * p * s].real(), i3 = tw[3 * p * s].imag();
        const Split a = x + static_cast<size_t>(p) * s, b = a + ms, c = b + ms, d = c + ms, o0 = y + static_cast<size_t>(4 * p) * s, o1 = o0 + s, o2 = o1 + s, o3 = o2 + s;
        SONDE_NO_ALIAS
        for (int q = 0; q < s; ++q) {
            const float ar = a.re[q] + c.re[q], ai = a.im[q] + c.im[q], br = a.re[q] - c.re[q], bi = a.im[q] - c.im[q];
            const float cr = b.re[q] + d.re[q], ci = b.im[q] + d.im[q], dr = b.re[q] - d.re[q], di = b.im[q] - d.im[q];
            const float ur = br + di, ui = bi - dr, vr = ar - cr, vi = ai - ci, wr = br - di, wi = bi + dr;
            o0.re[q] = ar + cr;
            o0.im[q] = ai + ci;
            o1.re[q] = ur * r1 - ui * i1;
            o1.im[q] = ur * i1 + ui * r1;
            o2.re[q] = vr * r2 - vi * i2;
            o2.im[q] = vr * i2 + vi * r2;
            o3.re[q] = wr * r3 - wi * i3;
            o3.im[q] = wr * i3 + wi * r3;
        }
    }
}

static void stage5(Split x, Split y, const cf* tw, int m, int s) {
    const float c1 = static_cast<float>(std::cos(2 * kPi / 5)), s1 = static_cast<float>(std::sin(2 * kPi / 5));
    const float c2 = static_cast<float>(std::cos(4 * kPi / 5)), s2 = static_cast<float>(std::sin(4 * kPi / 5));
    const size_t ms = static_cast<size_t>(m) * s;
    for (int p = 0; p < m; ++p) {
        const cf w1 = tw[p * s], w2 = tw[2 * p * s], w3 = tw[3 * p * s], w4 = tw[4 * p * s];
        const Split a = x + static_cast<size_t>(p) * s, b = a + ms, c = b + ms, d = c + ms, e = d + ms;
        const Split o0 = y + static_cast<size_t>(5 * p) * s, o1 = o0 + s, o2 = o1 + s, o3 = o2 + s, o4 = o3 + s;
        SONDE_NO_ALIAS
        for (int q = 0; q < s; ++q) {
            const float ar = a.re[q], ai = a.im[q];
            const float tr = b.re[q] + e.re[q], ti = b.im[q] + e.im[q], ur = c.re[q] + d.re[q], ui = c.im[q] + d.im[q];
            const float vr = b.re[q] - e.re[q], vi = b.im[q] - e.im[q], wr = c.re[q] - d.re[q], wi = c.im[q] - d.im[q];
            const float r1 = ar + c1 * tr + c2 * ur, i1 = ai + c1 * ti + c2 * ui, r2 = ar + c2 * tr + c1 * ur, i2 = ai + c2 * ti + c1 * ui;
            const float x1 = s1 * vi + s2 * wi, y1 = s1 * vr + s2 * wr, x2 = s2 * vi - s1 * wi, y2 = s2 * vr - s1 * wr;
            o0.re[q] = ar + tr + ur;
            o0.im[q] = ai + ti + ui;
            o1.re[q] = (r1 + x1) * w1.real() - (i1 - y1) * w1.imag();
            o1.im[q] = (r1 + x1) * w1.imag() + (i1 - y1) * w1.real();
            o2.re[q] = (r2 + x2) * w2.real() - (i2 - y2) * w2.imag();
            o2.im[q] = (r2 + x2) * w2.imag() + (i2 - y2) * w2.real();
            o3.re[q] = (r2 - x2) * w3.real() - (i2 + y2) * w3.imag();
            o3.im[q] = (r2 - x2) * w3.imag() + (i2 + y2) * w3.real();
            o4.re[q] = (r1 - x1) * w4.real() - (i1 + y1) * w4.imag();
            o4.im[q] = (r1 - x1) * w4.imag() + (i1 + y1) * w4.real();
        }
    }
}

static void stageAny(Split x, Split y, const cf* tw, int n, int r, int m, int s) {
    for (int p = 0; p < m; ++p)
        for (int j = 0; j < r; ++j) {
            const Split o = y + (static_cast<size_t>(r) * p + j) * s;
            std::fill(o.re, o.re + s, 0.f);
            std::fill(o.im, o.im + s, 0.f);
            for (int k = 0; k < r; ++k) {
                const cf w = tw[(static_cast<int64_t>(j) * p * s + static_cast<int64_t>(j) * k % r * (n / r)) % n];
                const Split a = x + (static_cast<size_t>(m) * k + p) * s;
                SONDE_NO_ALIAS
                for (int q = 0; q < s; ++q) {
                    o.re[q] += a.re[q] * w.real() - a.im[q] * w.imag();
                    o.im[q] += a.re[q] * w.imag() + a.im[q] * w.real();
                }
            }
        }
}

void MixedFft::forward(cf* data) {
    const size_t part = static_cast<size_t>(n_ + kStagger);
    Split x{&buf_[0], &buf_[part]}, y{&buf_[2 * part], &buf_[3 * part]};
    for (int i = 0; i < n_; ++i) {
        x.re[i] = data[i].real();
        x.im[i] = data[i].imag();
    }
    int s = 1, left = n_;
    for (int r : radix_) {
        const int m = left / r;
        if (r == 4 && s == 1) stageFirst(x, y, first_, m);
        else if (r == 4) stage4(x, y, tw_.data(), m, s);
        else if (r == 5) stage5(x, y, tw_.data(), m, s);
        else stageAny(x, y, tw_.data(), n_, r, m, s);
        std::swap(x, y);
        s *= r;
        left = m;
    }
    for (int i = 0; i < n_; ++i) data[i] = {x.re[i], x.im[i]};
}

void MixedFft::inverse(cf* x) {
    for (int i = 0; i < n_; ++i) x[i] = std::conj(x[i]);
    forward(x);
    for (int i = 0; i < n_; ++i) x[i] = std::conj(x[i]);
}

// ------------------------------------------------------------------ filter bank

static int downFor(double fs) { return std::max(1, static_cast<int>(std::lrint(fs / kBaseRate))); }

Channelizer::Channelizer(double rate)
    : fs(rate), n(downFor(rate) * kBins), down_(downFor(rate)), overlap_(n / 8), fill_(static_cast<size_t>(overlap_)), fft_(n),
      buf_(n), spec_(static_cast<size_t>(n) * kBatch) {
    hopLen = n - overlap_;
    binHz = fs / n;
}

size_t Channelizer::push(const cf* iq, size_t count) {
    size_t used = 0;
    while (used < count && !ready()) {
        const size_t k = std::min(count - used, buf_.size() - fill_);
        std::copy(iq + used, iq + used + k, buf_.begin() + static_cast<std::ptrdiff_t>(fill_));
        fill_ += k;
        used += k;
        if (fill_ < buf_.size()) break;
        cf* s = &spec_[static_cast<size_t>(hop_++) * n];
        std::copy(buf_.begin(), buf_.end(), s);
        fft_.forward(s);
        std::copy(buf_.end() - overlap_, buf_.end(), buf_.begin());
        fill_ = static_cast<size_t>(overlap_);
    }
    return used;
}

void Channelizer::next() {
    hops += kBatch;
    hop_ = 0;
}

// Response of a low-pass whose impulse response fits in the overlap.
std::vector<cf> Channelizer::filter(double halfHz, int bins) const {
    std::vector<cf> r(n);
    if (down_ > 1 || halfHz < fs / 2) {
        const std::vector<double> h = firwinKaiser(overlap_ | 1, halfHz, 5.6, fs);
        for (size_t i = 0; i < h.size(); ++i) r[i] = static_cast<float>(h[i]);
    } else {
        r[0] = 1;
    }
    MixedFft(n).forward(r.data());
    std::vector<cf> out(bins);
    for (int i = 0; i < bins; ++i) out[i] = r[i < bins / 2 ? i : n - bins + i] / static_cast<float>(n);        // 1/n: of the inverse FFT too
    return out;
}

void Channelizer::extract(int bin, const std::vector<cf>& h, std::vector<cf>& out) {
    const int m = static_cast<int>(h.size()), skip = m / 8;
    MixedFft& inv = inv_.try_emplace(h.size(), m).first->second;
    seg_.resize(m);
    out.clear();
    for (int hop = 0; hop < kBatch; ++hop) {
        const cf* s = spectrum(hop);
        for (int i = 0; i < m; ++i) seg_[i] = mul(s[((bin + (i < m / 2 ? i : i - m)) % n + n) % n], h[i]);
        inv.inverse(seg_.data());
        // the mixer runs on absolute time: a hop starts at 7/8 n times its number
        const cf w = unit(-2 * kPi / 8 * static_cast<double>(((bin * 7 * ((hops + hop) % 8)) % 8 + 8) % 8));
        for (int i = skip; i < m; ++i) out.push_back(mul(seg_[i], w));
    }
}

// ------------------------------------------------------------------ carriers

CarrierFinder::CarrierFinder(const Channelizer& ch)
    : need_(std::max(1, static_cast<int>(std::lrint(kFinderSeconds * ch.fs / ch.hopLen / Channelizer::kBatch)))), width_(ch.binHz * kFine),
      n_(ch.n), fs_(ch.fs), acc_(ch.n) {}

bool CarrierFinder::push(const Channelizer& ch) {
    for (int hop = 0; hop < Channelizer::kBatch; ++hop) {
        const cf* s = ch.spectrum(hop);
        for (int i = 0; i < ch.n; ++i) acc_[i] += std::norm(s[i]);
    }
    if (++count_ < need_) return false;
    const int n = ch.n, m = n / kFine;
    std::vector<double> p(m), floor(m), w;
    for (int i = 0; i < m; ++i) {
        for (int k = 0; k < kFine; ++k) p[i] += acc_[((i * kFine + k - kFine / 2 + n / 2) % n + n) % n];
        p[i] /= kFine * count_ * Channelizer::kBatch;
    }
    std::fill(acc_.begin(), acc_.end(), 0.0);
    count_ = 0;
    const int size = std::min(m / 2 * 2 - 1, 2 * static_cast<int>(150e3 / width_) + 1), half = size / 2, rank = size * 40 / 100;
    excess_.resize(m);
    for (int i = 0; i < m; ++i) {                   // noise: percentile 40 of the 300 kHz around
        w.clear();
        for (int k = i - half; k <= i + half; ++k) w.push_back(p[std::clamp(k, 0, m - 1)]);
        std::nth_element(w.begin(), w.begin() + rank, w.end());
        floor[i] = std::max(w[rank], 1e-20);
        excess_[i] = p[i] / floor[i] - 1;
    }
    std::nth_element(floor.begin(), floor.begin() + m / 2, floor.end());
    floorDb = 10 * std::log10(floor[m / 2] / (n_ * fs_));
    return true;
}

std::vector<Carrier> CarrierFinder::carriers() const {
    const int n = static_cast<int>(excess_.size()), mid = n / 2;
    const double on = std::pow(10, kThresholdDb / 10) - 1;
    std::vector<Carrier> all, out;
    for (int a = 0; a < n;) {
        if (excess_[a] <= on) {
            ++a;
            continue;
        }
        int e = a + 1;                              // gaps of up to three bins, between the tones, do not end it
        for (int k = e; k < std::min(n, e + 4); ++k)
            if (excess_[k] > on) e = k + 1;
        double peak = 0, total = 0, sum = 0, weight = 0;
        for (int i = a; i < e; ++i) {
            peak = std::max(peak, excess_[i]);
            total += std::max(excess_[i], 0.0);
        }
        int first = -1, last = 0;
        for (int i = a; i < e; ++i)
            if (excess_[i] > peak / 100) {          // the skirts of a strong signal do not count for width and centre
                sum += i * excess_[i];
                weight += excess_[i];
                if (first < 0) first = i;
                last = i;
            }
        a = e;
        const double c = sum / weight, width = (last - first + 1) * width_;
        // an unmodulated carrier has nearly everything in one bin
        if (std::fabs(c - mid) <= kLimit * n && width > 1.4e3 && width <= 32e3 && peak <= 0.75 * total) all.push_back({(c - mid) * width_, width, 10 * std::log10(peak)});
    }
    for (const Carrier& c : all)
        if (std::none_of(all.begin(), all.end(), [&](const Carrier& q) { return std::fabs(q.offset - c.offset) < 45e3 && q.snr > c.snr + 25; })) out.push_back(c);
    return out;
}

// ------------------------------------------------------------------ FSK

// Phase (rad) of n samples of an FSK signal of +-1 chips, with a Gaussian filter if bt > 0; the first and last chip go on outside.
static std::vector<double> fskPhase(const std::vector<double>& chips, double sps, double dev, double rate, double bt, int n) {
    const double sigma = bt > 0 ? std::sqrt(std::log(2.0)) / (2 * kPi * bt) * sps : 0, step = 2 * kPi * dev / rate;
    const int r = static_cast<int>(3 * sigma + 0.5), last = static_cast<int>(chips.size()) - 1;
    std::vector<double> g, ph(n);
    double sum = 0, acc = 0;
    for (int k = -r; k <= r; ++k) {
        g.push_back(r ? std::exp(-0.5 * k * k / (sigma * sigma)) : 1);
        sum += g.back();
    }
    for (int i = 0; i < n; ++i) {
        double f = 0;
        for (int k = -r; k <= r; ++k) f += g[k + r] / sum * chips[std::clamp(static_cast<int>(std::floor((i + k + 0.5) / sps)), 0, last)];
        acc += f;
        ph[i] = step * (acc - 0.5 * f);
    }
    return ph;
}

// Offset (-0.5..0.5) of the maximum of a parabola through three equidistant values.
static double vertex(double a, double b, double c) {
    const double d = 2 * b - a - c;
    return d > 0 ? std::clamp(0.5 * (c - a) / d, -0.5, 0.5) : 0;
}

static double levelDb(const std::vector<cf>& x, int a, int e) {
    double p = 0;
    for (int i = a; i < e; ++i) p += std::norm(x[i]);
    return 10 * std::log10(p / std::max(1, e - a) + 1e-20);
}

static void rotate(std::vector<cf>& x, double step) {               // by step radians more in every sample
    for (size_t a = 0; a < x.size(); a += 256) {
        double re = std::cos(step * static_cast<double>(a)), im = std::sin(step * static_cast<double>(a));
        const double c = std::cos(step), s = std::sin(step);
        for (size_t i = a, e = std::min(x.size(), a + 256); i < e; ++i) {
            x[i] = mul(x[i], {static_cast<float>(re), static_cast<float>(im)});
            const double t = re * c - im * s;
            im = re * s + im * c;
            re = t;
        }
    }
}

static int fftSize(int n) {
    int m = 1;
    while (m < n) m *= 2;
    return 2 * m;
}

Modem::Modem(double rate, double baud, double deviation, const std::string& header, int bits, Handler frame, int cpb, double bt, int side, double threshold)
    : rate_(rate), dev_(deviation), sps_(rate / baud), thr_(threshold), bits_(bits), cpb_(cpb), side_(side), k_(static_cast<int>(header.size())),
      step_(std::max(1, static_cast<int>(sps_ / 5))), box_(std::max(1, static_cast<int>(std::lrint(sps_)))),
      nfft_(fftSize(static_cast<int>(std::lrint(k_ * sps_)))), w_(static_cast<int>((cpb + 2 * side) * sps_)), half_(1 << (2 * side)),
      frame_(std::move(frame)), fft_(nfft_), x_(1) {
    std::vector<double> chips;
    double mean = 0, norm = 0;
    for (char c : header) {
        chips.push_back(c == '1' ? 1 : -1);
        mean += chips.back() / k_;
    }
    for (double c : chips) norm += (c - mean) * (c - mean);
    for (int i = 0; i < k_; ++i) {
        h_.push_back(static_cast<float>((chips[i] - mean) / std::sqrt(norm)));
        off_.push_back(static_cast<int>(std::lrint(i * sps_)));
    }
    for (double p : fskPhase(chips, sps_, dev_, rate_, bt, static_cast<int>(std::lrint(k_ * sps_)))) ref_.push_back(unit(-p));
    for (int one = 0; one < 2; ++one)
        for (int v = 0; v < 2 * half_; ++v) {
            if ((v >> side_ & 1) != one) continue;
            std::vector<double> p;
            for (int i = 0; i <= 2 * side_; ++i) {
                const double b = v >> i & 1 ? 1 : -1;
                if (i == side_ && cpb_ == 2) p.push_back(-b);
                p.push_back(b);
            }
            for (double a : fskPhase(p, sps_, dev_, rate_, bt, w_)) {
                tr_.push_back(static_cast<float>(std::cos(a)));
                ti_.push_back(static_cast<float>(std::sin(a)));
            }
        }
}

void Modem::shift(double hz) {
    const double w = 2 * kPi * hz / rate_;
    rotate(x_, -w);
    for (float& v : d_) v -= static_cast<float>(w);
    if (pend_) pend_->freq -= hz;
}

// Normalised correlation with the header for the positions a, a + step ... < e of x_.
void Modem::scores(int a, int e) {
    const int n = (e - a + step_ - 1) / step_;
    score_.assign(n, 0.f);
    s1_.assign(n, 0.f);
    s2_.assign(n, 0.f);
    for (int k = 0; k < k_; ++k) {
        const float h = h_[k], *c = &c_[a + off_[k]];
        for (int i = 0; i < n; ++i) {
            const float v = c[i * step_];
            score_[i] += h * v;
            s1_[i] += v;
            s2_[i] += v * v;
        }
    }
    for (int i = 0; i < n; ++i) score_[i] /= std::sqrt(std::max(s2_[i] - s1_[i] * s1_[i] / static_cast<float>(k_), 1e-9f));
}

void Modem::push(const std::vector<cf>& x, std::vector<Burst>& out) {
    const size_t old = x_.size();
    x_.insert(x_.end(), x.begin(), x.end());
    const float lim = static_cast<float>(3.5 * dev_ / rate_ * 2 * kPi);
    for (size_t i = old; i < x_.size(); ++i) {
        const cf a = x_[i], b = x_[i - 1];
        d_.push_back(std::clamp(std::atan2(a.imag() * b.real() - a.real() * b.imag(), a.real() * b.real() + a.imag() * b.imag()), -lim, lim));
    }
    const int size = static_cast<int>(x_.size());
    sum_.resize(d_.size() + 1);                     // sum_[0] = 0
    for (size_t i = 0; i < d_.size(); ++i) sum_[i + 1] = sum_[i] + d_[i];
    c_.resize(std::max<int>(0, static_cast<int>(sum_.size()) - box_));               // c_[n]: mean of the chip that starts at x_[n]
    for (size_t i = 0; i < c_.size(); ++i) c_[i] = static_cast<float>((sum_[i + box_] - sum_[i]) / box_);

    const int hdr = static_cast<int>(k_ * sps_) + box_ + 2;
    const int guard = static_cast<int>(k_ * sps_);  // look this far for a better match before accepting one
    for (;;) {
        if (!pend_) {
            const int a = static_cast<int>(scan_ - base_), e = size - hdr - guard;
            if (e <= a) break;
            scores(a, e + guard);
            const int m = (e - a + step_ - 1) / step_, g = guard / step_;            // m: positions with enough samples after them to decide
            const auto mag = [&](int i) { return std::fabs(score_[i]); };
            int hit = 0;
            while (hit < m && mag(hit) <= thr_) ++hit;
            if (hit == m) {
                scan_ += static_cast<int64_t>(m) * step_;
                break;
            }
            int j = hit;
            while (j < m) {                         // climb: a preamble resembles many headers
                int best = j;
                for (int i = j; i < std::min(j + g, static_cast<int>(score_.size())); ++i)
                    if (mag(i) > mag(best)) best = i;
                if (best == j) break;
                j = best;
            }
            if (j >= m) {
                scan_ = base_ + a + static_cast<int64_t>(hit) * step_;
                if (size <= 6 * guard + hdr) break;
                scan_ += guard;                     // endless false preamble
                continue;
            }
            pend_ = refine(a + j * step_, score_[j] > 0 ? 1 : -1);
        }
        const Pending p = *pend_;
        const double rel = p.pos - static_cast<double>(base_);
        if (rel + (k_ + (p.bits + 1) * cpb_ + side_) * sps_ * 1.003 + sps_ >= size) break;
        const double end = bits(rel + k_ * sps_, p);
        FrameResult r = frame_(soft_, p.sign);
        if (r.need > 0) {
            pend_->bits = r.need;
            continue;
        }
        pend_.reset();
        if (!r.msg) {
            scan_ = static_cast<int64_t>(p.pos + k_ * sps_ / 2);
        } else {
            out.push_back({std::move(*r.msg), p.freq, levelDb(x_, std::max(0, static_cast<int>(rel)), std::min(size, static_cast<int>(end)))});
            scan_ = static_cast<int64_t>(static_cast<double>(base_) + end - 3 * sps_);
        }
    }
    const int64_t keep = std::min(pend_ ? static_cast<int64_t>(pend_->pos) : scan_, base_ + size);
    const auto cut = static_cast<std::ptrdiff_t>(keep - base_ - static_cast<int>(4 * sps_));
    if (cut > 0) {
        x_.erase(x_.begin(), x_.begin() + cut);
        d_.erase(d_.begin(), d_.begin() + cut);
        base_ += cut;
    }
}

// Best start sample and frequency error near sample n.
Modem::Pending Modem::refine(int n, int sign) {
    const int r = 2 * step_, len = static_cast<int>(ref_.size()), lo = std::max(-r, -n), hi = std::min(r + 1, static_cast<int>(x_.size()) - len - n);
    const int rows = std::max(0, hi - lo);
    std::vector<cf> m(static_cast<size_t>(rows) * nfft_);
    float best = -1;
    int row = 0, col = 0;
    for (int i = 0; i < rows; ++i) {
        cf* s = &m[static_cast<size_t>(i) * nfft_];
        for (int k = 0; k < len; ++k) s[k] = mul(x_[n + lo + i + k], sign > 0 ? ref_[k] : std::conj(ref_[k]));
        fft_.forward(s);
        for (int k = 0; k < nfft_; ++k)
            if (std::norm(s[k]) > best) {
                best = std::norm(s[k]);
                row = i;
                col = k;
            }
    }
    const auto at = [&](int i, int k) { return std::sqrt(std::norm(m[static_cast<size_t>(i) * nfft_ + (k + nfft_) % nfft_])); };
    double f = 0, t = 0;
    if (rows) {
        f = col + vertex(at(row, col - 1), at(row, col), at(row, col + 1));
        if (row > 0 && row < rows - 1) t = vertex(at(row - 1, col), at(row, col), at(row + 1, col));
    }
    if (f >= nfft_ / 2) f -= nfft_;
    return {static_cast<double>(base_ + n + lo + row) + t, f * rate_ / nfft_, sign, bits_};
}

// Soft bits of the frame whose first chip after the header starts at x_[start].
double Modem::bits(double start, const Pending& p) {
    const int block = 32 / cpb_, count = p.bits;
    const double lead = side_ * sps_, el = std::max(1.0, sps_ / 6);
    const int a = std::max(0, static_cast<int>(start - lead - 2 * sps_));
    const int size = std::min(static_cast<int>(x_.size()) - a, static_cast<int>((count * cpb_ + 2 * side_ + 4) * sps_ * 1.003 + 2 * sps_) + 2);
    soft_.assign(count, 0.f);
    seg_.assign(x_.begin() + a, x_.begin() + a + std::max(size, w_));
    rotate(seg_, -2 * kPi * p.freq / rate_);
    xr_.resize(seg_.size());
    xi_.resize(seg_.size());
    for (size_t i = 0; i < seg_.size(); ++i) {
        xr_[i] = seg_[i].real();
        xi_[i] = p.sign < 0 ? -seg_[i].imag() : seg_[i].imag();
    }
    double t = start - a - lead, per = sps_ * cpb_, total = 0;
    const int w = w_, last = std::max(0, static_cast<int>(seg_.size()) - w);
    for (int i = 0; i < count; i += block) {
        const int nb = std::min(block, count - i);
        double s[3] = {};
        for (int o = 0; o < 3; ++o)
            for (int b = 0; b < nb; ++b) {
                const int ix = std::clamp(static_cast<int>(std::floor(t + per * b + (o == 0 ? 0 : o == 1 ? -el : el) + 0.5)), 0, last);
                const float *re = &xr_[ix], *im = &xi_[ix], *tr = tr_.data(), *ti = ti_.data();
                float top[2] = {0, 0};
                for (int one = 0; one < 2; ++one)
                    for (int v = 0; v < half_; ++v, tr += w, ti += w) {
                        float rr = 0, ii = 0;       // the template is conjugated
                        for (int k = 0; k < w; ++k) {
                            rr += re[k] * tr[k] + im[k] * ti[k];
                            ii += im[k] * tr[k] - re[k] * ti[k];
                        }
                        top[one] = std::max(top[one], rr * rr + ii * ii);
                    }
                const float m = std::sqrt(top[1]) - std::sqrt(top[0]);
                if (!o) soft_[i + b] = m;
                s[o] += std::fabs(m);
            }
        total += s[0];
        const double e = vertex(s[1], s[0], s[2]) * el * nb / block;
        per += 0.08 * e / block;                    // second-order loop: position and symbol period
        t += per * nb + 0.5 * e;
    }
    const float scale = static_cast<float>(1 / (total / count + 1e-12));
    for (float& v : soft_) v *= scale;
    return a + t + lead;
}

// ------------------------------------------------------------------ iMet-4

constexpr double kImetBaud = 1200, kMark = 1200, kSpace = 2200;
constexpr int kMaxBytes = 90;
static const std::string kImetSync = "1111111111110100000001";       // idle, then the byte 01 (start, least significant bit first, stop)

ImetModem::ImetModem(double rate) : rate_(rate), sps_(rate / kImetBaud), n_(static_cast<int>(std::lrint(sps_))), x_(1) {
    double mean = 0, norm = 0;
    for (char c : kImetSync) mean += (c == '1' ? 1.0 : -1.0) / static_cast<double>(kImetSync.size());
    for (char c : kImetSync) norm += ((c == '1' ? 1 : -1) - mean) * ((c == '1' ? 1 : -1) - mean);
    for (char c : kImetSync) h_.push_back(static_cast<float>(((c == '1' ? 1 : -1) - mean) / std::sqrt(norm)));
}

void ImetModem::shift(double hz) { rotate(x_, -2 * kPi * hz / rate_); }

void ImetModem::push(const std::vector<cf>& x, std::vector<Burst>& out) {
    x_.insert(x_.end(), x.begin(), x.end());
    const int size = static_cast<int>(x_.size()), k = static_cast<int>(h_.size()), whole = static_cast<int>((kMaxBytes * 10 + k + 2) * sps_);
    if (size < whole + rate_ / 5) return;
    d_.resize(size - 1);
    for (int i = 0; i < size - 1; ++i) {
        const cf a = x_[i + 1], b = x_[i];
        d_[i] = std::atan2(a.imag() * b.real() - a.real() * b.imag(), a.real() * b.real() + a.imag() * b.imag());
    }
    s_.assign(d_.size() - n_ + 1, 0.f);             // s_[i]: mark minus space over the bit that starts at sample i
    std::vector<cf> tone;
    std::vector<std::complex<double>> sum(d_.size() + 1);
    for (const double f : {kMark, kSpace}) {
        tone.assign(d_.size(), cf(1, 0));
        rotate(tone, -2 * kPi * f / rate_);
        for (size_t i = 0; i < d_.size(); ++i)
            sum[i + 1] = {sum[i].real() + static_cast<double>(d_[i] * tone[i].real()), sum[i].imag() + static_cast<double>(d_[i] * tone[i].imag())};
        const float sign = f == kMark ? 1.f : -1.f;
        for (size_t i = 0; i < s_.size(); ++i) {
            const double re = sum[i + n_].real() - sum[i].real(), im = sum[i + n_].imag() - sum[i].imag();
            s_[i] += sign * static_cast<float>(std::sqrt(re * re + im * im));
        }
    }
    const int end = size - whole;
    while (scan_ - base_ < end) {
        const int a = static_cast<int>(scan_ - base_), m = end + n_ - a;
        score_.resize(m);
        int i = -1;
        for (int j = 0; j < m; ++j) {
            float mean = 0, corr = 0, power = 0;
            for (int b = 0; b < k; ++b) mean += s_[a + j + std::lrint(b * sps_)];
            mean /= static_cast<float>(k);
            for (int b = 0; b < k; ++b) {
                const float v = s_[a + j + std::lrint(b * sps_)] - mean;
                corr += h_[b] * v;
                power += v * v;
            }
            score_[j] = corr / std::sqrt(power + 1e-9f);
            if (i < 0 && j < end - a && score_[j] > 0.8f) i = j;
            if (i >= 0 && j >= i + n_) break;       // the best of the next bit is enough
            if (i < 0 && j >= end - a) break;
        }
        if (i < 0) {
            scan_ = base_ + end;
            break;
        }
        i = static_cast<int>(std::max_element(score_.begin() + i, score_.begin() + std::min(m, i + n_)) - score_.begin());
        double pos = a + i + (k - 10) * sps_;
        std::optional<Telemetry> r = bytes(pos);
        if (!r) {
            scan_ += i + n_;
            continue;
        }
        const int e = std::min(static_cast<int>(pos), static_cast<int>(d_.size()));
        double mean = 0;
        for (int j = a + i; j < e; ++j) mean += d_[j];
        out.push_back({std::move(*r), mean / std::max(1, e - a - i) * rate_ / (2 * kPi), levelDb(x_, a + i, e)});
        scan_ = base_ + std::max(e, a + i + n_);
    }
    const auto cut = static_cast<std::ptrdiff_t>(std::min<int64_t>(scan_ - base_ - 1, size - 1));
    if (cut > 0) {
        x_.erase(x_.begin(), x_.begin() + cut);
        base_ += cut;
    }
}

// 8N1 bytes from the start bit at pos on; every byte corrects the timing with its start edge.
std::optional<Telemetry> ImetModem::bytes(double& pos) const {
    Bytes data;
    const double el = sps_ / 5;
    for (int c = 0; c < kMaxBytes; ++c) {
        float b[10];
        double sum[3] = {};
        for (int o = 0; o < 3; ++o)
            for (int i = 0; i < 10; ++i) {
                const long at = std::lrint(pos + (o == 0 ? 0 : o == 1 ? -el : el) + i * sps_);
                const float v = s_[std::clamp<long>(at, 0, static_cast<long>(s_.size()) - 1)];
                if (!o) b[i] = v;
                sum[o] += std::fabs(v);
            }
        if (b[0] > 0 || b[9] < 0) break;            // no start or stop bit: end of the transmission
        int v = 0;
        for (int i = 0; i < 8; ++i) v |= (b[1 + i] > 0) << i;
        data.push_back(static_cast<uint8_t>(v));
        const double e = sum[2] - sum[1];
        pos += 10 * sps_ + (e > 0 ? 1 : e < 0 ? -1 : 0) * std::min(1.0, 4 * std::fabs(e) / (sum[0] + 1e-12));
    }
    return decodeImet(data);
}

}  // namespace sdr::sonde
