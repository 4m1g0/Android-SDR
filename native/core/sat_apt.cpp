// NOAA APT: port of websdr/apps/sat/apt.py (web-sdr, GPL-3.0-or-later).
// A subcarrier of 2400 Hz modulated in amplitude with 4160 pixels/s, 2 lines/s: sync A (39 pixels), space (47), image A (909), telemetry (45), and
// the same for B.  FM audio at 20.8 kHz -> envelope -> 4160 pixels/s -> correlation with sync A -> lines -> levels from the telemetry wedges.
#include <array>
#include <numeric>

#include "sat_decoders.h"

namespace sdr::sat {

namespace {

constexpr int kAudio = 20800, kRatio = 5, kLine = 2080, kImg = 909, kSync = 39, kTel = 45;
constexpr int kAt[2] = {kSync + 47, 1040 + kSync + 47};        // image A and B in the line
constexpr int kMinLines = 24, kMaxLines = 3600;                // 30 minutes: 27 MB

using Line = std::vector<float>;                    // image A, image B, mean of telemetry A

struct Telemetry {
    bool found = false, valid = false;
    int channel = 0;
    std::array<double, 16> wedges{};
};

// The 16 wedges of 8 lines, from the fall between wedge 8 (white) and wedge 9 (black).
Telemetry telemetry(const std::vector<double>& s) {
    Telemetry t;
    const int n = static_cast<int>(s.size());
    std::vector<double> m, best;
    double bestDrop = -1e30;
    for (int ph = 0; ph < 8; ++ph) {
        const int nb = (n - ph) / 8;
        if (nb < 17) continue;
        m.assign(nb, 0);
        for (int i = 0; i < nb * 8; ++i) m[i / 8] += s[ph + i] / 8;
        double drop = -1e30;
        for (int i = 1; i < nb; ++i) drop = std::max(drop, m[i - 1] - m[i]);
        if (drop > bestDrop) bestDrop = drop, best = m;
    }
    if (best.empty()) return t;
    const auto [lo, hi] = std::minmax_element(best.begin(), best.end());
    const double limit = 0.5 * (*hi - *lo);
    int first = -1;
    for (size_t i = 1; i < best.size() && first < 0; ++i)
        if (best[i - 1] - best[i] > limit) first = static_cast<int>(i);
    if (first < 0) return t;
    int frames = 0;
    for (size_t j = static_cast<size_t>((first + 8) % 16); j + 16 <= best.size(); j += 16, ++frames)
        for (int i = 0; i < 16; ++i) t.wedges[i] += best[j + i];
    if (!frames) return t;
    for (double& w : t.wedges) w /= frames;
    t.found = true;
    t.valid = t.wedges[8] < t.wedges[0];
    for (int i = 1; i < 8; ++i) t.valid = t.valid && t.wedges[i] > t.wedges[i - 1];
    if (t.valid) {
        for (int i = 1; i < 6; ++i)
            if (std::fabs(t.wedges[i] - t.wedges[15]) < std::fabs(t.wedges[t.channel] - t.wedges[15])) t.channel = i;
        ++t.channel;
    }
    return t;
}

float percentile(std::vector<float>& v, double p) {
    const double at = p / 100 * static_cast<double>(v.size() - 1);
    const auto k = static_cast<std::ptrdiff_t>(at);
    std::nth_element(v.begin(), v.begin() + k, v.end());
    const float a = v[k], b = k + 1 < static_cast<std::ptrdiff_t>(v.size()) ? *std::min_element(v.begin() + k + 1, v.end()) : a;
    return a + (b - a) * static_cast<float>(at - static_cast<double>(k));
}

struct Levels {
    float lo = 0, hi = 255;
    uint8_t apply(float v) const { return static_cast<uint8_t>(std::clamp((v - lo) / (hi - lo) * 255.f, 0.f, 255.f)); }
};

float unit(float v) { return std::clamp(v, 0.f, 1.f); }

// Sea blue, land green to brown, clouds white.
void falseColour(uint8_t vis, uint8_t ir, uint8_t* rgb) {
    const float v = vis / 255.f, t = ir / 255.f;
    const float cloud = std::max(unit((t - 0.55f) / 0.25f), unit((v - 0.72f) / 0.2f) * unit(t * 2)), land = unit((v - 0.22f) / 0.25f);
    const float sea[3] = {10 + 40 * v, 40 + 90 * v, 100 + 120 * v}, ground[3] = {50 + 150 * v, 80 + 110 * v, 30 + 50 * v};
    const float white = 150 + 105 * std::max(v, t);
    for (int c = 0; c < 3; ++c)
        rgb[c] = static_cast<uint8_t>(std::clamp((sea[c] * (1 - land) + ground[c] * land) * (1 - cloud) + white * cloud, 0.f, 255.f));
}

class Apt : public ImageDecoder {
public:
    explicit Apt(double fs) : front_(fs, 40000, kAudio), analytic_(kAudio, 450, 4300, kAudio / 200 | 1) {
        const std::vector<double> h = firwinKaiser(101, 2150, 6, kAudio);
        lp_ = Resampler<float>(h, 1, kRatio);
        for (int i = 0; i < kSync; ++i) tmpl_[i] = i >= 4 && i < 32 && (i - 4) % 4 < 2 ? 1.f : 0.f;
        const float mean = 14.f / kSync, norm = std::sqrt(14 * (1 - mean) * (1 - mean) + 25 * mean * mean);
        for (float& v : tmpl_) v = (v - mean) / norm;
    }

