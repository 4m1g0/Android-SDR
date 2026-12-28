// LR-FHSS receiver: finds the frames anywhere in the capture, follows their hops and decodes them, several at the same time.
//
// 1. The power of every channel, 244 Hz apart (half a channel of the signal), is measured 41 times a second.  Only the channels with more power than
//    the ones around them are looked into: a header lasts 0.23 s in one place, and LoRa or wide signals raise all the neighbours alike.  So nothing
//    has to be tuned, and listening to the whole capture costs little.
// 2. Every block of samples is transformed once; from the spectrum come the channels to look into, 4 samples per bit, through the filter matched to the
//    pulse.  Search in those: products of samples one bit apart, correlated with the 32 bits of the sync word.  The result does not depend on the
//    frequency error, and is normalised by the energy, so neither on the level.  The few places that pass are correlated again, now coherently.
// 3. A header around that sync word gives the length, the coding rate, the bandwidth and the hop sequence, and with its place in the sequence, the
//    centre of the channel: from there on everything is known.  Any one is enough.
// 4. Each fragment is taken out of the stored spectra at its exact frequency and time.  GMSK is received as BPSK turning 90 degrees per bit, with the
//    phase of each hop measured by squaring; frequency and timing are tracked from hop to hop.  The bits go as likelihoods to the decoder.
//
// Times inside are in rows: samples of the channel bank, 4 per bit.  2 goes by groups of channels that fit in the cache, shared among threads if
// there are many.
#include "lora_fhss.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <numeric>
#include <thread>

namespace sdr::lora::fhss {

using cd = std::complex<double>;

constexpr int kOs = 4;                              // rows per bit
constexpr double kRowRate = kOs * kBitRate, kSpacing = kBitRate / 2;
constexpr int kSyncAt = 42;                         // bits of a header before the sync word
constexpr double kGain = kPi / 4;                   // of the matched filter, for the signal
constexpr float kSearchMin = 0.19f, kSyncMin = 0.36f;       // squared correlations, 0..1
constexpr double kKeep = 1.0 * kRowRate;            // rows of spectra kept, to go back to the beginning of a header
constexpr int kMapRows = 48;                        // rows in each line of the power history (24.6 ms)
constexpr size_t kMapLines = static_cast<size_t>(17.0 * kRowRate / kMapRows);       // the longest frame lasts 14.6 s
constexpr size_t kMaxJobs = 32;
constexpr double kIsi = 1.6;                        // power of a clean signal over the one that squaring finds: neighbour bits leak in
constexpr int kGroup = 128, kLanes = 16;            // channels in a group; transforms done at once
constexpr double kMargin = 6000;                    // Hz shown on each side of a channel
constexpr float kHot = 1.45f;                       // power over the median of its group of channels, during most of a header, to be looked into
constexpr int kHotLines = 7, kHotGroup = 32;
constexpr size_t kOverLines = 60, kShownLines = 400;
constexpr int kSyncWord = 0x2C0F7995;

static cd turn(double cycles) {                     // exp(2 pi i cycles)
    cycles = 2 * kPi * (cycles - std::floor(cycles));
    return {std::cos(cycles), std::sin(cycles)};
}
static double db(double v) { return 10 * std::log10(std::max(v, 1e-20)); }
static double wrapped(int64_t a, int64_t n) {       // (a mod n) / n
    a %= n;
    return static_cast<double>(a < 0 ? a + n : a) / static_cast<double>(n);
}

// ------------------------------------------------------------------ Fourier transform

// Forward, of any length 2^a 3^b 5^c; of `lanes` signals at once, stored one next to the other.  Swap re and im for the inverse (times n).
class MixedFft {
public:
    static bool can(int n) {
        for (int r : {2, 3, 5})
            while (n % r == 0) n /= r;
        return n == 1;
    }
    explicit MixedFft(int n) : n_(n) {
        for (int len = n; len > 1;) {
            const int r = len % 4 == 0 ? 4 : len % 5 == 0 ? 5 : len % 3 == 0 ? 3 : 2;
            Stage s{r, len / r, {}};
            for (int p = 0; p < s.m; ++p)
                for (int k = 1; k < r; ++k) {
                    const cd w = turn(-static_cast<double>(p) * k / len);
                    s.w.push_back(cf(static_cast<float>(w.real()), static_cast<float>(w.imag())));
                }
            len = s.m;
            stages_.push_back(std::move(s));
        }
    }
    int size() const { return n_; }

