// Meteor-M LRPT: port of websdr/apps/sat/lrpt (web-sdr, GPL-3.0-or-later).
// IQ -> 4 samples per symbol -> matched filter -> carrier (4th power) -> timing -> soft symbols -> synchronism of the frame, that also says the
// phase and the differential code -> Viterbi -> Reed-Solomon -> packets -> JPEG blocks -> one image per channel (APID 64 to 69).
#include "sat_lrpt.h"

#include <numeric>

#include "sat_decoders.h"

namespace sdr::sat {

// ------------------------------------------------------------------ timing

Timing::Timing(bool oqpsk, const std::vector<double>& mf) : oqpsk_(oqpsk) {
    // phase of the timing tone of the ideal signal
    const int n = static_cast<int>(mf.size()), c = n - 1;
    std::vector<double> g(2 * n - 1, 0);
    for (int i = 0; i < n; ++i)
        for (int k = 0; k < n; ++k) g[i + k] += mf[i] * mf[k];
    double m[kSps] = {};
    for (int ph = 0; ph < kSps; ++ph)
        for (int k = -12; k <= 12; ++k)
            for (int q = 0; q < 2; ++q) {
                const int j = ph - kSps * k - (q && oqpsk ? kSps / 2 : 0) + c;
                if (j >= 0 && j < 2 * n - 1) m[ph] += (q && oqpsk ? -1 : 1) * g[j] * g[j];
            }
    bias_ = -std::atan2(m[3] - m[1], m[0] - m[2]) / (2 * kPi);
}

void Timing::reset() {
    started_ = false;
    period_ = kSps;
    b0_ = 0;
    buf_.clear();
}

cf Timing::at(double pos) const {                   // cubic interpolation
    const int64_t i = static_cast<int64_t>(std::floor(pos));
    const float mu = static_cast<float>(pos - static_cast<double>(i));
    const cf* b = &buf_[static_cast<size_t>(i - b0_ - 1)];
    return b[0] * (-mu * (mu - 1) * (mu - 2) / 6) + b[1] * ((mu + 1) * (mu - 1) * (mu - 2) / 2) + b[2] * (-(mu + 1) * mu * (mu - 2) / 2) +
           b[3] * ((mu + 1) * mu * (mu - 1) / 6);
}

void Timing::feed(const cf* y, int64_t n0, std::vector<float>& re, std::vector<float>& im) {
    if (buf_.empty()) b0_ = n0;
    buf_.insert(buf_.end(), y, y + kLoopBlock);
    float m[kSps] = {};                             // n0 is a multiple of 4
    for (int i = 0; i < kLoopBlock; i += kSps)
        for (int k = 0; k < kSps; ++k) {
            const float a = y[i + k].real(), b = y[i + k].imag();
            m[k] += oqpsk_ ? a * a - b * b : a * a + b * b;
        }
    double tau = -std::atan2(m[3] - m[1], m[0] - m[2]) / (2 * kPi) - bias_;
    tau = (tau - std::floor(tau)) * kSps;           // instant of the symbols, modulo 4 samples
    if (!started_) {
        pos_ = static_cast<double>(n0) + 2 * kSps + tau;
        started_ = true;
    } else {
        const double mid = static_cast<double>(n0) + kLoopBlock / 2.0;
        double e = tau - (pos_ + period_ * std::nearbyint((mid - pos_) / period_)) + kSps / 2.0;
        e = e - std::floor(e / kSps) * kSps - kSps / 2.0;
        pos_ += 0.25 * e;
        period_ = std::clamp(period_ + 0.02 * e / (kLoopBlock / kSps), kSps * 0.998, kSps * 1.002);
    }
    const int extra = oqpsk_ ? kSps / 2 : 0;        // the Q rail of OQPSK comes half a symbol later
    const double last = static_cast<double>(b0_ + static_cast<int64_t>(buf_.size()) - 3 - extra);
    for (; pos_ <= last; pos_ += period_) {
        if (pos_ < static_cast<double>(b0_ + 1)) continue;
        re.push_back(at(pos_).real());
        im.push_back(at(pos_ + extra).imag());
    }
    const int64_t drop = static_cast<int64_t>(std::floor(pos_)) - 2 - b0_;
    if (drop > 0) {
        const int64_t k = std::min(drop, static_cast<int64_t>(buf_.size()));
        buf_.erase(buf_.begin(), buf_.begin() + static_cast<std::ptrdiff_t>(k));
        b0_ += k;
    }
}

// ------------------------------------------------------------------ front end

static std::vector<double> rrc() {                  // root raised cosine, roll-off 0.5, 10 symbols
    constexpr double b = 0.5;
    constexpr int n = 10 * kSps;
    std::vector<double> h(n + 1);
    double energy = 0;
    for (int i = 0; i <= n; ++i) {
        const double x = (i - n / 2.0) / kSps, a = 4 * b * x;
        if (std::fabs(x) < 1e-9) h[i] = 1 - b + 4 * b / kPi;
        else if (std::fabs(std::fabs(a) - 1) < 1e-9)
            h[i] = b / std::sqrt(2.0) * ((1 + 2 / kPi) * std::sin(kPi / (4 * b)) + (1 - 2 / kPi) * std::cos(kPi / (4 * b)));
        else h[i] = (std::sin(kPi * x * (1 - b)) + a * std::cos(kPi * x * (1 + b))) / (kPi * x * (1 - a * a));
        energy += h[i] * h[i];
    }
    for (double& v : h) v /= std::sqrt(energy);
    return h;
}

LrptFront::LrptFront(double fs, double symbolRate) : fsWork_(kSps * symbolRate), mfTaps_(rrc()), timing_{Timing(false, mfTaps_), Timing(true, mfTaps_)} {
    const int64_t num = std::llround(fsWork_), den = std::llround(fs), g = std::gcd(num, den);
    const int up = static_cast<int>(num / g), down = static_cast<int>(den / g);
    ok_ = fs >= 1.6 * symbolRate && up <= 512;
    if (!ok_) return;
    // the signal ends at 0.75 symbol rates and the matched filter removes what is between it and the images
    const double pass = 0.85 * symbolRate, stop = std::min(2 * symbolRate, fs - pass);
    rs_ = Resampler<cf>(lowpassTaps(fs * up, pass, stop), up, down);
    reset();
}

void LrptFront::reset() {
    pow_ = omega_ = theta_ = lock_ = 0;
    acquired_ = false;
    n_ = 0;
    wait_.clear();
    mf_ = Resampler<cf>(mfTaps_, 1, 1);
    for (Timing& t : timing_) t.reset();
}

void LrptFront::process(const cf* x, size_t n, const bool* wanted, std::vector<float>* re, std::vector<float>* im) {
    constexpr size_t kAcquire = 1 << 17;            // 0.46 s
    rs_.process(x, n, a_);
    if (a_.empty()) return;
    double p = 0;
    for (const cf& v : a_) p += std::norm(v);
    p = p / static_cast<double>(a_.size()) + 1e-20;
    level_ = 10 * std::log10(p + 1e-13);
    pow_ = pow_ > 0 ? 0.9 * pow_ + 0.1 * p : p;
    const float gain = static_cast<float>(1 / std::sqrt(pow_));
    for (cf& v : a_) v *= gain;
    mf_.process(a_.data(), a_.size(), b_);
    wait_.insert(wait_.end(), b_.begin(), b_.end());
    if (!acquired_) {
        if (wait_.size() < kAcquire) return;
        acquire();
        acquired_ = true;
    }
    size_t at = 0;
    for (; at + kLoopBlock <= wait_.size(); at += kLoopBlock, n_ += kLoopBlock) {
        track(&wait_[at], rot_.data());
        for (int m = 0; m < 2; ++m)
            if (wanted[m]) timing_[m].feed(rot_.data(), n_, re[m], im[m]);
    }
    wait_.erase(wait_.begin(), wait_.begin() + static_cast<std::ptrdiff_t>(at));
}

// Carrier error within 8 kHz: the 4th power of QPSK and OQPSK has a line at 4 times that frequency.
void LrptFront::acquire() {
    constexpr int n = 1 << 17;
    std::vector<cf> s(n);
    for (int i = 0; i < n; ++i) {
        const cf x = wait_[i], x2(x.real() * x.real() - x.imag() * x.imag(), 2 * x.real() * x.imag());
        s[i] = cf(x2.real() * x2.real() - x2.imag() * x2.imag(), 2 * x2.real() * x2.imag()) * static_cast<float>(0.5 - 0.5 * std::cos(2 * kPi * i / (n - 1)));
    }
    Fft(n).forward(s.data());
    const int lim = static_cast<int>(4 * 8000 / fsWork_ * n);
    int best = 0;
    for (int k = -lim; k <= lim; ++k)
        if (std::norm(s[k & (n - 1)]) > std::norm(s[best & (n - 1)])) best = k;
    double l[3];
    for (int d = 0; d < 3; ++d) l[d] = std::log(static_cast<double>(std::norm(s[(best + d - 1) & (n - 1)])) + 1e-30);
    const double den = l[0] - 2 * l[1] + l[2], delta = std::fabs(den) > 1e-12 ? std::clamp(0.5 * (l[0] - l[2]) / den, -1.0, 1.0) : 0;
    omega_ = 2 * kPi * (best + delta) / n / 4;
    theta_ = 0;
    rot_.resize(kLoopBlock);                        // the phase of the first block: from 0 the loop could slip at the start
    const double w = omega_;
    theta_ = track(&wait_[0], rot_.data());
    omega_ = w;
    lock_ = 0;
}

double LrptFront::track(const cf* x, cf* out) {
    const double cw = std::cos(omega_), sw = -std::sin(omega_);
    double re = std::cos(theta_), im = -std::sin(theta_);
    float sr = 0, si = 0, mag = 0;
    for (int i = 0; i < kLoopBlock; ++i) {
        const float c = static_cast<float>(re), s = static_cast<float>(im), a = x[i].real() * c - x[i].imag() * s, b = x[i].real() * s + x[i].imag() * c;
        out[i] = cf(a, b);
        const float a2 = a * a - b * b, b2 = 2 * a * b, p = a2 * a2 + b2 * b2;
        sr += a2 * a2 - b2 * b2;
        si += 2 * a2 * b2;
        mag += p;                                   // |x^4| = |x^2|^2
        const double t = re * cw - im * sw;
        im = re * sw + im * cw;
        re = t;
    }
    lock_ = 0.9 * lock_ + 0.1 * std::sqrt(static_cast<double>(sr) * sr + static_cast<double>(si) * si) / (static_cast<double>(mag) + 1e-20);
    const double e = std::atan2(-si, -sr) / 4;
    theta_ = std::fmod(theta_ + omega_ * kLoopBlock + 0.6 * e, 2 * kPi);
    omega_ += 0.09 * e / kLoopBlock;
    return e;
}

// ------------------------------------------------------------------ decoder

namespace {

constexpr int kFrameSymbols = kFrameSoft / 2, kUnlock = 6;
constexpr double kSyncGood = 0.75;                  // correlation of a synchronism that is there; noise gives up to 0.5
constexpr double kCarrier = 0.13;
enum Diff { kNone, kSymbol, kNrzm };
const char* const kDiffName[] = {"none", "symbol", "nrzm"};

float signedRoot(float p) { return p < 0 ? -std::sqrt(-p) : std::sqrt(p); }

class Lrpt : public ImageDecoder {
public:
    Lrpt(double fs, const LrptOptions& o) : opt_(o), front_(fs, o.symbolRate), images_(std::make_shared<LrptImages>()) {
        for (int m = 0; m < 2; ++m) all_[m] = wanted_[m] = o.modulation == "auto" || o.modulation == (m ? "oqpsk" : "qpsk");
        for (int d = 0; d < 3; ++d) diff_[d] = o.diff == "auto" || o.diff == kDiffName[d];
        pattern_[0] = syncPattern(false);
        pattern_[1] = syncPattern(true);
    }