    void process(const cf* x, size_t n, Sink& sink, std::vector<float>& audio) override {
        front_.process(x, n);
        audio = front_.audio48();
        analytic_.process(front_.audio(), z_);
        env_.resize(z_.size());
        for (size_t i = 0; i < z_.size(); ++i) env_[i] = std::abs(z_[i]);
        lp_.process(env_.data(), env_.size(), new_);
        px_.insert(px_.end(), new_.begin(), new_.end());
        while (locked_ ? nextLine(sink) : acquire(sink)) {}
        const int64_t have = static_cast<int64_t>(px_.size());
        const int64_t drop = std::min(have, locked_ ? static_cast<int64_t>(next_) - 64 - base_ : static_cast<int64_t>(from_));
        if (drop > 0) {
            px_.erase(px_.begin(), px_.begin() + static_cast<std::ptrdiff_t>(drop));
            base_ += drop;
            from_ = 0;
        }
    }

    void finish(Sink& sink) override {
        if (open_) close(sink, true);
        locked_ = false;
    }

    void retuned() override { locked_ = fresh_ = false; }       // looks for the sync again and goes on with the same image

    bool locked() const override { return locked_; }
    double levelDb() const override { return front_.levelDb(); }
    bool snrDb(double& db) const override { return front_.snrDb(db); }
    std::string text() const override { return locked_ ? "APT locked" : "searching for the APT sync"; }
    int line() const override { return lines_ ? static_cast<int>(lines_->size()) : 0; }
    void status(Json& j) const override { j.add("quality", locked_ ? quality_ : 0.0, 2).add("clock_ppm", period_ / kLine * 1e6, 1); }

private:
    // Correlation coefficient of sync A with the 39 pixels from px_[at].
    float correlation(size_t at) const {
        double c = 0, s = 0, s2 = 0;
        for (int i = 0; i < kSync; ++i) {
            const double v = px_[at + i];
            c += v * tmpl_[i];
            s += v;
            s2 += v * v;
        }
        const double mean = s / kSync;
        return static_cast<float>(c / std::sqrt(std::max(s2 / kSync - mean * mean, 1e-12) * kSync));
    }

