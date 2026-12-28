// LoRa decoder: settings, messages.  What the frames contain is told by lora_wan.cpp and lora_mesh.cpp, as debug.analyse of web-sdr does.
//
// Settings (set):
//   channel_hz     frequency of the only channel, when there is no plan
//   bw             125000, 250000 or 500000 (a plan is always received with 125000)
//   sf             "auto" or 7..12
//   sync           "" = any, or a sync word in hexadecimal: other frames are dropped
//   plan           "" = one channel, or the id of a plan (EU868, EU868-RX2, US915-1..8, AU915-1..8, AS923, KR920, IN865, EU433; any case):
//                  the channels that are inside the capture are received all at once
//   iq_inverted    "0" = as devices transmit, "1" = as LoRaWAN gateways transmit, "both"
//   ldro           "auto", "0" or "1": low data rate optimisation
//   implicit       "" = explicit header, or "length,cr,crc" with cr 1..4 and crc 0 / 1
//   lorawan_keys   lines "DevAddr NwkSKey AppSKey" or "AppKey [label]"; see LoraWan::setKeys
//   mesh_keys      lines "channel name PSK"; see Meshtastic::setKeys.  The public channels with the default key are always tried
//   live           "0" or "1": keeps the last samples of a channel for the live view (Store::Live)
//   focus          "auto" = the views go to the channel where something is being received, or the number of a channel in the plan: they stay there
//   show           number of a channel: the views go there, and with focus "auto" they leave when something arrives in another one
//   fhss           "1" = LR-FHSS is received too, anywhere in the capture, whatever the other settings say (as at the beginning), "0" = it is not
//   record         "seconds,path": writes the capture there as cu8, and then the message "recorded"
#include "lora.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "json.h"
#include "lora_debug.h"