    void process(const cf* x, size_t n, Sink& sink, std::vector<float>&) override {
        if (!front_.ok()) return;
        const size_t before = symbols();
        front_.process(x, n, wanted_, re_, im_);
        if (symbols() == before) return;
        if (!locked_) search();
        if (locked_) decode(false);
        preview(sink, false);
        if (images_->full()) close(sink);
    }

    void finish(Sink& sink) override {
        if (locked_) decode(true);
        close(sink);
    }

    bool locked() const override { return locked_; }
    double levelDb() const override { return front_.levelDb(); }
    bool snrDb(double& db) const override {
        db = snr_;
        return locked_ && haveSnr_;
    }
    std::string state() const { return !front_.ok() ? "sample rate not supported" : locked_ ? "locked" : front_.acquired() ? "searching" : "acquiring"; }
    std::string text() const override { return "LRPT " + state() + ", " + std::to_string(images_->rows()) + " lines"; }
    int line() const override { return images_->rows(); }
    void status(Json& j) const override {
        j.add("state", state());
        locked_ ? j.add("modulation", mode_ ? "oqpsk" : "qpsk").add("diff", kDiffName[var_]) : j.null("modulation").null("diff");
        j.add("cfo_hz", front_.cfoHz(), 1).add("carrier_lock", front_.lock(), 3).add("frames_ok", ok_).add("frames_bad", bad_)
            .add("rs_corrected", corrected_).add("rs_failed", failed_).add("packets", packets_).add("frames_lost", assembler_.gaps)
            .raw("apids", apids());
        onboard_ >= 0 ? j.add("onboard_ms", onboard_) : j.null("onboard_ms");
    }

private:
    size_t symbols() const { return re_[wanted_[0] ? 0 : 1].size(); }

