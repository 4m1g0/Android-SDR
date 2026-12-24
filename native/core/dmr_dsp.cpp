#include "dmr_dsp.h"

#include <algorithm>
#include <cmath>

namespace sdr::dmr {

constexpr int kFs2 = 32000;                                 // after decimation
constexpr int kTaps2 = 65;
constexpr float kThr = 0.87f, kThrKnown = 0.62f;            // normalised correlation for a sync word anywhere, and where one is expected
constexpr int kMaxMiss = 8, kSure = 3;

// Data sync words of TS 102 361-1 table 9.2: +-1 for symbols of +-3.  A voice word is the data word negated.
static const std::array<std::array<float, 24>, kKinds>& templates() {
    static const auto tpl = [] {
        const uint64_t words[kKinds] = {0xDFF57D75DF5D, 0xD5D7F77FD757, 0xF7FDD5DDFD55, 0xD7557F5FF7F5, 0xDD7FF5D757DD};
        std::array<std::array<float, 24>, kKinds> t{};
        for (size_t k = 0; k < kKinds; ++k)
            for (size_t i = 0; i < 24; ++i) t[k][i] = words[k] >> (47 - 2 * i) & 1 ? -1.f : 1.f;
        return t;
    }();
    return tpl;
}

static std::vector<float> firwinHamming(int n, double cutoff, double fs) {
    std::vector<double> h(static_cast<size_t>(n));
    double sum = 0;
    for (int i = 0; i < n; ++i) {
        const double t = i - (n - 1) / 2.0, a = 2 * kPi * cutoff / fs * t;
        sum += h[static_cast<size_t>(i)] = (t == 0 ? 1 : std::sin(a) / a) * (0.54 - 0.46 * std::cos(2 * kPi * i / (n - 1)));
    }
    std::vector<float> out;
    for (double v : h) out.push_back(static_cast<float>(v / sum));
    return out;
}

static std::vector<double> rrcTaps(int sps, int span, double beta) {     // unit gain at 0 Hz, 2 * span * sps + 1 taps
    std::vector<double> h;
    double sum = 0;
    for (int i = -span * sps; i <= span * sps; ++i) {
        const double t = static_cast<double>(i) / sps, x = 4 * beta * t;
        double v;
        if (i == 0) v = 1 - beta + 4 * beta / kPi;
        else if (std::fabs(std::fabs(x) - 1) < 1e-9)
            v = beta / std::sqrt(2) * ((1 + 2 / kPi) * std::sin(kPi / (4 * beta)) + (1 - 2 / kPi) * std::cos(kPi / (4 * beta)));
        else v = (std::sin(kPi * t * (1 - beta)) + x * std::cos(kPi * t * (1 + beta))) / (kPi * t * (1 - x * x));
        h.push_back(v);
        sum += v;
    }
    for (double& v : h) v /= sum;
    return h;
}

// ------------------------------------------------------------------ demodulator

Demod::Demod(double fs, double offsetHz) : fs_(std::llround(fs)), off_(std::llround(offsetHz)) {
    if (fs_ < 2 * kFs2 || fs_ > 40'000'000 || 2 * std::llabs(off_) > fs_ - 12500) return;
    int up = 1;                                             // fs * up / down = 32 kHz, or the nearest to it with up <= 64
    double bad = 1;
    for (int u = 1; u <= 64; ++u) {
        const double r = static_cast<double>(fs_) * u / kFs2, e = std::fabs(r - std::nearbyint(r)) / r;
        if (e < bad - 1e-12) bad = e, up = u;
    }
    const int down = static_cast<int>(std::llround(static_cast<double>(fs_) * up / kFs2));
    int n2 = down / up > 32 ? 512 : 1024;                   // samples at 32 kHz per chunk, a multiple of up
    n2 = (n2 + up - 1) / up * up;
    chunk_ = static_cast<size_t>(n2 / up) * static_cast<size_t>(down);
    dec_ = Resampler<cf>(firwinKaiser(static_cast<int>(7.4 * down) | 1, 13500, 5.0, static_cast<double>(fs_) * up), up, down);
    rrc_ = Resampler<float>(rrcTaps(kSps, 5, 0.2), 3, 1);
    wide_ = firwinHamming(kTaps2, 7000, kFs2);
    narrow_ = firwinHamming(kTaps2, 4700, kFs2);
    hist_.assign(kTaps2 - 1, cf{});
    for (int64_t i = 0; i < 1024; ++i) {
        const double p = -2 * kPi * static_cast<double>(off_ * i % fs_) / static_cast<double>(fs_);
        nco_.emplace_back(static_cast<float>(std::cos(p)), static_cast<float>(std::sin(p)));
    }
    valid_ = true;
}

void Demod::process(const cf* iq, std::vector<float>& hz) {
    mix_.resize(chunk_);
    for (size_t a = 0; a < chunk_; a += 1024) {
        const double p = -2 * kPi * static_cast<double>((off_ % fs_) * pos_ % fs_) / static_cast<double>(fs_);
        const float cr = static_cast<float>(std::cos(p)), ci = static_cast<float>(std::sin(p));
        const size_t m = std::min<size_t>(1024, chunk_ - a);
        const float *x = reinterpret_cast<const float*>(iq + a), *o = reinterpret_cast<const float*>(nco_.data());
        float* y = reinterpret_cast<float*>(&mix_[a]);
        for (size_t i = 0; i < m; ++i) {
            const float wr = o[2 * i] * cr - o[2 * i + 1] * ci, wi = o[2 * i] * ci + o[2 * i + 1] * cr;
            y[2 * i] = x[2 * i] * wr - x[2 * i + 1] * wi;
            y[2 * i + 1] = x[2 * i] * wi + x[2 * i + 1] * wr;
        }
        pos_ = (pos_ + static_cast<int64_t>(m)) % fs_;      // the phase repeats after fs samples
    }
    dec_.process(mix_.data(), chunk_, z_);
    const size_t n = z_.size();
    const float shift = locked ? afc : 0.f;
    if (shift != 0) {
        const double w = 2 * kPi * static_cast<double>(shift) / kFs2;
        for (size_t i = 0; i < n; ++i) {
            const double p = phase_ + w * static_cast<double>(i + 1);
            const float c = static_cast<float>(std::cos(p)), s = static_cast<float>(-std::sin(p)), re = z_[i].real(), im = z_[i].imag();
            z_[i] = {re * c - im * s, re * s + im * c};
        }
        phase_ = std::fmod(phase_ + w * static_cast<double>(n), 2 * kPi);
    }
    hist_.insert(hist_.end(), z_.begin(), z_.end());
    const std::vector<float>& h = locked ? narrow_ : wide_;
    f_.resize(n);
    power = 0;
    for (size_t i = 0; i < n; ++i) {
        const float* x = reinterpret_cast<const float*>(&hist_[i]);
        float re = 0, im = 0;
        for (size_t k = 0; k < kTaps2; ++k) re += h[k] * x[2 * k], im += h[k] * x[2 * k + 1];
        power += static_cast<double>(re * re + im * im);
        const float a = std::atan2(im * last_.real() - re * last_.imag(), re * last_.real() + im * last_.imag());
        last_ = {re, im};
        f_[i] = std::clamp(a * static_cast<float>(kFs2 / (2 * kPi)) + shift, -7000.f, 7000.f);
    }
    power /= static_cast<double>(n);
    hist_.erase(hist_.begin(), hist_.end() - (kTaps2 - 1));
    rrc_.process(f_.data(), n, y_);
    hz.insert(hz.end(), y_.begin(), y_.end());
}

// ------------------------------------------------------------------ bursts

static float slice(float u) { return (u >= 0 ? 1.f : -1.f) * (std::fabs(u) >= 2 ? 3.f : 1.f); }

static void toBits(const float* u, size_t n, uint8_t* out) {
    for (size_t i = 0; i < n; ++i) out[2 * i] = u[i] < 0, out[2 * i + 1] = std::fabs(u[i]) >= 2;
}

std::array<uint8_t, 196> Burst::info() const {
    std::array<uint8_t, 196> x{};
    std::copy(bits.begin(), bits.begin() + 98, x.begin());
    std::copy(bits.begin() + 166, bits.end(), x.begin() + 98);
    return x;
}

void Framer::correlate(int64_t a, size_t n) {
    rho_.assign(kKinds * n, 0.f);
    const int64_t i0 = a - base_;
    if (i0 < 0 || i0 + 23 * kSps + static_cast<int64_t>(n) > static_cast<int64_t>(y_.size())) return;
    sum_.assign(n, 0.f);
    energy_.assign(n, 0.f);
    const auto& tpl = templates();
    for (size_t s = 0; s < 24; ++s) {
        const float* w = &y_[static_cast<size_t>(i0) + s * kSps];
        for (size_t i = 0; i < n; ++i) sum_[i] += w[i], energy_[i] += w[i] * w[i];
        for (size_t k = 0; k < kKinds; ++k) {
            const float c = tpl[k][s];
            float* r = &rho_[k * n];
            for (size_t i = 0; i < n; ++i) r[i] += c * w[i];
        }
    }
    for (size_t i = 0; i < n; ++i) energy_[i] = 1.f / std::sqrt(24.f * std::max(energy_[i] - sum_[i] * sum_[i] / 24.f, 1.f));
    for (size_t k = 0; k < kKinds; ++k)
        for (size_t i = 0; i < n; ++i) rho_[k * n + i] *= energy_[i];
}

void Framer::feed(const std::vector<float>& hz, std::vector<Burst>& out) {
    y_.insert(y_.end(), hz.begin(), hz.end());
    const int64_t cut = std::max<int64_t>(0, std::min<int64_t>(static_cast<int64_t>(y_.size()) - 2 * kBurst, scan_ - base_ - kBurst / 2));
    y_.erase(y_.begin(), y_.begin() + cut);
    base_ += cut;
    run(out);
    float o = 0;
    int n = 0;
    for (const Track& t : tracks_)
        if (t.miss < 3) o += t.o, ++n;
    dem_.locked = n > 0;
    if (n) dem_.afc = std::clamp(o / static_cast<float>(n), -3000.f, 3000.f);
}

void Framer::run(std::vector<Burst>& out) {
    const int64_t end = base_ + static_cast<int64_t>(y_.size()) - (24 + 54 + 12) * kSps - 24;      // the burst and the next CACH are complete before here
    if (end <= scan_) return;
    const size_t m = static_cast<size_t>(end - scan_), n = m + 20;
    correlate(scan_ - 10, n);
    scanRho_.swap(rho_);                                    // expected() correlates too
    best_.assign(n, 0.f);
    for (size_t k = 0; k < kKinds; ++k)
        for (size_t i = 0; i < n; ++i) best_[i] = std::max(best_[i], std::fabs(scanRho_[k * n + i]));
    for (size_t i = 0; i < m; ++i) {
        const auto w = best_.begin() + static_cast<std::ptrdiff_t>(i);
        if (w[10] <= kThr || std::max_element(w, w + 21) != w + 10) continue;
        const int64_t p = scan_ + static_cast<int64_t>(i);
        expected(p - 60, out);
        size_t k = 0;
        for (size_t j = 1; j < kKinds; ++j)
            if (std::fabs(scanRho_[j * n + i + 10]) > std::fabs(scanRho_[k * n + i + 10])) k = j;
        found(p, static_cast<Kind>(k), scanRho_[k * n + i + 10] > 0 ? 1 : -1, out);
    }
    scan_ = end;
    expected(end - 60, out);
}

// Handles the bursts that the tracks expect to have their centre before limit.
void Framer::expected(int64_t limit, std::vector<Burst>& out) {
    for (;;) {
        size_t i = tracks_.size();
        for (size_t j = 0; j < tracks_.size(); ++j)
            if (tracks_[j].p + kBurst <= limit && (i == tracks_.size() || tracks_[j].p < tracks_[i].p)) i = j;
        if (i == tracks_.size()) return;
        Track& t = tracks_[i];
        t.p += kBurst;
        constexpr size_t n = 33;
        correlate(t.p - 16, n);
        size_t top = 0;
        for (size_t j = 1; j < rho_.size(); ++j)
            if (std::fabs(rho_[j]) > std::fabs(rho_[top])) top = j;
        // Unlike Python: bursts B to F carry no sync word, and some look a little like one, which cost 120 ms of voice.
        const float thr = t.vc >= 0 && t.vc < 5 ? kThr : kThrKnown;
        const bool sync = top / n == static_cast<size_t>(t.kind) && std::fabs(rho_[top]) > thr;
        burst(t, sync ? (rho_[top] > 0 ? 1 : -1) : 0, sync ? t.p - 16 + static_cast<int64_t>(top % n) : t.p, out);
        if (t.miss >= kMaxMiss) {
            lost.push_back(t.slot);
            tracks_.erase(tracks_.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }
}

void Framer::found(int64_t p, Kind kind, int sign, std::vector<Burst>& out) {
    for (size_t i = 0; i < tracks_.size();) {
        Track& t = tracks_[i];
        int64_t d = (p - t.p + kBurst / 2) % kBurst;
        d = (d < 0 ? d + kBurst : d) - kBurst / 2;
        if (std::llabs(d) <= 60 && kind == t.kind) {
            if (p - t.p > kBurst / 2) {
                t.p = p;
                burst(t, sign, p, out);
            }
            return;
        }
        if (std::llabs(d) < 125 * kSps) {                   // overlaps a slot that is being followed
            if (t.miss < 2) return;
            lost.push_back(t.slot);
            tracks_.erase(tracks_.begin() + static_cast<std::ptrdiff_t>(i));
        } else {
            ++i;
        }
    }
    float o = 0, g = 0;
    for (int i = 0; i < 24; ++i) {
        const float v = at(p + i * kSps);
        o += v / 24;
        g += templates()[kind][static_cast<size_t>(i)] * static_cast<float>(sign) * v / 72;
    }
    if (!(g > 0.55f * kUnitHz && g < 1.6f * kUnitHz) || std::fabs(o) > 2800 || kind == kRC) return;
    if (tracks_.size() >= 2) {
        const size_t old = tracks_[1].miss > tracks_[0].miss ? 1 : 0;
        lost.push_back(tracks_[old].slot);
        tracks_.erase(tracks_.begin() + static_cast<std::ptrdiff_t>(old));
    }
    Track t{};
    t.kind = kind, t.p = p, t.o = o, t.g = g, t.serial = ++serial_;
    tracks_.push_back(t);
    burst(tracks_.back(), sign, p, out);
}

void Framer::burst(Track& t, int sign, int64_t p, std::vector<Burst>& out) {
    float o = t.o, g = t.g;
    if (sign) {                                             // the sync word gives offset and deviation
        float o1 = 0, g1 = 0;
        for (int i = 0; i < 24; ++i) {
            const float v = at(p + i * kSps);
            o1 += v / 24;
            g1 += templates()[t.kind][static_cast<size_t>(i)] * static_cast<float>(sign) * v / 72;
        }
        if (g1 > 0.5f * kUnitHz && g1 < 1.7f * kUnitHz && std::fabs(o1 - o) < 900) o = (o + o1) / 2, g = (g + g1) / 2;
    }
    const int64_t p0 = p - 54 * kSps;
    int d = -5;
    float least = 0;
    for (int j = -5; j <= 5; ++j) {                         // timing with the least symbol error
        float e = 0;
        for (int i = 0; i < 132; ++i) {
            const float u = (at(p0 + j + i * kSps) - o) / g, r = u - slice(u);
            e += r * r;
        }
        if (j == -5 || e < least) least = e, d = j;
    }
    if (!sign) d = std::clamp(d, -1, 1);
    std::array<float, 132> v, dec;
    float vm = 0, dm = 0;
    for (size_t i = 0; i < 132; ++i) {
        v[i] = at(p0 + d + static_cast<int64_t>(i) * kSps);
        dec[i] = slice((v[i] - o) / g);
        vm += v[i] / 132, dm += dec[i] / 132;
    }
    float cv = 0, cc = 0;
    for (size_t i = 0; i < 132; ++i) cv += (dec[i] - dm) * v[i], cc += (dec[i] - dm) * (dec[i] - dm);
    const float g2 = cv / std::max(cc, 1.f);                // 0 when the carrier has just gone
    if (g2 > 0.5f * kUnitHz && g2 < 1.7f * kUnitHz) o = vm - g2 * dm, g = g2;
    Burst b;
    float e = 0;
    for (size_t i = 0; i < 132; ++i) {
        const float u = (v[i] - o) / g, r = u - slice(u);
        e += r * r;
        b.sym[i] = u * static_cast<float>(pol_);
    }
    b.t = static_cast<double>(p0) / kFsy;
    b.kind = t.kind;
    toBits(b.sym.data(), 132, b.bits.data());
    b.sync = sign != 0;
    b.offset = o, b.dev = g * 3, b.evm = std::sqrt(e / 132);
    const bool good = classify(t, sign, b);
    if (t.good < kSure) t.good = good && b.evm < 0.54f ? t.good + 1 : 0;       // noise folds to 0.58, a signal with 5 % of wrong bits to 0.5
    b.sure = t.good >= kSure;
    if (good) {
        t.miss = 0;
        t.p = p + d;
        t.o += 0.5f * (o - t.o);
        t.g += 0.5f * (g - t.g);
    } else {
        ++t.miss;
    }
    if (t.kind == kBS) {
        cach(t, p + d, o, g, b, good);
    } else if (t.kind != kMS) {
        t.slot = t.kind == kTS1 ? 1 : 2;
    } else if (!t.slot) {
        t.slot = 1;
        for (const Track& x : tracks_)
            if (&x != &t && x.slot == 1) t.slot = 2;
    }
    b.slot = t.slot;
    if (t.slot && (good || b.voice >= 0)) {
        if (b.cc < 0) b.cc = t.cc;
        out.push_back(b);
    }
}

void Framer::polarity(int evidence) {
    evidence_ = std::min(8, evidence_ + evidence);
    if (evidence_ > -4) return;
    pol_ = -pol_, evidence_ = 0;
    for (Track& t : tracks_) t.vc = -1;
}

// The two halves of a field around the sync word: bits a .. a + n - 1 and b .. b + n - 1.
static uint32_t field(const uint8_t* x, int a, int b, int n) { return toInt(x + a, n) << n | toInt(x + b, n); }

bool Framer::classify(Track& t, int sign, Burst& b) {
    const uint8_t* x = b.bits.data();
    std::array<uint8_t, 264> flip;                          // the same with the spectrum inverted
    std::array<float, 132> neg;
    for (size_t i = 0; i < 132; ++i) neg[i] = -b.sym[i];
    toBits(neg.data(), 132, flip.data());
    uint32_t st = field(x, 98, 156, 10);
    const int se = golay20().decode(st);
    if (sign) {
        if (sign * pol_ < 0) {
            uint32_t alt = field(flip.data(), 98, 156, 10);
            const int ae = golay20().decode(alt);
            const bool due = t.vc == 5 && !t.miss;          // unlike Python: burst A comes now, and 0.5 % of them pass the next test
            if (!due && (ae == 0 || ae == 1)) {             // a data burst if the spectrum were inverted
                polarity(-2);
                return false;
            }
            b.voice = t.vc = 0;
            return true;
        }
        polarity(se == 0 || se == 1 ? 1 : -1);
        t.vc = -1;
        if (se < 0) return false;
        data(t, b, st, se);
        return true;
    }
    const bool slotType = (se == 0 || se == 1) && static_cast<int>(st >> 16) == t.cc;
    uint32_t w = field(x, 108, 148, 8);
    const int ee = qr16().decode(w), cc = static_cast<int>(w >> 12);
    if (t.vc >= 0) {
        t.vc = (t.vc + 1) % 6;
        b.voice = t.vc;
        if (t.vc && ee >= 0 && (cc == t.cc || (t.cc < 0 && ee <= 1))) {
            polarity(1);
            t.cc = b.cc = cc;
            b.lcss = w >> 9 & 3, b.emb = true;
            b.errs += ee, b.nbits += 16;
            return true;
        }
        if (slotType) {                                     // the call ended and its terminator lost the sync word
            t.vc = b.voice = -1;
            data(t, b, st, se);
            return true;
        }
        if (t.miss >= 5) t.vc = b.voice = -1;
        return false;
    }
    if (slotType) {
        data(t, b, st, se);
        return true;
    }
    uint32_t inv = field(flip.data(), 108, 148, 8);
    const int ie = qr16().decode(inv);
    if (ie == 0 || ie == 1) polarity(-1);
    return false;
}

void Framer::data(Track& t, Burst& b, uint32_t st, int errs) {
    b.cc = static_cast<int>(st >> 16), b.dt = st >> 12 & 15;
    b.errs += errs, b.nbits += 20;
    if (errs <= 1 || t.cc < 0) t.cc = b.cc;
}

// The CACH before the burst names its slot, the one after it the other slot.
void Framer::cach(Track& t, int64_t p, float o, float g, Burst& b, bool good) {
    for (int j = 0; j < 2; ++j) {
        const int64_t q = p + (j ? 78 : -66) * kSps;
        float u[12];
        uint8_t x[24];
        for (int i = 0; i < 12; ++i) u[i] = (at(q + i * kSps) - o) / g * static_cast<float>(pol_);
        toBits(u, 12, x);
        const Cach c = cachDecode(x);
        if (good) t.votes = std::clamp(t.votes + (c.tc ^ j ? 1 : -1) * (c.errs ? 1 : 2), -9, 9);
        b.cach[static_cast<size_t>(j)] = {static_cast<double>(q) / (kBurst / 2), c};
    }
    b.ncach = 2;
    int v = t.votes;
    for (const Track& x : tracks_)
        if (&x != &t && x.kind == kBS) v -= x.votes;
    if (v) t.slot = v > 0 ? 2 : 1;
}

}  // namespace sdr::dmr
