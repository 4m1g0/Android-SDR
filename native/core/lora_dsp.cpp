// Receiver for all the channels and spreading factors at once: port of websdr/apps/lora/{gateway,dsp}.py.
//
// * Every channel is mixed down, filtered and resampled to twice its bandwidth.
// * Search: windows of one symbol are multiplied by the inverse chirp and transformed; a preamble gives the same peak bin in all of them
//   whatever the alignment.  4 of 5 windows with a peak in the same bin open a job, that begins before the preamble.
// * Job: follows the preamble until a down-chirp appears.  Up-chirps peak at cfo + shift and down-chirps at cfo - shift, which gives the
//   carrier error and the symbol boundaries.  Then every symbol is the peak bin of its window, with a loop for the carrier and the clock.
// * Judgement: what overlaps with a decoded frame without being valid itself is a ghost of it and is dropped.
// Samples are taken in blocks of fixed length, so the result does not depend on how they arrive.
#include <algorithm>
#include <cstring>
#include <numeric>

#include "lora.h"

namespace sdr::lora {

constexpr int kVotes = 5, kNeeded = 4;
constexpr int kBack = 14;                           // symbols before the detection that a job gets
constexpr size_t kMaxJobs = 24;
constexpr int kMaxPreamble = 80;                    // symbols of an endless preamble that are kept
constexpr int64_t kHistory = 4000000;               // samples of the frames being received that are kept for looking at them, in all the channels
constexpr double kTrackAlpha = 0.05, kTrackBeta = 0.0005;

// Peak / mean of the rest of a window of noise, SF7..12: passed by 8 % of the windows, and median (dsp._calib).
constexpr double kThreshold[6] = {9.1033, 9.3861, 10.1889, 10.5568, 11.5042, 12.0633};
constexpr double kMedian[6] = {6.7106, 7.2457, 8.1176, 8.7427, 9.3619, 10.2157};

static double wrap(double x, int n) {
    x = std::fmod(x + n / 2.0, n);
    return (x < 0 ? x + n : x) - n / 2.0;
}
static double positive(double x, int n) {
    x = std::fmod(x, n);
    return x < 0 ? x + n : x;
}
static double median(std::vector<double> v) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return (v[(v.size() - 1) / 2] + v[v.size() / 2]) / 2;
}
static double circularMedian(const std::vector<double>& bins, int n) {
    std::vector<double> rel;
    for (double b : bins) rel.push_back(wrap(b - bins[0], n));
    return positive(bins[0] + median(rel), n);
}
static double db(double p) { return 10 * std::log10(std::max(p, 1e-13)); }

static const std::vector<cf>& chirp(int sf) {       // up-chirp at one sample per chip
    static const auto make = [](int s) {
        const int n = 1 << s;
        std::vector<cf> c(n);
        for (int i = 0; i < n; ++i) {
            const double a = 2 * kPi * std::fmod(static_cast<double>(i) * i / (2.0 * n) - i / 2.0, 1.0);
            c[i] = cf(static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a)));
        }
        return c;
    };
    static const std::array<std::vector<cf>, 6> all{make(7), make(8), make(9), make(10), make(11), make(12)};
    return all[sf - 7];
}

// ------------------------------------------------------------------ channels

struct Receiver::Channel {
    double freq = 0, step = 0, phase = 0;           // cycles per sample, cycles
    bool live = false;
    Resampler<cf> rs;
    std::vector<cf> x;                              // samples kept, from position base
    int64_t base = 0;
    double noise = 0, level = 0, busy = 0;
    struct Search {
        std::array<bool, kVotes> hit{};             // the last windows, oldest first
        std::array<double, kVotes> bin{};
        double score = 0;
        int64_t until = 0;                          // windows before this one belong to a frame that was already found
    };
    std::array<std::array<Search, 6>, 2> search{};  // [inverted][SF - 7]
    int64_t frames = 0;
    double lastT = 0, lastSnr = 0;
    int lastSf = 0;
};

struct Receiver::Job {
    int ch = 0, sf = 7;
    bool inverted = false, dead = false, demod = false;
    int64_t base = 0, floor = 0;                    // first sample it may use; first one it still needs
    // preamble
    int64_t next = 0, first = 0;                    // next window, first one with the preamble
    std::vector<int64_t> hits;
    int since = 0;
    double ref = 0;                                 // bin
    std::optional<int64_t> pending;                 // window of the down-chirp, waiting for samples
    int candidates = 0;
    double candRatio = 0;
    int64_t candAt = 0;
    // symbols
    double s = 0, p0 = 0, pStart = 0;               // samples: down-chirps, first symbol, preamble
    double cfo = 0, cfo0 = 0, rate = 0, tau = 0;    // bins; drift of the symbol clock in bins per symbol, and its sum
    std::optional<int> sync;
    int preamble = 0, total = -1, low = 0;
    double snr = 0, rssi = 0;
    std::vector<int> symbols;
    std::vector<double> ratios, at;
    std::vector<float> cfos;

    int n() const { return 1 << sf; }
    int64_t ns() const { return static_cast<int64_t>(kOs) << sf; }
    double threshold() const { return kThreshold[sf - 7]; }
};

Receiver::~Receiver() = default;

Receiver::Receiver(double centerHz, double sampleRate, const Options& opt)
    : opt_(opt), fs_(sampleRate), outRate_(kOs * static_cast<double>(opt.bw)) {
    const bool valid = sampleRate >= 1.2 * opt.bw && sampleRate <= 2e7;
    if (!valid) fs_ = std::min(std::max(sampleRate, 1000.0), 2e7);
    // rate * up / down = twice the bandwidth, with the smallest numbers (the error of an odd rate is negligible)
    int up = 1, down = 1;
    double best = 1e9;
    for (int d = 1; d <= 4000 && best > 1e-12; ++d) {
        const double u = std::max(1.0, std::floor(d * outRate_ / fs_ + 0.5)), err = std::fabs(u / d - outRate_ / fs_);
        if (err < best - 1e-12) best = err, up = static_cast<int>(u), down = d;
    }
    // the stop edge keeps out the neighbours at 200 kHz, that would fold when the search takes one of every two samples
    const double pass = std::min(0.55 * opt.bw, 0.425 * outRate_);
    const double stop = std::max(std::min(outRate_ - pass, 1.1 * opt.bw), 1.3 * pass);
    noiseWidth_ = std::min(pass + stop, outRate_) / opt.bw;
    std::vector<double> taps;
    if (valid) taps = lowpassTaps(fs_ * up, pass, stop, 65, 1 << 20);
    for (double f : opt.freqs) {
        auto c = std::make_unique<Channel>();
        c->freq = f;
        c->live = valid && std::fabs(f - centerHz) + opt.bw / 2.0 <= 0.485 * fs_;
        c->step = std::remainder((centerHz - f) / fs_, 1.0);
        if (c->live) {
            c->rs = Resampler<cf>(taps, up, down);
            delay_ = c->rs.delay() / fs_;
        }
        ch_.push_back(std::move(c));
    }
    block_.resize(static_cast<size_t>(down) * std::max<size_t>(1, static_cast<size_t>(std::lround(fs_ / 20 / down))));
    for (int sf : opt.sfs) pos_[sf] = 0;
}