namespace sdr::lora {

static std::string format(const char* f, double v) {
    char b[64];
    std::snprintf(b, sizeof b, f, v);
    return b;
}

static std::string syncText(const std::optional<int>& sync) {
    if (!sync) return "unreadable";
    char b[16];
    std::snprintf(b, sizeof b, "0x%02X", *sync);
    const char* name = *sync == 0x34 ? " LoRaWAN (public)" : *sync == 0x12 ? " private" : *sync == 0x2B ? " Meshtastic" : "";
    return std::string(b) + name;
}

// ------------------------------------------------------------------ parsed frame -> lines for the page

struct Label {
    const char *key, *name, *unit;                  // name "" = not shown
};
static const Label kLabels[] = {
    {"mtype", "Message type", ""}, {"mtype_id", "", ""}, {"len", "", ""}, {"uplink", "Uplink", ""}, {"mic_status", "MIC check", ""}, {"mic", "MIC", ""},
    {"mic_enc", "MIC (encrypted)", ""}, {"mic_expected", "MIC expected", ""}, {"mic_key_label", "Key", ""}, {"devaddr", "DevAddr", ""},
    {"join_eui", "JoinEUI", ""}, {"dev_eui", "DevEUI", ""}, {"dev_nonce", "DevNonce", ""}, {"app_nonce", "AppNonce", ""}, {"net_name", "Network", ""},
    {"type", "", ""}, {"prefix", "", ""}, {"nwk_id", "NwkID", ""}, {"nwk_addr", "NwkAddr", ""}, {"net_id", "NetID", ""}, {"adr", "ADR", ""}, {"ack", "ACK", ""},
    {"adr_ack_req", "ADR ACK request", ""}, {"class_b", "Class B", ""}, {"fopts_len", "", ""}, {"fpending", "Frame pending", ""}, {"fcnt16", "", ""},
    {"fcnt32", "FCnt", ""}, {"fcnt_source", "", ""}, {"fopts_hex", "FOpts", ""}, {"fport", "FPort", ""}, {"frm_payload_hex", "FRMPayload", ""},
    {"frm_payload_plain_hex", "Decrypted", ""}, {"frm_payload_ascii", "Decrypted text", ""}, {"kind", "Channel", ""}, {"index", "Channel number", ""},
    {"plan", "Plan", ""}, {"name", "", ""}, {"rx_delay_s", "RX delay", " s"}, {"cflist", "CFList", ""}, {"lorawan_version", "LoRaWAN version", ""},
    {"previous", "Previous FCnt", ""}, {"gap", "Frames missed", ""}, {"rx1_dr_offset", "RX1 data rate offset", ""}, {"rx2_dr", "RX2 data rate", ""},
    {"dl_settings", "", ""},
    {"dest", "", ""}, {"sender", "", ""}, {"dest_str", "To", ""}, {"sender_str", "From", ""}, {"flags", "", ""}, {"decrypted", "", ""},
    {"via_mqtt", "Via MQTT", ""}, {"payload_len", "", ""}, {"portnum", "", ""}, {"portnum_name", "Port", ""}, {"payload", "Data", ""},
    {"latitude_i", "", ""}, {"longitude_i", "", ""}, {"hw_model", "", ""}, {"role", "", ""}, {"hw_model_name", "Hardware", ""}, {"role_name", "Role", ""},
    {"error_reason", "", ""}, {"error_name", "Routing error", ""}, {"macaddr", "MAC address", ""}, {"snr_towards", "", ""}, {"snr_back", "", ""},
    {"altitude", "Altitude", " m"}, {"altitude_hae", "Altitude (HAE)", " m"}, {"ground_speed", "Ground speed", " m/s"}, {"battery_level", "Battery", " %"},
    {"voltage", "Voltage", " V"}, {"channel_utilization", "Channel utilization", " %"}, {"air_util_tx", "Air time used", " %"},
    {"uptime_seconds", "Uptime", " s"}, {"temperature", "Temperature", " \xC2\xB0" "C"}, {"relative_humidity", "Relative humidity", " %"},
    {"barometric_pressure", "Barometric pressure", " hPa"}, {"wind_speed", "Wind speed", " m/s"}, {"current", "Current", " mA"}, {"lux", "Light", " lx"},
};

static std::string title(const std::string& key) {
    std::string s = key;
    std::replace(s.begin(), s.end(), '_', ' ');
    if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') s[0] = static_cast<char>(s[0] - 32);
    return s;
}

static std::string inLine(const Node& n) {          // "a, b" or "x 1, y 2"
    if (n.kind == 'v') return n.plain;
    std::string s;
    for (size_t i = 0; i < n.kids.size(); ++i) {
        s += i ? ", " : "";
        if (n.kind == 'o') s += n.keys[i] + " ";
        s += inLine(n.kids[i]);
    }
    return s;
}

static void unknownField(const Node& f, const std::string& path, Details& out) {
    const std::string at = path + f.text("field");
    if (const Node* sub = f.find("fields")) {
        for (const Node& k : sub->kids) unknownField(k, at + ".", out);
        return;
    }
    out.emplace_back("Field " + at, f.text(f.find("text") ? "text" : f.find("value") ? "value" : "hex"));
}

static void details(const Node& n, Details& out) {
    for (size_t i = 0; i < n.kids.size(); ++i) {
        const Node& k = n.kids[i];
        const std::string& key = n.keys[i];
        if (k.kind == 'o') {
            details(k, out);
            continue;
        }
        if (k.kind == 'l' && !k.kids.empty() && k.kids[0].kind == 'o') {
            for (const Node& e : k.kids) {
                if (e.find("cid")) {
                    const Node* f = e.find("fields");
                    out.emplace_back("MAC " + e.text("name"), f ? inLine(*f) : e.text("raw"));
                } else if (e.find("wire")) {
                    unknownField(e, "", out);
                } else {
                    out.emplace_back(title(key), inLine(e));
                }
            }
            continue;
        }
        const auto l = std::find_if(std::begin(kLabels), std::end(kLabels), [&key](const Label& x) { return key == x.key; });
        const bool labelled = l != std::end(kLabels);
        const std::string value = inLine(k);
        if (value.empty() || value == "null" || (labelled && !*l->name)) continue;
        // the same address is told by several layers
        std::pair<std::string, std::string> line(labelled ? l->name : title(key), value + (labelled ? l->unit : ""));
        if (std::find(out.begin(), out.end(), line) == out.end()) out.push_back(std::move(line));
    }
}

static std::string cut(const std::string& s, size_t n) {        // at a character
    if (s.size() <= n) return s;
    while (n && (static_cast<uint8_t>(s[n]) & 0xC0) == 0x80) --n;
    return s.substr(0, n) + "\xE2\x80\xA6";
}

Layers describe(const Kept& k, LoraWan& wanKeys, const Meshtastic& meshKeys, bool ignoreCrc) {
    Layers l;
    const Frame& f = k.f;
    if (!f.coded || !f.coded->headerOk) {
        l.summary = "No valid header, " + std::to_string(f.symbols.size()) + " symbols, sync word " + syncText(f.sync);
        return l;
    }
    const Bytes& payload = f.coded->payload;
    bool clean = false;
    const std::string raw = utf8(payload, &clean);
    if (clean) l.text = raw;
    if (f.coded->crcOk == false && !ignoreCrc) {
        l.summary = "CRC error, " + std::to_string(payload.size()) + " bytes";
        return l;
    }
    std::optional<Node> mesh, wan;
    if (f.sync != 0x34 && !k.hop) mesh = meshKeys.parse(payload);
    if (f.sync != 0x2B) wan = wanKeys.parse(payload, f.freqHz, f.sf, k.hop ? 0 : k.bw);
    if (k.hop && wan) {                             // LoRaWAN uses LR-FHSS only for uplinks: anything else is told as bytes
        const std::string type = wan->text("mtype_id");
        if (type != "0" && type != "2" && type != "4") wan.reset();
    }
    const bool open = mesh && mesh->text("decrypted") == "yes";
    const auto join = [&l](const std::string& s) {
        if (!s.empty()) l.summary += " \xC2\xB7 " + s;
    };
    if (wan && !open) {
        l.network = "lorawan";
        l.summary = "LoRaWAN " + wan->text("mtype");
        if (wan->find("devaddr")) l.summary += " " + wan->text("devaddr");
        if (wan->find("dev_eui")) l.summary += " DevEUI " + wan->text("dev_eui");
        if (wan->find("fcnt32")) l.summary += " FCnt " + wan->text("fcnt32");
        if (!wan->text("fport").empty()) l.summary += " FPort " + wan->text("fport");
        if (wan->text("mic_status") != "unknown") join("MIC " + wan->text("mic_status"));
        if (const std::optional<Bytes> plain = fromHex(wan->text("frm_payload_plain_hex")); plain && !plain->empty()) {
            const std::string s = utf8(*plain, &clean);
            if (clean) l.text = s;
            join(clean ? s : toHex(*plain));
        }
        l.wan = std::move(wan);
    } else if (mesh && (open || f.sync == 0x2B)) {
        l.network = "meshtastic";
        const Node* h = mesh->find("header");
        l.summary = "Meshtastic " + h->text("sender_str") + " \xE2\x86\x92 " + h->text("dest_str");
        const Node* d = mesh->find("data");
        l.summary += d ? " " + d->text("portnum_name") : " (encrypted)";
        if (const Node* c = d ? d->find("decoded") : nullptr) {
            if (c->find("text")) l.text = c->text("text");
            join(c->text("text"));
            join(c->text("long_name"));
            if (c->find("latitude") && c->find("longitude")) join(c->text("latitude") + ", " + c->text("longitude"));
            for (const char* m : {"device_metrics", "environment_metrics"})
                if (const Node* n = c->find(m)) join(inLine(*n));
            join(c->text("error_name"));
        }
        l.mesh = std::move(mesh);
    } else {
        l.summary = std::to_string(payload.size()) + " bytes, " + (l.text.empty() ? toHex(payload) : l.text);
    }
    return l;
}

static std::string hopPacketJson(const Kept& k, const Layers& l) {
    const fhss::Frame& f = *k.hop;
    std::string hops;
    for (const fhss::Hop& h : f.hops) {
        Json j;
        j.add("header", h.header).add("index", h.index).add("freq_hz", h.freqHz, 0).add("t_ms", h.tMs, 1).add("ms", h.ms, 1).add("bits", h.bits).add("ok", h.ok);
        j.add("outside", h.outside);
        h.errors ? j.add("errors", *h.errors) : j.null("errors");
        h.snrDb ? j.add("snr_db", *h.snrDb, 1) : j.null("snr_db");
        hops += (hops.empty() ? "" : ",") + j.str();
    }
    const char* rate = fhss::dataRate(f.p);
    Json j;
    j.add("type", "packet").add("modulation", "lrfhss").add("id", k.id).add("t", f.t, 3).add("freq_hz", f.freqHz, 0).add("center_hz", f.centerHz, 1).add("sf", 0).add("bw", k.bw);
    j.add("bw_hz", fhss::widthHz(f.p.bw), 1).add("grid_hz", fhss::gridHz(f.p.grid), 2).add("cr", fhss::crName(f.p.cr));
    rate ? j.add("data_rate", rate) : j.null("data_rate");
    j.add("headers", f.headers).add("headers_ok", f.headersOk).add("hop_id", f.p.hopId).add("hopping", f.p.hopping);
    j.add("offset_hz", f.offsetHz, 1).add("device_offset", f.deviceOffset).add("cfo_hz", f.cfoHz, 1).add("snr_db", f.snrDb, 1).add("rssi_db", f.rssiDb, 1);
    j.add("airtime_ms", f.airMs, 1);
    f.clockPpm ? j.add("clock_ppm", *f.clockPpm, 1) : j.null("clock_ppm");
    j.add("header_ok", true).add("length", f.length).add("crc_ok", f.data.ok).add("crc_rx", f.data.rx).add("crc_calc", f.data.calc);
    f.corrected ? j.add("corrected", *f.corrected) : j.null("corrected");
    j.add("recovery", f.recovery).add("payload", toHex(f.data.payload));
    l.text.empty() ? j.null("text") : j.add("text", l.text);
    j.add("network", l.network).add("summary", cut(l.summary, 160)).raw("hops", "[" + hops + "]");
    if (l.wan) j.raw("wan", l.wan->json());
    return j.str();
}

std::string packetJson(const Kept& k, const Layers& l) {
    if (k.hop) return hopPacketJson(k, l);
    const Frame& f = k.f;
    const std::optional<Coded>& c = f.coded;
    const bool header = c && c->headerOk;
    Details lines{{"Sync word", syncText(f.sync)}, {"Preamble", std::to_string(f.preamble) + " symbols"}};
    if (header) {
        lines.emplace_back("Header", k.implicit ? "implicit" : "explicit");
        lines.emplace_back("Code words corrected", std::to_string(c->corrected) + ", wrong " + std::to_string(c->uncorrectable));
        lines.emplace_back("CRC", c->crcOk == false ? "wrong" : c->crcOk ? "right" : "none");
        if (c->truncated) lines.emplace_back("Truncated", "yes");
    }
    lines.emplace_back("Low data rate optimisation", k.ldro ? "yes" : "no");
    lines.emplace_back("Inverted IQ", f.inverted ? "yes" : "no");
    lines.emplace_back("Clock error", format("%.1f ppm", f.clockPpm));
    if (l.wan) details(*l.wan, lines);
    if (l.mesh) details(*l.mesh, lines);
    std::string list;
    for (const auto& [name, value] : lines) list += (list.empty() ? "[" : ",[") + Json::quote(name) + "," + Json::quote(value) + "]";
    Json j;
    j.add("type", "packet").add("modulation", "lora").add("id", k.id).add("t", f.t, 3).add("freq_hz", f.freqHz, 0).add("channel", f.channel).add("sf", f.sf).add("bw", k.bw);
    header ? j.add("cr", c->cr) : j.null("cr");
    j.add("header_ok", header);
    header && c->crcOk ? j.add("crc_ok", *c->crcOk) : j.null("crc_ok");
    j.add("snr_db", f.snrDb, 1).add("rssi_db", f.rssiDb, 1).add("cfo_hz", f.cfoHz, 1).add("airtime_ms", k.airMs, 3).add("preamble", f.preamble);
    f.sync ? j.add("sync", *f.sync) : j.null("sync");
    j.add("iq_inverted", f.inverted).add("symbols", f.symbols.size()).add("length", header ? c->length : 0).add("payload", header ? toHex(c->payload) : "");
    l.text.empty() ? j.null("text") : j.add("text", l.text);
    j.add("network", l.network).add("summary", cut(l.summary, 160)).raw("details", "[" + list + "]");
    if (l.wan) j.raw("wan", l.wan->json());
    if (l.mesh) j.raw("mesh", l.mesh->json());
    return j.str();
}

// ------------------------------------------------------------------ decoder

class LoraDecoder : public Decoder {
public:
    ~LoraDecoder() override {
        if (file_) std::fclose(file_);            // the last live samples stay in the store, to be looked at when it has stopped
    }