    // Soft bits [from, from + n) of a mode, with a differential code and one of the 8 turns and swaps of I and Q.  Zeros out of the buffer.
    void flat(int mode, int var, int turn, int64_t from, int n, std::vector<float>& out) const {
        const std::vector<float>&re = re_[mode], &im = im_[mode];
        const auto rail = [&](bool q, int64_t i) {
            const std::vector<float>& x = q ? im : re;
            if (i < 0 || i >= static_cast<int64_t>(x.size())) return 0.f;
            const size_t k = static_cast<size_t>(i);
            return var != kSymbol ? x[k] : k ? signedRoot((q ? -1.f : 1.f) * x[k] * x[k - 1]) : 0.f;
        };
        const bool swap = turn >> 2;
        const float sign[2] = {turn >> 1 & 1 ? -1.f : 1.f, turn & 1 ? -1.f : 1.f};
        out.resize(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i) {
            const int64_t k = from + i;
            const int odd = static_cast<int>(k & 1);
            out[static_cast<size_t>(i)] = sign[odd] * rail(swap != static_cast<bool>(odd), (k - odd) / 2);
        }
    }

    void search() {
        constexpr size_t need = 2 * kFrameSymbols + 600, keep = 3 * kFrameSymbols;
        const size_t n = symbols();
        if (n < need || n - searched_ < kFrameSymbols / 2) return;
        searched_ = n;
        double best = 0;
        int mode = 0, var = 0, turn = 0;
        int64_t start = 0;
        const bool carrier = front_.lock() > 0.11;  // without one the correlations, that are most of the work, are not needed
        for (int m = 0; m < 2 && carrier; ++m) {
            if (!wanted_[m] || re_[m].size() < need) continue;
            const int len = static_cast<int>(re_[m].size());
            for (int v = 0; v < 3; ++v) {
                if (!diff_[v]) continue;
                const std::array<float, 52>& pat = pattern_[v == kNrzm];
                std::vector<float> rail[2], c(static_cast<size_t>(2 * len - 51));
                std::vector<float> part[2][2];      // [rail][even or odd values of the pattern]
                rail[0] = re_[m];
                rail[1] = im_[m];
                if (v == kSymbol)
                    for (int q = 0; q < 2; ++q) {
                        for (int i = len - 1; i > 0; --i) rail[q][i] = signedRoot((q ? -1.f : 1.f) * rail[q][i] * rail[q][i - 1]);
                        rail[q][0] = 0;
                    }
                for (int q = 0; q < 2; ++q)
                    for (int o = 0; o < 2; ++o) {
                        part[q][o].assign(static_cast<size_t>(len), 0);
                        float* out = part[q][o].data();
                        for (int k = 0; k < 26; ++k) {
                            const float p = pat[2 * k + o], *in = &rail[q][k];
                            for (int i = 0; i <= len - 26; ++i) out[i] += p * in[i];
                        }
                    }
                for (int t = 0; t < 8; ++t) {
                    const int a = t >> 2, b = 1 - a;
                    const float sa = t >> 1 & 1 ? -1.f : 1.f, sb = t & 1 ? -1.f : 1.f;
                    for (int i = 0; i <= len - 26; ++i) c[2 * i] = sa * part[a][0][i] + sb * part[b][1][i];
                    for (int i = 0; i < len - 26; ++i) c[2 * i + 1] = sb * part[b][0][i] + sa * part[a][1][i + 1];
                    double sum = 0;
                    if (v == kNrzm) for (float& x : c) x = std::fabs(x);
                    for (float x : c) sum += x * x;
                    const double sd = std::sqrt(sum / static_cast<double>(c.size())) + 1e-12;
                    const int k = static_cast<int>(std::max_element(c.begin(), c.end()) - c.begin()), size = static_cast<int>(c.size());
                    if (c[k] < 5.5 * sd) continue;
                    // the frame after or before has it too
                    const int other = k + kFrameSoft + 16 < size ? k + kFrameSoft : k - kFrameSoft - 16 >= 0 ? k - kFrameSoft : -1;
                    if (other < 0) continue;
                    const double z = c[k] / sd, z2 = *std::max_element(c.begin() + std::max(0, other - 16), c.begin() + other + 17) / sd;
                    if (z2 < 3.5) continue;
                    const double score = (z + z2) * (v == kNrzm ? 1.2 : 1);        // NRZ-M can also be read, worse, as "symbol"
                    if (score > best) best = score, mode = m, var = v, turn = t, start = k - kPatternAt;
                }
            }
        }
        if (best == 0) {
            if (++fails_ >= 3 && front_.lock() < kCarrier) return restart();
            for (int m = 0; m < 2; ++m) drop(m, re_[m].size() > keep ? re_[m].size() - keep : 0);
            searched_ = symbols();
            return;
        }
        mode_ = mode;
        var_ = var;
        turn_ = turn;
        pos_ = ((start % kFrameSoft) + kFrameSoft) % kFrameSoft;        // the frames before are in the buffer too
        streak_ = 0;
        locked_ = true;
        const int o = 1 - mode;
        wanted_[o] = false;
        re_[o].clear();
        im_[o].clear();
    }