bool Receiver::outOfSpan() const {
    return std::any_of(ch_.begin(), ch_.end(), [](const auto& c) { return !c->live; });
}

size_t Receiver::feed(const cf* iq, size_t n) {
    n = std::min(n, block_.size() - have_);
    const float* in = reinterpret_cast<const float*>(iq);
    float* out = reinterpret_cast<float*>(block_.data() + have_);
    for (size_t i = 0; i < 2 * n; ++i) {            // NaN, infinities and nonsense become 0 (integers: -ffast-math ignores NaN)
        uint32_t b;
        std::memcpy(&b, in + i, 4);
        b = (b & 0x7FFFFFFF) < 0x42000000 ? b : 0;  // |x| < 32
        std::memcpy(out + i, &b, 4);
    }
    have_ += n;
    return n;
}

void Receiver::run(double now, std::vector<Frame>& out) {
    have_ = 0;
    now_ = now;
    std::array<cf, 1024> table;
    size_t made = 0;
    for (auto& p : ch_) {
        Channel& c = *p;
        if (!c.live) continue;
        for (size_t i = 0; i < table.size(); ++i) {
            const double a = 2 * kPi * std::remainder(c.step * static_cast<double>(i), 1.0);
            table[i] = cf(static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a)));
        }
        mixed_.resize(block_.size());
        for (size_t i = 0; i < block_.size(); i += table.size()) {
            const cf turn(static_cast<float>(std::cos(2 * kPi * c.phase)), static_cast<float>(std::sin(2 * kPi * c.phase)));
            const size_t m = std::min(table.size(), block_.size() - i);
            for (size_t k = 0; k < m; ++k) mixed_[i + k] = block_[i + k] * (table[k] * turn);
            c.phase = std::remainder(c.phase + c.step * static_cast<double>(m), 1.0);
        }
        c.rs.process(mixed_.data(), mixed_.size(), res_);
        const size_t from = c.x.size();
        c.x.insert(c.x.end(), res_.begin(), res_.end());
        made = res_.size();
        if (&p - ch_.data() == watched_) added_ = res_;
        levels(c, from);
    }
    if (!made) return;
    end_ += static_cast<int64_t>(made);
    std::vector<Frame> found;
    for (size_t i = 0; i < jobs_.size(); ++i) feedJob(*jobs_[i], found);
    const auto sweep = [this] { jobs_.erase(std::remove_if(jobs_.begin(), jobs_.end(), [](const auto& j) { return j->dead; }), jobs_.end()); };
    sweep();
    for (int sf : opt_.sfs) search(sf, found);
    sweep();

    int64_t oldest = end_;
    for (const auto& [sf, p] : pos_) oldest = std::min(oldest, p);
    oldest -= (kBack + kVotes) * (static_cast<int64_t>(kOs) << opt_.sfs.back());
    const int64_t frames = std::count_if(jobs_.begin(), jobs_.end(), [](const auto& j) { return j->demod; });
    const int64_t past = end_ - kHistory / std::max<int64_t>(1, frames);
    for (size_t k = 0; k < ch_.size(); ++k) {
        Channel& c = *ch_[k];
        if (!c.live) continue;
        int64_t keep = oldest;
        bool active = false;
        for (const auto& j : jobs_)
            if (j->ch == static_cast<int>(k)) {
                keep = std::min(keep, j->floor);
                if (j->demod) active = true, keep = std::min(keep, std::max(past, static_cast<int64_t>(j->pStart) - j->ns()));
            }
        if (keep > c.base) {
            c.x.erase(c.x.begin(), c.x.begin() + (keep - c.base));
            c.base = keep;
            if (c.x.capacity() > 1000000 && c.x.size() < 500000) c.x.shrink_to_fit();
        }
        c.busy += (1 - std::exp(-static_cast<double>(made) / outRate_ / 2)) * (active - c.busy);
    }
    judge(found, out);
}

// Level of the block, and of the noise: the quiet part of the block, so that a short frame does not raise it.
void Receiver::levels(Channel& c, size_t from) {
    std::vector<double> p;
    double sum = 0;
    for (size_t i = from; i + 256 <= c.x.size(); i += 256) {
        float s = 0;
        for (size_t k = 0; k < 256; ++k) s += std::norm(c.x[i + k]);
        p.push_back(s / 256);
        sum += p.back();
    }
    if (p.empty()) return;
    c.level = sum / static_cast<double>(p.size());
    const size_t q = (p.size() - 1) * 3 / 10;
    std::nth_element(p.begin(), p.begin() + static_cast<std::ptrdiff_t>(q), p.end());
    const double v = p[q] + 1e-12;
    c.noise = c.noise <= 0 ? v : v < c.noise ? c.noise + 0.3 * (v - c.noise) : std::min(v, c.noise * 1.01);
}

// ------------------------------------------------------------------ transforms

SplitFft::SplitFft(int n) : n_(n), re_(static_cast<size_t>(n)), im_(static_cast<size_t>(n)) {
    for (int len = n; len >= 4; len /= 4)
        for (int k = 1; k <= 3; ++k)
            for (int part = 0; part < 2; ++part)
                for (int p = 0; p < len / 4; ++p) {
                    const double a = -2 * kPi * k * p / len;
                    tw_.push_back(static_cast<float>(part ? std::sin(a) : std::cos(a)));
                }
}

