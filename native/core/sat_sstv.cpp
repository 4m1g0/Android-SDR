// SSTV: port of websdr/apps/sat/sstv.py (web-sdr, GPL-3.0-or-later).
// FM audio at 24 kHz -> frequency of the tone -> VIS header -> lines, each one placed by its sync pulse of 1200 Hz.  A pixel is the mean
// frequency in its window, from 1500 Hz (black) to 2300 Hz (white).
#include <array>
#include <cctype>

#include "sat_decoders.h"

namespace sdr::sat {

namespace {

constexpr int kAudio = 24000;
constexpr double kMs = kAudio / 1000.0, kBlack = 1500, kWhite = 2300, kSyncHz = 1200, kLeader = 1900;

enum class Kind { Rgb, Robot36, Robot72, Pd };

struct Scan {
    double start, dur;                              // ms from the start of the sync pulse; it can be negative (Scottie)
    int npix;
};

struct Mode {
    const char* name;
    int vis, width, height;
    double sync, line;                              // ms; a line of PD is a pair of rows
    Kind kind;
    std::vector<Scan> scans;                        // G B R | Y Cr Cb | Y Cr Cb Y
    double first = 0;                               // ms from the end of the VIS to the first sync
    int lines() const { return kind == Kind::Pd ? height / 2 : height; }
};

Mode martin(const char* name, int vis, double scan) {
    const double sep = 0.572, sync = 4.862, g = sync + sep, b = g + scan + sep, r = b + scan + sep;
    return {name, vis, 320, 256, sync, r + scan + sep, Kind::Rgb, {{g, scan, 320}, {b, scan, 320}, {r, scan, 320}}};
}

Mode scottie(const char* name, int vis, double scan) {
    const double sep = 1.5, sync = 9;
    return {name, vis, 320, 256, sync, sync + 3 * sep + 3 * scan, Kind::Rgb,
            {{-2 * scan - sep, scan, 320}, {-scan, scan, 320}, {sync + sep, scan, 320}}, 2 * sep + 2 * scan};
}

Mode pd(const char* name, int vis, int w, int h, double scan) {
    const double s = 22.08;
    return {name, vis, w, h, 20, s + 4 * scan, Kind::Pd, {{s, scan, w}, {s + scan, scan, w}, {s + 2 * scan, scan, w}, {s + 3 * scan, scan, w}}};
}

const std::vector<Mode>& modes() {
    static const std::vector<Mode> kModes = {
        {"Robot36", 8, 320, 240, 9, 150, Kind::Robot36, {{12, 88, 320}, {106, 44, 160}, {106, 44, 160}}},
        {"Robot72", 12, 320, 240, 9, 300, Kind::Robot72, {{12, 138, 320}, {156, 69, 160}, {231, 69, 160}}},
        martin("MartinM1", 44, 146.432), martin("MartinM2", 40, 73.216), scottie("ScottieS1", 60, 138.24), scottie("ScottieS2", 56, 88.064),
        pd("PD50", 93, 320, 256, 91.52), pd("PD90", 99, 320, 256, 170.24), pd("PD120", 95, 640, 496, 121.6), pd("PD180", 96, 640, 496, 183.04)};
    return kModes;
}

const Mode* byName(const std::string& name) {
    std::string a;
    for (char c : name)
        if (c != ' ' && c != '-') a += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (const Mode& m : modes()) {
        std::string b = m.name;
        for (char& c : b) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (a == b) return &m;
    }
    return nullptr;
}

const Mode* byVis(int code) {
    for (const Mode& m : modes())
        if (m.vis == code) return &m;
    return nullptr;
}

// Sums of a function of the frequency, for the mean of any window.
class Sums {
public:
    enum { Pixel, Raw, Sync };
    int64_t base = 0;                               // first sample that can be asked for
    int64_t end() const { return start_ + static_cast<int64_t>(s_[0].size()) - 1; }
    void append(float f) {
        const double v[3] = {std::clamp(f, 1300.f, 2500.f), std::clamp(f, 800.f, 2800.f), std::fabs(f - 1200.f) < 160 ? 1.0 : 0.0};
        for (int i = 0; i < 3; ++i) s_[i].push_back(s_[i].back() + v[i]);
    }
    void trim(int64_t from) {
        if (from <= base || from > end()) return;
        base = from;
        const int64_t k = base - start_;
        if (k < 32768) return;
        for (auto& s : s_) {
            const double first = s[static_cast<size_t>(k)];
            s.erase(s.begin(), s.begin() + static_cast<std::ptrdiff_t>(k));
            for (double& v : s) v -= first;
        }
        start_ = base;
    }
    double sum(int which, int64_t a, int64_t b) const { return at(which, b) - at(which, a); }
    double mean(int which, double a, double b) const {
        int64_t ia = clip(std::llrint(a)), ib = clip(std::llrint(b));
        ib = std::min(std::max(ib, ia + 1), end());
        ia = std::min(ia, ib - 1);
        return (at(which, ib) - at(which, ia)) / static_cast<double>(std::max<int64_t>(1, ib - ia));
    }

private:
    int64_t clip(int64_t i) const { return std::clamp(i, base, end()); }
    double at(int which, int64_t i) const { return s_[which][static_cast<size_t>(clip(i) - start_)]; }
    int64_t start_ = 0;
    std::vector<double> s_[3] = {{0}, {0}, {0}};
};

void toRgb(float y, float cr, float cb, uint8_t* out) {
    cr -= 128;
    cb -= 128;
    const float c[3] = {y + 1.402f * cr, y - 0.344136f * cb - 0.714136f * cr, y + 1.772f * cb};
    for (int i = 0; i < 3; ++i) out[i] = static_cast<uint8_t>(std::clamp(c[i] + 0.5f, 0.f, 255.f));
}

class Sstv : public ImageDecoder {
public:
    Sstv(double fs, const std::string& mode) : front_(fs, 16000, kAudio), analytic_(kAudio, 700, 2700, (kAudio / 250) | 1), skip_(analytic_.delay()) {
        setMode(mode);
    }

