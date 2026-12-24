#include "sat.h"

#include <cstdlib>
#include <deque>
#include <numeric>

#include "sat_decoders.h"

namespace sdr {
namespace sat {

// ------------------------------------------------------------------ parts shared by APT and SSTV

FmFront::FmFront(double fs, double bandwidth, int outRate) {
    const int m = std::max(1, static_cast<int>(fs / std::max(96000.0, 2.5 * bandwidth)));
    const double fs1 = fs / m, pass = bandwidth / 2;
    const std::vector<double> h = lowpassTaps(fs, pass, std::max(fs1 - pass, pass * 1.2));
    dec_ = Resampler<cf>(h, 1, m);
    double h2 = 0;
    for (double v : h) h2 += v * v;
    noiseDb_ = 10 * std::log10(fs * h2 / bandwidth);
    const int64_t num = static_cast<int64_t>(kAudioRate) * m, den = std::llround(fs), g = std::gcd(num, den);
    const int up = static_cast<int>(num / g), down = static_cast<int>(den / g);
    const double pa = 0.4 * bandwidth, sa = std::min(0.7 * bandwidth, 22000.0);
    to48_ = Resampler<float>(lowpassTaps(fs1 * up, std::min(pa, sa * 0.8), sa), up, down);
    const int g2 = std::gcd(outRate, kAudioRate), up2 = outRate / g2;
    const double cut = 0.45 * std::min(kAudioRate, outRate);
    rs_ = Resampler<float>(lowpassTaps(static_cast<double>(kAudioRate) * up2, cut, cut * 1.25, 55), up2, kAudioRate / g2);
    gain_ = static_cast<float>(0.9 * fs1 / (2 * kPi * bandwidth / 2.5));
}

void FmFront::process(const cf* x, size_t n) {
    dec_.process(x, n, chan_);
    base_.resize(chan_.size());
    double p2 = 0, p4 = 0;
    for (size_t i = 0; i < chan_.size(); ++i) {
        const cf a = chan_[i], b = prev_;
        const double p = std::norm(a);
        p2 += p;
        p4 += p * p;
        base_[i] = gain_ * std::atan2(a.imag() * b.real() - a.real() * b.imag(), a.real() * b.real() + a.imag() * b.imag());
        prev_ = a;
    }
    if (!chan_.empty()) {
        p2 /= static_cast<double>(chan_.size());
        p4 /= static_cast<double>(chan_.size());
        level_ = 10 * std::log10(p2 + 1e-13);
        const double k = m2_ > 0 ? 0.1 : 1;         // about half a second
        m2_ += k * (p2 - m2_);
        m4_ += k * (p4 - m4_);
    }
    to48_.process(base_.data(), base_.size(), audio_);
    rs_.process(audio_.data(), audio_.size(), out_);
}

bool FmFront::snrDb(double& db) const {
    const double s = std::sqrt(std::max(0.0, 2 * m2_ * m2_ - m4_));      // moments of a constant envelope in Gaussian noise
    if (m2_ < 1e-12 || s < 0.05 * m2_) return false;
    db = std::min(50.0, 10 * std::log10(s / std::max(m2_ - s, 1e-6 * m2_)) + noiseDb_);
    return true;
}

static double kaiser(int i, int n, double beta) {
    const auto i0 = [](double x) {
        double sum = 1, term = 1;
        for (int k = 1; k < 60; ++k) sum += term *= (x / (2 * k)) * (x / (2 * k));
        return sum;
    };
    const double r = 2.0 * i / (n - 1) - 1;
    return i0(beta * std::sqrt(std::max(0.0, 1 - r * r))) / i0(beta);
}

Analytic::Analytic(double fs, double lo, double hi, int nb) {
    const auto sinc = [](double x) { return std::fabs(x) < 1e-12 ? 1.0 : std::sin(kPi * x) / (kPi * x); };
    constexpr int nh = 121;
    std::vector<double> bp(nb), h(nh);
    const double a = lo / (fs / 2), b = hi / (fs / 2);
    double gain = 0;
    for (int i = 0; i < nb; ++i) {
        const double m = i - (nb - 1) / 2.0;
        bp[i] = (b * sinc(b * m) - a * sinc(a * m)) * kaiser(i, nb, 6);
        gain += bp[i] * std::cos(kPi * m * 0.5 * (a + b));
    }
    for (int i = 0; i < nh; ++i) h[i] = (i - nh / 2) % 2 ? 2 / (kPi * (i - nh / 2)) * kaiser(i, nh, 6) : 0;
    const int n = nb + nh - 1;
    re_.assign(n, 0);
    im_.assign(n, 0);
    for (int i = 0; i < nb; ++i) re_[n - 1 - i - nh / 2] = static_cast<float>(bp[i] / gain);
    for (int i = 0; i < n; ++i) {
        double s = 0;
        for (int k = std::max(0, i - nh + 1); k <= std::min(i, nb - 1); ++k) s += bp[k] * h[i - k];
        im_[n - 1 - i] = static_cast<float>(s / gain);
    }
    hist_.assign(n - 1, 0);
}

void Analytic::process(const std::vector<float>& x, std::vector<cf>& out) {
    const size_t len = re_.size();
    hist_.insert(hist_.end(), x.begin(), x.end());
    out.resize(x.size());
    for (size_t i = 0; i < x.size(); ++i) {
        const float *p = &hist_[i], *a = re_.data(), *b = im_.data();
        float re = 0, im = 0;
        for (size_t k = 0; k < len; ++k) {
            re += a[k] * p[k];
            im += b[k] * p[k];
        }
        out[i] = cf(re, im);
    }
    hist_.erase(hist_.begin(), hist_.end() - static_cast<std::ptrdiff_t>(len - 1));
}

// ------------------------------------------------------------------ messages

static std::string base64(const uint8_t* p, size_t n) {
    static const char kSet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string s((n + 2) / 3 * 4, '=');
    char* o = &s[0];
    for (size_t i = 0; i < n; i += 3, o += 4) {
        const uint32_t v = static_cast<uint32_t>(p[i] << 16 | (i + 1 < n ? p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0));
        o[0] = kSet[v >> 18];
        o[1] = kSet[v >> 12 & 63];
        if (i + 1 < n) o[2] = kSet[v >> 6 & 63];
        if (i + 2 < n) o[3] = kSet[v & 63];
    }
    return s;
}

// Turns the images into messages.  They wait in a queue: a whole pass is tens of MB, that are written only when they are taken out.
class Messages : public Sink {
public:
    double time = 0;                                // Unix time of the last sample processed