    // The result is in re, im; tr, ti are as long.
    void run(float* re, float* im, float* tr, float* ti, int lanes) const {
        float *a = re, *b = im, *c = tr, *d = ti;
        size_t s = static_cast<size_t>(lanes);
        for (const Stage& g : stages_) {
            if (g.r == 4) four(g, s, a, b, c, d);
            else if (g.r == 5) five(g, s, a, b, c, d);
            else if (g.r == 3) three(g, s, a, b, c, d);
            else two(g, s, a, b, c, d);
            std::swap(a, c);
            std::swap(b, d);
            s *= static_cast<size_t>(g.r);
        }
        if (a == re) return;
        std::copy_n(a, static_cast<size_t>(n_ * lanes), re);
        std::copy_n(b, static_cast<size_t>(n_ * lanes), im);
    }

private:
    struct Stage {
        int r, m;
        std::vector<cf> w;                          // r - 1 per p
    };
    // One stage (Stockham): x[q + s (p + j m)] -> y[q + s (r p + k)]
    static void two(const Stage& g, size_t s, const float* xr, const float* xi, float* yr, float* yi) {
        const size_t M = s * static_cast<size_t>(g.m);
        for (size_t p = 0; p < static_cast<size_t>(g.m); ++p) {
            const float wr = g.w[p].real(), wi = g.w[p].imag();
            const float *__restrict ar = xr + s * p, *__restrict ai = xi + s * p;
            float *__restrict or_ = yr + 2 * s * p, *__restrict oi = yi + 2 * s * p;
            for (size_t q = 0; q < s; ++q) {
                const float dr = ar[q] - ar[q + M], di = ai[q] - ai[q + M];
                or_[q] = ar[q] + ar[q + M];
                oi[q] = ai[q] + ai[q + M];
                or_[q + s] = dr * wr - di * wi;
                oi[q + s] = dr * wi + di * wr;
            }
        }
    }
    static void three(const Stage& g, size_t s, const float* xr, const float* xi, float* yr, float* yi) {
        const size_t M = s * static_cast<size_t>(g.m);
        constexpr float h = 0.8660254037844386f;
        for (size_t p = 0; p < static_cast<size_t>(g.m); ++p) {
            const cf* w = &g.w[2 * p];
            const float ur = w[0].real(), ui = w[0].imag(), vr = w[1].real(), vi = w[1].imag();
            const float *__restrict ar = xr + s * p, *__restrict ai = xi + s * p;
            float *__restrict or_ = yr + 3 * s * p, *__restrict oi = yi + 3 * s * p;
            for (size_t q = 0; q < s; ++q) {
                const float sr = ar[q + M] + ar[q + 2 * M], si = ai[q + M] + ai[q + 2 * M];
                const float er = h * (ai[q + M] - ai[q + 2 * M]), ei = -h * (ar[q + M] - ar[q + 2 * M]);       // -i h (b - c)
                const float tr = ar[q] - 0.5f * sr, ti = ai[q] - 0.5f * si;
                const float br = tr + er, bi = ti + ei, cr = tr - er, ci = ti - ei;
                or_[q] = ar[q] + sr;
                oi[q] = ai[q] + si;
                or_[q + s] = br * ur - bi * ui;
                oi[q + s] = br * ui + bi * ur;
                or_[q + 2 * s] = cr * vr - ci * vi;
                oi[q + 2 * s] = cr * vi + ci * vr;
            }
        }
    }
    static void four(const Stage& g, size_t s, const float* xr, const float* xi, float* yr, float* yi) {
        const size_t M = s * static_cast<size_t>(g.m);
        for (size_t p = 0; p < static_cast<size_t>(g.m); ++p) {
            const cf* w = &g.w[3 * p];
            const float ur = w[0].real(), ui = w[0].imag(), vr = w[1].real(), vi = w[1].imag(), zr = w[2].real(), zi = w[2].imag();
            const float *__restrict ar = xr + s * p, *__restrict ai = xi + s * p;
            float *__restrict or_ = yr + 4 * s * p, *__restrict oi = yi + 4 * s * p;
            for (size_t q = 0; q < s; ++q) {
                const float pr = ar[q] + ar[q + 2 * M], pi = ai[q] + ai[q + 2 * M], mr = ar[q] - ar[q + 2 * M], mi = ai[q] - ai[q + 2 * M];
                const float qr = ar[q + M] + ar[q + 3 * M], qi = ai[q + M] + ai[q + 3 * M], nr = ar[q + M] - ar[q + 3 * M], ni = ai[q + M] - ai[q + 3 * M];
                const float br = mr + ni, bi = mi - nr, cr = pr - qr, ci = pi - qi, dr = mr - ni, di = mi + nr;
                or_[q] = pr + qr;
                oi[q] = pi + qi;
                or_[q + s] = br * ur - bi * ui;
                oi[q + s] = br * ui + bi * ur;
                or_[q + 2 * s] = cr * vr - ci * vi;
                oi[q + 2 * s] = cr * vi + ci * vr;
                or_[q + 3 * s] = dr * zr - di * zi;
                oi[q + 3 * s] = dr * zi + di * zr;
            }
        }
    }
    static void five(const Stage& g, size_t s, const float* xr, const float* xi, float* yr, float* yi) {
        const size_t M = s * static_cast<size_t>(g.m);
        constexpr float c1 = 0.30901699437494745f, c2 = -0.8090169943749473f, s1 = 0.9510565162951535f, s2 = 0.5877852522924732f;
        for (size_t p = 0; p < static_cast<size_t>(g.m); ++p) {
            const cf* w = &g.w[4 * p];
            const float *__restrict ar = xr + s * p, *__restrict ai = xi + s * p;
            float *__restrict or_ = yr + 5 * s * p, *__restrict oi = yi + 5 * s * p;
            const float w1r = w[0].real(), w1i = w[0].imag(), w2r = w[1].real(), w2i = w[1].imag(), w3r = w[2].real(), w3i = w[2].imag(), w4r = w[3].real(),
                        w4i = w[3].imag();
            for (size_t q = 0; q < s; ++q) {
                const float t1r = ar[q + M] + ar[q + 4 * M], t1i = ai[q + M] + ai[q + 4 * M], t2r = ar[q + 2 * M] + ar[q + 3 * M], t2i = ai[q + 2 * M] + ai[q + 3 * M];
                const float t3r = ar[q + M] - ar[q + 4 * M], t3i = ai[q + M] - ai[q + 4 * M], t4r = ar[q + 2 * M] - ar[q + 3 * M], t4i = ai[q + 2 * M] - ai[q + 3 * M];
                const float m1r = ar[q] + c1 * t1r + c2 * t2r, m1i = ai[q] + c1 * t1i + c2 * t2i, m2r = ar[q] + c2 * t1r + c1 * t2r, m2i = ai[q] + c2 * t1i + c1 * t2i;
                const float n1r = s1 * t3i + s2 * t4i, n1i = -(s1 * t3r + s2 * t4r), n2r = s2 * t3i - s1 * t4i, n2i = -(s2 * t3r - s1 * t4r);
                const float ar1 = m1r + n1r, ai1 = m1i + n1i, ar4 = m1r - n1r, ai4 = m1i - n1i, ar2 = m2r + n2r, ai2 = m2i + n2i, ar3 = m2r - n2r, ai3 = m2i - n2i;
                or_[q] = ar[q] + t1r + t2r;
                oi[q] = ai[q] + t1i + t2i;
                or_[q + s] = ar1 * w1r - ai1 * w1i;
                oi[q + s] = ar1 * w1i + ai1 * w1r;
                or_[q + 2 * s] = ar2 * w2r - ai2 * w2i;
                oi[q + 2 * s] = ar2 * w2i + ai2 * w2r;
                or_[q + 3 * s] = ar3 * w3r - ai3 * w3i;
                oi[q + 3 * s] = ar3 * w3i + ai3 * w3r;
                or_[q + 4 * s] = ar4 * w4r - ai4 * w4i;
                oi[q + 4 * s] = ar4 * w4i + ai4 * w4r;
            }
        }
    }
    int n_;
    std::vector<Stage> stages_;
};

// ------------------------------------------------------------------ threads

class Team {                                        // does f(0..parts-1), this thread too
public:
    explicit Team(int helpers) {
        for (int i = 0; i < helpers; ++i) threads_.emplace_back([this] { work(); });
    }
    ~Team() {
        {
            const std::lock_guard<std::mutex> hold(lock_);
            quit_ = true;
        }
        wake_.notify_all();
        for (std::thread& t : threads_) t.join();
    }
    void each(int parts, const std::function<void(int)>& f) {
        if (threads_.empty()) {
            for (int i = 0; i < parts; ++i) f(i);
            return;
        }
        {
            const std::lock_guard<std::mutex> hold(lock_);
            f_ = &f, parts_ = parts, next_ = 0, busy_ = static_cast<int>(threads_.size()), ++round_;
        }
        wake_.notify_all();
        take(f, parts);
        std::unique_lock<std::mutex> hold(lock_);
        done_.wait(hold, [this] { return !busy_; });
    }

private:
    void take(const std::function<void(int)>& f, int parts) {
        for (int i; (i = next_++) < parts;) f(i);
    }
    void work() {
        std::unique_lock<std::mutex> hold(lock_);
        for (int64_t seen = 0;;) {
            wake_.wait(hold, [&] { return quit_ || round_ != seen; });
            if (quit_) return;
            seen = round_;
            const std::function<void(int)>& f = *f_;
            const int parts = parts_;
            hold.unlock();
            take(f, parts);
            hold.lock();
            if (!--busy_) done_.notify_one();
        }
    }
    std::vector<std::thread> threads_;
    std::mutex lock_;
    std::condition_variable wake_, done_;
    const std::function<void(int)>* f_ = nullptr;
    int parts_ = 0, busy_ = 0;
    int64_t round_ = 0;
    bool quit_ = false;
    std::atomic<int> next_{0};
};

// ------------------------------------------------------------------ bank of channels

struct Layout {                                     // how a capture is cut into blocks
    int n = 0, m = 0, hop = 0, rows = 0, overlap = 0, skip = 0;     // samples in, rows out; new ones of each; what they have in common
    explicit Layout(double fs) {
        const int64_t rate = std::llround(fs);
        if (rate < 100000 || rate > 20000000) return;
        const int64_t g = std::gcd<int64_t>(15625, 8 * rate);
        const int64_t up = 15625 / g, down = 8 * rate / g;          // row rate / fs
        if (down > 200000) return;
        const int64_t l = down * static_cast<int64_t>(std::ceil(0.0062 * fs / static_cast<double>(down)));      // three bits
        const int64_t h = down * std::max<int64_t>(1, static_cast<int64_t>(std::ceil((0.05 * fs - static_cast<double>(l)) / static_cast<double>(down))));
        const int64_t mm = (h + l) * up / down;
        if (!MixedFft::can(static_cast<int>(h + l)) || !MixedFft::can(static_cast<int>(mm))) return;
        n = static_cast<int>(h + l), m = static_cast<int>(mm), hop = static_cast<int>(h), rows = static_cast<int>(h * up / down);
        overlap = static_cast<int>(l), skip = static_cast<int>(l * up / down);
    }
};

// Half a period of a cosine, two bits long, 1 at 0 Hz: matched to the pulse.  With a delay, so that it is causal.
static cd matched(double f, double delay) {
    const double x = f / kBitRate, d = 1 - 16 * x * x, edge = std::min(1.0, std::max(0.0, (std::abs(x) - 1.6) / 0.35));
    const double h = std::abs(d) < 1e-6 ? kPi / 4 : std::cos(2 * kPi * x) / d, c = std::cos(edge * kPi / 2);
    return h * c * c * turn(-f * delay);
}

struct Search {                                     // place where the sync word may be
    int row, ch;
    float v;
};

class Bank {
public:
    explicit Bank(double fs) : at_(fs), fs_(fs), big_(at_.n), small_(at_.m) {
        step = fs / at_.n;
        delay = at_.overlap / 2.0 / fs;
        const int top = at_.n / 2 - 1;
        kLo = -top + at_.m / 2;
        kHi = top - at_.m / 2;
        const int count = std::max(0, static_cast<int>((kHi - kLo) * step / kSpacing)) + 1;
        for (int i = 0; i < count; ++i) {
            k.push_back(kLo + static_cast<int>(std::nearbyint(i * kSpacing / step)));
            freqs.push_back(k.back() * step);
        }
        base_ = kLo - at_.m / 2 - 1;
        width_ = kHi + at_.m / 2 + 2 - base_;
        for (int i = 0; i < at_.m; ++i) {
            around_.push_back(i < (at_.m + 1) / 2 ? i : i - at_.m);
            const cd h = matched(around_.back() * step, delay) / static_cast<double>(at_.n);
            hr_.push_back(static_cast<float>(h.real()));
            hi_.push_back(static_cast<float>(h.imag()));
        }
        input_.resize(static_cast<size_t>(at_.n));
        have_ = static_cast<size_t>(at_.overlap);
        for (std::vector<float>* v : {&fr_, &fi_, &tr_, &ti_}) v->resize(static_cast<size_t>(at_.n));
    }