    bool acquire(Sink& sink) {
        constexpr size_t need = kLine * 6 + 64;
        if (px_.size() < from_ + need) return false;
        std::vector<float> folded(kLine);
        for (int k = 0; k < 6; ++k)                 // whole lines whose last window is complete
            for (int i = 0; i < kLine; ++i) folded[i] += correlation(from_ + static_cast<size_t>(k * kLine + i)) / 6;
        const int p = static_cast<int>(std::max_element(folded.begin(), folded.end()) - folded.begin());
        const float peak = folded[p];
        for (float& v : folded) v = std::fabs(v);
        std::nth_element(folded.begin(), folded.begin() + kLine / 2, folded.end());
        if (peak >= 0.45f && peak > 2.5f * (folded[kLine / 2] + 1e-6f)) {
            locked_ = true;
            next_ = static_cast<double>(base_ + static_cast<int64_t>(from_) + p);
            from_ = 0;
            low_ = 0;
            misses_ = 0;
            if (!open_) {
                open_ = true;
                lines_ = std::make_shared<std::vector<Line>>();
                good_ = 0;
                gains_.clear();
                ImageInfo info;
                info.mode = "apt";
                info.title = "APT";
                info.width = 2 * kImg;
                info.extra = "{\"split\":909}";
                sink.start(info);
            }
            return true;
        }
        from_ += need - kLine;                      // nothing in 3 s: goes on, keeping the last line
        if (open_ && ++misses_ > 5) close(sink, false);
        return true;
    }

    bool nextLine(Sink& sink) {
        const double expected = next_;
        if (static_cast<int64_t>(expected) + kLine + 24 - base_ > static_cast<int64_t>(px_.size())) return false;
        // best position of sync A within 8 pixels
        const int64_t centre = std::llround(expected) - base_, first = std::max<int64_t>(0, centre - 8);
        float c[17];
        const int count = static_cast<int>(centre + 9 - first);
        for (int i = 0; i < count; ++i) c[i] = correlation(static_cast<size_t>(first + i));
        const int k = static_cast<int>(std::max_element(c, c + count) - c);
        quality_ = c[k];
        const bool good = quality_ >= 0.6;
        double anchor = expected;
        if (good) {
            anchor = static_cast<double>(base_ + first + k);
            if (k > 0 && k < count - 1) {
                const double den = c[k - 1] - 2 * c[k] + c[k + 1];
                if (std::fabs(den) > 1e-9) anchor += 0.5 * (c[k - 1] - c[k + 1]) / den;
            }
            if (fresh_) period_ = 0.9 * period_ + 0.1 * (anchor - prev_ - kLine);
            low_ = 0;
        } else if (++low_ > 20) {                   // signal lost
            close(sink, false);
            locked_ = false;
            from_ = static_cast<size_t>(std::max<int64_t>(0, static_cast<int64_t>(expected) - base_));
            return true;
        }
        fresh_ = true;
        prev_ = anchor;
        px2_.resize(kLine);
        const int64_t at = static_cast<int64_t>(std::floor(anchor));
        const float fr = static_cast<float>(anchor - static_cast<double>(at));
        const float* src = &px_[static_cast<size_t>(std::max<int64_t>(0, at - base_))];
        for (int i = 0; i < kLine; ++i) px2_[i] = src[i] * (1 - fr) + src[i + 1] * fr;
        // level of reference: the mean of the sync, that does not depend on the bandwidth of the receiver
        float ref = std::accumulate(px2_.begin(), px2_.begin() + kSync, 0.f) / kSync;
        if (good) {
            gains_.push_back(ref);
            if (gains_.size() > 16) gains_.erase(gains_.begin());
        }
        if (!gains_.empty()) {
            std::vector<float> g = gains_;
            std::sort(g.begin(), g.end());
            ref = 0.5f * (g[(g.size() - 1) / 2] + g[g.size() / 2]);
        }
        const float gain = 91.5f / std::max(ref, 1e-9f);
        Line line(2 * kImg + 1);
        for (int s = 0; s < 2; ++s)
            for (int i = 0; i < kImg; ++i) line[s * kImg + i] = px2_[kAt[s] + i] * gain;
        line[2 * kImg] = std::accumulate(px2_.begin() + kAt[0] + kImg, px2_.begin() + kAt[0] + kImg + kTel, 0.f) / kTel * gain;
        std::vector<uint8_t> row(2 * kImg);
        for (int i = 0; i < 2 * kImg; ++i) row[i] = static_cast<uint8_t>(std::clamp(line[i], 0.f, 255.f));
        lines_->push_back(std::move(line));
        if (good) good_ = lines_->size();
        sink.rows(static_cast<int>(lines_->size()) - 1, 1, row.data());
        next_ = anchor + kLine + period_;
        if (lines_->size() >= kMaxLines) {          // the next line starts another image
            close(sink, true);
            locked_ = false;
        }
        return true;
    }