    void start(const ImageInfo& info) override {
        live_ = info;
        id_ = nextId_++;
        open_ = true;
        lastFlush_ = time;
        text(startText(id_, info, false, 0));
    }
    void rows(int y, int count, const uint8_t* px) override {
        if (!open_) return;
        const size_t w = static_cast<size_t>(live_.width) * live_.channels;
        for (int i = 0; i < count; ++i, ++y, px += w) {
            if (!rows_.empty() && (y < y_ || y > y_ + have() || (y == y_ + have() && rows_.size() + w > kMaxRaw))) flush();
            if (rows_.empty()) y_ = y;
            const size_t at = static_cast<size_t>(y - y_) * w;
            if (at == rows_.size()) rows_.resize(at + w);
            std::copy(px, px + w, rows_.begin() + static_cast<std::ptrdiff_t>(at));
        }
    }
    void done(int height, bool complete, bool last, bool discard, const std::string& extra) override {
        if (!open_) return;
        flush();
        text(doneText(id_, live_, height, complete, last, discard, extra));
        open_ = false;
    }
    void image(const ImageInfo& info, bool complete, RowSource source) override {
        Item it;
        it.id = nextId_++;
        it.of = id_;
        it.info = info;
        it.complete = complete;
        it.source = std::move(source);
        queue_.push_back(std::move(it));
    }
    void text(std::string s) {
        Item it;
        it.text = std::move(s);
        queue_.push_back(std::move(it));
    }
    void tick() {                                   // the live rows go out at most 4 times per second
        if (!rows_.empty() && time - lastFlush_ >= 0.249) flush();
    }
    void drain(int count, std::vector<std::string>& out) {
        for (int rows = 0; !queue_.empty() && rows < count;) {
            Item& it = queue_.front();
            if (!it.source) {
                out.push_back(std::move(it.text));
                queue_.pop_front();
                continue;
            }
            if (it.y == 0) out.push_back(startText(it.id, it.info, true, it.of));
            const size_t w = static_cast<size_t>(it.info.width) * it.info.channels;
            const int n = std::min(static_cast<int>(kMaxRaw / w), it.info.height - it.y);
            std::vector<uint8_t> px(w * n);
            for (int i = 0; i < n; ++i) it.source(it.y + i, &px[w * i]);
            out.push_back(rowsText(it.id, it.y, it.info, px));
            ++rows;
            if ((it.y += n) < it.info.height) continue;
            out.push_back(doneText(it.id, it.info, it.info.height, it.complete, true, false, it.info.extra));
            queue_.pop_front();
        }
    }
    int liveId() const { return open_ ? id_ : 0; }
    int queued() const {
        return static_cast<int>(std::count_if(queue_.begin(), queue_.end(), [](const Item& i) { return static_cast<bool>(i.source); }));
    }

private:
    static constexpr size_t kMaxRaw = 48000;        // 64000 characters in base64
    struct Item {
        std::string text;
        int id = 0, of = 0, y = 0;
        bool complete = true;
        ImageInfo info;
        RowSource source;
    };
    int have() const { return static_cast<int>(rows_.size() / (static_cast<size_t>(live_.width) * live_.channels)); }
    void flush() {
        lastFlush_ = time;
        if (!rows_.empty()) text(rowsText(id_, y_, live_, rows_));
        rows_.clear();
    }
    std::string startText(int id, const ImageInfo& i, bool last, int of) const {
        Json j;
        j.add("type", "image_start").add("id", id).add("mode", i.mode).add("title", i.title).add("width", i.width);
        i.height ? j.add("height", i.height) : j.null("height");
        j.add("channels", i.channels).add("live", !last);
        if (of) j.add("of", of);
        return j.raw("extra", i.extra).add("t", time, 2).str();
    }
    static std::string rowsText(int id, int y, const ImageInfo& i, const std::vector<uint8_t>& px) {
        return Json().add("type", "rows").add("id", id).add("y", y).add("width", i.width).add("count", px.size() / (static_cast<size_t>(i.width) * i.channels))
            .add("channels", i.channels).add("data", base64(px.data(), px.size())).str();
    }
    std::string doneText(int id, const ImageInfo& i, int height, bool complete, bool last, bool discard, const std::string& extra) const {
        return Json().add("type", "image_done").add("id", id).add("mode", i.mode).add("title", i.title).add("width", i.width).add("height", height)
            .add("complete", complete).add("final", last).add("discard", discard).raw("extra", extra).add("t", time, 2).str();
    }