    void configure(double centerHz, double sampleRate) override {
        center_ = centerHz;
        rate_ = sampleRate;
        rebuild();
        rebuildFhss();
    }

    void process(const cf* iq, size_t n, double now, DecoderOutput& out) override {
        if (file_) record(iq, n, out);
        if (fhss_) {
            hopped_.clear();
            fhss_->process(iq, n, now, hopped_);
            for (fhss::Frame& f : hopped_) {
                tell(store().add(std::move(f)), out);
                ++hops_;
            }
            active_ = fhss_->stats().active;
        }
        while (rx_ && n) {
            const size_t m = rx_->feed(iq, n);
            iq += m;
            n -= m;
            if (!rx_->ready()) break;
            const double t = now - static_cast<double>(n) / rate_;
            frames_.clear();
            rx_->run(t, frames_);
            for (const Frame& f : frames_) tell(store().add(f, used_, ldro_, implicit_), out);
            follow();
            if (t - sent_ >= 0 && t - sent_ < 0.999) continue;
            sent_ = t;
            out.messages.push_back(state(t));
        }
    }

    bool set(const std::string& key, const std::string& value) override {
        const auto one = [&value](std::initializer_list<const char*> l) {
            return std::any_of(l.begin(), l.end(), [&value](const char* s) { return value == s; });
        };
        if (key == "lorawan_keys") return store().setWanKeys(value);
        if (key == "mesh_keys") return store().setMeshKeys(value);
        if (key == "implicit") return setImplicit(value);
        if (key == "record") return startRecord(value);
        if (key == "fhss") return setFhss(value);
        if (key == "live") {
            if (!one({"0", "1"})) return false;
            live_ = value == "1";
            sampled_ = -1;
            if (!live_) store().liveOff();
            if (rx_) rx_->watch(-1);
            return true;
        }
        if (key == "focus" || key == "show") {
            const bool all = key == "focus" && value == "auto";
            if (!all && (value.empty() || value.size() > 2 || value.find_first_not_of("0123456789") != std::string::npos)) return false;
            const int channel = all ? -1 : std::atoi(value.c_str());
            if (key == "focus") focus_ = channel;
            if (channel < 0) return true;
            shown_ = channel;
            hopsHz_ = 0;
            return true;
        }
        if (key == "channel_hz") {
            char* end = nullptr;
            const double f = std::strtod(value.c_str(), &end);
            if (value.empty() || *end || !(f >= 1e6 && f <= 1e10)) return false;
            freq_ = f;
        } else if (key == "bw") {
            if (!one({"125000", "250000", "500000"})) return false;
            bw_ = std::atoi(value.c_str());
        } else if (key == "sf") {
            if (!one({"auto", "7", "8", "9", "10", "11", "12"})) return false;
            sf_ = std::atoi(value.c_str());         // 0 = auto
        } else if (key == "sync") {
            std::optional<Bytes> b = fromHex(value);
            if (!b || b->size() > 1) return false;
            sync_ = b->empty() ? std::nullopt : std::optional<int>((*b)[0]);
        } else if (key == "plan") {
            const Plan* p = nullptr;
            for (const Plan& x : plans())
                if (x.id.size() == value.size() && std::equal(value.begin(), value.end(), x.id.begin(), [](char a, char b) {
                        return (a >= 'a' && a <= 'z' ? a - 32 : a) == b;
                    })) p = &x;
            if (!p && !value.empty()) return false;
            plan_ = p;
        } else if (key == "iq_inverted") {
            if (!one({"0", "1", "both"})) return false;
            inverted_ = value;
        } else if (key == "ldro") {
            if (!one({"auto", "0", "1"})) return false;
            ldro_ = value == "auto" ? std::nullopt : std::optional<int>(value == "1");
        } else {
            return false;
        }
        rebuild();
        return true;
    }

private:
    bool setImplicit(const std::string& v) {
        if (v.empty()) return implicit_.reset(), true;
        int length = 0, cr = 0, crc = 0, used = 0;
        if (std::sscanf(v.c_str(), "%3d,%1d,%1d%n", &length, &cr, &crc, &used) != 3 || used != static_cast<int>(v.size())) return false;
        if (length < 1 || length > 255 || cr < 1 || cr > 4 || crc < 0 || crc > 1) return false;
        implicit_ = Implicit{length, cr, crc == 1};
        return true;
    }