    // Takes samples until a block is complete: then blocks.back() is new.
    size_t feed(const cf* iq, size_t n, bool& full) {
        n = std::min(n, input_.size() - have_);
        std::copy_n(iq, n, input_.begin() + static_cast<std::ptrdiff_t>(have_));
        have_ += n;
        full = have_ == input_.size();
        if (!full) return n;
        for (size_t i = 0; i < input_.size(); ++i) fr_[i] = input_[i].real(), fi_[i] = input_[i].imag();
        big_.run(fr_.data(), fi_.data(), tr_.data(), ti_.data(), 1);
        Block b;
        if (static_cast<double>(blocks.size()) * at_.rows > kKeep) {
            b = std::move(blocks.front());
            blocks.pop_front();
        }
        b.number = next++;
        b.re.resize(static_cast<size_t>(width_)), b.im.resize(static_cast<size_t>(width_));
        for (int i = 0; i < width_; ++i) {
            const size_t j = static_cast<size_t>(((base_ + i) % at_.n + at_.n) % at_.n);
            b.re[static_cast<size_t>(i)] = fr_[j], b.im[static_cast<size_t>(i)] = fi_[j];
        }
        blocks.push_back(std::move(b));
        std::copy(input_.begin() + at_.hop, input_.end(), input_.begin());
        have_ = static_cast<size_t>(at_.overlap);
        return n;
    }

    // n rows from first of some channels, at most kLanes: rows of kGroup values, of which the first ones are written.  Zeros where there is no signal yet.
    void channels(const int* cols, int count, int64_t first, int n, float* re, float* im) const {
        const int m = at_.m;
        thread_local std::vector<float> work;
        for (int r = 0; r < n; ++r) std::fill_n(re + r * kGroup, count, 0.f), std::fill_n(im + r * kGroup, count, 0.f);
        for (const Block& b : blocks) {
            const int64_t a0 = std::max(first, b.number * at_.rows), a1 = std::min(first + n, (b.number + 1) * at_.rows);
            if (a1 <= a0) continue;
            work.assign(static_cast<size_t>(4 * m * kLanes), 0.f);
            float *xr = work.data(), *xi = xr + m * kLanes, *tr = xi + m * kLanes, *ti = tr + m * kLanes;
            for (int c = 0; c < count; ++c) {
                const int at = k[static_cast<size_t>(cols[c])] - base_, half = (m + 1) / 2;
                const auto part = [&](int from, int to, int shift) {
                    const float *r = b.re.data() + at + shift, *i = b.im.data() + at + shift;
                    for (int j = from; j < to; ++j) {
                        xr[j * kLanes + c] = r[j] * hr_[static_cast<size_t>(j)] - i[j] * hi_[static_cast<size_t>(j)];
                        xi[j * kLanes + c] = r[j] * hi_[static_cast<size_t>(j)] + i[j] * hr_[static_cast<size_t>(j)];
                    }
                };
                part(0, half, 0);
                part(half, m, -m);
            }
            small_.run(xi, xr, ti, tr, kLanes);     // inverse
            float wr[kLanes] = {}, wi[kLanes] = {};
            for (int c = 0; c < count; ++c) {
                const cd w = blockTurn(k[static_cast<size_t>(cols[c])], b.number);
                wr[c] = static_cast<float>(w.real()), wi[c] = static_cast<float>(w.imag());
            }
            for (int64_t a = a0; a < a1; ++a) {
                const int64_t from = (a - b.number * at_.rows + at_.skip) * kLanes;
                const float *ar = xr + from, *ai = xi + from;
                float *__restrict o = re + (a - first) * kGroup, *__restrict p = im + (a - first) * kGroup;
                for (int c = 0; c < count; ++c) o[c] = ar[c] * wr[c] - ai[c] * wi[c], p[c] = ar[c] * wi[c] + ai[c] * wr[c];
            }
        }
    }

    int64_t rows() const { return next * at_.rows; }
    int hop() const { return at_.hop; }
    int overlap() const { return at_.overlap; }
    bool covers(double f) const { return kLo * step - kSpacing <= f && f <= kHi * step + kSpacing; }

    // n rows from row (it may be a fraction) at exactly f.  False if they are no longer or not yet there.
    bool take(double f, double row, int n, std::vector<cd>& out) const {
        const int64_t first = static_cast<int64_t>(std::floor(row));
        const double frac = row - std::floor(row);
        if (blocks.empty() || first < blocks.front().number * at_.rows || first + n > rows() || !covers(f)) return false;
        const int kk = std::min(std::max(static_cast<int>(std::nearbyint(f / step)), kLo), kHi), m = at_.m;
        const double rest = f - kk * step;
        std::vector<cf> h(static_cast<size_t>(m));
        for (int i = 0; i < m; ++i) {
            const double g = around_[static_cast<size_t>(i)] * step;
            h[static_cast<size_t>(i)] = cf(matched(g - rest, delay) * turn(g * frac / kRowRate) / static_cast<double>(at_.n));
        }
        out.resize(static_cast<size_t>(n));
        std::vector<float> work(static_cast<size_t>(4 * m));
        float *xr = work.data(), *xi = xr + m, *tr = xi + m, *ti = tr + m;
        for (const Block& b : blocks) {
            const int64_t a0 = std::max(first, b.number * at_.rows), a1 = std::min(first + n, (b.number + 1) * at_.rows);
            if (a1 <= a0) continue;
            for (int i = 0; i < m; ++i) {
                const size_t j = static_cast<size_t>(kk + around_[static_cast<size_t>(i)] - base_);
                const cf v = cf(b.re[j], b.im[j]) * h[static_cast<size_t>(i)];
                xr[i] = v.real(), xi[i] = v.imag();
            }
            small_.run(xi, xr, ti, tr, 1);
            const cd w = blockTurn(kk, b.number);
            for (int64_t a = a0; a < a1; ++a) {
                const size_t j = static_cast<size_t>(a - b.number * at_.rows + at_.skip);
                const double t = (static_cast<double>(a) + frac) / kRowRate;
                // the bank is turned back by whole steps at whole rows; the fraction of a row belongs to the carrier too
                out[static_cast<size_t>(a - first)] = cd(xr[j], xi[j]) * w * turn(-rest * t + rest * delay);
            }
        }
        return true;
    }

    struct Block {
        int64_t number = 0;
        std::vector<float> re, im;
    };
    std::deque<Block> blocks;                       // spectra
    std::vector<int> k;                             // of each channel
    std::vector<double> freqs;                      // Hz from the centre of the capture
    double step = 0, delay = 0;                     // Hz; seconds
    int64_t next = 0;
    int kLo = 0, kHi = 0;

private:
    cd blockTurn(int kk, int64_t number) const { return turn(-wrapped(kk * (number * at_.hop - at_.overlap), at_.n)); }
    Layout at_;
    double fs_;
    MixedFft big_, small_;
    int base_ = 0, width_ = 0;
    std::vector<int> around_;
    std::vector<float> hr_, hi_, fr_, fi_, tr_, ti_;
    std::vector<cf> input_;
    size_t have_ = 0;
};

// ------------------------------------------------------------------ power

// Power of every channel of the bank in each line of kMapRows rows, as the matched filter would give it, without computing the filters.
class Meter {
public:
    Meter(const Bank& bank, double fs)
        : channels_(static_cast<int>(bank.k.size())), overlap_(bank.overlap()), every_(kMapRows * fs / kRowRate), width_(static_cast<int>(1.5 * every_)), fft_(size(width_)) {
        const int n = fft_.size(), taps = static_cast<int>(std::ceil(2 * kBitRate / kSub));
        const double df = fs / n;                   // first in steps of half the spacing, then the shape of the filter
        double energy = 0;
        for (int i = 0; i < width_; ++i) {
            const double w = 0.5 - 0.5 * std::cos(2 * kPi * i / (width_ - 1));
            window_.push_back(static_cast<float>(w));
            energy += w * w;
        }
        const double low = bank.freqs[0] - (taps + 0.5) * kSub;
        for (int i = 0; i < 2 * (channels_ + taps); ++i)
            edges_.push_back(std::min(n - 1, std::max(0, static_cast<int>(std::nearbyint((low + i * kSub) / df)) + n / 2)));
        for (int j = -taps; j <= taps; ++j) {
            const double h = std::norm(matched(j * kSub, 0));
            if (h > 1e-5) kernel_.emplace_back(j + taps, static_cast<float>(h * df / (fs * energy)));          // smaller ones are slow: denormals
        }
        for (std::vector<float>* v : {&re_, &im_, &tr_, &ti_}) v->resize(static_cast<size_t>(n));
        power_.resize(static_cast<size_t>(n));
        band_.resize(edges_.size());
    }