// count butterflies of radix 4.  d: distance between the inputs, ds between the outputs, os between butterflies in the output,
// ts between their twiddles (0: the same ones), m between the twiddle arrays.
template <int os, int ts>
static inline void radix4(const float* __restrict xr, const float* __restrict xi, float* __restrict yr, float* __restrict yi, const float* __restrict w,
                          int count, int d, int ds, int m) {
    for (int i = 0; i < count; ++i) {
        const float ar = xr[i], ai = xi[i], br = xr[i + d], bi = xi[i + d], cr = xr[i + 2 * d], ci = xi[i + 2 * d], dr = xr[i + 3 * d], di = xi[i + 3 * d];
        const float pr = ar + cr, pi = ai + ci, mr = ar - cr, mi = ai - ci, qr = br + dr, qi = bi + di, nr = br - dr, ni = bi - di;
        const float ur = mr + ni, ui = mi - nr, vr = pr - qr, vi = pi - qi, tr = mr - ni, ti = mi + nr;
        const float *t = w + i * ts, c1 = t[0], s1 = t[m], c2 = t[2 * m], s2 = t[3 * m], c3 = t[4 * m], s3 = t[5 * m];
        float *__restrict zr = yr + i * os, *__restrict zi = yi + i * os;
        zr[0] = pr + qr;
        zi[0] = pi + qi;
        zr[ds] = ur * c1 - ui * s1;
        zi[ds] = ur * s1 + ui * c1;
        zr[2 * ds] = vr * c2 - vi * s2;
        zi[2 * ds] = vr * s2 + vi * c2;
        zr[3 * ds] = tr * c3 - ti * s3;
        zi[3 * ds] = tr * s3 + ti * c3;
    }
}

// Stockham: every stage goes from one pair of arrays to the other one.
void SplitFft::forward(std::vector<float>& re, std::vector<float>& im) {
    const float* tw = tw_.data();
    int len = n_, s = 1;
    for (; len >= 4; len /= 4, s *= 4) {
        const int m = len / 4;
        if (s == 1) radix4<4, 1>(re.data(), im.data(), re_.data(), im_.data(), tw, m, m, 1, m);
        else
            for (int p = 0; p < m; ++p)
                radix4<1, 0>(re.data() + s * p, im.data() + s * p, re_.data() + 4 * s * p, im_.data() + 4 * s * p, tw + p, s, s * m, s, m);
        tw += 6 * m;
        re.swap(re_);
        im.swap(im_);
    }
    if (len == 2) {
        const float *__restrict xr = re.data(), *__restrict xi = im.data();
        float *__restrict yr = re_.data(), *__restrict yi = im_.data();
        for (int q = 0; q < s; ++q) {
            yr[q] = xr[q] + xr[q + s];
            yi[q] = xi[q] + xi[q + s];
            yr[q + s] = xr[q] - xr[q + s];
            yi[q + s] = xi[q] - xi[q + s];
        }
        re.swap(re_);
        im.swap(im_);
    }
}

// Spectrum of the window (m samples) -> pw_, and its peak.
Receiver::Peak Receiver::peak(int m) {
    ffts_.try_emplace(m, m).first->second.forward(zr_, zi_);
    pw_.resize(static_cast<size_t>(m));
    const float *re = zr_.data(), *im = zi_.data();
    float* __restrict p = pw_.data();
    float top = 0, sum = 0;
    for (int i = 0; i < m; ++i) p[i] = re[i] * re[i] + im[i] * im[i];
    for (int i = 0; i < m; ++i) sum += p[i];
    for (int i = 0; i < m; ++i) top = std::max(top, p[i]);
    int k = 0;
    while (k < m - 1 && p[k] < top) ++k;
    float near = 0;
    for (int d = -3; d <= 3; ++d) near += p[(k + d + m) % m];
    const float noise = std::max((sum - near) / static_cast<float>(m - 7), 1e-30f);
    return {top / noise, noise, k};
}

// out = the samples x[0], x[2], ... (conjugated if inv) times the up-chirp (inverse) or times the down-chirp (direct), then zeros.
static void dechirp(const cf* x, const std::vector<cf>& c, bool inv, bool up, int pad, std::vector<float>& re, std::vector<float>& im) {
    const size_t n = c.size();
    re.resize(n * static_cast<size_t>(pad));
    im.resize(re.size());
    const float *a = reinterpret_cast<const float*>(x), *b = reinterpret_cast<const float*>(c.data());
    float *__restrict r = re.data(), *__restrict q = im.data();
    const float si = inv ? -1.f : 1.f, sc = up ? -1.f : 1.f;
    for (size_t i = 0; i < n; ++i) {
        const float xr = a[2 * kOs * i], xi = si * a[2 * kOs * i + 1], cr = b[2 * i], ci = sc * b[2 * i + 1];
        r[i] = xr * cr - xi * ci;
        q[i] = xr * ci + xi * cr;
    }
    std::fill(re.begin() + static_cast<std::ptrdiff_t>(n), re.end(), 0.f);
    std::fill(im.begin() + static_cast<std::ptrdiff_t>(n), im.end(), 0.f);
}

void Receiver::window(const Job& j, int64_t w, int phase, bool up, int pad) {
    const Channel& c = *ch_[j.ch];
    dechirp(&c.x[static_cast<size_t>(w - c.base) + phase], chirp(j.sf), j.inverted, up, pad, zr_, zi_);
}

// Best sampling phase of the window at w, bin as seen from w.
Receiver::Best Receiver::ratioBest(const Job& j, int64_t w, bool up) {
    Best best{-1, 0};
    for (int r = 0; r < kOs; ++r) {
        window(j, w, r, up, 2);
        const Peak p = peak(2 * j.n());
        const double off = static_cast<double>(r) / kOs;
        if (p.ratio > best.ratio) best = {p.ratio, positive(p.bin / 2.0 + (up ? -off : off), j.n())};
    }
    return best;
}

double Receiver::parabolic(int k, int m) const {
    const auto lg = [this, m](int i) { return std::log(pw_[static_cast<size_t>((i + m) % m)] + 1e-30); };
    const double l = lg(k - 1), c = lg(k), r = lg(k + 1), den = l - 2 * c + r;
    return k + (den < 0 ? std::min(0.5, std::max(-0.5, 0.5 * (l - r) / den)) : 0.0);
}