    bool setFhss(const std::string& v) {
        if (v != "0" && v != "1") return false;
        if (fhssOn_ == (v == "1")) return true;
        fhssOn_ = v == "1";
        rebuildFhss();
        return true;
    }

    void rebuildFhss() {
        fhss_.reset();
        active_.clear();
        hopsHz_ = linesHz_ = 0;
        if (!fhssOn_ || !(rate_ > 0) || !fhss::Receiver::fits(rate_)) return;
        fhss_ = std::make_unique<fhss::Receiver>(center_, rate_);
        fhss_->know(plan_ ? plan_->channels : std::vector<double>{freq_});
    }

    void tell(const Store::Entry& e, DecoderOutput& out) {
        const std::optional<Coded>& c = e.kept->f.coded;
        ++count_;
        ++(!c || !c->headerOk ? noHeader_ : c->crcOk == false ? crcBad_ : c->crcOk ? crcOk_ : noCrc_);
        lorawan_ += e.layers.network == "lorawan";
        meshtastic_ += e.layers.network == "meshtastic";
        out.messages.push_back(packetJson(*e.kept, e.layers));
    }

    bool startRecord(const std::string& v) {
        const size_t comma = v.find(',');
        const double seconds = std::atof(v.c_str());
        if (comma == std::string::npos || !(seconds > 0 && seconds <= 60) || file_) return false;
        path_ = v.substr(comma + 1);
        file_ = std::fopen(path_.c_str(), "wb");
        want_ = seconds;
        left_ = -1;
        return file_ != nullptr;
    }