    void close(Sink& sink, bool complete) {
        open_ = false;
        fresh_ = false;
        const std::shared_ptr<std::vector<Line>> lines = std::move(lines_);
        lines_.reset();
        const int received = static_cast<int>(lines->size());
        lines->resize(good_);                       // the lines without a sync at the end are noise
        const int n = static_cast<int>(lines->size());
        const bool image = n >= kMinLines;
        if (!image) {
            sink.done(received, complete, true, true, "{}");
            return;
        }
        std::vector<double> strip(n);
        for (int i = 0; i < n; ++i) strip[i] = (*lines)[i][2 * kImg];
        const Telemetry tel = telemetry(strip);
        Levels lv[2];
        const bool calibrated = tel.valid && tel.wedges[7] - tel.wedges[8] > 30;
        for (int s = 0; s < 2; ++s) {
            if (calibrated) {
                lv[s].lo = static_cast<float>(tel.wedges[8]);
                lv[s].hi = static_cast<float>(tel.wedges[7]);
                continue;
            }
            std::vector<float> all;
            all.reserve(static_cast<size_t>(n) * kImg);
            for (const Line& l : *lines) all.insert(all.end(), l.begin() + s * kImg, l.begin() + (s + 1) * kImg);
            lv[s].lo = percentile(all, 1);
            lv[s].hi = percentile(all, 99.5);
            if (lv[s].hi - lv[s].lo < 1) lv[s].hi = lv[s].lo + 1;
        }
        Json extra;
        extra.add("split", kImg).add("calibration", calibrated ? "telemetry" : "percentile");
        tel.channel ? extra.add("channel_a", tel.channel) : extra.null("channel_a");
        if (tel.found) {
            std::string w = "[";
            for (double v : tel.wedges) w += (w.size() > 1 ? "," : "") + Json::number(v, 1);
            extra.raw("wedges", w + "]");
        }
        extra.add("duration_s", n / 2.0, 1);
        sink.done(received, complete, false, false, extra.str());
        ImageInfo info;
        info.mode = "apt";
        info.title = "APT A+B";
        info.width = 2 * kImg;
        info.height = n;
        info.extra = extra.str();
        const std::array<Levels, 2> l{lv[0], lv[1]};
        sink.image(info, complete, [lines, l](int y, uint8_t* row) {
            const Line& in = (*lines)[y];
            for (int i = 0; i < 2 * kImg; ++i) row[i] = l[i / kImg].apply(in[i]);
        });
        info.title = "APT false colour";
        info.width = kImg;
        info.channels = 3;
        info.extra = "{}";
        sink.image(info, complete, [lines, l](int y, uint8_t* row) {
            const Line& in = (*lines)[y];
            for (int i = 0; i < kImg; ++i) falseColour(l[0].apply(in[i]), l[1].apply(in[kImg + i]), row + 3 * i);
        });
    }

    FmFront front_;
    Analytic analytic_;
    Resampler<float> lp_;
    float tmpl_[kSync];
    std::vector<cf> z_;
    std::vector<float> env_, new_, px_, px2_, gains_;
    int64_t base_ = 0;                              // index of px_[0]
    size_t from_ = 0;                               // start of the search in px_
    bool locked_ = false, open_ = false, fresh_ = false;        // fresh_: prev_ belongs to the line before
    double next_ = 0, prev_ = 0, period_ = 0, quality_ = 0;
    int low_ = 0, misses_ = 0;
    size_t good_ = 0;                               // lines up to the last one with a sync
    std::shared_ptr<std::vector<Line>> lines_;
};

}  // namespace

std::unique_ptr<ImageDecoder> makeApt(double fs) { return std::make_unique<Apt>(fs); }

}  // namespace sdr::sat