double Receiver::fracBest(const Job& j, int64_t w, bool up) {
    float top = -1;
    double bin = 0;
    const int m = 8 * j.n();
    for (int r = 0; r < kOs; ++r) {
        window(j, w, r, up, 8);
        const Peak p = peak(m);
        const double off = static_cast<double>(r) / kOs, f = parabolic(p.bin, m) / 8;
        if (pw_[p.bin] > top) top = pw_[p.bin], bin = positive(f + (up ? -off : off), j.n());
    }
    return bin;
}

double Receiver::fracNear(int m, double center, double half) const {
    const int c = static_cast<int>(std::lround(center * 8)), h = static_cast<int>(half * 8);
    int k = 0;
    float top = -1;
    for (int d = -h; d <= h; ++d) {
        const int i = ((c + d) % m + m) % m;
        if (pw_[i] > top) top = pw_[i], k = i;
    }
    return positive(parabolic(k, m) / 8, m / 8);
}

bool Receiver::canAlign(const Job& j, double p) const {
    const auto i = static_cast<int64_t>(std::floor(p));
    return i - 1 >= j.base && i + j.ns() + 2 <= end_;
}

// Dechirped window at the fractional position p (cubic interpolation) -> zr_, zi_.
void Receiver::aligned(const Job& j, double p, bool up, int pad) {
    const Channel& c = *ch_[j.ch];
    const double fl = std::floor(p), mu = p - fl;
    const cf* x = &c.x[static_cast<size_t>(static_cast<int64_t>(fl) - c.base) - 1];
    const auto w0 = static_cast<float>(-mu * (mu - 1) * (mu - 2) / 6), w1 = static_cast<float>((mu + 1) * (mu - 1) * (mu - 2) / 2);
    const auto w2 = static_cast<float>(-(mu + 1) * mu * (mu - 2) / 2), w3 = static_cast<float>((mu + 1) * mu * (mu - 1) / 6);
    const int n = static_cast<int>(j.ns());
    res_.resize(static_cast<size_t>(n));
    for (int i = 0; i < n; i += kOs) res_[i] = w0 * x[i] + w1 * x[i + 1] + w2 * x[i + 2] + w3 * x[i + 3];
    dechirp(res_.data(), chirp(j.sf), j.inverted, up, pad, zr_, zi_);
}

// ------------------------------------------------------------------ search

void Receiver::search(int sf, std::vector<Frame>& found) {
    const int n = 1 << sf, ns = kOs * n, si = sf - 7;
    const int64_t pos = pos_[sf], m = (end_ - pos) / ns;
    if (m <= 0) return;
    pos_[sf] = pos + m * ns;
    const double thr = kThreshold[si], decay = std::exp(-static_cast<double>(m * ns) / outRate_ / 2);
    for (int inv = 0; inv < 2; ++inv) {
        if (!(inv ? opt_.inverted : opt_.normal)) continue;
        for (size_t k = 0; k < ch_.size(); ++k) {
            Channel& c = *ch_[k];
            if (!c.live) continue;
            Channel::Search& s = c.search[inv][si];
            double top = 0;
            for (int64_t i = 0; i < m; ++i) {
                const int64_t w = pos + i * ns;
                Best b{-1, 0};
                for (int r = 0; r < kOs; ++r) {
                    dechirp(&c.x[static_cast<size_t>(w - c.base) + r], chirp(sf), inv, true, 2, zr_, zi_);
                    const Peak p = peak(2 * n);
                    if (p.ratio > b.ratio) b = {p.ratio, positive(p.bin / 2.0 - static_cast<double>(r) / kOs, n)};
                }
                top = std::max(top, b.ratio);
                std::rotate(s.hit.begin(), s.hit.begin() + 1, s.hit.end());
                std::rotate(s.bin.begin(), s.bin.begin() + 1, s.bin.end());
                s.hit.back() = b.ratio > thr && w >= s.until;
                s.bin.back() = b.bin;
                if (!s.hit.back() || std::count(s.hit.begin(), s.hit.end(), true) < kNeeded) continue;
                std::vector<double> bins;
                for (int v = 0; v < kVotes; ++v)
                    if (s.hit[v]) bins.push_back(s.bin[v]);
                auto j = std::make_unique<Job>();
                j->ref = circularMedian(bins, n);
                for (int v = 0; v < kVotes; ++v)
                    if (s.hit[v] && std::fabs(wrap(s.bin[v] - j->ref, n)) <= 1.5) j->hits.push_back(w - (kVotes - 1 - v) * ns);
                if (static_cast<int>(j->hits.size()) < kNeeded || jobs_.size() >= kMaxJobs) continue;
                if (std::any_of(jobs_.begin(), jobs_.end(), [&](const auto& o) {
                        return !o->dead && o->ch == static_cast<int>(k) && o->sf == sf && o->inverted == (inv == 1);
                    })) continue;
                s.hit.fill(false);
                j->ch = static_cast<int>(k);
                j->sf = sf;
                j->inverted = inv == 1;
                j->base = std::max(c.base, w - kBack * ns);
                j->floor = std::max(j->base, j->hits.front() - 3 * ns);
                j->first = j->hits.front();
                j->next = w + ns;
                jobs_.push_back(std::move(j));
                feedJob(*jobs_.back(), found);
            }
            s.score = std::max(s.score * decay, db(top / kMedian[si]));
        }
    }
}

// ------------------------------------------------------------------ one frame

void Receiver::feedJob(Job& j, std::vector<Frame>& found) {
    while (!j.dead && (j.demod ? demodulate(j, found) : track(j))) {}
}

