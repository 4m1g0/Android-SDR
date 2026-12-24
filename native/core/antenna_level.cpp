// Field test of antennas: level of the channel of a known transmitter, continuous or in bursts.  Port of the meter of
// websdr/apps/antennas/measure.py (web-sdr, GPL-3.0-or-later).  All is relative to full scale.
#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

#include "antenna.h"
#include "antenna_designs.h"
#include "json.h"

namespace sdr {

using antenna::cd;

constexpr double kBlockS = 0.005, kReportS = 0.2, kSkipS = 0.4;             // kSkipS: what the radio had already received before the button
constexpr size_t kNoiseBlocks = 200;
constexpr int kBursts = 3, kQuiet = 8;                                      // 40 ms of silence separate two bursts

static double levelDb(double p) { return 10 * std::log10(std::max(p, 1e-20)); }

static double median(std::vector<double> v) {
    if (v.empty()) return 0;
    const size_t k = v.size() / 2;
    std::nth_element(v.begin(), v.begin() + static_cast<ptrdiff_t>(k), v.end());
    return v.size() % 2 ? v[k] : (v[k] + *std::max_element(v.begin(), v.begin() + static_cast<ptrdiff_t>(k))) / 2;
}

struct LevelBlock {
    double power, noise;
    bool clipped;
};

// Power inside the channel, and the noise it would have by itself (from the sides), every 5 ms.
class LevelMeter {
public:
    LevelMeter(double fs, double offset, double bw) : fft_(powerOfTwo(fs)) {
        const int m = fft_.size();
        parts_ = std::max(1, static_cast<int>(fs * kBlockS / m + 1e-9));
        n_ = m * parts_;
        double sum = 0;
        for (int i = 0; i < n_; ++i) {
            window_.push_back(static_cast<float>(0.5 - 0.5 * std::cos(2 * kPi * i / (n_ - 1))));
            sum += static_cast<double>(window_[i]) * window_[i];
        }
        scale_ = 1 / (n_ * sum);
        for (int k = 0; k < n_; ++k) {
            const double f = (k < (n_ + 1) / 2 ? k : k - n_) * fs / n_, d = std::fabs(f - offset);
            const bool in = d <= bw / 2, side = d >= 0.75 * bw + 1e3 && d <= std::max(2 * bw, 60e3) && std::fabs(f) < 0.42 * fs && std::fabs(f) > 10e3;
            if (!in && !side) continue;
            Bin b{k % m, in, {}};
            for (int r = 0; r < parts_; ++r) {
                const double a = -2 * kPi * static_cast<double>(static_cast<int64_t>(r) * k % n_) / n_;
                b.turn.emplace_back(static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a)));
            }
            bins_.push_back(std::move(b));
            inside_ += in;
            sides_ += side;
        }
        work_.assign(parts_, std::vector<cf>(m));
        buf_.reserve(n_);
    }
    bool valid() const { return inside_ > 0 && sides_ > 0; }
    double seconds(double fs) const { return n_ / fs; }
    void forgetNoise() { noises_.clear(); }

    void process(const cf* iq, size_t n, std::vector<LevelBlock>& out) {
        while (n) {
            const size_t k = std::min(n, n_ - buf_.size());
            buf_.insert(buf_.end(), iq, iq + k);
            iq += k;
            n -= k;
            if (buf_.size() < static_cast<size_t>(n_)) return;
            out.push_back(block());
            buf_.clear();
        }
    }

private:
    struct Bin {
        int at;                                     // in the short transforms
        bool inside;
        std::vector<cf> turn;
    };
    static int powerOfTwo(double fs) {              // the block is a small multiple of it: 5 x 1024 at 1.024 MS/s
        int m = 64;
        while (m < 1024 && 2 * m <= fs * kBlockS) m *= 2;
        return m;
    }
    LevelBlock block() {
        int clip = 0;
        for (int i = 0; i < n_; ++i) {
            const cf v = buf_[i];
            clip += std::fabs(v.real()) > 0.99f || std::fabs(v.imag()) > 0.99f;
            work_[i % parts_][i / parts_] = v * window_[i];
        }
        for (auto& w : work_) fft_.forward(w.data());
        double total = 0;
        std::vector<double> side;
        side.reserve(sides_);
        for (const Bin& b : bins_) {
            float re = 0, im = 0;
            for (int r = 0; r < parts_; ++r) {
                const cf x = work_[r][b.at], t = b.turn[r];
                re += x.real() * t.real() - x.imag() * t.imag();
                im += x.real() * t.imag() + x.imag() * t.real();
            }
            const double p = (static_cast<double>(re) * re + static_cast<double>(im) * im) * scale_;
            if (b.inside) total += p;
            else side.push_back(p);
        }
        if (noises_.size() >= kNoiseBlocks) noises_.erase(noises_.begin());
        noises_.push_back(median(std::move(side)) / std::log(2.0) * inside_);          // median of an exponential -> mean
        return {total, median(noises_), clip > 1e-3 * n_};
    }

    Fft fft_;
    int parts_ = 1, n_ = 0, inside_ = 0, sides_ = 0;
    double scale_ = 0;
    std::vector<float> window_;
    std::vector<Bin> bins_;
    std::vector<std::vector<cf>> work_;
    std::vector<cf> buf_;
    std::vector<double> noises_;                    // of the last second
};