    bool setMode(const std::string& name) override {
        forced_ = byName(name);
        return true;
    }

    void process(const cf* x, size_t n, Sink& sink, std::vector<float>& audio) override {
        front_.process(x, n);
        audio = front_.audio48();
        analytic_.process(front_.audio(), z_);
        for (const cf& v : z_) {
            const cf d = v * std::conj(prev_);
            prev_ = v;
            if (skip_ > 0) --skip_;
            else sums_.append(std::atan2(d.imag(), d.real()) * static_cast<float>(kAudio / (2 * kPi)));
        }
        while (mode_ ? decodeLines(sink) : searchVis(sink)) {}
        if (!mode_) sums_.trim(sums_.end() - static_cast<int64_t>(1300 * kMs));
    }

    void finish(Sink& sink) override {
        if (mode_) close(sink, line_ >= mode_->lines(), "");
    }

    bool locked() const override { return mode_ && misses_ < 3; }
    double levelDb() const override { return front_.levelDb(); }
    bool snrDb(double& db) const override { return front_.snrDb(db); }
    std::string text() const override {
        return mode_ ? std::string("receiving ") + mode_->name : unknown_ >= 0 ? "unknown VIS code " + std::to_string(unknown_) : "waiting for a VIS header";
    }
    int line() const override { return mode_ ? rowsDone() : 0; }
    int lines() const override { return mode_ ? mode_->height : 0; }
    void status(Json& j) const override {
        mode_ ? j.add("sstv_mode", mode_->name) : j.null("sstv_mode");
        j.add("forced", forced_ ? forced_->name : "").add("sync_found", found_).add("sync_missed", line_ - found_);
    }

private:
    int rowsDone() const { return line_ * (mode_->kind == Kind::Pd ? 2 : 1); }