// Follows the preamble.  True: something changed, go on; false: more samples are needed.
bool Receiver::track(Job& j) {
    const int64_t ns = j.ns();
    const double thr = j.threshold();
    if (j.pending) {
        const Sfd r = startOfFrame(j, *j.pending);
        if (r != Sfd::Rejected) return r == Sfd::Done;
    }
    while (j.next + ns <= end_) {
        const int64_t w = j.next;
        j.next += ns;
        j.floor = std::max(j.floor, j.next - kMaxPreamble * ns);
        const Best up = ratioBest(j, w, true), down = ratioBest(j, w, false);
        const bool isDown = down.ratio > thr && down.ratio > up.ratio && j.hits.size() >= 3;
        if (isDown) {                               // the strongest of up to 3 windows in a row
            if (!j.candidates++ || down.ratio > j.candRatio) j.candRatio = down.ratio, j.candAt = w;
            if (j.candidates < 3) continue;
        }
        if (j.candidates) {
            j.candidates = 0;
            const Sfd r = startOfFrame(j, j.candAt);
            if (r != Sfd::Rejected) return r == Sfd::Done;
            if (isDown) continue;
        }
        if (up.ratio > thr && std::fabs(wrap(up.bin - j.ref, j.n())) <= 2) {
            j.hits.push_back(w);
            if (j.hits.size() > 16) j.hits.erase(j.hits.begin());
            j.since = 0;
        } else if (++j.since > 6) {
            j.dead = true;
            return false;
        }
    }
    return false;
}

static void line(const std::vector<double>& x, const std::vector<double>& y, double& slope, double& at0) {      // least squares
    const double n = static_cast<double>(x.size());
    const double mx = std::accumulate(x.begin(), x.end(), 0.0) / n, my = std::accumulate(y.begin(), y.end(), 0.0) / n;
    double a = 0, b = 0;
    for (size_t i = 0; i < x.size(); ++i) a += (x[i] - mx) * (y[i] - my), b += (x[i] - mx) * (x[i] - mx);
    slope = b > 0 ? a / b : 0;
    at0 = my - slope * mx;
}

// Down-chirps near wd: carrier error, symbol boundaries, sync word and measurements.
Receiver::Sfd Receiver::startOfFrame(Job& j, int64_t wd) {
    const int n = j.n();
    const int64_t ns = j.ns();
    const auto nsd = static_cast<double>(ns);
    if (end_ < wd + 3 * ns + 4) {
        j.pending = wd;
        return Sfd::Wait;
    }
    j.pending.reset();
    const int64_t oldest = std::max(j.base, ch_[j.ch]->base);
    std::vector<int64_t> hits;
    for (int64_t w : j.hits)
        if (w >= oldest) hits.push_back(w);
    if (hits.size() > 10) hits.erase(hits.begin(), hits.end() - 10);
    if (hits.size() < 3) return Sfd::Rejected;
    std::vector<double> bu, rel, at;
    for (int64_t w : hits) bu.push_back(fracBest(j, w, true));
    for (size_t i = 0; i < hits.size(); ++i) {
        rel.push_back(wrap(bu[i] - bu.back(), n));
        at.push_back(static_cast<double>(hits[i] - wd) / nsd);
    }
    double slope = 0, icpt = std::accumulate(rel.begin(), rel.end(), 0.0) / static_cast<double>(rel.size());
    if (hits.size() >= 4) line(at, rel, slope, icpt);
    slope = std::min(0.5, std::max(-0.5, slope));
    const double bUp = positive(bu.back() + icpt, n), bDown = fracBest(j, wd, false), d = positive(bUp - bDown, n);
    double shift = positive(d / 2, n), cfo = wrap(bUp - d / 2, n);                      // two solutions: the smaller error
    const double other = wrap(bUp - d / 2 - n / 2.0, n);
    if (std::fabs(other) < std::fabs(cfo)) cfo = other, shift = positive(d / 2 + n / 2.0, n);
    double s = static_cast<double>(wd) - shift * kOs;
    // which symbol: up or down energy in the windows around
    for (int i = 0; i < 3; ++i) {
        const int64_t w = std::llround(s);
        if (w + ns + kOs > end_ || w < oldest || !(ratioBest(j, w, true).ratio > ratioBest(j, w, false).ratio)) break;
        s += nsd;
    }
    for (int i = 0; i < 3; ++i) {
        const int64_t w = std::llround(s) - ns;
        if (w - 2 * ns < oldest || !(ratioBest(j, w, false).ratio > ratioBest(j, w, true).ratio)) break;
        s -= nsd;
    }
    if (std::llround(s) - 3 * ns < oldest) return Sfd::Rejected;
    const auto fits = [&](double p) { return canAlign(j, p) && static_cast<int64_t>(std::floor(p)) - 1 >= oldest; };
    // chirp aligned with the symbols at p with its peak where the carrier error says?
    const auto confirms = [&](double p, bool up, double thr) {
        aligned(j, p, up, 2);
        const Peak k = peak(2 * n);
        return k.ratio > thr && std::fabs(wrap(k.bin / 2.0 - cfo, n)) <= 2;
    };
    // preamble: backwards from the first symbol of the sync word
    int pre = 0, miss = 0, k = 1;
    for (; fits(s - (2 + k) * nsd); ++k) {
        if (confirms(s - (2 + k) * nsd, true, 0.6 * j.threshold())) pre = k, miss = 0;
        else if (++miss >= 2) break;
    }
    pre = std::max(pre, static_cast<int>(hits.size()));
    if (miss < 2) pre = std::max(pre, static_cast<int>(std::lround((s - 2 * nsd - static_cast<double>(j.first)) / nsd)));     // began before what is kept
    // Fine carrier error, boundaries and clock drift with the aligned chirps: window i is at s + i * ns, the preamble at i <= -3, the
    // down-chirps at 0 and 1.  Up bin = cfo + eps + drift * i, down bin = cfo - eps - drift * i.
    for (int it = 0; it < 3; ++it) {
        std::vector<double> ju, du, jd, dd;
        for (int i = 1; i <= std::min(pre, 8); ++i)
            if (fits(s - (2 + i) * nsd)) ju.push_back(-2 - i);
        for (int i : {0, 1})
            if (fits(s + i * nsd)) jd.push_back(i);
        if (ju.size() < 2 || jd.empty()) break;
        const auto bin = [&](double i, bool up) {
            aligned(j, s + i * nsd, up, 8);
            peak(8 * n);
            return wrap(fracNear(8 * n, cfo, 2) - cfo, n);
        };
        for (double i : ju) du.push_back(bin(i, true));
        for (double i : jd) dd.push_back(bin(i, false));
        double drift = 0, ignored = 0, a = 0, b = 0;
        if (ju.size() >= 4) line(ju, du, drift, ignored);
        drift = std::min(0.5, std::max(-0.5, drift));
        for (size_t i = 0; i < ju.size(); ++i) a += (du[i] - drift * ju[i]) / static_cast<double>(ju.size());
        for (size_t i = 0; i < jd.size(); ++i) b += (dd[i] + drift * jd[i]) / static_cast<double>(jd.size());
        cfo += 0.5 * (a + b);
        s -= 0.5 * (a - b) * kOs;
        slope = drift;
    }
    // is it really a start of frame?
    if (!fits(s) || !fits(s + nsd)) return Sfd::Rejected;
    const double thr = 0.75 * j.threshold();
    if (!confirms(s, false, thr) && !confirms(s + nsd, false, thr)) return Sfd::Rejected;
    int seen = 0, good = 0;
    for (int i = 1; i <= std::min(pre, 8); ++i) {
        if (!fits(s - (2 + i) * nsd)) continue;
        ++seen;
        good += confirms(s - (2 + i) * nsd, true, thr);
    }
    if (seen < 3 || 2 * good < seen) return Sfd::Rejected;
    const double freq = ch_[j.ch]->freq;
    // The carrier and the symbol clock come from one crystal, so their relative errors are the same.  (Conjugated samples, those of an
    // inverted frame, turn the sign of the first one.)
    if (freq > 1e6) slope = std::min(0.5, std::max(-0.5, (j.inverted ? -cfo : cfo) * opt_.bw / freq));
    int nib[2];
    bool readable = true;
    for (int i = 0; i < 2; ++i) {
        aligned(j, s - (2 - i) * nsd, true, 8);
        const double v = positive(wrap(parabolic(peak(8 * n).bin, 8 * n) / 8 - cfo, n), n);
        nib[i] = static_cast<int>(std::lround(v / 8));
        readable &= std::fabs(v - 8 * nib[i]) <= 2.5 && nib[i] <= 15;
    }
    if (readable) j.sync = (nib[0] << 4) | nib[1];
    if (opt_.sync && j.sync != opt_.sync) {
        j.dead = true;
        return Sfd::Done;
    }
    const Channel& c = *ch_[j.ch];
    double power = 0;
    const int64_t a = std::max(static_cast<int64_t>(std::llround(s - (pre + 2) * nsd)), oldest), b = std::llround(s);
    for (int64_t i = a; i < b; ++i) power += std::norm(c.x[static_cast<size_t>(i - c.base)]);
    power /= static_cast<double>(std::max<int64_t>(1, b - a));
    std::vector<double> ratios;
    for (size_t i = hits.size() > 6 ? hits.size() - 6 : 0; i < hits.size(); ++i) ratios.push_back(ratioBest(j, hits[i], true).ratio);
    // The peak tells what is below the noise (all that passes the filter folds into the n bins), but a chirp that is not aligned has side
    // lobes that hide the noise of a strong frame: there the level tells.
    const double byLevel = (power - c.noise) / c.noise * noiseWidth_, byPeak = noiseWidth_ * std::max(median(ratios) - 1, 1e-3) / n;
    const double snr = byLevel > 4 ? byLevel : byPeak;
    j.snr = db(snr);
    j.rssi = db(snr * c.noise / noiseWidth_);
    j.s = s;
    j.cfo = j.cfo0 = cfo;
    j.rate = slope;
    j.tau = 2.25 * slope;
    j.preamble = pre;
    j.p0 = s + 2.25 * nsd;
    j.pStart = s - (pre + 2) * nsd;
    j.demod = true;
    ch_[j.ch]->search[j.inverted][j.sf - 7].until = static_cast<int64_t>(j.p0);        // the job may end before the search gets there
    j.floor = static_cast<int64_t>(std::floor(j.p0)) - ns - 4;
    return Sfd::Done;
}