    void drop(int m, size_t n) {
        re_[m].erase(re_[m].begin(), re_[m].begin() + static_cast<std::ptrdiff_t>(n));
        im_[m].erase(im_[m].begin(), im_[m].begin() + static_cast<std::ptrdiff_t>(n));
    }

    void restart() {                                // looks for the carrier again
        front_.reset();
        locked_ = haveSnr_ = false;
        streak_ = fails_ = 0;
        searched_ = 0;
        for (int m = 0; m < 2; ++m) {
            wanted_[m] = all_[m];
            re_[m].clear();
            im_[m].clear();
        }
    }

    struct Sync {
        bool known = false;                         // false: out of the buffer
        int64_t at = 0;
        double score = 0, here = 0;                 // best correlation in the window and the one of the expected place
    };
    Sync syncNear(int64_t expected, int turn, int win = 16) {
        Sync s;
        s.at = expected;
        const int64_t lo = expected - win + kPatternAt;
        const int n = 2 * win + 52;
        if (lo < 0 || lo + n > 2 * static_cast<int64_t>(re_[mode_].size())) return s;
        flat(mode_, var_, turn, lo, n, seg_);
        const std::array<float, 52>& pat = pattern_[var_ == kNrzm];
        float mean = 0;
        for (float v : seg_) mean += std::fabs(v);
        const double norm = 52 * static_cast<double>(mean) / n + 1e-9;
        for (int i = 0; i <= 2 * win; ++i) {
            float c = 0;
            for (int k = 0; k < 52; ++k) c += pat[k] * seg_[static_cast<size_t>(i + k)];
            if (var_ == kNrzm) c = std::fabs(c);
            if (!i || c / norm > s.score) s.score = c / norm, s.at = expected - win + i;
            if (i == win) s.here = c / norm;
        }
        s.known = true;
        return s;
    }