    void push(const cf* iq, size_t n) { kept_.insert(kept_.end(), iq, iq + n); }

    // The next line, if it ends before the sample "until".  whole: false for the first ones, that begin before the capture.
    bool line(int64_t until, std::vector<float>& out, bool& whole) {
        const auto a = static_cast<int64_t>(std::nearbyint((static_cast<double>(line_) + 0.5) * every_ - overlap_ / 2.0 - width_ / 2.0));
        if (a + width_ > until) {
            const int64_t drop = std::min(static_cast<int64_t>(kept_.size()), std::max<int64_t>(0, a - from_));
            kept_.erase(kept_.begin(), kept_.begin() + static_cast<std::ptrdiff_t>(drop));
            from_ += drop;
            return false;
        }
        ++line_;
        whole = a >= 0;
        const int n = fft_.size();
        std::fill(re_.begin(), re_.end(), 0.f);
        std::fill(im_.begin(), im_.end(), 0.f);
        for (int i = static_cast<int>(std::max<int64_t>(0, from_ - a)); i < width_; ++i) {
            const cf v = kept_[static_cast<size_t>(a + i - from_)];
            const float w = window_[static_cast<size_t>(i)];
            re_[static_cast<size_t>(i)] = v.real() * w, im_[static_cast<size_t>(i)] = v.imag() * w;
        }
        fft_.run(re_.data(), im_.data(), tr_.data(), ti_.data(), 1);
        for (int i = 0; i < n; ++i) {               // the lowest frequency first
            const auto j = static_cast<size_t>(i < n / 2 ? i + (n + 1) / 2 : i - n / 2);
            power_[static_cast<size_t>(i)] = re_[j] * re_[j] + im_[j] * im_[j];
        }
        for (size_t i = 0; i + 1 < edges_.size(); ++i) {
            float s = power_[static_cast<size_t>(edges_[i])];
            for (int j = edges_[i] + 1; j < edges_[i + 1]; ++j) s += power_[static_cast<size_t>(j)];
            band_[i] = s;
        }
        out.assign(static_cast<size_t>(channels_), 0.f);
        float* __restrict o = out.data();
        for (const auto& [at, w] : kernel_) {
            const float* __restrict q = band_.data() + at;
            for (int c = 0; c < channels_; ++c) o[c] += w * q[2 * c];
        }
        return true;
    }

private:
    static constexpr double kSub = kSpacing / 2;
    static int size(int n) {
        while (!MixedFft::can(n)) ++n;
        return n;
    }
    int channels_, overlap_;
    double every_;                                  // samples from one line to the next
    int width_;
    MixedFft fft_;
    std::vector<float> window_, re_, im_, tr_, ti_, power_, band_;
    std::vector<int> edges_;
    std::vector<std::pair<int, float>> kernel_;
    std::vector<cf> kept_;                          // samples from number from_
    int64_t from_ = 0, line_ = 0;
};

// ------------------------------------------------------------------ one hop

using Hops3 = std::vector<std::array<cd, 3>>;       // phase states of a hop: a quarter of a bit early, in time, late

static double vertex(double a, double b, double c) {        // of a parabola through three points, in steps from the middle one
    const double d = a - 2 * b + c;
    return d < 0 ? std::min(0.5, std::max(-0.5, 0.5 * (a - c) / d)) : 0;
}

static double both(double a, double b) {            // likelihood of the product of two signs
    return std::copysign(1.0, a) * std::copysign(1.0, b) * std::min(std::abs(a), std::abs(b)) + std::log1p(std::exp(-std::abs(a + b))) -
           std::log1p(std::exp(-std::abs(a - b)));
}

struct Soft {
    std::vector<float> bits;
    double f = 0, late = 0, amp2 = 0, var = 1, snr = 0;
};

static Soft demodulate(const Hops3& y, double noise, double span) {
    static const cd quarter[4] = {{1, 0}, {0, -1}, {-1, 0}, {0, 1}};
    const size_t n = y.size();
    std::vector<std::array<cd, 3>> sq(n);
    std::vector<cd> z(n);
    double power = 0;
    for (size_t i = 0; i < n; ++i) {
        for (size_t j = 0; j < 3; ++j) {
            const cd v = y[i][j] * quarter[i % 4];
            sq[i][j] = v * v;
        }
        z[i] = y[i][1] * quarter[i % 4];
        power += std::norm(y[i][1]) / static_cast<double>(n);
    }
    const auto sum = [&](double f, size_t j) {
        const double mid = (static_cast<double>(n) - 1) / 2;
        cd s = 0, w = turn(2 * f * mid / kBitRate);
        const cd inc = turn(-2 * f / kBitRate);
        for (size_t i = 0; i < n; ++i, w *= inc) s += w * sq[i][j];
        return s;
    };
    const int half = std::max(1, static_cast<int>(std::ceil(span / 0.75)));
    const double df = span / half;
    std::vector<double> S;
    for (int i = -half; i <= half; ++i) S.push_back(std::abs(sum(i * df, 1)));
    const int best = static_cast<int>(std::max_element(S.begin(), S.end()) - S.begin());
    Soft o;
    o.f = (best - half) * df;
    if (best > 0 && best < 2 * half) {
        const size_t i = static_cast<size_t>(best);
        o.f += vertex(S[i - 1], S[i], S[i + 1]) * df;
    }
    const cd s[3] = {sum(o.f, 0), sum(o.f, 1), sum(o.f, 2)};
    const double e[3] = {std::abs(s[0]), std::abs(s[1]), std::abs(s[2])};
    o.amp2 = e[1] / static_cast<double>(n);
    o.var = std::max({power - kIsi * o.amp2, noise, 0.01 * power, 1e-30});
    o.snr = o.amp2 / o.var;
    o.late = 0.25 * (e[1] >= std::max(e[0], e[2]) ? vertex(e[0], e[1], e[2]) : e[2] > e[0] ? 0.5 : -0.5);
    const cd phase = std::polar(1.0, -0.5 * std::arg(s[1]));
    double before = 0;
    for (size_t i = 0; i < n; ++i) {
        const double r = (z[i] * turn(-o.f * (static_cast<double>(i) - (static_cast<double>(n) - 1) / 2) / kBitRate) * phase).real();
        const double l = std::min(40.0, std::max(-40.0, 4 * std::sqrt(o.amp2) * r / o.var));
        if (i) o.bits.push_back(static_cast<float>(-both(before, l)));
        before = l;
    }
    return o;
}

// Power of the signal and of the rest in a hop whose bits are known: least squares with the neighbours, that leak into each state, and a small
// frequency error; without the edges.
static std::pair<double, double> measure(const Hops3& y, const Bits& bits) {
    static const cd quarter[4] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}};
    const int n = static_cast<int>(bits.size()) + 1, taps = n > 24 ? 5 : 3, cols = taps + 3;
    static constexpr int shift[5] = {0, -1, 1, -2, 2};
    std::vector<cd> c(static_cast<size_t>(n));
    double sign = 1;
    for (int i = 0; i < n; ++i) {
        if (i) sign *= bits[static_cast<size_t>(i - 1)] ? 1 : -1;
        c[static_cast<size_t>(i)] = sign * quarter[i % 4];
    }
    const auto row = [&](int i, cd* a) {
        for (int t = 0; t < taps; ++t) a[t] = c[static_cast<size_t>(i - shift[t])];
        for (int t = 0; t < 3; ++t) a[taps + t] = a[t] * (i - (n - 1) / 2.0) / static_cast<double>(n);
    };
    cd A[8][9] = {}, a[8];
    for (int i = 2; i < n - 2; ++i) {
        row(i, a);
        for (int p = 0; p < cols; ++p) {
            for (int q = 0; q < cols; ++q) A[p][q] += std::conj(a[p]) * a[q];
            A[p][cols] += std::conj(a[p]) * y[static_cast<size_t>(i)][1];
        }
    }
    for (int p = 0; p < cols; ++p) A[p][p] += 1e-9;
    for (int p = 0; p < cols; ++p) {
        int best = p;
        for (int q = p + 1; q < cols; ++q)
            if (std::norm(A[q][p]) > std::norm(A[best][p])) best = q;
        std::swap(A[p], A[best]);
        for (int q = 0; q < cols; ++q) {
            if (q == p) continue;
            const cd f = A[q][p] / A[p][p];
            for (int r = p; r <= cols; ++r) A[q][r] -= f * A[p][r];
        }
    }
    double rest = 0;
    for (int i = 2; i < n - 2; ++i) {
        row(i, a);
        cd v = y[static_cast<size_t>(i)][1];
        for (int p = 0; p < cols; ++p) v -= a[p] * A[p][cols] / A[p][p];
        rest += std::norm(v);
    }
    return {std::norm(A[0][cols] / A[0][0]), rest / std::max(1, n - 4 - cols)};
}