bool Receiver::demodulate(Job& j, std::vector<Frame>& found) {
    const int n = j.n(), sf = j.sf;
    const bool ldro = opt_.ldro ? *opt_.ldro != 0 : autoLdro(sf, opt_.bw);
    const int cap = frameSymbols(sf, 255, 4, true, true, ldro);
    while (true) {
        const int done = static_cast<int>(j.symbols.size());
        if ((j.total >= 0 && done >= j.total) || done >= cap) {
            finish(j, j.total < 0, found);
            return false;
        }
        const double p = j.p0 + static_cast<double>(done * j.ns()) - j.tau * kOs;
        if (!canAlign(j, p)) return false;
        aligned(j, p, true, 1);
        std::complex<double> turn(1, 0);
        const std::complex<double> step = std::polar(1.0, -2 * kPi * j.cfo / n);
        for (int i = 0; i < n; ++i) {
            const auto tr = static_cast<float>(turn.real()), ti = static_cast<float>(turn.imag()), re = zr_[i], im = zi_[i];
            zr_[i] = re * tr - im * ti;
            zi_[i] = re * ti + im * tr;
            turn = {turn.real() * step.real() - turn.imag() * step.imag(), turn.real() * step.imag() + turn.imag() * step.real()};
        }
        j.at.push_back(p);
        j.cfos.push_back(static_cast<float>(j.cfo));
        const int k = peak(n).bin, l = (k + n - 1) % n, r = (k + 1) % n;
        float sum = 0;
        for (float v : pw_) sum += v;
        const double noise = std::max((static_cast<double>(sum) - pw_[l] - pw_[k] - pw_[r]) / (n - 3), 1e-30), ratio = pw_[k] / noise;
        const std::complex<double> zl(zr_[l], zi_[l]), zc(zr_[k], zi_[k]), zr(zr_[r], zi_[r]), den = 2.0 * zc - zl - zr, num = zl - zr;
        const double dd = std::norm(den);
        const double e = dd > 1e-30 ? std::min(0.5, std::max(-0.5, (num.real() * den.real() + num.imag() * den.imag()) / dd)) : 0;
        j.cfo += kTrackAlpha * e;
        j.rate += kTrackBeta * e;
        j.tau += j.rate;
        j.symbols.push_back(k);
        j.ratios.push_back(ratio);
        j.floor = std::max(j.floor, static_cast<int64_t>(std::floor(p)) - j.ns() - 4);
        j.low = ratio < 0.9 * j.threshold() ? j.low + 1 : 0;
        if (done + 1 == 8) {
            const std::optional<Coded> h = decodeSymbols(j.symbols, sf, ldro);
            if (h && h->headerOk) j.total = h->symbols;
        }
        if (j.total < 0 && done + 1 > 8 && j.low >= 3) {
            finish(j, true, found);
            return false;
        }
    }
}