    // A frame failed.  If its synchronism is not where it should be: a jump of symbols, or a turn of the carrier.
    bool recover() {
        const Sync now = syncNear(pos_, turn_);
        if (!now.known || now.score >= kSyncGood) return false;
        const Sync far = syncNear(pos_, turn_, 700);
        if (far.known && far.score > kSyncGood && far.at != pos_) {
            pos_ = far.at;
            return true;
        }
        double best = kSyncGood;
        int turn = -1;
        for (int t = 0; t < 8; ++t) {
            if (t == turn_) continue;
            const Sync s = syncNear(pos_, t);
            if (s.known && s.score > best) best = s.score, turn = t;
        }
        if (turn < 0) return false;
        turn_ = turn;
        return true;
    }

    void decode(bool last) {
        int tries = 0;
        for (;;) {
            const int64_t end = pos_ + kFrameSoft + (last ? -100 : 200);
            if (end > 2 * static_cast<int64_t>(re_[mode_].size())) break;
            const Sync s = syncNear(pos_, turn_);
            if (s.known && s.score > kSyncGood && s.score > 1.3 * s.here) pos_ = s.at;
            flat(mode_, var_, turn_, pos_ - 2 * kOverlap, kFrameSoft + 4 * kOverlap, soft_);
            viterbi(soft_.data(), bits_);
            std::vector<uint8_t> frame(kFrameBytes, 0);
            for (int i = 0; i < kFrameBits; ++i)
                frame[i / 8] = static_cast<uint8_t>(frame[i / 8] << 1 | (var_ == kNrzm && i ? bits_[i] ^ bits_[i - 1] : bits_[i]));
            const RsResult r = decodeFrame(frame);
            if (!r.ok && tries < 2 && recover()) {
                ++tries;
                continue;
            }
            tries = 0;
            corrected_ += r.corrected;
            failed_ += r.failed;
            if (r.ok) {
                ++ok_;
                streak_ = 0;
                if (var_ != kSymbol) measure();
                found_.clear();
                assembler_.feed(&frame[4], found_);
                for (const Packet& p : found_) {
                    ++packets_;
                    if (p.apid == 70 && p.data.size() >= 12) {
                        if (p.data[8] < 24 && p.data[9] < 60 && p.data[10] < 60)
                            onboard_ = ((p.data[8] * 60 + p.data[9]) * 60 + p.data[10]) * 1000 + p.data[11] * 4;
                    } else {
                        images_->add(p);
                    }
                }
            } else {
                ++bad_;
                ++streak_;
            }
            pos_ += kFrameSoft;
            const int64_t used = std::max<int64_t>(0, (pos_ - 400) / 2);        // what is before serves to start the Viterbi
            drop(mode_, static_cast<size_t>(std::min(used, static_cast<int64_t>(re_[mode_].size()))));
            pos_ -= 2 * used;
            if (streak_ >= kUnlock) {
                const Sync n = syncNear(pos_, turn_);
                if (!n.known || n.score >= kSyncGood) streak_ = kUnlock / 2;    // noisy frames, but they are there
            }
            if (streak_ >= kUnlock || (streak_ >= 2 && front_.lock() < kCarrier)) return restart();
        }
    }

