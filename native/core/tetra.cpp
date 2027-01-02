// TETRA decoder (TMO downlink and DMO): bursts -> logical channels -> MAC / CMCE -> events, network state and clear voice.
// Port of tetra_sdr/decoder.py plus the call table of tetra_sdr/web/hub.py (web-sdr, GPL-3.0-or-later).
#include <algorithm>
#include <deque>
#include <iterator>
#include <optional>

#include "decoder.h"
#include "json.h"
#include "tetra_mac.h"
#include "tetra_phy.h"

#ifdef HAVE_TETRA_CODEC
#include "tetra_codec.h"
#endif

namespace sdr {
namespace tetra {
namespace {

// All the times are positions in the 72 kHz stream.
constexpr int64_t seconds(double s) { return static_cast<int64_t>(s * kWorkRate); }
constexpr int64_t kNever = -(int64_t{1} << 60);
constexpr int64_t kGap = seconds(0.8);             // silence on a traffic channel that ends a talk-spurt
constexpr int64_t kLockTime = seconds(2.5);        // sync bursts come once per second
constexpr int64_t kLost = seconds(5);
constexpr int64_t kCallIdle = seconds(60);         // the release of the call was not heard
constexpr int kMinFrames = 4;                      // shorter talk-spurts are ignored; also the cushion of the player (0.24 s)
constexpr int kJudged = 10;                        // the last frames that say whether it is speech
constexpr size_t kMaxCalls = 64, kMaxCarriers = 64, kMaxSeen = 64;

#ifdef HAVE_TETRA_CODEC
bool haveCodec() { return tetra_codec_ready(); }        // on the phone it can come at any moment
class Speech {
public:
    Speech() = default;
    ~Speech() { tetra_codec_free(c_); }
    Speech(const Speech&) = delete;
    Speech& operator=(const Speech&) = delete;
    void reset() {
        if (c_) tetra_codec_reset(c_);
        else c_ = tetra_codec_new();
    }
    bool decode(const Bits& bits, std::vector<float>& pcm) {        // false: the CRC failed
        int16_t s[TETRA_CODEC_SAMPLES];
        pcm.clear();
        if (!c_ || bits.size() != TETRA_CODEC_BITS) return false;
        const bool ok = tetra_codec_decode(c_, bits.data(), s) == 0;
        for (int16_t v : s) pcm.push_back(static_cast<float>(v) / 32768.f);
        return ok;
    }

private:
    tetra_codec* c_ = nullptr;
};
#else
bool haveCodec() { return false; }
class Speech {
public:
    void reset() {}
    bool decode(const Bits&, std::vector<float>& pcm) { return pcm.clear(), false; }
};
#endif

struct Call {
    std::optional<int64_t> id;                     // none in DMO
    std::optional<int64_t> group, talker, usage;
    bool encrypted = false, ended = false, elsewhere = false;       // elsewhere: allocated to another carrier
    int64_t t = kNever;
};

// A talk-spurt as it is listed: whoever is talking, once in every turn.
struct Talk {
    bool open = false, encrypted = false, recorded = false;
    int id = 0;
    int64_t begin = 0, samples = 0;                // samples: of clear voice
    double t = 0, hz = 0;                          // t: Unix time of begin
    const char* mode = "?";
    std::optional<int64_t> mcc, mnc;
    Call who;
};

struct Slot {
    int n = 0;
    int64_t last = kNever, start = 0;              // traffic: last burst, first burst of the talk-spurt
    int bursts = 0;                                // of this talk-spurt
    Talk talk;
    int usage = 0;
    int frames = 0;                                // decoded in this talk-spurt
    uint32_t bad = 0;                              // last frames, one bit each
    bool judged = false, speech = false;           // enough frames to know; they are (mostly) speech
    bool encrypted = false;
    int64_t encryptedPdu = kNever, clearPdu = kNever;           // signalling addressed to the users of this traffic channel
    std::optional<Call> call;
    std::vector<float> held;                       // audio of the first frames
    Speech codec;
};

struct Network {
    std::optional<int64_t> mcc, mnc, cc, la, dlFreq, band, offset;
    std::optional<bool> encryption, voiceService;
    std::string securityClass;                     // "2" / "3"; empty: not known
    std::optional<int64_t> ksg, keyNumber;         // encryption algorithm: a network only says it in some messages
    double ksgTime = 0;                            // Unix time: when it was last said
};

std::string mhz(int64_t hz) { return Json::number(static_cast<double>(hz) / 1e6, 4); }

std::string hz(double v) {
    char b[32];
    std::snprintf(b, sizeof b, "%+.0f Hz", v);
    return b;
}

Bits cut(const Bits& b, size_t from, size_t to) { return Bits(b.begin() + static_cast<std::ptrdiff_t>(from), b.begin() + static_cast<std::ptrdiff_t>(to)); }

Bits join(Bits a, const Bits& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

// Fields of the 510 bits of a burst
Bits sb(const Bits& b) { return cut(b, 94, 214); }
Bits syncBkn2Tmo(const Bits& b) { return cut(b, 282, 498); }
Bits bkn2Dmo(const Bits& b) { return cut(b, 252, 468); }
Bits bkn1(const Bits& b) { return cut(b, 14, 230); }
Bits bkn2Tmo(const Bits& b) { return cut(b, 282, 498); }
Bits bbTmo(const Bits& b) { return join(cut(b, 230, 244), cut(b, 266, 282)); }

class TetraDecoder : public Decoder {
public:
    bool sounds() const override { return true; }
    TetraDecoder() {
        for (int i = 0; i < 4; ++i) slots_[i].n = i + 1;
    }

    void configure(double centerHz, double sampleRate) override {
        const double before = channel();
        center_ = centerHz;
        fs_ = sampleRate;
        if (std::fabs(channel() - before) > 1) forgetNetwork();
        restart();
    }

    bool set(const std::string& key, const std::string& value) override {
        if (key == "channel_hz") {
            if (value.empty() || value.size() > 24 || value.find_first_not_of("0123456789.") != std::string::npos) return false;
            const double f = std::strtod(value.c_str(), nullptr);
            if (!(f >= 1e6 && f <= 1e10)) return false;
            const bool changed = std::fabs(f - channel()) > 0.5;
            channelHz_ = f;
            if (changed) {
                forgetNetwork();
                restart();
            }
            return true;
        }
        if (key == "slot") {
            if (value == "auto") fixedSlot_ = 0;
            else if (value.size() == 1 && value[0] >= '1' && value[0] <= '4') fixedSlot_ = value[0] - '0';
            else return false;
            listening_ = fixedSlot_;
            return true;
        }
        if (key == "all_events") {                 // for the tests: repeated events too, and the bits of the traffic channels
            if (value != "0" && value != "1") return false;
            allEvents_ = value == "1";
            return true;
        }
        return false;
    }

    void process(const cf* iq, size_t n, double now, DecoderOutput& out) override {
        out_ = &out;
        for (size_t i = 0; i < n && running_;) {
            i += frontend_.process(iq + i, n - i, samples_);
            for (const cf& v : samples_) power_ += (std::norm(v) - power_) * kPowerRate;
            finder_.feed(samples_);
            nowHere_ = now - static_cast<double>(n - i) / fs_;
            while (finder_.next(burst_, dmo_)) burst(burst_);
        }
        nowHere_ = now;
        if (now - lastState_ >= 0.5 || now < lastState_) {
            lastState_ = now;
            follow(position());
            for (Slot& s : slots_) {
                if (!s.talk.open) continue;
                if (position() - s.last > kGap + seconds(0.5)) closeTalk(s, "silence");
                else say(s, "update");
            }
            state(now);
        }
        out.messages.insert(out.messages.end(), pending_.begin(), pending_.end());
        pending_.clear();
        std::move(clips_.begin(), clips_.end(), std::back_inserter(out.clips));
        clips_.clear();
        out_ = nullptr;
    }

private:
    static constexpr float kPowerRate = 1.f / 7200;

    // ---- set-up
    double channel() const { return channelHz_ > 0 ? channelHz_ : center_; }
    int64_t position() const { return base_ + finder_.position(); }
    double timeOf(int64_t t) const { return nowHere_ - static_cast<double>(position() - t) / kWorkRate; }

    void restart() {                               // the signal is new, what is known about the network stays
        base_ = position() + kLost;                // everything that was going on is over
        finder_.reset(0);
        const double offset = channel() - center_;
        inBand_ = fs_ > 0 && std::fabs(offset) <= fs_ / 2 - 12500;
        running_ = inBand_ && frontend_.configure(fs_, offset);
        synced_ = dmo_ = false;
        lastGood_ = kNever;
        power_ = 0;
        quality_ = 0;
        freqError_.reset();
        residual_ = afc_ = 0;
        residuals_ = 0;
        afcAt_ = -1;
        mac_.reset();
        for (Slot& s : slots_) endSpurt(s);
        listening_ = fixedSlot_;
    }

    void forgetNetwork() {
        net_ = Network();
        calls_.clear();
        carriers_.clear();
        seen_.clear();
        for (Slot& s : slots_) s.call.reset();
        mode_ = "?";
        okBlocks_ = badBlocks_ = trafficSlots_ = 0;
        ber_ = 0;
        scrambler_ = kDefaultScrambler;
        encryptedPdu_ = clearCall_ = kNever;
        dmoEncrypted_ = false;
    }

    // ---- events
    // True if `key` has not been reported in the last seconds.
    bool fresh(const std::string& key, double secs) {
        if (allEvents_) return true;
        for (auto& [k, t] : seen_)
            if (k == key) {
                if (t_ - t < seconds(secs)) return false;
                t = t_;
                return true;
            }
        if (seen_.size() >= kMaxSeen) seen_.pop_front();
        seen_.emplace_back(key, t_);
        return true;
    }

    void emit(const char* event, const std::string& text, const Fields* f = nullptr, const char* key = nullptr, const std::string& json = "") {
        Json j;
        j.add("type", "event").add("event", event).add("t", timeOf(t_), 3).add("text", text);
        if (f) f->write(j);
        if (key) j.raw(key, json);
        out_->messages.push_back(j.str());
    }

    void count(bool ok) {
        ++(ok ? okBlocks_ : badBlocks_);
        if (!ok) return;
        lastGood_ = t_;
        quality_ = quality_ > 0 ? quality_ + 0.05f * (burst_.quality - quality_) : burst_.quality;
        burstOk_ = true;
    }

    // ---- bursts
    void burst(const Burst& b) {
        t_ = base_ + b.start;
        if (synced_ && t_ - lastGood_ > kLost) synced_ = false;
        burstOk_ = false;
        if (b.kind == Burst::Sts) syncBurst(b);
        else if (synced_ && dmo_) normalDmo(b);
        else if (synced_) normalTmo(b);
        if (burstOk_) trackFrequency(b);
    }

    // The training sequences are found at any offset, but the matched filter is not centred: moves the oscillator when it is worth it.
    void trackFrequency(const Burst& b) {
        if (afcAt_ >= 0 && b.start + kBurstSamples >= afcAt_) {
            if (b.start < afcAt_) return;          // the change is inside this burst
            afc_ += residual_;
            residual_ = 0;
            residuals_ = 0;
            afcAt_ = -1;
        }
        const double total = afc_ + b.freqErrorHz;
        freqError_ = freqError_ ? 0.9 * *freqError_ + 0.1 * total : total;
        if (afcAt_ >= 0) return;
        ++residuals_;
        residual_ += (b.freqErrorHz - residual_) / std::min(residuals_, 20);
        if (residuals_ >= 20 && std::fabs(residual_) > 250 && std::fabs(afc_ + residual_) < 6000)
            afcAt_ = frontend_.retune(residual_, b.start + 6 * kBurstSamples);
    }

    // Position of a burst in the slot structure of the last sync burst; false if it is not on it.
    bool onGrid() const {
        // DMO uses every other slot at most and nothing else says that a burst with a bad CRC is speech and not noise.
        const int64_t period = dmo_ ? 2 * kBurstSamples : kBurstSamples, margin = dmo_ ? 12 : 40, r = (t_ - syncStart_) % period;
        return r <= margin || r >= period - margin;
    }

    void syncBurst(const Burst& b) {
        const Block s = decodeBlock(sb(b.bits), kDefaultScrambler, kSchS);
        ber_ = 0.5 * ber_ + 0.5 * s.ber;
        count(s.ok);
        if (!s.ok) return;
        const Fields f = MacParser::syncPdu(s.bits);
        const std::string err = "  freq error " + hz(afc_ + b.freqErrorHz);
        if (f.text("mode") == "TMO") {
            const bool first = !synced_ || dmo_ || net_.mcc != f.get("mcc") || net_.mnc != f.get("mnc") || net_.cc != f.get("colour_code");
            if (net_.mcc && (net_.mcc != f.get("mcc") || net_.mnc != f.get("mnc") || net_.cc != f.get("colour_code"))) {        // another cell
                const auto ok = okBlocks_;
                forgetNetwork();
                okBlocks_ = ok;
            }
            if (dmo_) net_ = Network();            // what was said in direct mode is of others
            dmo_ = false;
            synced_ = true;
            mode_ = "TMO";
            net_.mcc = f.get("mcc");
            net_.mnc = f.get("mnc");
            net_.cc = f.get("colour_code");
            scrambler_ = scramblerTmo(static_cast<int>(*net_.mcc), static_cast<int>(*net_.mnc), static_cast<int>(*net_.cc));
            const int tn = static_cast<int>(f.get("timeslot")) + 1;
            const int64_t fn = std::clamp<int64_t>(f.get("frame"), 1, 18), mn = std::clamp<int64_t>(f.get("multiframe"), 1, 60);
            syncStart_ = t_;
            syncSlot_ = ((mn - 1) * 18 + (fn - 1)) * 4 + (tn - 1);
            if (first)
                emit("sync", "TMO sync  MCC=" + f.show("mcc") + " MNC=" + f.show("mnc") + " CC=" + f.show("colour_code") + "  TN=" + std::to_string(tn) +
                     " FN=" + std::to_string(fn) + " MN=" + std::to_string(mn) + err, &f);
            const Block h = decodeBlock(syncBkn2Tmo(b.bits), scrambler_, kSchH);
            count(h.ok);
            if (h.ok) handle(mac_.tmoMac(h.bits, tn));
        } else {
            dmo_ = synced_ = true;
            mode_ = "DMO";
            syncStart_ = t_;
            dmoEncrypted_ = f.get("air_interface_encryption") != 0;
            const char* sc = dmoClass(f.get("air_interface_encryption"));
            net_.securityClass = sc ? sc : "";
            net_.ksg = f.opt("ksg");
            net_.keyNumber = f.opt("key_number");
            net_.ksgTime = timeOf(t_);
            const std::string who = std::string("DMO sync  ") + communicationType(f.has("communication_type") ? f.get("communication_type") : -1, "?") + "  " +
                                    (f.get("master_slave_link") ? "master" : "slave"), enc = std::string("  encryption=") + (dmoEncrypted_ ? "ON (" + ksgName(f.get("ksg")) + ")" : "off");
            if (fresh(who + enc, 10))
                emit("sync", who + "  TN=" + std::to_string(f.get("timeslot") + 1) + " FN=" + std::to_string(f.get("frame")) + enc + err, &f);
            const Block h = decodeBlock(bkn2Dmo(b.bits), kDefaultScrambler, kSchH);
            count(h.ok);
            if (!h.ok) return;
            const Fields half = MacParser::dmoSyncHalf(h.bits, f);
            if (half.has("fill_bit")) dmoHalf(half, f);
        }
    }

    void dmoHalf(const Fields& half, const Fields& sync) {
        const auto src = half.opt("src_address"), dst = half.opt("dst_address"), type = half.opt("message_type");
        if (half.has("mnc") && src) {
            const int64_t ctype = sync.get("communication_type");
            if (ctype == 0) scrambler_ = scramblerDmo(static_cast<int>(half.get("mnc")), static_cast<int>(*src));
            else if (ctype == 1) scrambler_ = scramblerDmo(static_cast<int>(half.get("repeater_address")), static_cast<int>(*src));
        }
        net_.mcc = half.opt("mcc");
        net_.mnc = half.opt("mnc");
        const std::string name = type ? dmoMessage(*type) : "None";
        const std::string text = "DMO " + (name.empty() ? std::to_string(*type) : name) + "  from " + half.show("src_address") + " to " +
                                 half.show("dst_address") + "  MCC=" + half.show("mcc", "None") + " MNC=" + half.show("mnc", "None");
        if (fresh(text, 5)) emit("call", text, &half);
        Slot& s = slots_[0];
        if (type && (*type == 7 || *type == 8)) {
            if (s.call) s.call->ended = true;
        } else if (src) {
            s.call = Call();
            s.call->group = dst;
            s.call->talker = src;
            s.call->encrypted = dmoEncrypted_;
            s.call->t = t_;
        }
    }

    void normalTmo(const Burst& b) {
        const int64_t n = syncSlot_ + (t_ - syncStart_ + kBurstSamples / 2) / kBurstSamples;
        const int tn = static_cast<int>(n % 4) + 1, fn = static_cast<int>((n / 4) % 18) + 1;
        Bits bb = bbTmo(b.bits), info;
        scramble(bb, scrambler_);
        const bool ok = decodeRm3014(bb, info);
        count(ok);
        if (!ok) return;                           // almost certainly a false detection or a burst with the wrong scrambler
        const Aach a = MacParser::aach(info, fn);
        const bool traffic = std::string_view(a.channel) == "traffic";
        if (b.kind == Burst::Nts1) {
            Bits full = join(bkn1(b.bits), bkn2Tmo(b.bits));
            if (traffic) {
                scramble(full, scrambler_);
                trafficBurst(tn, a, &full);
                return;
            }
            const Block f = decodeBlock(std::move(full), scrambler_, kSchF);
            count(f.ok);
            if (f.ok) handle(mac_.tmoMac(f.bits, tn));
            return;
        }
        const Block first = decodeBlock(bkn1(b.bits), scrambler_, kSchH);
        count(first.ok);
        if (first.ok) handle(mac_.tmoMac(first.bits, tn));
        if (traffic) {
            trafficBurst(tn, a, nullptr);
            return;
        }
        const Block second = decodeBlock(bkn2Tmo(b.bits), scrambler_, kSchH);
        count(second.ok);
        if (second.ok) handle(mac_.tmoMac(second.bits, tn));
    }

    void normalDmo(const Burst& b) {
        if (b.kind == Burst::Nts1) {
            Bits full = join(bkn1(b.bits), bkn2Dmo(b.bits));
            const Block f = decodeBlock(full, scrambler_, kSchF);
            if (f.ok) {
                count(true);
                handle({MacParser::dmoMac(f.bits, 1)});
            } else {
                scramble(full, scrambler_);
                trafficBurst(1, Aach(), &full);
            }
            return;
        }
        for (Bits part : {bkn1(b.bits), bkn2Dmo(b.bits)}) {
            const Block h = decodeBlock(std::move(part), scrambler_, kSchH);
            if (!h.ok) continue;
            count(true);
            handle({MacParser::dmoMac(h.bits, 1)});
        }
    }

    // ---- traffic channels and voice
    // type4: the 432 bits of a full slot; null if its first half was stolen for signalling (its second half is not decoded).
    void trafficBurst(int tn, const Aach& a, const Bits* type4) {
        if (dmo_ && !onGrid()) return;
        ++trafficSlots_;
        if (allEvents_) {
            Fields f;
            f.set("timeslot", tn);
            if (type4) {
                std::string hex;
                for (size_t i = 0; i + 4 <= type4->size(); i += 4) hex += "0123456789abcdef"[bitsToInt(*type4, i, 4)];
                f.setText("bits", hex);
            }
            emit("traffic", "TN" + std::to_string(tn) + " traffic channel", &f, "aach",
                 Json().add("header", a.header).add("field1", a.field1).add("field2", a.field2).add("dl_channel", a.channel).str());
        }
        if (!onGrid()) return;
        Slot& s = slots_[tn - 1];
        if (t_ - s.last > kGap || s.usage != a.field1) {
            endSpurt(s);
            s.start = t_;
        }
        const int64_t before = s.last;
        s.last = t_;
        ++s.bursts;
        s.usage = a.field1;
        if (!dmo_ && !callOf(s))
            for (const Call& c : calls_)           // the usage marker says which call it is
                if (!c.ended && !c.elsewhere && c.usage && *c.usage == a.field1 && t_ - c.t < kCallIdle) s.call = c;
        s.encrypted = isEncrypted(s);
        talk(s, before);
        if (s.encrypted) {
            s.frames = 0;
            s.held.clear();
            s.judged = s.speech = false;
        } else if (type4 && haveCodec()) {
            voiceFrame(s, tn, *type4);
        }
        follow(t_);
    }

    void voiceFrame(Slot& s, int tn, const Bits& type4) {
        if (!s.frames) {
            s.codec.reset();
            s.bad = 0;
            s.held.clear();
        }
        const bool ok = s.codec.decode(type4, pcm_);
        s.frames = std::min(s.frames + 1, 1000000);
        s.bad = (s.bad << 1 | (ok ? 0u : 1u)) & ((1u << kJudged) - 1);
        if (!s.judged) s.held.insert(s.held.end(), pcm_.begin(), pcm_.end());
        const bool before = s.judged;
        if (s.frames >= kMinFrames) {
            s.judged = true;
            s.speech = 2 * __builtin_popcount(s.bad) <= std::min(s.frames, kJudged);       // else unknown encryption, data or too weak
        }
        follow(t_);
        if (s.speech) {
            const std::vector<float>& a = before ? pcm_ : s.held;
            if (listening_ == tn) out_->audio.insert(out_->audio.end(), a.begin(), a.end());
            if (!s.talk.encrypted) {
                s.talk.samples += static_cast<int64_t>(a.size());
                s.talk.recorded = true;
                std::vector<float>& rec = clip(s, Clip::More).pcm;
                rec.insert(rec.end(), a.begin(), a.end());
            }
        }
        if (s.judged) s.held.clear();
    }

    // ---- the list of who talks, and its recordings.  May run without an output (a retune), hence pending_ and clips_.
    void talk(Slot& s, int64_t before) {
        Talk& k = s.talk;
        const Call* c = callOf(s);
        int64_t begin = s.start;
        if (k.open) {
            const bool other = c && ((k.who.talker && c->talker && *k.who.talker != *c->talker) || (k.who.id && c->id && *k.who.id != *c->id));
            if (other || (c && k.encrypted && !s.encrypted)) {      // without a call to say so, the rest of an encrypted one is not clear
                std::swap(before, s.last);         // it ended with the burst before this one
                closeTalk(s, "new call");
                s.last = before;
                begin = t_;
            }
        }
        if (!k.open && s.bursts >= kMinFrames) {
            k = Talk();
            k.open = true;
            k.id = ++id_;
            k.begin = begin;
            k.t = timeOf(begin);
            k.hz = channel();
            k.mode = mode_;
            k.mcc = net_.mcc;
            k.mnc = net_.mnc;
            k.encrypted = s.encrypted;
            if (c) k.who = *c;
            say(s, "start");
        }
        if (!k.open) return;
        if (c) k.who = *c;
        if (s.encrypted && !k.encrypted) {
            k.encrypted = true;
            k.samples = 0;
            if (k.recorded) clip(s, Clip::Drop);
            k.recorded = false;
        }
    }

    void closeTalk(Slot& s, const char* why) {
        say(s, "end", why);
        if (s.talk.recorded) clip(s, Clip::End);
        s.talk = Talk();
    }

    void say(const Slot& s, const char* what, const char* why = nullptr) {
        pending_.push_back(Json().add("type", "call").add("event", what).raw("call", talkJson(s, why)).str());
    }

    Clip& clip(const Slot& s, Clip::State state) {
        Clip& c = Clip::of(clips_, s.n, s.talk.t);
        c.state = state;
        c.call = talkJson(s, nullptr);
        if (state == Clip::Drop) c.pcm.clear();
        return c;
    }

    std::string talkJson(const Slot& s, const char* why) const {
        const Talk& k = s.talk;
        const double secs = static_cast<double>(s.last - k.begin) / kWorkRate + 0.06;
        Json j;
        j.add("id", k.id).add("slot", s.n).add("t_start", k.t, 3).add("duration", secs, 2).add("mode", k.mode).add("freq_hz", k.hz, 0);
        number(j, "call_id", k.who.id);
        number(j, "src", k.who.talker);
        number(j, "dst", k.who.group);
        // Not encrypted as far as is known, but what arrives is not speech: null.
        j.add("group", true).raw("encrypted", k.encrypted ? "true" : k.samples || !haveCodec() ? "false" : "null");
        number(j, "mcc", k.mcc);
        number(j, "mnc", k.mnc);
        j.add("level_db", 10 * std::log10(static_cast<double>(power_) + 1e-13), 1).add("audio_s", static_cast<double>(k.samples) / 8000, 2);
        if (why) j.add("end", why);
        else j.null("end");
        return j.str();
    }

    void endSpurt(Slot& s) {
        if (s.talk.open) closeTalk(s, "silence");
        s.bursts = 0;
        s.frames = 0;
        s.bad = 0;
        s.judged = s.speech = s.encrypted = false;
        s.held.clear();
    }

    // Automatic choice of the slot: stays on a call until it ends, then takes the oldest of the talk-spurts that are on the air.
    void follow(int64_t t) {
        if (fixedSlot_) {
            listening_ = fixedSlot_;
            return;
        }
        auto audible = [&](const Slot& s) { return t - s.last < kGap && !s.encrypted && (!s.judged || s.speech) && haveCodec(); };
        if (listening_) {
            const Slot& s = slots_[listening_ - 1];
            const Call* c = callOf(s);
            const int64_t patience = s.call && s.call->ended ? seconds(0.3) : c ? seconds(5) : seconds(2);
            if (t - s.last < patience && !s.encrypted && (audible(s) || t - s.last >= kGap)) return;
            listening_ = 0;
        }
        for (int i = 0; i < 4; ++i)
            if (audible(slots_[i]) && (!listening_ || slots_[i].start < slots_[listening_ - 1].start)) listening_ = i + 1;
    }

    const Call* callOf(const Slot& s) const {
        if (!s.call || s.call->ended || (s.call->usage && *s.call->usage != s.usage)) return nullptr;
        return t_ - std::max(s.call->t, s.last) < kCallIdle ? &*s.call : nullptr;
    }

    bool isEncrypted(const Slot& s) const {
        if (dmo_) return dmoEncrypted_;
        if (const Call* c = callOf(s)) return c->encrypted;
        // Encrypted air interface: the set-up cannot be read and the channel coding looks right, so it takes the rest of the signalling.
        if (std::max(s.encryptedPdu, s.clearPdu) > t_ - seconds(20)) return s.encryptedPdu > s.clearPdu;
        return net_.encryption.value_or(false) && t_ - encryptedPdu_ < seconds(30) && t_ - clearCall_ > seconds(60);
    }

    // ---- PDU -> events
    void noteCarrier(int64_t f, bool main) {
        if (std::find(carriers_.begin(), carriers_.end(), f) != carriers_.end()) return;
        if (carriers_.size() >= kMaxCarriers) carriers_.erase(carriers_.begin());
        carriers_.push_back(f);
        Fields d;
        d.set("frequency", f);
        emit("carrier", "carrier " + mhz(f) + " MHz seen (" + (main ? "main" : "traffic") + ")", &d);
    }

    // Frequency of the carrier a channel allocation points to, if it can be known.
    std::optional<int64_t> allocated(const Fields& f) const {
        if (!f.has("carrier_number")) return std::nullopt;
        const bool ext = f.has("ext_frequency_band");
        const auto band = ext ? f.opt("ext_frequency_band") : net_.band;
        const auto offset = ext && f.has("ext_offset") ? f.opt("ext_offset") : net_.offset;
        if (!band || !offset) return std::nullopt;                                  // SYSINFO not seen yet
        return bandFrequency(*band, f.get("carrier_number"), *offset);
    }

    // Is that carrier the one being received?  The channel is not trusted if it is not where the network says (converters, recordings).
    bool isThisCarrier(std::optional<int64_t> f) const {
        if (!f || std::fabs(static_cast<double>(*f) - channel()) < 12500) return true;
        return net_.dlFreq && *net_.dlFreq == *f && std::fabs(static_cast<double>(*net_.dlFreq) - channel()) >= 12500;
    }

    void handle(const std::vector<Fields>& pdus) {
        for (const Fields& f : pdus) {
            if (const auto c = allocated(f)) noteCarrier(*c, false);
            const std::string kind = f.text("mac_pdu");
            std::optional<int64_t> ssi;
            for (const char* k : {"ssi", "ussi", "smi"})
                if (!ssi && f.get(k)) ssi = f.get(k);
            const bool enc = f.has("encrypted");
            Slot& s = slots_[static_cast<size_t>(f.get("timeslot", 1) - 1) & 3];
            if (kind == "MAC-RESOURCE" && ssi) {
                if (enc) encryptedPdu_ = t_;
                if (t_ - s.last < seconds(2)) (enc ? s.encryptedPdu : s.clearPdu) = t_;
            }
            if (kind == "MAC-BROADCAST" && f.get("broadcast_type", -1) == 0) {
                sysinfo(f);
            } else if (enc) {
                const std::string text = kind + " to " + (ssi ? std::to_string(*ssi) : "None") + "  ENCRYPTED (air-interface), cannot be decoded";
                if (fresh(text, 10)) emit("mac", text, &f);
            } else if (f.has("cmce")) {
                cmce(f, ssi, s);
            } else if (f.has("ksg")) {
                algorithm(f, ssi);
            } else if (kind == "DMAC-DATA") {
                const std::string text = "DMO " + f.text("message") + "  " + f.show("src_address", "") + " -> " + f.show("dst_address", "");
                if (fresh(text, 5)) emit("mac", text, &f);
            }
        }
    }

    void algorithm(const Fields& f, std::optional<int64_t> ssi) {
        net_.ksg = f.opt("ksg");
        net_.keyNumber = f.opt("key_number");
        net_.ksgTime = timeOf(t_);
        const bool params = f.has("security_class");
        if (params) net_.securityClass = f.show("security_class");
        const std::string text = f.text("mm") + " to " + (ssi ? std::to_string(*ssi) : "None") + "  encryption " + ksgName(*net_.ksg) +
                                 (params ? "  security class " + net_.securityClass : "");
        if (fresh(text, 10)) emit("mac", text, &f);
    }

    void sysinfo(const Fields& f) {
        net_.la = f.opt("location_area");
        net_.dlFreq = f.opt("dl_frequency");
        net_.band = f.opt("frequency_band");
        net_.offset = f.opt("offset");
        net_.encryption = f.get("air_interface_encryption") != 0;
        if (!*net_.encryption) net_.securityClass.clear();
        else if (f.has("sec_class3")) net_.securityClass = f.get("sec_class3") ? "3" : "2";                                // only in some of the SYSINFO
        net_.voiceService = f.get("voice_service") != 0;
        noteCarrier(*net_.dlFreq, true);
        const std::string text = "SYSINFO  DL " + mhz(*net_.dlFreq) + " MHz  LA=" + f.show("location_area") + "  encryption=" +
                                 (*net_.encryption ? "ON" : "off") + "  voice=" + (*net_.voiceService ? "yes" : "no") + "  registration=" +
                                 (f.get("registration_required") ? "required" : "open");
        if (fresh(text, 60)) emit("sysinfo", text, &f);
    }

    void cmce(const Fields& f, std::optional<int64_t> ssi, Slot& here) {
        const std::string name = f.text("cmce"), dest = ssi ? std::to_string(*ssi) : "None";
        if (name == "D-SDS-DATA") {
            const std::string sds = f.text("sds_text");
            const std::string text = "SDS  " + f.show("calling_party_ssi", "None") + " -> " + dest +
                                     (sds.empty() ? "  (protocol " + f.show("sds_protocol") + ", not text)" : "  \"" + sds + "\"");
            if (fresh(text, 3)) emit("sds", text, &f);
            return;
        }
        std::string text = name + "  call=" + f.show("call_id", "None");
        if (name == "D-SETUP")
            text += "  group/dest=" + dest + "  from=" + f.show("calling_party_ssi") + "  " + communicationType(f.get("communication_type", -1), "") +
                    "  " + (f.get("simplex_duplex") ? "duplex" : "simplex") + "  " + (f.get("encryption_flag") ? "ENCRYPTED" : "clear");
        else if (name == "D-TX-GRANTED")
            text += "  talker=" + f.show("transmitting_party_ssi");
        else if (name == "D-RELEASE")
            text += "  cause=" + f.show("disconnect_cause", "None");
        updateCall(name, f, ssi, here);
        if (fresh(text, 3)) emit("call", text, &f);
    }

    void updateCall(const std::string& name, const Fields& f, std::optional<int64_t> ssi, Slot& here) {
        const auto id = f.opt("call_id");
        const bool setup = name == "D-SETUP", connect = name == "D-CONNECT", granted = name == "D-TX-GRANTED", release = name == "D-RELEASE";
        if (!id || !(setup || connect || granted || release)) return;
        clearCall_ = t_;
        auto it = std::find_if(calls_.begin(), calls_.end(), [&](const Call& c) { return c.id == id; });
        if (it != calls_.end() && it->ended && setup) {                             // the network reuses the identifiers: this is a new call
            calls_.erase(it);
            it = calls_.end();
        }
        if (it == calls_.end()) {
            if (calls_.size() >= kMaxCalls) calls_.pop_front();
            calls_.emplace_back();
            it = std::prev(calls_.end());
            it->id = id;
        }
        Call& c = *it;
        c.t = t_;
        c.ended = release;
        if (!release) {
            if (ssi) c.group = ssi;
            if (f.has("usage")) c.usage = f.get("usage");
            if (f.has("encryption_flag")) c.encrypted = f.get("encryption_flag") != 0;
            if (setup && f.has("calling_party_ssi")) c.talker = f.get("calling_party_ssi");
            if (granted && f.has("transmitting_party_ssi")) c.talker = f.get("transmitting_party_ssi");
        }
        for (Slot& s : slots_)
            if (s.call && s.call->id == id) s.call = c;
        if (release) return;
        const int64_t mask = f.get("timeslot_assigned");
        if (mask) {
            c.elsewhere = !isThisCarrier(allocated(f));
            if (c.elsewhere) return;
            for (int i = 0; i < 4; ++i)
                if (mask & (8 >> i)) slots_[i].call = c;
        } else if (t_ - here.last < seconds(1)) {  // said on the traffic channel itself
            here.call = c;
        }
    }

    // ---- state
    static void number(Json& j, const char* key, const std::optional<int64_t>& v) {
        if (v) j.add(key, *v);
        else j.null(key);
    }
    static void flag(Json& j, const char* key, const std::optional<bool>& v) {
        if (v) j.add(key, *v);
        else j.null(key);
    }

    void state(double now) {
        const int64_t t = position();
        t_ = std::max(t_, t - kLost);              // callOf() looks at t_
        const bool lock = running_ && synced_ && t - lastGood_ < kLockTime;
        Json j;
        j.add("type", "state").add("t", now, 3).add("lock", lock).add("mode", mode_).add("channel_hz", channel(), 0).add("in_band", inBand_);
        number(j, "mcc", net_.mcc);
        number(j, "mnc", net_.mnc);
        number(j, "cc", net_.cc);
        number(j, "la", net_.la);
        number(j, "dl_freq_hz", net_.dlFreq);
        flag(j, "encryption", mode_[0] == 'D' ? std::optional<bool>(dmoEncrypted_) : net_.encryption);
        if (net_.securityClass.empty()) j.null("security_class");
        else j.add("security_class", net_.securityClass);
        number(j, "ksg", net_.ksg);
        number(j, "key_number", net_.keyNumber);
        if (net_.ksg) j.add("algorithm", ksgName(*net_.ksg)).add("ksg_time", net_.ksgTime, 3);
        else j.null("algorithm"), j.null("ksg_time");
        flag(j, "voice_service", net_.voiceService);
        j.add("level_db", 10 * std::log10(static_cast<double>(power_) + 1e-13), 1);
        if (lock && freqError_) j.add("freq_error_hz", *freqError_, 0);
        else j.null("freq_error_hz");
        j.add("quality", lock ? static_cast<double>(quality_) : 0.0, 3).add("ber", ber_, 2);
        j.add("bursts_ok", okBlocks_).add("bursts_bad", badBlocks_).add("traffic_slots", trafficSlots_).add("codec", haveCodec());
        j.raw("slot_mode", fixedSlot_ ? std::to_string(fixedSlot_) : "\"auto\"");
        if (listening_) j.add("listening", listening_);
        else j.null("listening");
        std::string rows;
        for (int i = 0; i < 4; ++i) {
            const Slot& s = slots_[i];
            const bool active = t - s.last < seconds(0.5);
            const Call* c = callOf(s);
            Json r;
            r.add("slot", i + 1).add("active", active);
            number(r, "call_id", c ? c->id : std::nullopt);
            number(r, "group", c ? c->group : std::nullopt);
            number(r, "talker", c ? c->talker : std::nullopt);
            r.add("encrypted", c ? c->encrypted : active && s.encrypted).add("voice", active && s.speech);
            rows += (i ? "," : "") + r.str();
        }
        j.raw("slots", "[" + rows + "]");
        out_->messages.push_back(j.str());
    }

    double center_ = 0, fs_ = 0, channelHz_ = 0;   // channelHz_: 0 = the centre
    bool running_ = false, inBand_ = false, allEvents_ = false;
    int fixedSlot_ = 0, listening_ = 0;            // 0: automatic, none
    DecoderOutput* out_ = nullptr;
    std::vector<std::string> pending_;
    std::vector<Clip> clips_;
    int id_ = 0;                                   // of the last talk-spurt listed
    double nowHere_ = 0, lastState_ = 0;

    Frontend frontend_;
    BurstFinder finder_;
    MacParser mac_;
    std::vector<cf> samples_;
    std::vector<float> pcm_;
    Burst burst_;
    int64_t base_ = 0, t_ = 0;                     // t_: the burst being decoded

    bool synced_ = false, dmo_ = false, dmoEncrypted_ = false, burstOk_ = false;
    const char* mode_ = "?";
    uint32_t scrambler_ = kDefaultScrambler;
    int64_t syncStart_ = 0, syncSlot_ = 0, lastGood_ = kNever, encryptedPdu_ = kNever, clearCall_ = kNever;
    float power_ = 0, quality_ = 0;
    double ber_ = 0, residual_ = 0, afc_ = 0;      // Hz: measured now, already corrected
    std::optional<double> freqError_;
    int residuals_ = 0;
    int64_t afcAt_ = -1;                           // where the next correction takes effect (position since restart)
    int64_t okBlocks_ = 0, badBlocks_ = 0, trafficSlots_ = 0;
    Network net_;
    std::deque<Call> calls_;
    std::vector<int64_t> carriers_;
    std::deque<std::pair<std::string, int64_t>> seen_;
    Slot slots_[4];
};

}  // namespace
}  // namespace tetra

std::unique_ptr<Decoder> makeTetraDecoder() { return std::make_unique<tetra::TetraDecoder>(); }

}  // namespace sdr