void Receiver::finish(Job& j, bool energyEnd, std::vector<Frame>& found) {
    const auto n = static_cast<double>(j.symbols.size()), ns = static_cast<double>(j.ns());
    while (energyEnd && j.symbols.size() > 8 && j.ratios[j.symbols.size() - 1] < 0.9 * j.threshold()) j.symbols.pop_back();
    Frame f;
    f.channel = j.ch;
    f.sf = j.sf;
    f.preamble = j.preamble;
    f.freqHz = ch_[j.ch]->freq;
    f.inverted = j.inverted;
    f.sync = j.sync;
    f.cfoHz = (j.inverted ? -1 : 1) * j.cfo0 * opt_.bw / j.n();
    f.snrDb = j.snr;
    f.rssiDb = j.rssi;
    f.clockPpm = j.rate / j.n() * 1e6;
    f.start = j.pStart;
    f.end = j.p0 + n * ns;
    f.t = now_ - (static_cast<double>(end_) - j.pStart) / outRate_ - delay_;
    f.durationMs = (j.preamble + 4.25 + static_cast<double>(j.symbols.size())) * ns / outRate_ * 1000;
    f.coded = decodeSymbols(j.symbols, j.sf, opt_.ldro ? *opt_.ldro != 0 : autoLdro(j.sf, opt_.bw));
    f.sfd = j.s;
    f.data = j.p0;
    f.tauBins = j.tau;
    f.rate = j.rate;
    j.at.resize(j.symbols.size());
    j.cfos.resize(j.symbols.size());
    f.at = std::move(j.at);
    f.cfo = std::move(j.cfos);
    f.symbols = std::move(j.symbols);
    const Channel& c = *ch_[j.ch];
    const int64_t a = std::max(c.base, static_cast<int64_t>(f.start) - j.ns()), b = std::min(end_, static_cast<int64_t>(f.end) + j.ns());
    if (b > a) f.iq = std::make_shared<Samples>(pack(&c.x[static_cast<size_t>(a - c.base)], static_cast<size_t>(b - a), a));
    found.push_back(std::move(f));
    j.dead = true;
}

// ------------------------------------------------------------------ which frames are real

// A strong frame also looks a little like other SFs or channels: what overlaps with a decoded frame and has no valid header itself, or
// repeats its bytes with less signal, is a ghost.  A frame without a valid header waits until nothing else is being received there.
void Receiver::judge(std::vector<Frame>& found, std::vector<Frame>& out) {
    const size_t from = out.size();
    std::stable_sort(found.begin(), found.end(), [](const Frame& a, const Frame& b) { return a.snrDb > b.snrDb; });
    const auto remember = [this](const Frame& f, bool header) {
        recent_.push_back({f.sf, f.channel, header, f.inverted, header ? f.coded->payload : Bytes{}, f.start, f.end});
        if (recent_.size() > 64) recent_.pop_front();
    };
    for (Frame& f : found) {
        if (!f.coded || !f.coded->headerOk) {
            doubtful_.push_back(std::move(f));
            continue;
        }
        if (std::any_of(recent_.begin(), recent_.end(), [&f](const Recent& r) {
                return r.header && r.sf == f.sf && r.inverted == f.inverted && r.channel != f.channel && r.payload == f.coded->payload &&
                       std::fabs(r.start - f.start) < 2 * (kOs << f.sf);
            })) continue;
        remember(f, true);
        out.push_back(std::move(f));
    }
    std::vector<Frame> wait;
    for (Frame& f : doubtful_) {
        if (std::any_of(recent_.begin(), recent_.end(), [&f](const Recent& r) { return r.channel == f.channel && r.start < f.end && f.start < r.end; })) continue;
        if (std::any_of(jobs_.begin(), jobs_.end(), [&f](const auto& j) { return j->ch == f.channel && j->demod && j->pStart < f.end; })) {
            wait.push_back(std::move(f));
            continue;
        }
        remember(f, false);
        out.push_back(std::move(f));
    }
    doubtful_ = std::move(wait);
    for (size_t i = from; i < out.size(); ++i) {
        Channel& c = *ch_[out[i].channel];
        ++c.frames;
        c.lastT = out[i].t;
        c.lastSf = out[i].sf;
        c.lastSnr = out[i].snrDb;
    }
}

const std::vector<cf>& Receiver::kept(int channel) const { return ch_[static_cast<size_t>(channel)]->x; }

int Receiver::receiving(int channel, double* grid, bool* inverted) const {
    for (const auto& j : jobs_) {
        if (j->ch != channel || !j->demod) continue;
        if (grid) *grid = j->p0 - j->tau * kOs;
        if (inverted) *inverted = j->inverted;
        return j->sf;
    }
    return 0;
}

std::vector<ChannelState> Receiver::channels() const {
    std::vector<ChannelState> out;
    for (size_t k = 0; k < ch_.size(); ++k) {
        const Channel& c = *ch_[k];
        ChannelState s;
        s.freqHz = c.freq;
        s.inSpan = c.live;
        s.receivingSf = receiving(static_cast<int>(k));
        s.frames = c.frames;
        s.noiseDb = db(c.noise);
        s.levelDb = db(c.level);
        s.busy = c.busy;
        s.lastT = c.lastT;
        s.lastSf = c.lastSf;
        s.lastSnr = c.lastSnr;
        double first = 0, second = 0;
        for (int sf : opt_.sfs) {
            const double v = s.score[sf - 7] = std::max(c.search[0][sf - 7].score, c.search[1][sf - 7].score);
            if (v > first) second = first, first = v, s.bestSf = sf;
            else second = std::max(second, v);
        }
        const auto unit = [](double v) { return std::min(1.0, std::max(0.0, v)); };
        s.confidence = unit((first - 3) / 9) * unit((first - second) / 4);
        if (first < 4) s.bestSf = 0, s.confidence = 0;
        if (s.receivingSf) s.bestSf = s.receivingSf, s.confidence = 1;
        out.push_back(s);
    }
    return out;
}

