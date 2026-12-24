// DMR decoder: one 12.5 kHz channel, both time slots.  Port of websdr/apps/dmr (web-sdr, GPL-3.0-or-later).
//
// Messages, with the fields of web-sdr (docs/dmr.md there): state (about twice a second), call {event: start | update | end, call}, event, message.
// Settings: channel_hz (anywhere in the band; until it is set, the centre), slot = 1 | 2 | auto (what is heard).
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <optional>

#include "decoder.h"
#include "dmr_tracker.h"
#include "json.h"

namespace sdr {
namespace {

using namespace dmr;

class DmrDecoder final : public Decoder {
public:
    bool sounds() const override { return true; }
    void configure(double centerHz, double sampleRate) override {
        center_ = centerHz, fs_ = sampleRate;
        rebuild();
    }

    bool set(const std::string& key, const std::string& value) override {
        if (key == "slot") {
            if (value != "1" && value != "2" && value != "auto") return false;
            link_.setListen(value == "auto" ? 0 : value[0] - '0');
            return true;
        }
        if (key != "channel_hz" || value.empty() || value.size() > 20 || value.find_first_not_of("0123456789.") != std::string::npos) return false;
        const double hz = std::strtod(value.c_str(), nullptr);
        if (hz < 1e6 || hz > 1e10) return false;
        if (channel_ && *channel_ == hz) return true;
        channel_ = hz;
        if (fs_ > 0) rebuild();
        return true;
    }

    void process(const cf* iq, size_t n, double now, DecoderOutput& out) override {
        if (!demod_ || !n) return;
        try {
            out.messages.insert(out.messages.end(), pending_.begin(), pending_.end());
            pending_.clear();
            takeClips(out);                                 // of the calls ended by a retune
            run(iq, n, now, out);
        } catch (...) {                                     // out of memory: start again
            in_.clear();
            link_.reset();
            started_ = false;
        }
    }

private:
    void rebuild() {
        link_.close("retuned", pending_);
        if (pending_.size() > 16) pending_.erase(pending_.begin(), pending_.end() - 16);
        link_.reset();
        link_.levelDb.reset();
        link_.freqHz = channel_.value_or(center_);
        demod_.emplace(fs_, link_.freqHz - center_);
        framer_.emplace(*demod_);
        in_.clear();
        samples_ = 0, sinceState_ = fs_, started_ = false;
    }

    void run(const cf* iq, size_t n, double now, DecoderOutput& out) {
        if (!started_) link_.t0 = std::nearbyint((now - static_cast<double>(n) / fs_) * 1e3) / 1e3, started_ = true;
        const size_t chunk = demod_->valid() ? demod_->chunk() : 32768;
        while (n) {                                         // fixed chunks: the results do not depend on the size of the blocks
            const size_t m = std::min(n, chunk - in_.size());
            in_.insert(in_.end(), iq, iq + m);
            iq += m, n -= m;
            samples_ += static_cast<int64_t>(m);
            if (in_.size() < chunk) break;
            if (demod_->valid()) step(out);
            in_.clear();
            sinceState_ += static_cast<double>(chunk);
            if (sinceState_ >= fs_ * 0.5) out.messages.push_back(state()), sinceState_ = 0;
        }
        const double late = now - link_.t0 - static_cast<double>(samples_) / fs_;
        if (std::fabs(late) > 1 && !link_.busy()) link_.t0 += late;      // lost samples: put the clock right between calls
    }

    void step(DecoderOutput& out) {
        hz_.clear(), bursts_.clear();
        demod_->process(in_.data(), hz_);
        framer_->feed(hz_, bursts_);
        const double p = demod_->power;
        link_.levelDb.reset();
        if (p > 1e-15) link_.levelDb = std::nearbyint(100 * std::log10(p)) / 10;
        for (Burst& b : bursts_) link_.handle(b, out.messages);
        link_.poll(framer_->time(), framer_->lost, out.messages);
        framer_->lost.clear();
        out.audio.insert(out.audio.end(), link_.audio.begin(), link_.audio.end());
        link_.audio.clear();
        takeClips(out);
    }

    void takeClips(DecoderOutput& out) {
        std::move(link_.clips.begin(), link_.clips.end(), std::back_inserter(out.clips));
        link_.clips.clear();
    }

    std::string state() const {
        const auto& last = link_.last;
        const bool locked = demod_->locked && last && last->sure && framer_->time() - last->t < 0.5;
        Json sig;
        sig.add("locked", locked).raw("level_db", link_.levelDb ? Json::number(*link_.levelDb, 1) : "null");
        if (locked) {
            const auto ber = link_.ber();
            sig.add("mode", link_.mode).raw("cc", link_.cc < 0 ? "null" : std::to_string(link_.cc)).add("offset_hz", std::lrint(last->offset));
            sig.add("deviation_hz", std::lrint(last->dev)).add("mer_db", 10 * std::log10(5 / std::max(static_cast<double>(last->evm * last->evm), 1e-4)), 1);
            sig.raw("ber", ber ? Json::number(*ber, 4) : "null").add("inverted", framer_->polarity() < 0);
        } else {
            sig.null("mode").null("cc").null("offset_hz").null("deviation_hz").null("mer_db").null("ber").add("inverted", false);
        }
        std::string slots = "[";
        for (int n = 1; n <= 2; ++n) {
            const Link::Slot& s = link_.slot(n);
            slots += (n > 1 ? "," : "") + Json().add("slot", n).add("doing", locked ? s.doing : "").raw("call", s.call ? s.call->json() : "null").str();
        }
        Json j;
        j.add("type", "state").raw("channel", Json().add("freq_hz", link_.freqHz, 0).add("in_band", demod_->valid()).str()).raw("signal", sig.str());
        j.raw("slots", slots + "]").raw("stats", Json().add("bursts", link_.bursts).add("crc_ok", link_.crcOk).add("crc_bad", link_.crcBad).str());
        if (const auto& s = link_.site)
            j.raw("site", Json().add("slco", s->slco).add("hex", s->hex).add("type", "system").add("syscode", s->syscode).add("model", s->model)
                              .add("net", s->net).add("site", s->site).add("text", s->text).str());
        else j.null("site");
        if (const auto& a = link_.activity)
            j.raw("activity", Json().add("t", a->t, 3).raw("slots", "[" + Json::quote(a->slots[0]) + "," + Json::quote(a->slots[1]) + "]").str());
        else j.null("activity");
        j.raw("voice", Json().add("available", true).add("reason", "").str());
        return j.raw("listen", Json().add("slot", link_.listening() ? std::to_string(link_.listening()) : "auto").add("hearing", link_.hearing()).str()).str();
    }

    double center_ = 0, fs_ = 0, sinceState_ = 0;
    std::optional<double> channel_;
    std::optional<Demod> demod_;
    std::optional<Framer> framer_;                          // refers to demod_
    Link link_;
    std::vector<cf> in_;                                    // less than a chunk
    std::vector<float> hz_;
    std::vector<Burst> bursts_;
    std::vector<std::string> pending_;                      // calls ended by a retune
    int64_t samples_ = 0;
    bool started_ = false;
};

}  // namespace

std::unique_ptr<Decoder> makeDmrDecoder() { return std::make_unique<DmrDecoder>(); }

}  // namespace sdr