    void record(const cf* iq, size_t n, DecoderOutput& out) {
        if (left_ < 0) left_ = static_cast<int64_t>(want_ * rate_), took_ = 0;
        n = std::min(n, static_cast<size_t>(left_));
        bytes_.resize(2 * n);
        const float* x = reinterpret_cast<const float*>(iq);
        for (size_t i = 0; i < 2 * n; ++i) bytes_[i] = static_cast<uint8_t>(std::min(255.f, std::max(0.f, x[i] * 127.5f + 128)));
        const bool ok = std::fwrite(bytes_.data(), 1, bytes_.size(), file_) == bytes_.size();
        took_ += static_cast<int64_t>(n);
        left_ -= static_cast<int64_t>(n);
        if (ok && left_ > 0) return;
        const bool done = std::fclose(file_) == 0 && ok;
        file_ = nullptr;
        Json j;
        j.add("type", "recorded").add("ok", done).add("path", path_).add("samples", took_).add("rate", rate_, 0).add("center_hz", center_, 0);
        out.messages.push_back(j.add("freq_hz", plan_ ? center_ : freq_, 0).str());
    }

    // Which channel the views show: with "auto" the one where something is being received, by LoRa or by LR-FHSS, until it ends.
    void follow() {
        const std::vector<ChannelState> chans = rx_->channels();
        const auto valid = [&chans](int c) { return c >= 0 && c < static_cast<int>(chans.size()) && chans[static_cast<size_t>(c)].inSpan; };
        int now = valid(focus_) ? focus_ : shown_;
        if (!valid(now))
            for (now = 0; now + 1 < static_cast<int>(chans.size()) && !valid(now);) ++now;
        if (!valid(now)) return;
        const auto hopping = [&](int c) {
            return std::any_of(active_.begin(), active_.end(), [&](const auto& a) { return a.freqHz == chans[static_cast<size_t>(c)].freqHz; });
        };
        if (focus_ < 0 && !chans[static_cast<size_t>(now)].receivingSf) {
            int lora = -1, hops = hopping(now) ? now : -1;
            for (int c = 0; c < static_cast<int>(chans.size()); ++c) {
                if (!valid(c)) continue;
                if (chans[static_cast<size_t>(c)].receivingSf) lora = c;
                if (hops < 0 && hopping(c)) hops = c;
            }
            now = lora >= 0 ? lora : hops >= 0 ? hops : now;
        }
        shown_ = now;
        if (fhss_) showHops(chans[static_cast<size_t>(now)].freqHz);
        if (live_) show(now, chans[static_cast<size_t>(now)]);
    }