    std::deque<Item> queue_;
    ImageInfo live_;
    std::vector<uint8_t> rows_;                     // of the live image, from row y_
    int y_ = 0, id_ = 0, nextId_ = 1;
    bool open_ = false;
    double lastFlush_ = 0;
};

// ------------------------------------------------------------------ the decoder

class SatDecoder : public Decoder {
public:
    bool sounds() const override { return true; }
    void configure(double centerHz, double sampleRate) override {
        center_ = centerHz;
        block_.clear();
        jump_ = true;
        if (dec_ && sampleRate == fs_) {
            dec_->retuned();                        // the image goes on
            return;
        }
        fs_ = sampleRate;
        rebuild();
    }

    void process(const cf* iq, size_t n, double now, DecoderOutput& out) override {
        if (!n) msg_.drain(16, texts_);
        const size_t size = static_cast<size_t>(std::max(1.0, fs_ / kBlocks));
        while (n && fs_ > 0) {
            const size_t m = std::min(n, size - block_.size());
            block_.insert(block_.end(), iq, iq + m);
            iq += m;
            n -= m;
            msg_.time = now - static_cast<double>(n) / fs_;
            if (block_.size() == size) run();
        }
        out.messages.insert(out.messages.end(), std::make_move_iterator(texts_.begin()), std::make_move_iterator(texts_.end()));
        out.audio.insert(out.audio.end(), audio_.begin(), audio_.end());
        texts_.clear();
        audio_.clear();
    }