// One measurement: feed it until it gives a result.
class LevelTake {
public:
    LevelTake(bool bursts, double seconds, double blockS)
        : bursts_(bursts), blockS_(blockS), need_(std::max<size_t>(1, static_cast<size_t>(seconds / blockS + 1e-9))), skip_(static_cast<int>(kSkipS / blockS + 1e-9)) {}

    double progress() const {
        const double t = static_cast<double>(p_.size()) / static_cast<double>(need_);
        return std::min(1.0, bursts_ ? std::max(static_cast<double>(runs_.size()) / (kBursts + 1), t) : t);
    }

    // -> the message with the result, or empty
    std::string feed(const LevelBlock& b) {
        if (skip_ > 0) {
            --skip_;
            return "";
        }
        p_.push_back(b.power);
        noise_.push_back(b.noise);
        if (!bursts_) {
            clip_ += b.clipped;
            return p_.size() >= need_ ? steady() : "";
        }
        if (b.power > 2 * b.noise) {
            if (quiet_ >= kQuiet) runs_.emplace_back();
            quiet_ = 0;
            runs_.back().push_back(b.power - b.noise);
            clip_ += b.clipped;
        } else if (++quiet_ == kQuiet && !runs_.empty() && runs_.back().size() < 2) {
            runs_.pop_back();                       // one block alone is a peak of the noise or a click
        }
        const bool endless = !runs_.empty() && static_cast<double>(runs_.back().size()) * blockS_ >= 3;       // no need to wait for more
        return endless || (runs_.size() >= kBursts && quiet_ >= kQuiet) || p_.size() >= need_ ? burst() : "";
    }

private:
    std::string done(double level, double noise, double spread, bool below, size_t count) const {
        size_t blocks = p_.size();
        if (bursts_) {
            blocks = 0;
            for (const auto& r : runs_) blocks += r.size();
        }
        return Json().add("type", "measured").add("kind", bursts_ ? "bursts" : "steady").add("db", levelDb(level), 2)
            .add("snr_db", levelDb(level) - levelDb(noise), 1).add("spread_db", spread, 2).add("below", below)
            .add("clipped", static_cast<double>(clip_) > 0.02 * static_cast<double>(std::max<size_t>(1, blocks))).add("count", count).str();
    }
    std::string steady() const {
        // median: short messages of others on the channel do not count; below a tenth of the noise its unevenness decides
        const double noise = median(noise_), s = median(p_) - noise, floor = 0.1 * noise;
        constexpr size_t k = 40;                    // fifths of a second
        double lo = 1e300, hi = -1e300;
        for (size_t i = 0; i + k <= p_.size(); i += k) {
            double sum = 0;
            for (size_t j = 0; j < k; ++j) sum += p_[i + j] / k;
            lo = std::min(lo, sum - noise);
            hi = std::max(hi, sum - noise);
        }
        return done(std::max(s, floor), noise, s > floor && hi > lo ? levelDb(hi) - levelDb(std::max(lo, floor)) : 0, s <= floor, 1);
    }
    std::string burst() const {
        const double noise = median(noise_);
        std::vector<double> levels;
        for (std::vector<double> r : runs_) {       // the blocks at the ends of a burst are only partly full
            std::sort(r.begin(), r.end());
            const double at = 0.9 * static_cast<double>(r.size() - 1);
            const size_t i = static_cast<size_t>(at), j = std::min(i + 1, r.size() - 1);
            const double p90 = r[i] + (r[j] - r[i]) * (at - static_cast<double>(i));
            r.erase(r.begin(), std::lower_bound(r.begin(), r.end(), p90 / 2));
            levels.push_back(median(std::move(r)));
        }
        if (levels.empty()) return done(2 * noise, noise, 0, true, 0);
        const auto [lo, hi] = std::minmax_element(levels.begin(), levels.end());
        return done(median(levels), noise, levelDb(*hi) - levelDb(*lo), false, levels.size());
    }

