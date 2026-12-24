#include "dmr_tracker.h"

#include <algorithm>
#include <cmath>

#include "json.h"

namespace sdr::dmr {

constexpr double kVoiceTimeout = 0.7;                       // s without a good voice burst: the call is over
constexpr size_t kPending = 84;                             // voice bursts kept while it is not known whether the call is encrypted (5 s)
constexpr size_t kLateBursts = 12;                          // of those, how many are decoded when it turns out to be clear
constexpr size_t kLateSamples = kVoiceRate / 2;             // and what is heard of them
constexpr size_t kMaxRecent = 32, kMaxMessages = 256, kMaxHold = 24;

static double round2(double v, double scale) { return std::nearbyint(v * scale) / scale; }

static std::string count(uint64_t v) { return std::to_string(v); }

static std::string opt(const std::optional<double>& v, int decimals) { return v ? Json::number(*v, decimals) : "null"; }

static Json& text(Json& j, const char* key, const std::string& v) { return v.empty() ? j.null(key) : j.add(key, v); }

std::string Call::json() const {
    Json j;
    j.add("id", id).add("slot", slot).add("t_start", tStart, 3).raw("t_end", opt(tEnd, 3)).add("duration", duration, 2).add("cc", cc).add("mode", mode);
    j.add("freq_hz", freqHz, 0);
    if (who) j.add("group", group).add("dst", dst).add("src", src);
    else j.null("group").null("dst").null("src");
    text(j, "alias", alias);
    j.add("emergency", emergency).add("broadcast", broadcast).raw("encrypted", encrypted ? (*encrypted ? "true" : "false") : "null");
    text(j, "alg", alg);
    j.raw("key_id", keyId < 0 ? "null" : std::to_string(keyId)).add("late_entry", late);
    if (gps) {
        Json g;
        g.add("lat", gps->lat, 6).add("lon", gps->lon, 6).raw("error_m", gps->errorM < 0 ? "null" : std::to_string(gps->errorM));
        j.raw("gps", g.str());
    } else {
        j.null("gps");
    }
    text(j, "lc", lc);
    j.raw("ber", opt(ber, 4)).raw("level_db", opt(levelDb, 1)).add("offset_hz", offsetHz);
    j.add("audio_s", static_cast<double>(samples) / kVoiceRate, 2);
    return text(j, "end", end).str();
}

std::string Link::Event::json() const {
    Json j;
    j.add("type", "event").add("id", id).add("t", t, 3).add("t_last", tLast, 3).add("slot", slot).add("kind", kind).add("name", name).add("text", text);
    j.add("cc", cc).add("n", n);
    if (who && known) j.add("src", src).add("dst", dst);
    else if (who) j.null("src").null("dst");
    return j.str();
}

std::string Link::Message::json() const {
    Json j;
    j.add("type", "message").add("id", id).add("t", t, 3).add("slot", slot).add("src", src).add("dst", dst).add("group", group).add("text", text);
    return j.add("format", format).add("cc", cc).add("n", n).str();
}

void Link::close(const char* why, Out& out) {
    for (Slot& s : slots_)
        if (s.call) end(s, why, out);
}

void Link::reset() {
    for (int i = 0; i < 2; ++i) {
        slots_[i] = Slot();
        slots_[i].n = i + 1;
    }
    quality_.clear();
    recent_.clear();
    slc_.clear();
    slcT_ = -9;
    cc = -1, mode = "", follow_ = 0;
    site.reset(), activity.reset(), last.reset();
    bursts = crcOk = crcBad = 0;
    audio.clear();
}

std::optional<double> Link::ber() const {
    int e = 0, n = 0;
    for (const auto& q : quality_) e += q.first, n += q.second;
    if (!n) return {};
    return static_cast<double>(e) / n;
}

// A repeated message only raises the count of the one already sent, which keeps its id.
void Link::event(const Burst& b, const char* kind, const std::string& name, const std::string& text, const std::optional<std::string>& key,
                 const std::optional<Who>& who, Out& out) {
    const double t = t0 + b.t;
    const std::string& k = key ? *key : text;
    const auto old = std::find_if(recent_.begin(), recent_.end(),
                                  [&](const Event& e) { return e.slot == b.slot && e.kind == kind && e.name == name && e.key == k; });
    if (old != recent_.end() && t - old->tLast < 10) {
        ++old->n;
        old->tLast = t, old->text = text;
        if (who) old->who = true, old->known = who->known, old->src = who->src, old->dst = who->dst;
        if (old->n < 4 || t - old->sent >= 1) {
            old->sent = t;
            out.push_back(old->json());
        }
        return;
    }
    Event e;
    e.id = ++id_, e.slot = b.slot, e.cc = b.cc;
    e.t = e.tLast = e.sent = t;
    e.kind = kind, e.name = name, e.text = text, e.key = k;
    if (who) e.who = true, e.known = who->known, e.src = who->src, e.dst = who->dst;
    out.push_back(e.json());
    if (old != recent_.end()) *old = std::move(e);
    else recent_.push_back(std::move(e));
    if (recent_.size() > kMaxRecent) recent_.pop_front();
}

// ------------------------------------------------------------------ input

void Link::handle(Burst& b, Out& out) {
    static const char* const modes[] = {"repeater", "simplex", "direct", "direct", ""};
    if (b.slot != 1 && b.slot != 2) return;
    Slot& s = slots_[b.slot - 1];
    last = Last{b.t, b.sure, b.offset, b.dev, b.evm};
    mode = modes[b.kind];
    ++bursts;
    if (b.cc >= 0) cc = b.cc;
    for (int i = 0; i < b.ncach; ++i) shortLc(b, b.cach[static_cast<size_t>(i)], out);
    s.last = b.t;
    if (b.voice >= 0) {
        voice(s, b, out);
    } else {
        s.first.clear();
        data(s, b, out);
    }
    if (!b.nbits) return;
    quality_.emplace_back(b.errs, b.nbits);
    if (quality_.size() > 40) quality_.pop_front();
    if (s.call) s.call->errs += b.errs, s.call->bits += b.nbits;
}

void Link::poll(double now, const std::vector<int>& lost, Out& out) {
    for (Slot& s : slots_) {
        if (s.call && (now - s.lastVoice > kVoiceTimeout || std::find(lost.begin(), lost.end(), s.n) != lost.end())) end(s, "signal lost", out);
        if (now - s.packet.t > 3) s.packet = Slot::Rx();
        if (now - s.last > 1) s.doing = "";
    }
}

// ------------------------------------------------------------------ calls

void Link::start(Slot& s, const Burst& b, double t, bool late) {
    Call c;
    c.id = ++id_, c.slot = s.n, c.cc = b.cc, c.mode = mode, c.freqHz = freqHz;
    c.t = t, c.tStart = t0 + t, c.late = late, c.levelDb = levelDb, c.offsetHz = std::lrint(b.offset);
    s.call = std::move(c);
    s.lastVoice = t;
    s.other = 0, s.have = 0;
    s.cand.reset(), s.clear.reset(), s.voc.reset();
    s.hold.clear(), s.pending.clear();
    s.recorded = false;
    s.alias = AliasAssembler();
}

void Link::end(Slot& s, const char* why, Out& out) {
    s.call->end = why;
    s.call->tEnd = s.call->tStart + round2(std::max(0.0, s.lastVoice - s.call->t), 100);
    update(s, "end", out);
    if (s.recorded) clip(s, Clip::End);
    s.recorded = false;
    s.call.reset();
    s.pending.clear(), s.voc.reset();
    if (follow_ == s.n) follow_ = 0;
}

void Link::update(Slot& s, const char* what, Out& out) {
    Call& c = *s.call;
    c.duration = round2(std::max(0.0, s.lastVoice - c.t), 100);
    if (c.bits) c.ber = static_cast<double>(c.errs) / static_cast<double>(c.bits);
    out.push_back(Json().add("type", "call").add("event", what).raw("call", c.json()).str());
}

// A full link control that passed its check.
void Link::linkControl(Slot& s, const Burst& b, const std::array<uint8_t, 9>& lc, bool embedded, Out& out) {
    const Lc d = parseLc(lc.data());
    if (d.type == Lc::kVoice) {
        if (s.call && s.call->who && (d.group != s.call->group || d.dst != s.call->dst || d.src != s.call->src)) {
            if (embedded && s.cand != lc) {                 // one damaged LC must not split a call
                s.cand = lc;
                return;
            }
            end(s, "new call", out);
        }
        if (!s.call) {
            start(s, b, b.t, embedded);
            update(s, "start", out);
        }
        s.cand.reset();
        Call& c = *s.call;
        const bool isNew = !c.who, emergency = c.emergency;
        const auto encrypted = c.encrypted;
        c.who = true, c.group = d.group, c.dst = d.dst, c.src = d.src;
        c.emergency |= d.emergency, c.broadcast = d.broadcast;
        c.encrypted = c.encrypted.value_or(false) || d.encrypted;
        privacy(s);
        if (isNew || encrypted != c.encrypted || emergency != c.emergency) update(s, "update", out);
        return;
    }
    if (embedded && s.call && d.type == Lc::kAlias) {
        const std::string a = s.alias.feed(d.block, d.data);
        if (!a.empty() && a != s.call->alias) {
            s.call->alias = a;
            update(s, "update", out);
        }
        return;
    }
    if (embedded && s.call && d.type == Lc::kGps) {
        const auto& g = s.call->gps;
        if ((!g || g->lat != d.lat || g->lon != d.lon || g->errorM != d.errorM) && (d.lat != 0 || d.lon != 0)) {
            s.call->gps = d;
            update(s, "update", out);
        }
        return;
    }
    if ((d.type == Lc::kProtected || d.type == Lc::kUnknown) && !embedded) {   // a header we cannot read: a call, but whose?
        if (!s.call) {
            start(s, b, b.t, false);
            update(s, "start", out);
        }
        s.call->lc = d.hex;
        s.clear = false;
        s.pending.clear();
    }
    if (d.type == Lc::kDataTerminator) return;
    static const char hex[] = "0123456789ABCDEF";
    const std::string name = std::string("LC 0x") + hex[d.flco >> 4] + hex[d.flco & 15] + " " + fidName(d.fid) + (d.type == Lc::kProtected ? " protected" : "");
    event(b, "lc", name, d.hex, embedded ? std::optional<std::string>(d.hex.substr(0, 4)) : std::nullopt, {}, out);
}

void Link::privacy(Slot& s) {
    if (s.call->encrypted.value_or(false)) {
        s.clear = false;
        s.pending.clear();
        s.call->samples = 0;
        if (s.recorded) clip(s, Clip::Drop);
        s.recorded = false;
        s.voc.reset();
        if (hearing() == s.n) audio.clear();
        if (follow_ == s.n) follow_ = 0;
    } else if (!s.clear && s.call->who) {
        s.clear = true;
        const std::vector<VoiceFrames> f(s.pending.begin(), s.pending.end());
        s.pending.clear();
        decode(s, f.data(), f.size(), true);
    }
}

// ------------------------------------------------------------------ voice

void Link::voice(Slot& s, Burst& b, Out& out) {
    const VoiceFrames f = voiceFrames(b.bits.data());
    if (b.sync || b.emb) b.errs += frameErrors(f), b.nbits += kFrameBits;
    if (!s.call) {                                          // nothing but voice bursts: late entry
        if (b.voice == 0 && b.sync) {
            s.first.clear();
        } else if (s.first.empty() || b.t - s.first.back().t > 0.1) {
            s.first.clear();
            return;
        }
        s.first.push_back(b);
        if (s.first.size() > kPending) s.first.pop_front();
        if (!b.sure || !b.emb) return;
        std::deque<Burst> run;
        run.swap(s.first);
        run.pop_back();                                     // b itself
        start(s, b, run.empty() ? b.t : run.front().t, true);
        update(s, "start", out);
        for (Burst& x : run) speech(s, x, voiceFrames(x.bits.data()), out);
    }
    speech(s, b, f, out);
}

// A voice burst of the current call.
void Link::speech(Slot& s, Burst& b, const VoiceFrames& f, Out& out) {
    if (!s.call) return;
    s.doing = "voice", s.other = 0;
    if (b.sync || b.emb) {
        s.lastVoice = b.t + 0.06;
        s.hold.push_back(f);
        if (!s.clear) {
            s.pending.insert(s.pending.end(), s.hold.begin(), s.hold.end());
            while (s.pending.size() > kPending) s.pending.pop_front();
        } else if (*s.clear) {
            decode(s, s.hold.data(), s.hold.size(), false);
        }
        s.hold.clear();
    } else if (s.clear.value_or(true) && s.hold.size() < kMaxHold) {     // noise after an unterminated call, or a fade: the next bursts tell
        s.hold.push_back(f);
    }
    if (b.voice == 0) {
        s.have = 0;
    } else if (b.voice >= 1 && b.voice <= 4 && !(b.emb && b.lcss == 0)) {
        std::copy(b.bits.begin() + 116, b.bits.begin() + 148, s.frag + 32 * (b.voice - 1));
        s.have |= 1u << b.voice;
        if (b.voice == 4 && s.have == 0x1E) {
            const auto lc = embLcDecode(s.frag);
            b.nbits += 128;
            b.errs += lc ? lc->errs : 8;
            if (lc) linkControl(s, b, lc->lc, true, out);
        }
    }
    if (b.voice == 5 && s.call) update(s, "update", out);
}

// The part of the recording that is being filled.
Clip& Link::clip(const Slot& s, Clip::State state) {
    Clip& c = Clip::of(clips, s.n, s.call->tStart);
    c.state = state;
    c.call = s.call->json();
    if (state == Clip::Drop) c.pcm.clear();
    return c;
}

// Clear voice.  Both slots go through the vocoder, which is most of the work of this decoder.
void Link::decode(Slot& s, const VoiceFrames* f, size_t n, bool late) {
    if (!n || !s.clear.value_or(false)) return;
    s.call->samples += static_cast<int64_t>(3 * n * kVoiceFrame);
    if (!listen_ && !follow_) follow_ = s.n;                 // automatic: this call until it ends
    const bool heard = hearing() == s.n;
    std::vector<float>& rec = clip(s, Clip::More).pcm;
    s.recorded = true;
    const size_t before = rec.size();
    if (late) {                                             // all of the backlog is recorded, only its end is heard
        Vocoder all;
        for (size_t i = 0; i < n; ++i) all.decode(f[i], rec, false);
        if (!heard) {
            s.voc = std::move(all);
            return;
        }
        if (n > kLateBursts) f += n - kLateBursts, n = kLateBursts;
        s.voc.emplace();
        std::vector<float> end;
        for (size_t i = 0; i < n; ++i) s.voc->decode(f[i], end, true);
        audio.insert(audio.end(), end.end() - static_cast<std::ptrdiff_t>(std::min(end.size(), kLateSamples)), end.end());
        return;
    }
    if (!s.voc) s.voc.emplace();
    for (size_t i = 0; i < n; ++i) s.voc->decode(f[i], rec, heard);
    if (heard) audio.insert(audio.end(), rec.begin() + static_cast<std::ptrdiff_t>(before), rec.end());
}

// ------------------------------------------------------------------ data and control bursts

bool Link::check(Burst& b, bool ok, int errs) {
    ++(ok ? crcOk : crcBad);
    b.errs += ok ? errs : std::max(errs, 10), b.nbits += 196;
    return ok;
}

void Link::data(Slot& s, Burst& b, Out& out) {
    const int dt = b.dt;
    if (s.call && (dt < 0 || dt > 2) && ++s.other >= 2) end(s, "no terminator", out);
    if (dt < 0) return;
    if (dt == 9) {
        s.doing = "idle";
        return;
    }
    if (dt == 8 || dt == 10) return block(s, b, nullptr, out);
    const auto info = b.info();
    if (dt > 7) {
        uint8_t raw[25];
        toBytes(info.data(), 196, raw);
        if (b.sure) event(b, "data", dataTypeName(dt), toHex(raw, 25), std::string(), {}, out);
        return;
    }
    const Bptc r = bptcDecode(info.data());
    const uint8_t* p = r.bytes.data();
    const uint16_t crc = static_cast<uint16_t>(p[10] << 8 | p[11]);
    if (dt == 1 || dt == 2) {
        s.doing = "voice";
        uint8_t cw[12];
        std::copy(p, p + 12, cw);
        for (int i = 9; i < 12; ++i) cw[i] ^= dt == 1 ? 0x96 : 0x99;
        int fixed = 0;
        auto lc = rs129Decode(cw, fixed);
        if (fixed && !r.clean) lc.reset();
        check(b, lc.has_value(), r.errs);
        if (dt == 1) {
            if (lc) {
                linkControl(s, b, *lc, false, out);
                if (s.call) s.lastVoice = std::max(s.lastVoice, b.t);
            }
        } else if (s.call) {
            if (lc && !s.call->who) {
                const Lc d = parseLc(lc->data());
                if (d.type == Lc::kVoice) s.call->who = true, s.call->group = d.group, s.call->dst = d.dst, s.call->src = d.src;
            }
            end(s, "terminator", out);
        }
        return;
    }
    if (dt == 7) return block(s, b, &r, out);
    if (dt == 5) {
        const bool ok = check(b, r.clean && crc16(p, 10, 0) == crc, r.errs);
        if (s.mbc) csbk(b, s.mbc->data(), ok && p[0] & 0x80 ? p : nullptr, out);
        s.mbc.reset();
        return;
    }
    const uint16_t mask = dt == 0 ? kMaskPi : dt == 3 ? kMaskCsbk : dt == 4 ? kMaskMbc : kMaskData;
    if (!check(b, r.clean && crc16(p, 10, mask) == crc, r.errs)) return;
    if (dt == 0) {
        const Pi d = parsePi(p);
        if (!s.call) {
            start(s, b, b.t, true);
            update(s, "start", out);
        }
        s.call->encrypted = true, s.call->alg = d.alg, s.call->keyId = d.keyId;
        s.lastVoice = std::max(s.lastVoice, b.t);
        privacy(s);
        return update(s, "update", out);
    }
    s.doing = dt == 6 ? "data" : "control";
    if (dt == 3) return csbk(b, p, nullptr, out);
    if (dt == 4) {
        s.mbc.emplace();
        std::copy(p, p + 10, s.mbc->begin());
        return;
    }
    const DataHeader h = parseDataHeader(p);
    if (h.dpf == 15) {                                      // second header: what follows is the manufacturer's business
        s.packet.proprietary = true;
        return event(b, "data", "proprietary header " + fidName(h.fid), h.hex, {}, {}, out);
    }
    s.packet = Slot::Rx();
    s.packet.h = h, s.packet.t = b.t;
    if (h.dpf == 2 || h.dpf == 3 || h.dpf == 13) return;    // logged when complete
    std::string t = h.addressed ? count(h.src) + " to " + (h.group ? "TG " : "") + count(h.dst) + " " + sapName(h.sap, "") + " " : "";
    event(b, "data", h.name, t + h.hex, h.hex, Who{h.addressed, h.src, h.dst}, out);
}

void Link::csbk(const Burst& b, const uint8_t* p, const uint8_t* ext, Out& out) {
    const Csbk d = parseCsbk(p, b.kind != kBS, ext);
    std::optional<std::string> key;
    if (d.op == 0x3D && d.addressed) key = count(d.src) + ">" + count(d.dst);
    event(b, "csbk", d.name, d.text, key, Who{d.addressed, d.src, d.dst}, out);
}

// One rate 1/2, 3/4 or 1 block of a packet.
void Link::block(Slot& s, Burst& b, const Bptc* half, Out& out) {
    s.doing = "data";
    if (!s.packet.h.blocks) {
        if (b.sure) event(b, "data", dataTypeName(b.dt), "block of a packet whose header was not received", std::string(), {}, out);
        return;
    }
    Bytes p;
    int errs = 0;
    if (half) {
        p.assign(half->bytes.begin(), half->bytes.end());
        errs = half->errs;
    } else if (b.dt == 8) {
        float u[98];
        std::copy(b.sym.begin(), b.sym.begin() + 49, u);
        std::copy(b.sym.begin() + 83, b.sym.end(), u + 49);
        const Trellis t = trellisDecode(u);
        p.assign(t.bytes.begin(), t.bytes.end());
        errs = t.errs;
    } else {
        const auto x = b.info();
        uint8_t bits[192];
        std::copy(x.begin(), x.begin() + 96, bits);
        std::copy(x.begin() + 100, x.end(), bits + 96);
        p.resize(24);
        toBytes(bits, 192, p.data());
    }
    Slot::Rx& k = s.packet;
    k.t = b.t;
    ++k.n;
    if (k.h.confirmed && !k.proprietary) {
        const int n = p[0] >> 1, crc = (p[0] & 1) << 8 | p[1];
        const bool ok = crc9(p.data() + 2, p.size() - 2, n, b.dt == 7 ? kMask9R12 : b.dt == 8 ? kMask9R34 : kMask9R1) == crc;
        if (check(b, ok, errs)) k.blocks[n] = Bytes(p.begin() + 2, p.end());
    } else {
        b.errs += errs, b.nbits += 196;
        k.blocks[k.n - 1] = std::move(p);
    }
    if (k.n < k.h.blocks - (k.proprietary ? 1 : 0)) return;
    const Slot::Rx done = std::move(k);
    s.packet = Slot::Rx();
    packet(b, done, out);
}

void Link::packet(const Burst& b, const Slot::Rx& k, Out& out) {
    const DataHeader& h = k.h;
    const Who who{h.addressed, h.src, h.dst};
    const std::string text = count(h.src) + " to " + (h.group ? "TG " : "") + count(h.dst);
    Bytes d;
    for (const auto& x : k.blocks) d.insert(d.end(), x.second.begin(), x.second.end());
    const std::string hex = toHex(d.data(), std::min<size_t>(d.size(), 100));
    if (k.proprietary) return event(b, "data", "proprietary packet", text + ", " + count(d.size()) + " bytes " + hex, {}, who, out);
    if (h.dpf != 2 && h.dpf != 3 && h.dpf != 13 && h.dpf != 14) return event(b, "data", h.name + " data", text + ", " + hex, {}, who, out);
    bool ok = k.blocks.size() == static_cast<size_t>(h.blocks) && d.size() >= 4;
    if (ok) {
        const uint8_t* e = d.data() + d.size() - 4;
        ok = crc32(d.data(), d.size() - 4) == (static_cast<uint32_t>(e[3]) << 24 | static_cast<uint32_t>(e[2]) << 16 | static_cast<uint32_t>(e[1]) << 8 | e[0]);
    }
    ++(ok ? crcOk : crcBad);
    if (!ok) {
        const std::string t = text + ", " + count(k.blocks.size()) + " of " + std::to_string(h.blocks) + " blocks, not shown";
        return event(b, "data", h.name + " with errors", t, text, who, out);
    }
    const size_t tail = 4 + static_cast<size_t>(h.pad);
    d.resize(d.size() > tail ? d.size() - tail : 0);
    const Packet r = parsePacket(h, d);
    if (r.text.empty()) return event(b, "data", r.format, text + " " + r.detail, {}, who, out);
    const double t = t0 + b.t;
    for (auto m = messages_.rbegin(); m != messages_.rend() && t - m->t <= 60; ++m) {
        if (m->src == h.src && m->dst == h.dst && m->text == r.text && m->slot == b.slot) {        // a retransmission
            ++m->n;
            out.push_back(m->json());
            return;
        }
    }
    Message m;
    m.id = ++id_, m.slot = b.slot, m.cc = b.cc, m.t = t, m.src = h.src, m.dst = h.dst, m.group = h.group, m.text = r.text, m.format = r.format;
    out.push_back(m.json());
    messages_.push_back(std::move(m));
    if (messages_.size() > kMaxMessages) messages_.pop_front();
}

// ------------------------------------------------------------------ short LC of the CACH

void Link::shortLc(const Burst& b, const Burst::CachAt& a, Out& out) {
    if (a.q - slcT_ < 0.5) return;                          // the same CACH seen from the burst before it
    const bool gap = a.q - slcT_ > 1.5;
    slcT_ = a.q;
    const int lcss = a.c.lcss;
    if (lcss == 1) {
        slc_.assign(1, a.c.payload);
        return;
    }
    if (gap || slc_.empty() || lcss == 0) {
        slc_.clear();
        return;
    }
    slc_.push_back(a.c.payload);
    if (lcss == 3 && slc_.size() < 4) return;
    std::vector<std::array<uint8_t, 17>> fr;
    fr.swap(slc_);
    if (fr.size() != 4) return;
    uint8_t bits[68];
    for (size_t i = 0; i < 4; ++i) std::copy(fr[i].begin(), fr[i].end(), bits + 17 * i);
    const auto info = shortLcDecode(bits);
    if (!info) return;
    const ShortLc d = parseShortLc(*info);
    if (d.type == ShortLc::kActivity) activity = Activity{t0 + b.t, {d.activity[0], d.activity[1]}};
    if (d.type == ShortLc::kSystem) site = d;
    if (d.type == ShortLc::kSystem || d.type == ShortLc::kUnknown) event(b, "slc", "short LC", d.text, {}, {}, out);
}

}  // namespace sdr::dmr