    bool set(const std::string& key, const std::string& v) override {
        double x = 0;
        if (key == "mode") {
            if (v != "apt" && v != "sstv" && v != "lrpt") return false;
            if (v != mode_) mode_ = v, rebuild();
        } else if (key == "channel_hz") {
            if (!number(v, 0, 1e11, x)) return false;
            if (x == channel_) return true;
            const bool other = std::fabs(x - channel_) > 10000;      // another signal, not a correction
            channel_ = x;
            jump_ = true;
            if (other) rebuild();
        } else if (key == "doppler_hz") {
            if (!number(v, -100000, 100000, x)) return false;
            doppler_ = x;
        } else if (key == "sstv_mode") {
            if (!validSstvMode(v)) return false;
            sstvMode_ = v;
            if (dec_) dec_->setMode(v);
        } else if (key == "lrpt_modulation" || key == "lrpt_diff") {
            const bool mod = key == "lrpt_modulation";
            if (!(v == "auto" || (mod ? v == "qpsk" || v == "oqpsk" : v == "none" || v == "nrzm" || v == "symbol"))) return false;
            std::string& now = mod ? lrpt_.modulation : lrpt_.diff;
            if (now != v) now = v, lrptChanged();
        } else if (key == "lrpt_symbol_rate") {
            if (v != "72000" && v != "80000") return false;
            if (lrpt_.symbolRate != std::atoi(v.c_str())) lrpt_.symbolRate = std::atoi(v.c_str()), lrptChanged();
        } else if (key == "lrpt_apids") {
            if (v != "0" && v != "1") return false;
            if (lrpt_.apids != (v == "1")) lrpt_.apids = v == "1", lrptChanged();
        } else if (key == "finish") {
            if (v != "1") return false;
            if (!block_.empty()) run();
            rebuild();
            msg_.text(Json().add("type", "finished").add("t", msg_.time, 2).str());
        } else {
            return false;
        }
        return true;
    }

private:
    static constexpr int kBlocks = 20;              // per second: the results do not depend on the blocks of the caller

    static bool number(const std::string& s, double lo, double hi, double& v) {
        if (s.empty() || s.find_first_not_of("0123456789.+-eE") != std::string::npos) return false;
        char* end;
        v = std::strtod(s.c_str(), &end);
        return *end == 0 && v >= lo && v <= hi;
    }

    void lrptChanged() {
        if (mode_ == "lrpt") rebuild();
    }

    void rebuild() {                                // closes the image and starts again
        if (dec_) dec_->finish(msg_);
        dec_.reset();
        block_.clear();
        jump_ = true;
        stateIn_ = 0;
        if (fs_ < 100000) return;
        if (mode_ == "apt") dec_ = makeApt(fs_);
        if (mode_ == "sstv") dec_ = makeSstv(fs_, sstvMode_);
        if (mode_ == "lrpt") dec_ = makeLrpt(fs_, lrpt_);
        to8k_ = Resampler<float>(lowpassTaps(kAudioRate, 3400, 4000), 1, kAudioRate / 8000);
    }