    // Leader (1900 Hz), break (1200 Hz), leader and start bit, in pieces of 1 ms.
    bool searchVis(Sink& sink) {
        const int64_t s = std::max(sums_.base, search_);
        const int n = static_cast<int>(static_cast<double>(sums_.end() - s) / kMs), step = static_cast<int>(kMs);
        if (n < 700) return false;
        std::vector<uint8_t> raw(n + 4, 0), cls(n);
        for (int i = 0; i < n; ++i) {
            const double f = sums_.sum(Sums::Raw, s + static_cast<int64_t>(i) * step, s + static_cast<int64_t>(i + 1) * step) / step;
            raw[i + 2] = std::fabs(f - kSyncHz) <= 150 ? 2 : std::fabs(f - kLeader) <= 150 ? 1 : 0;
        }
        for (int i = 0; i < n; ++i) {               // median of 5
            uint8_t w[5];
            std::copy(&raw[i], &raw[i] + 5, w);
            std::nth_element(w, w + 2, w + 5);
            cls[i] = w[2];
        }
        struct Run {
            int c, at, len;
        };
        std::vector<Run> r;
        for (int i = 0; i < n; ++i) {
            if (r.empty() || r.back().c != cls[i]) r.push_back({cls[i], i, 0});
            ++r.back().len;
        }
        for (size_t i = 0; i + 3 < r.size(); ++i) {
            if (!(r[i].c == 1 && r[i].len >= 100 && r[i + 1].c == 2 && r[i + 1].len >= 4 && r[i + 1].len <= 18 && r[i + 2].c == 1 &&
                  r[i + 2].len >= 200 && r[i + 3].c == 2 && r[i + 3].len >= 60))
                continue;
            const int64_t bit = s + static_cast<int64_t>(r[i + 3].at) * step;       // start bit
            if (sums_.end() < bit + 320 * step) return false;
            const Run& l = r[i + 2];
            const double off = sums_.mean(Sums::Raw, static_cast<double>(s + (l.at + 10) * step), static_cast<double>(s + (l.at + l.len - 10) * step)) - kLeader;
            int code = 0, ones = 0;
            for (int k = 0; k < 8; ++k) {
                const double at = static_cast<double>(bit) + 30 * (k + 1) * kMs;
                if (sums_.mean(Sums::Raw, at + 8 * kMs, at + 22 * kMs) - off >= kSyncHz) continue;
                ++ones;
                if (k < 7) code |= 1 << k;
            }
            search_ = bit + 300 * step;
            const Mode* m = forced_ ? forced_ : byVis(code);
            unknown_ = m ? -1 : code;
            if (m) begin(sink, *m, code, ones % 2 == 0);
            return true;
        }
        if (r.size() > 4) search_ = s + static_cast<int64_t>(r[r.size() - 4].at) * step;
        return false;
    }

    void begin(Sink& sink, const Mode& m, int code, bool parity) {
        mode_ = &m;
        next_ = static_cast<double>(search_) + m.first * kMs;
        period_ = 0;
        misses_ = line_ = found_ = 0;
        lastFound_ = false;
        for (auto& v : y_) v.assign(m.width, 0);
        for (auto& v : cr_) v.assign(m.width, 128);
        for (auto& v : cb_) v.assign(m.width, 128);
        ImageInfo info;
        info.mode = "sstv";
        info.title = std::string("SSTV ") + m.name;
        info.width = m.width;
        info.height = m.height;
        info.channels = 3;
        info.extra = Json().add("sstv_mode", m.name).add("vis", code).add("vis_ok", parity).add("forced", forced_ != nullptr).str();
        sink.start(info);
    }

    // Sync pulse within tol ms of the expected place.  -1: not enough samples; 0: none; 1: found.
    int findSync(double expected, double tolMs, double& anchor) const {
        const int64_t len = std::llrint(mode_->sync * kMs), tol = static_cast<int64_t>(tolMs * kMs), guard = std::max<int64_t>(2, len / 4);
        const int64_t lo = std::llrint(expected) - tol, hi = std::llrint(expected) + tol;
        if (sums_.end() < hi + len + guard + 2) return -1;
        std::vector<double> score(static_cast<size_t>(hi - lo + 1));
        double best = -10;
        for (int64_t i = lo; i <= hi; ++i) {        // what follows the pulse must not be 1200 Hz: the stop bit may be before it
            const double v = sums_.sum(Sums::Sync, i, i + len) / static_cast<double>(len) -
                             sums_.sum(Sums::Sync, i + len, i + len + guard) / static_cast<double>(guard);
            best = std::max(best, score[static_cast<size_t>(i - lo)] = v);
        }
        if (best < 0.55) return 0;
        double sum = 0;
        int count = 0;
        for (size_t i = 0; i < score.size(); ++i)
            if (score[i] >= best - 0.04) sum += static_cast<double>(i), ++count;
        anchor = static_cast<double>(lo) + sum / count;
        return 1;
    }

    bool decodeLines(Sink& sink) {
        const Mode& m = *mode_;
        const double period = m.line * kMs;
        double first = 1e9, last = 0;
        for (const Scan& s : m.scans) first = std::min(first, s.start), last = std::max(last, s.start + s.dur);
        bool did = false;
        while (line_ < m.lines()) {
            double anchor = next_;
            const int sync = findSync(next_, line_ ? 6 : 8, anchor);
            if (sync < 0 || static_cast<double>(sums_.end()) < anchor + last * kMs + 2) break;
            if (static_cast<double>(sums_.base) > anchor + first * kMs - 1) {
                close(sink, false, "buffer underrun");
                return true;
            }
            if (sync && lastFound_) period_ = 0.7 * period_ + 0.3 * (anchor - prevAnchor_ - period);
            lastFound_ = sync;
            prevAnchor_ = anchor;
            next_ = anchor + period + period_;
            misses_ = sync ? 0 : misses_ + 1;
            found_ += sync;
            decodeLine(sink, anchor);
            ++line_;
            did = true;
            if (misses_ >= 12) {
                close(sink, false, "signal lost");
                return true;
            }
            sums_.trim(static_cast<int64_t>(anchor - 2 * period));
        }
        if (line_ < m.lines()) return did;
        close(sink, true, "");
        return true;
    }