    void measure() {                                // Es/N0 from the frame coded again
        convolve(bits_, coded_);
        double a = 0, p = 0;
        for (int i = 0; i < kFrameSoft; ++i) {
            const double v = soft_[static_cast<size_t>(i + 2 * kOverlap)];
            a += coded_[i] ? -v : v;
            p += v * v;
        }
        a /= kFrameSoft;
        if (a <= 0) return;
        const double db = 10 * std::log10(a * a / std::max(p / kFrameSoft - a * a, 1e-12));
        snr_ = haveSnr_ ? 0.8 * snr_ + 0.2 * db : db;
        haveSnr_ = true;
    }

    // ---------------------------------------------------------------- images

    std::string apids() const {
        std::string s = "[";
        for (const auto& c : images_->channels()) s += (s.size() > 1 ? "," : "") + std::to_string(c.first);
        return s + "]";
    }

    // Channels of the colour image: 66, 65, 64; one that has not been received is replaced by another that has.
    std::array<int, 3> rgb() const {
        std::array<int, 3> c{66, 65, 64};
        const auto& ch = images_->channels();
        for (int& a : c) {
            if (ch.count(a)) continue;
            for (const auto& other : ch)
                if (std::find(c.begin(), c.end(), other.first) == c.end()) {
                    a = other.first;
                    break;
                }
        }
        return c;
    }