    // Moves the carrier to 0 Hz.  The shift goes to its new value in a straight line of one second, for the loops not to see a step.
    void mix() {
        const size_t n = block_.size();
        if (jump_ || std::fabs(doppler_ - shift_) > 2000) shift_ = target_ = doppler_, slope_ = 0;
        jump_ = false;
        if (doppler_ != target_) {
            target_ = doppler_;
            slope_ = (target_ - shift_) / fs_;
        }
        constexpr size_t kChunk = 256;
        for (size_t a = 0; a < n; a += kChunk) {
            const size_t e = std::min(n, a + kChunk);
            const double w = -2 * kPi * (channel_ + shift_ - center_) / fs_, cw = std::cos(w), sw = std::sin(w);
            double re = std::cos(phase_), im = std::sin(phase_);
            for (size_t i = a; i < e; ++i) {
                const float c = static_cast<float>(re), s = static_cast<float>(im), xr = block_[i].real(), xi = block_[i].imag();
                block_[i] = cf(xr * c - xi * s, xr * s + xi * c);
                const double t = re * cw - im * sw;
                im = re * sw + im * cw;
                re = t;
            }
            phase_ = std::fmod(phase_ + w * static_cast<double>(e - a), 2 * kPi);
            if (slope_ != 0) {
                shift_ += slope_ * static_cast<double>(e - a);
                if ((slope_ > 0) == (shift_ >= target_)) shift_ = target_, slope_ = 0;
            }
        }
    }

    bool inSpan() const {
        const double half = mode_ == "lrpt" ? 54000 : mode_ == "apt" ? 20000 : 8000;
        return std::fabs(channel_ + doppler_ - center_) + half < fs_ / 2;
    }

    void run() {
        const bool ok = dec_ && inSpan();
        if (ok) {
            mix();
            fm_.clear();
            dec_->process(block_.data(), block_.size(), msg_, fm_);
            if (!fm_.empty()) {
                to8k_.process(fm_.data(), fm_.size(), low_);
                for (float v : low_) audio_.push_back(std::clamp(v, -1.f, 1.f));
            }
            msg_.tick();
        }
        block_.clear();
        if (--stateIn_ < 0) {
            stateIn_ = kBlocks - 1;
            state(ok);
        }
        msg_.drain(4, texts_);
    }

    void state(bool ok) {
        double snr;
        Json j;
        j.add("type", "state").add("t", msg_.time, 2).add("mode", mode_).add("channel_hz", channel_, 1).add("doppler_hz", shift_, 1);
        j.add("locked", ok && dec_->locked());
        ok ? j.add("level_db", dec_->levelDb(), 1) : j.null("level_db");
        ok && dec_->snrDb(snr) ? j.add("snr_db", snr, 1) : j.null("snr_db");
        j.add("text", ok ? dec_->text() : dec_ ? "the channel is outside of the captured band" : "choose a mode");
        msg_.liveId() ? j.add("image", msg_.liveId()) : j.null("image");
        const int line = ok ? dec_->line() : 0, lines = ok ? dec_->lines() : 0;
        j.add("line", line);
        lines ? j.add("lines", lines).add("progress", static_cast<double>(line) / lines, 3) : j.null("lines").null("progress");
        j.add("queued", msg_.queued());
        if (ok) dec_->status(j);
        texts_.push_back(j.str());
    }

    double center_ = 0, fs_ = 0, channel_ = 0, doppler_ = 0, shift_ = 0, target_ = 0, slope_ = 0, phase_ = 0;
    bool jump_ = true;
    int stateIn_ = 0;
    std::string mode_, sstvMode_ = "auto";
    LrptOptions lrpt_;
    std::unique_ptr<ImageDecoder> dec_;
    Messages msg_;
    Resampler<float> to8k_;
    std::vector<cf> block_;
    std::vector<float> fm_, low_, audio_;
    std::vector<std::string> texts_;
};

}  // namespace sat

std::unique_ptr<Decoder> makeSatDecoder() { return std::make_unique<sat::SatDecoder>(); }

}  // namespace sdr