    // The lines of power of LR-FHSS: around the frame that is being received, anywhere in the capture, and after it they stay there.
    void showHops(double channel) {
        if (focus_ >= 0) {
            hopsHz_ = 0;
        } else if (!active_.empty() && std::none_of(active_.begin(), active_.end(), [this](const auto& a) { return a.freqHz == hopsHz_; })) {
            hopsHz_ = active_.back().freqHz;
            hopsWidth_ = active_.back().widthHz;
        }
        const double f = hopsHz_ > 0 ? hopsHz_ : channel, width = hopsHz_ > 0 ? hopsWidth_ : fhss::widthHz(used_ < 500000 ? 2 : 8);
        const bool other = f != linesHz_ || width != linesWidth_;
        linesHz_ = f, linesWidth_ = width;
        store().fhssLines(fhss_->takeLines(f - width / 2 - 6000, f + width / 2 + 6000, other), other);
    }

    // The samples of that channel go to the store.
    void show(int now, const ChannelState& s) {
        Store::Live l;
        l.channel = now;
        l.bw = used_;
        l.freqHz = s.freqHz;
        l.inverted = inverted_ == "1";
        l.sf = rx_->receiving(now, &l.grid, &l.inverted);
        l.receiving = l.sf != 0;
        if (!l.sf) l.sf = sf_ ? sf_ : s.bestSf ? s.bestSf : s.lastSf;
        store().live(rx_->added(), rx_->kept(now), rx_->position(), l, now != sampled_);
        sampled_ = now;
        rx_->watch(now);
    }