    // Values of a scan from 0 to 255: the mean of the central 80 % of each pixel.
    void scan(double anchor, const Scan& s, std::vector<float>& out) const {
        const double t0 = anchor + s.start * kMs, w = s.dur * kMs / s.npix;
        const int rep = static_cast<int>(out.size()) / s.npix;
        for (int i = 0; i < s.npix; ++i) {
            const double f = sums_.mean(Sums::Pixel, t0 + w * (i + 0.1), t0 + w * (i + 0.9));
            const float v = static_cast<float>(std::clamp((f - kBlack) / (kWhite - kBlack) * 255, 0.0, 255.0));
            for (int k = 0; k < rep; ++k) out[static_cast<size_t>(i * rep + k)] = v;
        }
    }

    void decodeLine(Sink& sink, double anchor) {
        const Mode& m = *mode_;
        const int w = m.width, k = line_;
        std::vector<uint8_t> px(static_cast<size_t>(w) * 6);
        const auto colour = [&](int row, int slot, int chroma) {
            for (int i = 0; i < w; ++i) toRgb(y_[slot][i], cr_[chroma][i], cb_[chroma][i], &px[static_cast<size_t>(row * w + i) * 3]);
        };
        if (m.kind == Kind::Rgb) {
            for (int c = 0; c < 3; ++c) {           // G B R
                scan(anchor, m.scans[c], y_[0]);
                for (int i = 0; i < w; ++i) px[static_cast<size_t>(3 * i + (c + 1) % 3)] = static_cast<uint8_t>(y_[0][i]);
            }
            sink.rows(k, 1, px.data());
        } else if (m.kind == Kind::Robot72) {
            scan(anchor, m.scans[0], y_[0]);
            scan(anchor, m.scans[1], cr_[0]);
            scan(anchor, m.scans[2], cb_[0]);
            colour(0, 0, 0);
            sink.rows(k, 1, px.data());
        } else if (m.kind == Kind::Robot36) {       // Cr comes with the even lines and Cb with the odd ones: these correct the line before
            const int odd = k % 2;
            scan(anchor, m.scans[0], y_[odd]);
            scan(anchor, m.scans[1 + odd], odd ? cb_[0] : cr_[0]);
            colour(0, 0, 0);
            if (odd) colour(1, 1, 0);
            sink.rows(k - odd, 1 + odd, px.data());
        } else {
            scan(anchor, m.scans[0], y_[0]);
            scan(anchor, m.scans[1], cr_[0]);
            scan(anchor, m.scans[2], cb_[0]);
            scan(anchor, m.scans[3], y_[1]);
            colour(0, 0, 0);
            colour(1, 1, 0);
            sink.rows(2 * k, 2, px.data());
        }
    }

    void close(Sink& sink, bool complete, const std::string& reason) {
        Json extra;
        extra.add("sstv_mode", mode_->name).add("sync_found", found_).add("sync_missed", line_ - found_).add("clock_ppm", period_ / (mode_->line * kMs) * 1e6, 1);
        if (!reason.empty()) extra.add("ended", reason);
        sink.done(rowsDone(), complete, true, line_ == 0, extra.str());
        mode_ = nullptr;
        search_ = sums_.end();
        period_ = 0;
        line_ = found_ = 0;
    }

    FmFront front_;
    Analytic analytic_;
    int skip_;                                      // delay of the filter
    std::vector<cf> z_;
    cf prev_{1, 0};
    Sums sums_;
    const Mode *forced_ = nullptr, *mode_ = nullptr;        // mode_: of the image being received
    int64_t search_ = 0;
    int unknown_ = -1, misses_ = 0, line_ = 0, found_ = 0;
    bool lastFound_ = false;
    double next_ = 0, prevAnchor_ = 0, period_ = 0;
    std::vector<float> y_[2], cr_[1], cb_[1];
};

}  // namespace

bool validSstvMode(const std::string& name) { return name == "auto" || byName(name); }

std::unique_ptr<ImageDecoder> makeSstv(double fs, const std::string& mode) { return std::make_unique<Sstv>(fs, mode); }

}  // namespace sdr::sat