    bool bursts_;
    double blockS_;
    size_t need_;
    int skip_, clip_ = 0, quiet_ = 99;
    std::vector<double> p_, noise_;
    std::vector<std::vector<double>> runs_;         // powers of each burst
};

class LevelDecoder : public Decoder {
public:
    void configure(double centerHz, double sampleRate) override {
        center_ = centerHz;
        fs_ = sampleRate;
        rebuild();
    }

    bool set(const std::string& key, const std::string& value) override {
        if (key == "kind") {
            if (value != "steady" && value != "bursts") return false;
            bursts_ = value == "bursts";
            return true;
        }
        double v;
        if (!antenna::parseNumber(value, v)) return false;
        if (key == "channel_hz") {
            if (v < 1e5 || v > 1e10) return false;
            channel_ = v;
        } else if (key == "bandwidth_hz") {
            if (v < 5e3 || v > 250e3) return false;
            bw_ = v;
        } else if (key == "measure") {
            if (v == 0) {
                seconds_ = 0;
                take_.reset();
                return true;
            }
            if (v < (bursts_ ? 1 : 0.4) || v > (bursts_ ? 300 : 30)) return false;
            seconds_ = v;
            takeBursts_ = bursts_;
            start();
            return true;
        } else {
            return false;
        }
        rebuild();
        return true;
    }

    void process(const cf* iq, size_t n, double, DecoderOutput& out) override {
        if (!meter_) return;
        const size_t report = static_cast<size_t>(fs_ * kReportS);
        while (n) {
            const size_t k = std::min(n, report - seen_);
            for (size_t i = 0; i < k; ++i) peak_ = std::max({peak_, std::fabs(iq[i].real()), std::fabs(iq[i].imag())});
            blocks_.clear();
            if (meter_->valid()) meter_->process(iq, k, blocks_);
            for (const LevelBlock& b : blocks_) {
                strongest_ = std::max(strongest_, b.power);
                noise_ = b.noise;
                clipped_ = clipped_ || b.clipped;
                if (!take_) continue;
                const std::string r = take_->feed(b);
                if (r.empty()) continue;
                out.messages.push_back(r);
                take_.reset();
                seconds_ = 0;
            }
            iq += k;
            n -= k;
            seen_ += k;
            if (seen_ == report) level(out);
        }
    }

private:
    void rebuild() {                                // a measurement in progress starts again
        meter_.reset();
        if (fs_ >= 20e3 && channel_ > 0) meter_.emplace(fs_, channel_ - center_, bw_);
        clear();
        if (seconds_ > 0) start();
    }
    void clear() {
        seen_ = 0;
        peak_ = 0;
        strongest_ = noise_ = 0;
        clipped_ = false;
    }
    void start() {
        if (!meter_) return;                        // it starts in configure()
        meter_->forgetNoise();                      // the noise of the position before says nothing about this one
        take_.emplace(takeBursts_, seconds_, meter_->seconds(fs_));
    }
    void level(DecoderOutput& out) {                // the strongest 5 ms, so that short bursts are seen too
        const double s = strongest_ - noise_;
        Json j;
        j.add("type", "level");
        if (meter_->valid() && s > noise_) j.add("db", levelDb(s), 1).add("snr_db", levelDb(s) - levelDb(noise_), 1);
        else j.null("db").null("snr_db");
        meter_->valid() ? j.add("noise_db", levelDb(noise_), 1) : j.null("noise_db");
        j.add("peak_dbfs", 20 * std::log10(std::max(static_cast<double>(peak_), 1e-6)), 1).add("clipped", clipped_).add("in_band", meter_->valid());
        take_ ? j.add("progress", take_->progress(), 2) : j.null("progress");
        out.messages.push_back(j.str());
        clear();
    }

    double center_ = 0, fs_ = 0, channel_ = 0, bw_ = 30e3, seconds_ = 0;
    bool bursts_ = false, takeBursts_ = false;
    std::optional<LevelMeter> meter_;
    std::optional<LevelTake> take_;
    std::vector<LevelBlock> blocks_;
    size_t seen_ = 0;
    float peak_ = 0;
    double strongest_ = 0, noise_ = 0;
    bool clipped_ = false;
};

std::unique_ptr<Decoder> makeLevelDecoder() { return std::make_unique<LevelDecoder>(); }

}  // namespace sdr