    void rebuild() {
        if (!(rate_ > 0)) return;
        shown_ = sampled_ = -1;
        hopsHz_ = 0;
        if (fhss_) fhss_->know(plan_ ? plan_->channels : std::vector<double>{freq_});
        Options o;
        o.freqs = plan_ ? plan_->channels : std::vector<double>{freq_};
        o.bw = plan_ ? 125000 : bw_;
        if (sf_) o.sfs = {sf_};
        o.normal = inverted_ != "1";
        o.inverted = inverted_ != "0";
        o.sync = sync_;
        o.ldro = ldro_;
        used_ = o.bw;
        rx_ = std::make_unique<Receiver>(center_, rate_, o);
    }

    std::string state(double now) const {
        const std::vector<ChannelState> chans = rx_->channels();
        std::string list = "[";
        const ChannelState* top = &chans[0];        // the one with the most signal
        for (const ChannelState& c : chans) {
            Json j;
            j.add("freq_hz", c.freqHz, 0).add("in_span", c.inSpan);
            c.receivingSf ? j.add("receiving_sf", c.receivingSf) : j.null("receiving_sf");
            j.add("packets", c.frames).add("activity", c.busy, 3);
            j.add("noise_db", c.noiseDb, 1).add("level_db", c.levelDb, 1);
            if (c.lastSf) {
                j.raw("last", Json().add("t", c.lastT, 3).add("sf", c.lastSf).add("snr_db", c.lastSnr, 1).str());
            } else {
                j.null("last");
            }
            list += (list.size() > 1 ? "," : "") + j.str();
            if (c.confidence > top->confidence || (c.confidence >= top->confidence && c.busy > top->busy)) top = &c;
        }
        Json scores, counters, j;
        for (int sf = 7; sf <= 12; ++sf)
            if (!sf_ || sf == sf_) scores.add(std::to_string(sf).c_str(), top->score[sf - 7], 1);
        counters.add("packets", count_).add("crc_ok", crcOk_).add("crc_bad", crcBad_).add("no_crc", noCrc_).add("no_header", noHeader_);
        counters.add("lorawan", lorawan_).add("meshtastic", meshtastic_).add("lrfhss", hops_);
        j.add("type", "state").add("t", now, 3);
        plan_ ? j.add("plan", plan_->id) : j.null("plan");
        j.add("bw", used_).add("out_of_span", rx_->outOfSpan());
        j.add("freq_hz", top->freqHz, 0).add("activity", top->busy, 3).add("noise_db", top->noiseDb, 1).add("level_db", top->levelDb, 1);
        top->bestSf ? j.add("sf", top->bestSf) : j.null("sf");
        j.add("sf_confidence", top->confidence, 2).raw("sf_scores", scores.str()).raw("counters", counters.str());
        j.raw("keys", store().keysJson()).add("shown", shown_);
        if (fhss_) {
            const fhss::Receiver::Stats f = fhss_->stats();
            std::string active;
            for (const auto& a : f.active)
                active += (active.empty() ? "" : ",") + Json().add("freq_hz", a.freqHz, 0).add("bw_hz", a.widthHz, 0).add("done", a.done).add("fragments", a.fragments).str();
            j.raw("fhss", Json().raw("active", "[" + active + "]").add("headers", f.headers).add("frames", f.frames).add("dropped", f.dropped).add("noise_db", f.noiseDb, 1).str());
        }
        return j.raw("channels", list + "]").str();
    }