// The signal of a hop, 4 samples per bit, to be looked at.
static std::optional<Wave> trace(const std::vector<cf>& wave, const float* soft, size_t n, const uint8_t* sent) {
    if (wave.empty()) return {};
    Wave o;
    double phase = 0;
    o.deg.push_back(0);
    for (size_t i = 1; i < wave.size(); ++i) {
        const double step = std::arg(cd(wave[i]) * std::conj(cd(wave[i - 1])));
        phase += step;
        o.hz.push_back(static_cast<int>(std::lround(step * kRowRate / (2 * kPi))));
        o.deg.push_back(static_cast<int>(std::lround(phase * 180 / kPi)));
    }
    for (size_t i = 0; i < n; ++i) {
        o.bits += soft[i] < 0 ? '1' : '0';
        o.soft.push_back(std::abs(soft[i]));
        if (sent) o.sent += sent[i] ? '1' : '0';
    }
    return o;
}

static double median(std::vector<double> v) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    const size_t n = v.size();
    return n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

double nominal(double freq, int grid, const std::vector<double>& known) {
    const double most = grid ? 8e3 : 16e3;
    double near = freq + 1e9;
    for (double k : known)
        if (std::abs(k - freq) < std::abs(near - freq)) near = k;
    if (std::abs(near - freq) > most) near = std::nearbyint(freq / 1e5) * 1e5;
    return std::abs(near - freq) <= most ? near : std::nearbyint(freq / 100) * 100;
}

// ------------------------------------------------------------------ receiver

struct Heard {                                      // a header
    Header h;
    double row = 0, freq = 0, amp2 = 0, var = 1;
    int errors = 0;
    std::vector<float> soft;
    std::vector<cf> wave;
};
struct Piece {                                      // a fragment
    double freq = 0, row = 0, snr = 0, moved = 0, amp2 = 0, var = 1;
    int bits = 0;
    bool outside = false;
    std::vector<float> soft;
    Hops3 y;
    std::vector<cf> wave;
};

struct Job {                                        // a frame being received: everything is known since a header was decoded
    explicit Job(const Heard& h) : p(h.h.p), length(h.h.length), sizes(fragments(length, p.cr)), offsets(hopOffsets(p, static_cast<int>(sizes.size()))) { add(h); }

    void add(const Heard& h) {
        double best = 0;
        for (const auto& x : heads)
            if (x) best = std::max(best, x->amp2);
        std::optional<Heard>& mine = heads[static_cast<size_t>(h.h.index)];
        if (h.amp2 < best / 100 || (mine && h.amp2 < mine->amp2)) return;           // a spurious copy of a strong signal
        if (h.amp2 > best * 100) heads = {};
        heads[static_cast<size_t>(h.h.index)] = h;
        if (!pieces.empty()) return;
        row = h.row + (h.h.index + 1) * kHeaderBits * kOs;
        base = h.freq - offsets[static_cast<size_t>(3 - h.h.index)];
    }
    bool matches(const Heard& h) const {
        return h.h.length == length && h.h.p.sameFrame(p) && std::abs(h.row + (h.h.index + 1) * kHeaderBits * kOs - begin()) < 4 * kOs;
    }
    double begin() const {                          // row where the data began
        double r = row;
        for (const Piece& f : pieces) r -= f.moved;
        return r;
    }

    Params p;
    int length;
    std::vector<int> sizes;
    std::vector<double> offsets;
    std::array<std::optional<Heard>, 4> heads;
    std::vector<Piece> pieces;
    double row = 0, base = 0;                       // of the next fragment; what is added to its offset
};

struct Receiver::Impl {
    Impl(double center_, double fs_)
        : center(center_), fs(fs_), bank(fs_), meter(bank, fs_), team(std::min(3, std::max(0, static_cast<int>(std::thread::hardware_concurrency()) - 2))),
          fft128(128), fft1024(1024), floor(bank.k.size()) {
        for (int i = 31; i >= 0; --i) sign.push_back(kSyncWord >> i & 1 ? 1.f : -1.f);
        cd state = 1;
        syncRef.push_back(state);
        for (float s : sign) {
            state *= cd(0, s);
            syncRef.push_back(state);
        }
        for (cd& v : syncRef) v = std::conj(v);
    }

    struct Group {                                  // up to kGroup channels of the search
        std::vector<float> re, im;
        std::vector<Search> found;                  // over the threshold; ch: place in hot
    };

    cf at(int row, int ch) const {
        const Group& g = group[static_cast<size_t>(ch / kGroup)];
        const size_t i = static_cast<size_t>(row * kGroup + ch % kGroup);
        return {g.re[i], g.im[i]};
    }
    int column(double f) const { return std::min(static_cast<int>(floor.size()) - 1, std::max(0, static_cast<int>(std::nearbyint((f - bank.freqs[0]) / kSpacing)))); }
    double noiseAt(double f) const { return floor[static_cast<size_t>(column(f))]; }

    void block(std::vector<Frame>& out) {
        power();
        search();
        headers();
        follow(out);
    }

    void power() {
        const int ch = static_cast<int>(floor.size()), groups = std::max(1, ch / kHotGroup);
        bool whole = false;
        for (std::vector<float> line; meter.line(bank.next * bank.hop(), line, whole);) {
            std::vector<float> over(line);
            for (int g = 0; g < groups; ++g) {      // the last channels go with the last whole group
                const int a = g * kHotGroup, n = std::min(ch, kHotGroup), end = g + 1 == groups ? ch : a + n;
                float v[kHotGroup];
                std::copy_n(line.begin() + a, n, v);
                std::nth_element(v, v + n / 2, v + n);
                const float around = n % 2 ? v[n / 2] : 0.5f * (v[n / 2] + *std::max_element(v, v + n / 2));
                for (int c = a; c < end; ++c) {
                    float& f = floor[static_cast<size_t>(c)];
                    f = settled ? f + 0.05f * (around - f) : around;
                    over[static_cast<size_t>(c)] /= around + 1e-30f;
                }
            }
            settled = whole;
            overs.push_back(std::move(over));
            if (overs.size() > kOverLines) overs.pop_front();
            map.push_back(std::move(line));
            if (map.size() > kMapLines) map.pop_front();
            ++fresh;
            mapRow += kMapRows;
        }
    }

    // Channels where a header may have its sync word beginning in these rows.
    void findHot(int64_t first, int64_t last) {
        hot.clear();
        const auto lineOf = [](int64_t row) { return row >= 0 ? row / kMapRows : -((kMapRows - 1 - row) / kMapRows); };
        const int64_t base = mapRow / kMapRows - static_cast<int64_t>(overs.size());
        const int64_t i0 = std::max<int64_t>(0, lineOf(first - kSyncAt * kOs) + 1 - base);
        const int64_t i1 = std::min(lineOf(last + (kHeaderBits - kSyncAt) * kOs) - base + 1, static_cast<int64_t>(overs.size()));
        if (i1 <= i0) return;
        const size_t ch = floor.size();
        const int64_t n = std::min<int64_t>(kHotLines, i1 - i0);
        std::vector<float> run(ch), top(ch);
        for (int64_t i = i0; i < i1; ++i) {
            const float* add = overs[static_cast<size_t>(i)].data();
            for (size_t c = 0; c < ch; ++c) run[c] += add[c];
            if (i - i0 >= n) {
                const float* old = overs[static_cast<size_t>(i - n)].data();
                for (size_t c = 0; c < ch; ++c) run[c] -= old[c];
            }
            if (i - i0 + 1 >= n)
                for (size_t c = 0; c < ch; ++c) top[c] = std::max(top[c], run[c]);
        }
        const float most = kHot * static_cast<float>(n);
        int next = 0;                               // and two channels on each side
        for (int c = 0; c < static_cast<int>(ch); ++c)
            if (top[static_cast<size_t>(c)] > most)
                for (next = std::max(next, c - 2); next <= std::min(c + 2, static_cast<int>(ch) - 1); ++next) hot.push_back(next);
    }