    static const uint8_t* rowOf(const LrptImages& im, int apid, int y) {        // nullptr: not received
        const auto c = im.channels().find(apid);
        const size_t s = static_cast<size_t>(y / 8);
        if (c == im.channels().end() || s >= c->second.size() || !c->second[s]) return nullptr;
        return &(*c->second[s])[static_cast<size_t>(y % 8 * kWidth)];
    }

    void preview(Sink& sink, bool last) {           // the last stripe waits until the next one starts, because its channels come one after another
        const int until = std::min(images_->rows() - (last ? 0 : 8), sent_ + 64);       // little by little, also after a long hole
        if (sent_ >= until) return;
        const std::array<int, 3> c = rgb();
        if (!sent_) {
            ImageInfo info;
            info.mode = "lrpt";
            info.title = "Meteor LRPT";
            info.width = kWidth;
            info.channels = 3;
            sink.start(info);
        }
        std::vector<uint8_t> row(3 * kWidth);
        for (; sent_ < until; ++sent_) {
            for (int k = 0; k < 3; ++k) {
                const uint8_t* in = rowOf(*images_, c[k], sent_);
                for (int x = 0; x < kWidth; ++x) row[3 * x + k] = in ? in[x] : 0;
            }
            sink.rows(sent_, 1, row.data());
        }
    }