// ------------------------------------------------------------------ to look at what was received

Samples pack(const cf* x, size_t n, int64_t from) {
    const float* in = reinterpret_cast<const float*>(x);
    float top = 1e-9f;
    for (size_t i = 0; i < 2 * n; ++i) top = std::max(top, std::fabs(in[i]));
    Samples s;
    s.from = from;
    s.scale = top / 32000;
    s.v.resize(2 * n);
    const float k = 1 / s.scale;
    for (size_t i = 0; i < 2 * n; ++i) s.v[i] = static_cast<int16_t>(in[i] * k);
    return s;
}

std::vector<float> symbolPower(const Samples& s, double p, int sf, bool inverted, bool up, double cfoBins) {
    const int n = 1 << sf;
    const double at = p - static_cast<double>(s.from), fl = std::floor(at), mu = at - fl;
    const auto w0 = static_cast<float>(-mu * (mu - 1) * (mu - 2) / 6), w1 = static_cast<float>((mu + 1) * (mu - 1) * (mu - 2) / 2);
    const auto w2 = static_cast<float>(-(mu + 1) * mu * (mu - 2) / 2), w3 = static_cast<float>((mu + 1) * mu * (mu - 1) / 6);
    std::vector<cf> x(static_cast<size_t>(kOs * n));
    for (int i = 0; i < n; ++i) {
        const int64_t k = static_cast<int64_t>(fl) + kOs * i;
        x[static_cast<size_t>(kOs * i)] = w0 * s.at(k - 1) + w1 * s.at(k) + w2 * s.at(k + 1) + w3 * s.at(k + 2);
    }
    std::vector<float> re, im;
    dechirp(x.data(), chirp(sf), inverted, up, 1, re, im);
    for (int i = 0; i < n; ++i) {
        const double a = -2 * kPi * std::remainder(cfoBins * i / n, 1.0);
        const cf z = cf(re[i], im[i]) * cf(static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a)));
        re[i] = z.real();
        im[i] = z.imag();
    }
    SplitFft(n).forward(re, im);
    for (int i = 0; i < n; ++i) re[i] = re[i] * re[i] + im[i] * im[i];
    return re;
}

Image chirpImage(const Samples& s, int sf, const ImageOptions& o) {
    static constexpr int kDiv[] = {16, 12, 8}, kOverlap[] = {4, 8, 16}, kPad[] = {2, 4, 4};
    const int64_t ns = static_cast<int64_t>(kOs) << sf, from = std::min(std::max<int64_t>(o.from, 0), s.size());
    const int64_t n = std::max<int64_t>(0, (o.to < 0 ? s.size() : std::min(o.to, s.size())) - from);
    Image g;
    g.win = std::max(16, static_cast<int>(ns) / kDiv[o.res]);
    g.hop = std::max(1, g.win / kOverlap[o.res]);
    int nfft = 1;
    while (nfft < g.win * kPad[o.res]) nfft *= 2;
    nfft = std::min(nfft, 4096);
    if (n > g.win + static_cast<int64_t>(o.maxCols - 1) * g.hop) g.hop = static_cast<int>((n - g.win + o.maxCols - 2) / (o.maxCols - 1));
    g.cols = 1 + static_cast<int>(std::max<int64_t>(0, n - g.win) / g.hop);
    const int bins = nfft / kOs, join = std::max(1, bins / o.maxRows);
    g.rows = bins / join;
    std::vector<float> hann(static_cast<size_t>(g.win)), db(static_cast<size_t>(g.rows) * static_cast<size_t>(g.cols));
    double sum = 0;
    for (int i = 0; i < g.win; ++i) sum += hann[i] = static_cast<float>(0.5 - 0.5 * std::cos(2 * kPi * i / (g.win - 1)));
    std::vector<cf> down;                           // conjugated chirp at the rate of the samples
    if (o.dechirp)
        for (int64_t i = 0; i < ns; ++i) {
            const double t = static_cast<double>(i) / static_cast<double>(ns), a = -kPi * (1 << sf) * (t * t - t);
            down.emplace_back(static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a)));
        }
    SplitFft fft(nfft);
    std::vector<float> re, im;
    for (int c = 0; c < g.cols; ++c) {
        re.assign(static_cast<size_t>(nfft), 0.f);
        im = re;
        for (int i = 0; i < g.win; ++i) {
            const int64_t k = from + static_cast<int64_t>(c) * g.hop + i;
            cf x = s.at(k) * hann[i];
            if (o.dechirp) x = (o.inverted ? std::conj(x) : x) * down[static_cast<size_t>(((k - (o.split >= 0 && k >= o.split ? o.after : o.grid)) % ns + ns) % ns)];
            re[i] = x.real();
            im[i] = x.imag();
        }
        fft.forward(re, im);
        for (int r = 0; r < g.rows; ++r) {
            float top = 0;
            for (int i = r * join; i < (r + 1) * join; ++i) {
                const auto p = [&](int k) { return re[k] * re[k] + im[k] * im[k]; };
                // the tones of a dechirped symbol are at f or at f - bandwidth: both halves of the spectrum fall on each other
                top = std::max(top, o.dechirp ? p(i) + p(i + bins) : p((i - bins / 2 + nfft) % nfft));
            }
            db[static_cast<size_t>(r) * static_cast<size_t>(g.cols) + c] = static_cast<float>(10 * std::log10(top / (sum * sum) + 1e-20));
        }
    }
    g.lo = o.lo;
    g.hi = o.hi;
    if (!(o.hi > o.lo)) {
        std::vector<float> some;
        for (size_t i = 0; i < db.size(); i += 1 + db.size() / 400000) some.push_back(db[i]);
        std::nth_element(some.begin(), some.begin() + static_cast<std::ptrdiff_t>(some.size() / 2), some.end());
        g.lo = some[some.size() / 2] + 4.0;
        g.hi = std::max<double>(*std::max_element(db.begin(), db.end()), g.lo + 1);
    }
    g.v.resize(db.size());
    for (size_t i = 0; i < db.size(); ++i) g.v[i] = static_cast<uint8_t>(std::min(255.0, std::max(0.0, (db[i] - g.lo) / (g.hi - g.lo) * 255)));
    return g;
}

}  // namespace sdr::lora