    void search() {
        const int64_t end = std::min(bank.rows(), mapRow) - (kHeaderBits - kSyncAt) * kOs;
        if (end - searched < kMapRows) return;
        const int64_t first = std::max<int64_t>(0, searched - 4);       // 4 rows again, so that a maximum on the edge is seen whole
        const int rows = static_cast<int>(end - first);
        searched = end;
        findHot(first, end);
        const size_t groups = (hot.size() + kGroup - 1) / kGroup;
        if (!groups) return;
        if (group.size() < groups) group.resize(groups);
        const auto one = [&](int g) { searchGroup(static_cast<size_t>(g), first, rows); };
        if (groups > 3) {
            team.each(static_cast<int>(groups), one);
        } else {
            for (size_t g = 0; g < groups; ++g) one(static_cast<int>(g));
        }
        confirm(first, groups);
    }

    // Channels and search of one group.  rows: the ones where a sync word may begin.
    void searchGroup(size_t index, int64_t first, int rows) {
        Group& g = group[index];
        const int* cols = hot.data() + index * kGroup;
        const int count = std::min<int>(kGroup, static_cast<int>(hot.size() - index * kGroup));
        g.re.assign(static_cast<size_t>((rows + 128) * kGroup), 0.f);
        g.im.assign(g.re.size(), 0.f);
        const float *re = g.re.data(), *im = g.im.data();
        for (int c = 0; c < count; c += kLanes) bank.channels(cols + c, std::min(kLanes, count - c), first, rows + 128, g.re.data() + c, g.im.data() + c);
        g.found.clear();
        thread_local std::vector<float> products, ratio;
        const int dn = rows + 124;
        products.resize(static_cast<size_t>(3 * kGroup * dn));
        ratio.resize(static_cast<size_t>(kGroup * rows));
        for (int r = 0; r < dn; ++r) {
            const float *__restrict ar = re + r * kGroup, *__restrict ai = im + r * kGroup, *__restrict br = ar + kOs * kGroup, *__restrict bi = ai + kOs * kGroup;
            float *__restrict p = products.data() + 3 * kGroup * r;
            for (int c = 0; c < kGroup; ++c) p[c] = br[c] * ar[c] + bi[c] * ai[c];
            for (int c = 0; c < kGroup; ++c) p[c + kGroup] = bi[c] * ar[c] - br[c] * ai[c];
            for (int c = 0; c < kGroup; ++c) p[c + 2 * kGroup] = 0.5f * (ar[c] * ar[c] + ai[c] * ai[c] + br[c] * br[c] + bi[c] * bi[c]);
        }
        for (int r = 0; r < rows; ++r) {
            float acc[3 * kGroup] = {};
            for (int b = 0; b < 32; ++b) {
                const float* __restrict p = products.data() + 3 * kGroup * (r + kOs * b);
                const float w = sign[static_cast<size_t>(b)];
                for (int c = 0; c < 2 * kGroup; ++c) acc[c] += w * p[c];
                for (int c = 2 * kGroup; c < 3 * kGroup; ++c) acc[c] += p[c];
            }
            float* __restrict o = ratio.data() + r * kGroup;
            for (int c = 0; c < kGroup; ++c) {
                const float e = acc[c + 2 * kGroup];
                o[c] = (acc[c] * acc[c] + acc[c + kGroup] * acc[c + kGroup]) / (e * e + 1e-30f);
            }
        }
        // maxima in time, and in frequency if weak (inside the group: one more at an edge does no harm, the strongest counts)
        for (int r = 0; r < rows; ++r) {
            const float *o = ratio.data() + r * kGroup, *up = r ? o - kGroup : o, *down = r + 1 < rows ? o + kGroup : o;
            for (int c = 0; c < count; ++c) {
                const float v = o[c];
                if (v <= kSearchMin || v < up[c] || v < down[c]) continue;
                if (v <= 0.35f && ((c && cols[c - 1] == cols[c] - 1 && v < o[c - 1]) || (c + 1 < count && cols[c + 1] == cols[c] + 1 && v < o[c + 1]))) continue;
                g.found.push_back({r, static_cast<int>(index) * kGroup + c, v});
            }
        }
    }

    struct Candidate {
        double row, freq, power, channel;
    };

    void confirm(int64_t first, size_t groups) {
        std::vector<Candidate> strong;
        std::vector<float> w(4 * 128);
        for (size_t i = 0; i < groups; ++i)
            for (const Search& s : group[i].found) {
                std::fill(w.begin(), w.end(), 0.f);
                float* v = w.data();
                double energy = 0;
                for (int i = 0; i < 33; ++i) {
                    const cf x = at(s.row + kOs * i, s.ch), y = x * cf(syncRef[static_cast<size_t>(i)]);
                    energy += std::norm(x);
                    v[i] = y.real(), v[128 + i] = y.imag();
                }
                fft128.run(v, v + 128, v + 256, v + 384, 1);
                int best = 0;
                float p = -1;
                for (int i = 0; i < 128; ++i) {
                    const float q = v[i] * v[i] + v[128 + i] * v[128 + i];
                    if (q > p) p = q, best = i;
                }
                if (p <= kSyncMin * (33 * energy + 1e-30)) continue;
                const double f = bank.freqs[static_cast<size_t>(hot[static_cast<size_t>(s.ch)])];
                strong.push_back({static_cast<double>(s.row + first), f + (best < 64 ? best : best - 128) * kBitRate / 128, p, f});
            }
        // A strong signal is seen in several channels, and far ones give a wrong frequency (it repeats every 488 Hz): the strongest one counts.
        std::stable_sort(strong.begin(), strong.end(), [](const Candidate& a, const Candidate& b) { return a.power > b.power; });
        for (const Candidate& c : strong)
            if (std::all_of(pending.begin(), pending.end(), [&c](const Candidate& o) { return std::abs(c.row - o.row) > 6 || std::abs(c.channel - o.channel) > 1.6 * kBitRate; }))
                pending.push_back(c);
    }

    void headers() {
        std::stable_sort(pending.begin(), pending.end(), [](const Candidate& a, const Candidate& b) { return a.power > b.power; });    // the others may be its spurious copies
        std::vector<Candidate> wait;
        for (const Candidate& c : pending) {
            if (c.row + (kHeaderBits - kSyncAt + 1) * kOs + 8 > static_cast<double>(bank.rows())) {
                wait.push_back(c);
                continue;
            }
            const std::optional<Heard> h = header(c.row, c.freq);
            if (!h) continue;
            ++stats.headers;
            const auto old = std::find_if(jobs.begin(), jobs.end(), [&h](const Job& j) { return j.matches(*h); });
            if (old != jobs.end()) old->add(*h);
            else if (jobs.size() < kMaxJobs) jobs.emplace_back(*h);
        }
        pending = std::move(wait);
    }

    std::optional<Hops3> hop(double f, double row, int bits) const {
        std::vector<cd> v;
        if (!bank.take(f, row - 1, bits * kOs + 3, v)) return {};
        Hops3 y(static_cast<size_t>(bits + 1));
        for (size_t i = 0; i < y.size(); ++i) y[i] = {v[i * kOs], v[i * kOs + 1], v[i * kOs + 2]};
        return y;
    }

    // From the beginning of the first bit to the end of the last one, to be looked at.
    std::vector<cf> wave(double f, double row, int bits) const {
        std::vector<cd> v;
        if (!bank.take(f, row, bits * kOs + 1, v)) return {};
        std::vector<cf> o;
        for (const cd& x : v) o.emplace_back(x);
        return o;
    }