    double center_ = 0, rate_ = 0, freq_ = 868.1e6, sent_ = -1e9;
    int bw_ = 125000, sf_ = 0, used_ = 125000;
    std::optional<int> sync_, ldro_;
    std::optional<Implicit> implicit_;
    std::string inverted_ = "0";
    const Plan* plan_ = nullptr;
    std::unique_ptr<Receiver> rx_;
    std::vector<Frame> frames_;
    std::unique_ptr<fhss::Receiver> fhss_;
    std::vector<fhss::Frame> hopped_;
    std::vector<fhss::Receiver::Active> active_;    // LR-FHSS frames being received
    bool fhssOn_ = true, live_ = false;
    double hopsHz_ = 0, hopsWidth_ = 0;             // where LR-FHSS was seen last; 0: nowhere, so the channel shown
    double linesHz_ = 0, linesWidth_ = 0;           // what the lines in the store are of
    int focus_ = -1, shown_ = -1, sampled_ = -1;    // sampled: the channel whose samples are in the store
    std::FILE* file_ = nullptr;
    std::string path_;
    double want_ = 0;
    int64_t left_ = 0, took_ = 0;
    std::vector<uint8_t> bytes_;
    int64_t count_ = 0, crcOk_ = 0, crcBad_ = 0, noCrc_ = 0, noHeader_ = 0, lorawan_ = 0, meshtastic_ = 0, hops_ = 0;
};

}  // namespace sdr::lora

std::unique_ptr<sdr::Decoder> sdr::makeLoraDecoder() { return std::make_unique<sdr::lora::LoraDecoder>(); }