    void close(Sink& sink) {
        preview(sink, true);
        const std::shared_ptr<const LrptImages> im = images_;
        const int rows = im->rows();
        if (rows) {
            const std::array<int, 3> c = rgb();
            const std::string channels = "[" + std::to_string(c[0]) + "," + std::to_string(c[1]) + "," + std::to_string(c[2]) + "]";
            Json extra;
            extra.raw("apids", apids()).raw("rgb", channels).add("frames_ok", ok_).add("frames_bad", bad_).add("rs_corrected", corrected_)
                .add("bad_packets", im->badPackets);
            onboard_ >= 0 ? extra.add("onboard_ms", onboard_) : extra.null("onboard_ms");
            sink.done(sent_, true, false, false, extra.str());
            ImageInfo info;
            info.mode = "lrpt";
            info.title = "Meteor LRPT RGB " + std::to_string(c[0]) + "-" + std::to_string(c[1]) + "-" + std::to_string(c[2]);
            info.width = kWidth;
            info.height = rows;
            info.channels = 3;
            info.extra = extra.str();
            std::array<std::array<uint8_t, 256>, 3> lut;
            for (int k = 0; k < 3; ++k) lut[k] = equalizer(*im, c[k]);
            sink.image(info, true, [im, c, lut](int y, uint8_t* out) {
                for (int k = 0; k < 3; ++k) {
                    const uint8_t* in = rowOf(*im, c[k], y);
                    for (int x = 0; x < kWidth; ++x) out[3 * x + k] = in ? lut[k][in[x]] : 0;
                }
            });
            if (opt_.apids)
                for (const auto& ch : im->channels()) {
                    const int apid = ch.first;
                    info.title = "Meteor LRPT APID " + std::to_string(apid);
                    info.channels = 1;
                    info.extra = Json().add("apid", apid).str();
                    sink.image(info, true, [im, apid](int y, uint8_t* out) {
                        const uint8_t* in = rowOf(*im, apid, y);
                        for (int x = 0; x < kWidth; ++x) out[x] = in ? in[x] : 0;
                    });
                }
        }
        images_ = std::make_shared<LrptImages>();
        sent_ = 0;
    }

    static std::array<uint8_t, 256> equalizer(const LrptImages& im, int apid) {     // of the histogram, without the pixels at 0
        std::array<uint8_t, 256> lut;
        for (int i = 0; i < 256; ++i) lut[i] = static_cast<uint8_t>(i);
        const auto c = im.channels().find(apid);
        if (c == im.channels().end()) return lut;
        std::array<int64_t, 256> hist{};
        for (const auto& s : c->second)
            if (s) for (uint8_t v : *s) ++hist[v];
        hist[0] = 0;
        const int64_t total = std::accumulate(hist.begin(), hist.end(), int64_t{0});
        if (total < 16) return lut;
        int64_t sum = 0;
        for (int i = 1; i < 256; ++i) {
            sum += hist[i];
            lut[i] = static_cast<uint8_t>(std::nearbyint(static_cast<double>(sum) / static_cast<double>(total) * 255));
        }
        return lut;
    }

    LrptOptions opt_;
    LrptFront front_;
    bool all_[2], wanted_[2], diff_[3];             // wanted_: demodulated now ([0] QPSK, [1] OQPSK)
    std::array<float, 52> pattern_[2];
    std::vector<float> re_[2], im_[2], seg_, soft_;
    std::vector<uint8_t> bits_, coded_;
    size_t searched_ = 0;
    int fails_ = 0;
    bool locked_ = false, haveSnr_ = false;
    int mode_ = 0, var_ = 0, turn_ = 0, streak_ = 0;
    int64_t pos_ = 0;                               // soft bit where the next frame starts
    double snr_ = 0;
    int64_t ok_ = 0, bad_ = 0, corrected_ = 0, failed_ = 0, packets_ = 0;
    int onboard_ = -1, sent_ = 0;
    PacketAssembler assembler_;
    std::vector<Packet> found_;
    std::shared_ptr<LrptImages> images_;
};

}  // namespace

std::unique_ptr<ImageDecoder> makeLrpt(double fs, const LrptOptions& opt) { return std::make_unique<Lrpt>(fs, opt); }

}  // namespace sdr::sat