    std::optional<Heard> header(double row, double f) const {        // whose sync word begins at row
        for (int again = 0; again < 2; ++again) {                    // timing and frequency on the sync word
            std::vector<cd> v;
            if (!bank.take(f, row - 2, 33 * kOs + 2, v)) return {};
            std::vector<std::vector<float>> F;
            float top = -1;
            int bi = 0, bc = 0;
            for (int c = 0; c < 5; ++c) {
                std::vector<float> w(4 * 1024), p(1024);
                for (size_t i = 0; i < 33; ++i) {
                    const cd x = v[i * kOs + static_cast<size_t>(c)] * syncRef[i];
                    w[i] = static_cast<float>(x.real()), w[1024 + i] = static_cast<float>(x.imag());
                }
                fft1024.run(w.data(), w.data() + 1024, w.data() + 2048, w.data() + 3072, 1);
                for (size_t i = 0; i < 1024; ++i) {
                    p[i] = w[i] * w[i] + w[1024 + i] * w[1024 + i];
                    if (p[i] > top) top = p[i], bi = static_cast<int>(i), bc = c;
                }
                F.push_back(std::move(p));
            }
            const auto P = [&F](int i, int c) { return static_cast<double>(F[static_cast<size_t>(c)][static_cast<size_t>(i & 1023)]); };
            f += ((bi < 512 ? bi : bi - 1024) + vertex(P(bi - 1, bc), P(bi, bc), P(bi + 1, bc))) * kBitRate / 1024;
            row += bc - 2 + (bc > 0 && bc < 4 ? vertex(P(bi, bc - 1), P(bi, bc), P(bi, bc + 1)) : 0);
        }
        const double start = row - kSyncAt * kOs;
        const std::optional<Hops3> y = hop(f, start, kHeaderBits);
        if (!y) return {};
        const Soft d = demodulate(*y, noiseAt(f), 5);
        const std::optional<Header> h = decodeHeader(d.bits);
        if (!h) return {};
        const Bits sent = headerBits(h->p, h->length, h->index);
        Heard o;
        o.h = *h;
        for (size_t i = 2; i < sent.size(); ++i) o.errors += (d.bits[i] < 0) != (sent[i] == 1);
        if (o.errors > 28) return {};                                // noise gives a valid CRC once in 256 times, but not close to it
        o.freq = f + d.f;
        o.row = start + d.late * kOs * 0.5;
        const std::optional<Hops3> again = hop(o.freq, start, kHeaderBits);
        std::tie(o.amp2, o.var) = measure(again ? *again : *y, sent);
        o.soft = d.bits;
        o.wave = wave(o.freq, start, kHeaderBits);
        return o;
    }

    void follow(std::vector<Frame>& out) {
        for (size_t j = 0; j < jobs.size();) {
            Job& job = jobs[j];
            while (job.pieces.size() < job.sizes.size()) {
                const int n = job.sizes[job.pieces.size()] + kGuardBits;
                if (job.row + n * kOs + 8 > static_cast<double>(bank.rows())) break;
                fragment(job, n);
            }
            if (job.pieces.size() < job.sizes.size()) {
                ++j;
                continue;
            }
            finish(job, out);
            jobs.erase(jobs.begin() + static_cast<std::ptrdiff_t>(j));
        }
    }

    void fragment(Job& job, int n) const {
        Piece f;
        f.freq = job.base + job.offsets[4 + job.pieces.size()];
        f.row = job.row;
        f.bits = n;
        f.moved = n * kOs;
        f.soft.resize(static_cast<size_t>(n - kGuardBits));
        std::optional<Hops3> y = hop(f.freq, f.row, n);
        f.outside = !y;
        if (y) {
            const Soft d = demodulate(*y, noiseAt(f.freq), 4);
            std::copy(d.bits.begin() + kGuardBits, d.bits.end(), f.soft.begin());
            f.snr = d.snr, f.amp2 = d.amp2, f.var = d.var;
            f.y = std::move(*y);
            f.wave = wave(f.freq + d.f, f.row, n);
            if (d.snr > 1) {
                const double trust = std::min(1.0, d.snr / 4) * std::min(1.0, n / 30.0);
                job.base += 0.3 * trust * d.f;
                f.moved += 0.2 * trust * d.late * kOs;
            }
        }
        job.row += f.moved;
        job.pieces.push_back(std::move(f));
    }

    void finish(const Job& job, std::vector<Frame>& out) {
        const std::vector<Piece>& f = job.pieces;
        std::vector<double> level;
        for (const Piece& p : f)
            if (p.amp2 > 0) level.push_back(p.amp2);
        const double usual = median(level);
        std::vector<size_t> order(f.size());
        std::iota(order.begin(), order.end(), size_t{0});
        std::stable_sort(order.begin(), order.end(), [&f](size_t a, size_t b) { return f[a].snr < f[b].snr; });
        Data dec;
        std::string how;
        const auto attempt = [&](const std::string& name, const std::function<double(size_t)>& weight) {
            std::vector<float> soft;
            for (size_t i = 0; i < f.size(); ++i) {
                const float w = static_cast<float>(weight(i));
                for (float v : f[i].soft) soft.push_back(v * w);
            }
            Data d = decodeData(soft, job.length, job.p.cr);
            if (d.ok) how = name;
            if (d.ok || dec.payload.empty()) dec = std::move(d);
            return dec.ok;
        };
        // as received; all hops alike; without the hops where another signal was much stronger; without the worst ones
        bool ok = attempt("", [](size_t) { return 1.0; }) || attempt("equal weights", [&f](size_t i) {
            double m = 0;
            for (float v : f[i].soft) m += std::abs(v) / static_cast<double>(f[i].soft.size());
            return 1 / (m + 1e-9);
        }) || attempt("strong interference erased", [&](size_t i) { return f[i].amp2 < 6 * usual ? 1.0 : 0.0; });
        for (size_t k = 1; !ok && k < std::max<size_t>(2, f.size() / 3 + 1); ++k)
            ok = attempt(std::to_string(k) + " worst fragments erased", [&](size_t i) { return std::find(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(k), i) == order.begin() + static_cast<std::ptrdiff_t>(k) ? 1.0 : 0.0; });
        if (!ok) {                                  // without a CRC to say so: is it a frame at all?
            const auto heads = std::count_if(job.heads.begin(), job.heads.end(), [](const auto& h) { return h.has_value(); });
            const int errors = std::find_if(job.heads.begin(), job.heads.end(), [](const auto& h) { return h.has_value(); })->value().errors;
            const auto seen = std::count_if(f.begin(), f.end(), [this](const Piece& p) { return p.snr > 1.3 && p.amp2 > 1.5 * noiseAt(p.freq); });
            if (heads < 2 && (errors > 14 || static_cast<double>(seen) < 0.4 * static_cast<double>(f.size()))) {
                ++stats.dropped;
                return;
            }
        }
        ++stats.frames;
        out.push_back(frame(job, dec, how));
    }

    Frame frame(const Job& job, const Data& dec, const std::string& how) const {
        Frame o;
        const Bits sent = dec.ok && !dec.payload.empty() ? encodeData(dec.payload, job.p.cr) : Bits{};
        const double begin = job.begin();
        int last = 0, top = 0;
        for (int i = 3; i >= 0; --i)
            if (job.heads[static_cast<size_t>(i)]) last = i, ++o.headersOk, top = std::max(top, i);
        const Heard& head = *job.heads[static_cast<size_t>(last)];
        const double zero = head.freq - job.offsets[static_cast<size_t>(3 - last)];
        while (top < 3 && heard(zero + job.offsets[static_cast<size_t>(2 - top)], begin - (top + 2) * kHeaderBits * kOs, head.amp2)) ++top;     // sent, but not decoded
        std::vector<double> amps, vars;
        constexpr double ms = 1000 / kBitRate;
        for (int i = top; i >= 0; --i) {
            const std::optional<Heard>& h = job.heads[static_cast<size_t>(i)];
            Hop x;
            x.header = true, x.index = i, x.bits = kHeaderBits, x.ok = h.has_value();
            x.freqHz = center + (h ? h->freq : zero + job.offsets[static_cast<size_t>(3 - i)]);
            x.tMs = (top - i) * kHeaderBits * ms, x.ms = kHeaderBits * ms;
            if (h) {
                x.errors = h->errors, x.snrDb = db(h->amp2 / h->var);
                amps.push_back(h->amp2), vars.push_back(h->var);
                const Bits right = headerBits(h->h.p, h->h.length, h->h.index);
                o.waves.push_back(trace(h->wave, h->soft.data() + kGuardBits, h->soft.size() - kGuardBits, right.data() + kGuardBits));
            } else {
                o.waves.emplace_back();
            }
            o.hops.push_back(std::move(x));
        }
        int t = (top + 1) * kHeaderBits, corrected = 0;
        size_t at = 0;
        double moved = 0, planned = 0;
        for (size_t i = 0; i < job.pieces.size(); ++i) {
            const Piece& f = job.pieces[i];
            const int n = f.bits - kGuardBits;
            Hop x;
            x.index = static_cast<int>(i), x.bits = n, x.freqHz = center + f.freq, x.tMs = t * ms, x.ms = f.bits * ms, x.outside = f.outside;
            if (!f.outside) {
                double a2 = f.amp2, var = f.var, snr = f.snr;
                if (!sent.empty()) {
                    Bits bits{0, 0};
                    bits.insert(bits.end(), sent.begin() + static_cast<std::ptrdiff_t>(at), sent.begin() + static_cast<std::ptrdiff_t>(at) + n);
                    int wrong = 0;
                    for (size_t b = 0; b < f.soft.size(); ++b) wrong += (f.soft[b] < 0) != (bits[b + 2] == 1);
                    x.errors = wrong;
                    corrected += wrong;
                    if (n > 8) std::tie(a2, var) = measure(f.y, bits);
                    snr = a2 / var;
                }
                if (n > 8) amps.push_back(a2), vars.push_back(var);
                x.snrDb = db(snr);
            }
            o.waves.push_back(trace(f.wave, f.soft.data(), f.soft.size(), sent.empty() ? nullptr : sent.data() + at));
            x.ok = !f.outside && (!x.errors || *x.errors <= n / 4);
            o.hops.push_back(std::move(x));
            t += f.bits;
            at += static_cast<size_t>(n);
            moved += f.moved, planned += f.bits * kOs;
        }
        o.centerHz = zero + center;
        o.freqHz = nominal(o.centerHz, job.p.grid, known);
        o.p = job.p;
        o.headers = top + 1;
        o.length = job.length;
        o.offsetHz = o.centerHz - o.freqHz;       // device offset and frequency error together
        const int unit = std::min(job.p.grid ? 4 : 26, std::max(job.p.grid ? -3 : -25, static_cast<int>(std::nearbyint(o.offsetHz / kBitRate))));
        o.deviceOffset = -unit;
        o.cfoHz = o.offsetHz - unit * kBitRate;
        const double first = begin - (top + 1) * kHeaderBits * kOs, a2 = median(amps);
        o.t = t0 + first / kRowRate - bank.delay;
        o.snrDb = db(a2 / std::max(median(vars), 1e-30));
        o.rssiDb = db(a2 / (kGain * kGain));
        o.airMs = airtimeMs(job.length, job.p.cr, top + 1);
        if (job.pieces.size() > 5) o.clockPpm = (moved - planned) / planned * 1e6;
        if (dec.ok) o.recovery = how, o.corrected = corrected;
        o.data = dec;
        o.picture = picture(first, job.pieces.back().row + job.pieces.back().bits * kOs, zero, widthHz(job.p.bw) / 2 + kMargin);
        return o;
    }

    bool heard(double f, double row, double like) const {            // was there something like that where a header should have been?
        if (!bank.covers(f)) return false;
        const double i0 = static_cast<double>(map.size()) - (static_cast<double>(mapRow) - row) / kMapRows;
        const int a = std::max(0, static_cast<int>(std::ceil(i0))), b = std::min(static_cast<int>(map.size()), static_cast<int>(i0 + kHeaderBits * kOs / static_cast<double>(kMapRows)));
        if (b - a < 5) return false;
        const auto c = static_cast<size_t>(column(f));
        std::vector<double> v;
        for (int i = a; i < b; ++i) v.push_back(map[static_cast<size_t>(i)][c]);
        return median(v) > std::max(4.0 * floor[c], 0.3 * like);
    }

    Picture picture(double first, double end, double f, double half) const {
        const double base = static_cast<double>(mapRow) - static_cast<double>(map.size()) * kMapRows;
        const int i0 = std::max(0, static_cast<int>((first - base) / kMapRows) - 6);
        const int i1 = std::min(static_cast<int>(map.size()), static_cast<int>(std::ceil((end - base) / kMapRows)) + 6);
        Picture o;
        if (i1 - i0 < 2) return o;
        const int c0 = column(f - half), ch = column(f + half) + 1 - c0, kr = (ch + 279) / 280, kc = (i1 - i0 + 419) / 420;
        o.rows = (ch + kr - 1) / kr, o.cols = (i1 - i0 + kc - 1) / kc;
        std::vector<float> top(static_cast<size_t>(o.rows * o.cols));
        for (int i = i0; i < i1; ++i)
            for (int c = 0; c < ch; ++c) {
                float& v = top[static_cast<size_t>(c / kr * o.cols + (i - i0) / kc)];
                v = std::max(v, map[static_cast<size_t>(i)][static_cast<size_t>(c0 + c)]);
            }
        const double noise = median(std::vector<double>(floor.begin() + c0, floor.begin() + c0 + ch));
        for (float v : top) o.v.push_back(static_cast<uint8_t>(std::min(255.0, std::max(0.0, 10 * std::log10(v / (noise + 1e-30) + 1e-6) / 40 * 255))));
        o.t0 = (base + i0 * kMapRows - first) / kRowRate * 1000, o.t1 = (base + i1 * kMapRows - first) / kRowRate * 1000;
        o.f0 = center + bank.freqs[static_cast<size_t>(c0)] - kSpacing / 2, o.f1 = center + bank.freqs[static_cast<size_t>(c0 + ch - 1)] + kSpacing / 2;
        return o;
    }

    double center, fs;
    Bank bank;
    Meter meter;
    Team team;
    MixedFft fft128, fft1024;
    std::vector<double> known;                      // channels
    std::vector<float> sign;
    std::vector<cd> syncRef;
    std::vector<float> floor;                       // noise in each channel
    bool settled = false;
    std::deque<std::vector<float>> map, overs;      // lines of power; the last ones over the level of their surroundings
    int64_t mapRow = 0, searched = 0;               // where the next line begins; rows
    size_t fresh = 0;                               // lines that have not been taken
    std::vector<int> hot;                           // channels being looked into, in order
    std::vector<Group> group;
    std::vector<Candidate> pending;                 // sync words whose header is not complete
    std::vector<Job> jobs;
    double t0 = 0;                                  // time of the first sample
    Stats stats;
};

bool Receiver::fits(double sampleRate) { return Layout(sampleRate).n > 0; }

Receiver::Receiver(double centerHz, double sampleRate) : d_(std::make_unique<Impl>(centerHz, sampleRate)) {}
Receiver::~Receiver() = default;
void Receiver::know(const std::vector<double>& channels) { d_->known = channels; }

void Receiver::process(const cf* iq, size_t n, double now, std::vector<Frame>& out) {
    while (n) {
        bool full = false;
        const size_t m = d_->bank.feed(iq, n, full);
        d_->meter.push(iq, m);
        iq += m;
        n -= m;
        if (!full) continue;
        // the block may come late, never early
        const double t = now - static_cast<double>(n) / d_->fs - static_cast<double>(d_->bank.next) * d_->bank.hop() / d_->fs;
        d_->t0 = d_->bank.next == 1 ? t : std::min(d_->t0, t);
        d_->block(out);
    }
}

Receiver::Stats Receiver::stats() const {
    Stats s = d_->stats;
    for (const Job& j : d_->jobs)
        s.active.push_back({nominal(d_->center + j.base, j.p.grid, d_->known), widthHz(j.p.bw), static_cast<int>(j.pieces.size()), static_cast<int>(j.sizes.size())});
    s.noiseDb = db(median(std::vector<double>(d_->floor.begin(), d_->floor.end())));
    return s;
}

Receiver::Lines Receiver::takeLines(double low, double high, bool again) {
    const auto c0 = static_cast<size_t>(d_->column(low - d_->center)), c1 = static_cast<size_t>(d_->column(high - d_->center)) + 1, k = (c1 - c0 + 511) / 512;
    const size_t n = std::min(d_->map.size(), again ? kShownLines : d_->fresh);
    Lines o;
    o.low = d_->center + d_->bank.freqs[c0], o.high = d_->center + d_->bank.freqs[c1 - 1];
    for (size_t i = d_->map.size() - n; i < d_->map.size(); ++i) {
        const float* line = d_->map[i].data();
        Bytes b;
        for (size_t c = c0; c < c1; c += k)
            b.push_back(static_cast<uint8_t>(std::min(255.0, std::max(0.0, (db(*std::max_element(line + c, line + std::min(c1, c + k))) + 130) * 2))));
        o.v.push_back(std::move(b));
    }
    d_->fresh = 0;
    return o;
}

}  // namespace sdr::lora::fhss
