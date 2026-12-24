// LoRaWAN frames (port of websdr/apps/lora/lorawan.py), channel plans, and the values of the parsed frames.
#include <algorithm>
#include <cstring>
#include <sstream>

#include "json.h"
#include "lora.h"

namespace sdr::lora {

// ------------------------------------------------------------------ values

std::string toHex(const uint8_t* p, size_t n, bool upper) {
    const char* d = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; ++i) s += {d[p[i] >> 4], d[p[i] & 15]};
    return s;
}
std::string toHex(const Bytes& b, bool upper) { return toHex(b.data(), b.size(), upper); }

std::optional<Bytes> fromHex(std::string s) {
    if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s.erase(0, 2);
    if (s.size() % 2) return {};
    Bytes b;
    int v = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return {};
        v = v * 16 + d;
        if (i % 2) b.push_back(static_cast<uint8_t>(v)), v = 0;
    }
    return b;
}

std::string utf8(const Bytes& b, bool* clean) {
    std::string out;
    bool ok = true;
    for (size_t i = 0; i < b.size();) {
        const uint8_t c = b[i];
        const size_t len = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
        size_t good = len ? 1 : 0;
        while (good && good < len && i + good < b.size()) {
            const uint8_t lo = good > 1 ? 0x80 : c == 0xE0 ? 0xA0 : c == 0xF0 ? 0x90 : 0x80, hi = good > 1 ? 0xBF : c == 0xED ? 0x9F : c == 0xF4 ? 0x8F : 0xBF;
            if (b[i + good] < lo || b[i + good] > hi) break;
            ++good;
        }
        if (len && good == len) {
            ok &= c >= 0x20 && c != 0x7F && !(c == 0xC2 && b[i + 1] < 0xA0);
            out.append(b.begin() + static_cast<std::ptrdiff_t>(i), b.begin() + static_cast<std::ptrdiff_t>(i + len));
            i += len;
        } else {
            ok = false;
            out += "\xEF\xBF\xBD";
            i += std::max<size_t>(1, good);
        }
    }
    if (clean) *clean = ok;
    return out;
}

Node Node::scalar(const std::string& s) {
    Node n('v');
    n.value = n.plain = s;
    return n;
}
Node Node::str(const std::string& s) {
    Node n = scalar(s);
    n.value = Json::quote(s);
    return n;
}
Node Node::boolean(bool b) {
    Node n = scalar(b ? "true" : "false");
    n.plain = b ? "yes" : "no";
    return n;
}
Node Node::real(double v, int decimals) {
    std::string s = Json::number(v, decimals);
    if (s.find('.') != std::string::npos) {
        while (s.back() == '0') s.pop_back();
        if (s.back() == '.') s.pop_back();
    }
    return scalar(s);
}
Node Node::hex(const Bytes& b, bool upper) { return str(toHex(b, upper)); }

Node& Node::put(const std::string& key, Node v) {
    for (size_t i = 0; i < keys.size(); ++i)
        if (keys[i] == key) return kids[i] = std::move(v);
    keys.push_back(key);
    kids.push_back(std::move(v));
    return kids.back();
}
Node& Node::push(Node v) {
    kids.push_back(std::move(v));
    return kids.back();
}
const Node* Node::find(const std::string& key) const {
    for (size_t i = 0; i < keys.size(); ++i)
        if (keys[i] == key) return &kids[i];
    return nullptr;
}
std::string Node::text(const std::string& key) const {
    const Node* n = find(key);
    return n ? n->plain : "";
}
std::string Node::json() const {
    if (kind == 'v') return value;
    std::string s;
    for (size_t i = 0; i < kids.size(); ++i) {
        if (i) s += ',';
        if (kind == 'o') s += Json::quote(keys[i]) + ":";
        s += kids[i].json();
    }
    return kind == 'o' ? "{" + s + "}" : "[" + s + "]";
}

// ------------------------------------------------------------------ regional plans

struct Region {
    const char *id, *name;
    double lo, hi;                                  // Hz
    std::vector<std::array<int, 3>> dr;             // data rate, SF, kHz
    std::vector<double> up, more;                   // default channels, usual additional ones
    double rx2;
    int rx2Dr;
    double f0, up500;                               // 64 channels each 200 kHz, 8 of 500 kHz each 1.6 MHz; 0: none
};

static const std::vector<Region>& regions() {
    static const std::vector<std::array<int, 3>> eu{{0, 12, 125}, {1, 11, 125}, {2, 10, 125}, {3, 9, 125}, {4, 8, 125}, {5, 7, 125}, {6, 7, 250}};
    static const std::vector<std::array<int, 3>> kr(eu.begin(), eu.end() - 1);
    static const std::vector<std::array<int, 3>> us{{0, 10, 125}, {1, 9, 125}, {2, 8, 125}, {3, 7, 125}, {4, 8, 500}, {8, 12, 500}, {9, 11, 500},
                                                    {10, 10, 500}, {11, 9, 500}, {12, 8, 500}, {13, 7, 500}};
    static const std::vector<std::array<int, 3>> au{{0, 12, 125}, {1, 11, 125}, {2, 10, 125}, {3, 9, 125}, {4, 8, 125}, {5, 7, 125}, {6, 8, 500},
                                                    {8, 12, 500}, {9, 11, 500}, {10, 10, 500}, {11, 9, 500}, {12, 8, 500}, {13, 7, 500}};
    static const std::vector<Region> all{
        {"EU868", "EU863-870", 863e6, 870e6, eu, {868.1e6, 868.3e6, 868.5e6}, {867.1e6, 867.3e6, 867.5e6, 867.7e6, 867.9e6}, 869.525e6, 0, 0, 0},
        {"US915", "US902-928", 902e6, 928e6, us, {}, {}, 0, 0, 902.3e6, 903.0e6},
        {"AU915", "AU915-928", 915e6, 928e6, au, {}, {}, 0, 0, 915.2e6, 915.9e6},
        {"AS923", "AS923", 915e6, 928e6, eu, {923.2e6, 923.4e6}, {}, 923.2e6, 2, 0, 0},
        {"KR920", "KR920-923", 920.9e6, 923.3e6, kr, {922.1e6, 922.3e6, 922.5e6}, {}, 921.9e6, 0, 0, 0},
        {"IN865", "IN865-867", 865e6, 867e6, kr, {865.0625e6, 865.4025e6, 865.985e6}, {}, 866.55e6, 2, 0, 0},
        {"EU433", "EU433", 433.05e6, 434.79e6, eu, {433.175e6, 433.375e6, 433.575e6}, {}, 434.665e6, 0, 0, 0},
    };
    return all;
}

const std::vector<Plan>& plans() {
    static const std::vector<Plan> all = [] {
        std::vector<Plan> out;
        for (const Region& r : regions()) {
            for (int b = 0; r.f0 > 0 && b < 8; ++b) {
                Plan p{std::string(r.id) + "-" + std::to_string(b + 1), std::string(r.name) + " \xC2\xB7 sub-band " + std::to_string(b + 1), {}};
                for (int i = 0; i < 8; ++i) p.channels.push_back(std::round(r.f0 + (8 * b + i) * 0.2e6));
                out.push_back(p);
            }
            if (r.f0 > 0) continue;
            Plan p{r.id, "", r.up};
            p.channels.insert(p.channels.end(), r.more.begin(), r.more.end());
            std::sort(p.channels.begin(), p.channels.end());
            p.name = std::string(r.name) + " \xC2\xB7 " + std::to_string(p.channels.size()) + " channels";
            out.push_back(p);
            if (p.id == "EU868") out.push_back({"EU868-RX2", "EU863-870 \xC2\xB7 868.1-868.5 and RX2 869.525", {868.1e6, 868.3e6, 868.5e6, 869.525e6}});
        }
        return out;
    }();
    return all;
}

std::pair<double, int> tuning(const std::vector<double>& freqs, double bw) {
    const auto [a, b] = std::minmax_element(freqs.begin(), freqs.end());
    const double lo = *a - bw / 2, hi = *b + bw / 2, need = (hi - lo) / 2, center = (lo + hi) / 2;
    for (int rate : {1024000, 1920000, 2400000}) {
        if (need > 0.45 * rate) continue;
        const double near = *std::min_element(freqs.begin(), freqs.end(), [center](double x, double y) { return std::fabs(x - center) < std::fabs(y - center); });
        const double off = std::fabs(near - center), side = center < near ? -1 : 1;
        // keep the spike at the centre of the capture out of the channels if there is room
        for (double move : {0.8 * bw - off, -(0.8 * bw + off)}) {
            const double c = center + side * move;
            if (off < 0.7 * bw && std::fabs(c - center) <= 0.45 * rate - need &&
                std::all_of(freqs.begin(), freqs.end(), [&](double f) { return std::fabs(f - c) >= 0.55 * bw; })) return {c, rate};
        }
        return {center, rate};
    }
    return {center, 0};
}

std::string regionsJson() {
    const auto list = [](const std::vector<double>& v) {
        std::string s;
        for (double f : v) s += (s.empty() ? "" : ",") + Json::number(f, 0);
        return "[" + s + "]";
    };
    std::string out;
    for (const Region& r : regions()) {
        std::string dr;
        for (const auto& d : r.dr) dr += (dr.empty() ? "[" : ",[") + std::to_string(d[0]) + "," + std::to_string(d[1]) + "," + std::to_string(d[2]) + "]";
        Json j;
        j.add("id", r.id).add("name", r.name).add("lo", r.lo, 0).add("hi", r.hi, 0).raw("dr", "[" + dr + "]");
        j.raw("up", list(r.up)).raw("more", list(r.more)).add("rx2_hz", r.rx2, 0).add("rx2_dr", r.rx2Dr).add("up125", r.f0, 0).add("up500", r.up500, 0);
        j.add("down500", r.f0 > 0 ? 923.3e6 : 0.0, 0);
        out += (out.empty() ? "" : ",") + j.str();
    }
    return "[" + out + "]";
}

static int dataRate(const Region& r, int sf, int bw) {
    for (const auto& d : r.dr)
        if (d[1] == sf && d[2] * 1000 == bw) return d[0];
    return -1;
}

static Node channelOf(const Region& r, double f) {
    const auto near = [f](double c) { return std::fabs(f - c) < 5e3; };
    Node n = Node::object();
    for (size_t i = 0; i < r.up.size() + r.more.size(); ++i) {
        const bool def = i < r.up.size();
        if (!near(def ? r.up[i] : r.more[i - r.up.size()])) continue;
        n.put("kind", Node::str(def ? "default uplink" : "additional uplink"));
        n.put("index", Node::num(i));
        return n;
    }
    if (r.rx2 > 0 && near(r.rx2)) {
        n.put("kind", Node::str("RX2 downlink"));
        n.put("index", Node::null());
        n.put("rx2_dr", Node::num(r.rx2Dr));
        return n;
    }
    const struct {
        double f0, step;
        int count, first, per;
        const char* kind;
    } grids[] = {{r.f0, 0.2e6, 64, 0, 8, "uplink 125 kHz"}, {r.up500, 1.6e6, 8, 64, 1, "uplink 500 kHz"}, {923.3e6, 0.6e6, 8, 0, 0, "downlink 500 kHz"}};
    for (const auto& g : grids) {
        const double i = std::floor((f - g.f0) / g.step + 0.5);
        if (r.f0 <= 0 || i < 0 || i >= g.count || !near(g.f0 + i * g.step)) continue;
        n.put("kind", Node::str(g.kind));
        n.put("index", Node::num(g.first + static_cast<int>(i)));
        if (g.per) n.put("sub_band", Node::num(static_cast<int>(i) / g.per + 1));
        return n;
    }
    return Node::null();
}

// The plan that suits the frame best; dr: its data rate, or -1.
static std::optional<Node> planOf(double f, int sf, int bw, int& dr) {
    std::optional<Node> best;
    int top = -1;
    for (const Region& r : regions()) {
        if (f < r.lo || f > r.hi) continue;
        Node ch = channelOf(r, f);
        const int d = dataRate(r, sf, bw), score = (ch.kind == 'o') * 2 + (d >= 0);
        if (score <= top) continue;
        top = score;
        dr = d;
        best = Node::object();
        best->put("plan", Node::str(r.id));
        best->put("name", Node::str(r.name));
        best->put("channel", std::move(ch));
        best->put("data_rate", d >= 0 ? Node::num(d) : Node::null());
    }
    return best;
}

// ------------------------------------------------------------------ frames

static uint32_t le(const uint8_t* p, int n) {
    uint32_t v = 0;
    for (int i = n - 1; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}
static Bytes part(const Bytes& b, size_t from, size_t to) {
    to = std::min(to, b.size());
    return from < to ? Bytes(b.begin() + static_cast<std::ptrdiff_t>(from), b.begin() + static_cast<std::ptrdiff_t>(to)) : Bytes{};
}
static Node reversedHex(const uint8_t* p, size_t n) {
    Bytes b(p, p + n);
    std::reverse(b.begin(), b.end());
    return Node::hex(b, true);
}
static std::string hex32(uint32_t v, int digits = 8) {
    char s[16];
    std::snprintf(s, sizeof s, "%0*X", digits, v);
    return s;
}

static Node addressInfo(uint32_t d) {
    static const struct {
        uint32_t prefix;
        int width, nwk, addr;
    } types[] = {{0, 1, 6, 25}, {2, 2, 6, 24}, {6, 3, 9, 20}, {14, 4, 11, 17}, {30, 5, 12, 15}, {62, 6, 13, 13}, {126, 7, 15, 10}, {254, 8, 17, 7}};
    Node n = Node::object();
    n.put("devaddr", Node::str(hex32(d)));
    n.put("type", Node::null());
    for (uint32_t t = 0; t < 8; ++t) {
        const auto& a = types[t];
        if (d >> (32 - a.width) != a.prefix) continue;
        const uint32_t id = (d >> a.addr) & ((1u << a.nwk) - 1);
        std::string bits;
        for (int i = a.width - 1; i >= 0; --i) bits += static_cast<char>('0' + ((a.prefix >> i) & 1));
        n.put("type", Node::num(t));
        n.put("prefix", Node::str(bits));
        n.put("nwk_id", Node::num(id));
        n.put("nwk_addr", Node::num(d & ((1u << a.addr) - 1)));
        n.put("net_id", Node::str(hex32((t << 21) | id, 6)));
        break;
    }
    return n;
}

static const char* networkName(const std::string& netId) {
    static const std::map<std::string, const char*> names{
        {"000000", "Experimental / private"}, {"000001", "Experimental / private"}, {"000013", "The Things Network"}, {"000002", "Actility"},
        {"000003", "Proximus"}, {"000004", "Swisscom"}, {"000005", "Fastnet"}, {"000006", "Orange"}, {"00000A", "Helium (legacy)"}, {"C00053", "Helium"}};
    const auto it = names.find(netId);
    return it == names.end() ? nullptr : it->second;
}

struct MacCommand {
    const char *up, *down;
    int upLen, downLen;                             // -1: does not exist in that direction
};
static const MacCommand kMac[] = {
    {"ResetInd", "ResetConf", 1, 1}, {"LinkCheckReq", "LinkCheckAns", 0, 2}, {"LinkADRAns", "LinkADRReq", 1, 4},
    {"DutyCycleAns", "DutyCycleReq", 0, 1}, {"RXParamSetupAns", "RXParamSetupReq", 1, 4}, {"DevStatusAns", "DevStatusReq", 2, 0},
    {"NewChannelAns", "NewChannelReq", 1, 5}, {"RXTimingSetupAns", "RXTimingSetupReq", 0, 1}, {"TxParamSetupAns", "TxParamSetupReq", 0, 1},
    {"DlChannelAns", "DlChannelReq", 1, 4}, {"RekeyInd", "RekeyConf", 1, 1}, {"ADRParamSetupAns", "ADRParamSetupReq", 0, 1},
    {"DeviceTimeReq", "DeviceTimeAns", 0, 5}, {"-", "ForceRejoinReq", -1, 2}, {"RejoinParamSetupAns", "RejoinParamSetupReq", 1, 1},
    {"PingSlotInfoReq", "-", 1, -1}, {"PingSlotChannelAns", "PingSlotChannelReq", 1, 4}, {"-", "BeaconTimingAns", -1, 3},
    {"BeaconFreqAns", "BeaconFreqReq", 1, 3}};

static Node macFields(int cid, bool up, const uint8_t* d) {
    Node f = Node::object();
    const auto num = [&f](const char* k, uint32_t v) { f.put(k, Node::num(v)); };
    const auto yes = [&f](const char* k, int v) { f.put(k, Node::boolean(v != 0)); };
    if (cid == 0x02 && !up) {
        num("margin_db", d[0]), num("gateway_count", d[1]);
    } else if (cid == 0x03 && !up) {
        num("data_rate", d[0] >> 4), num("tx_power", d[0] & 15);
        std::string mask;
        for (int i = 15; i >= 0; --i) mask += static_cast<char>('0' + ((le(d + 1, 2) >> i) & 1));
        f.put("ch_mask", Node::str(mask));
        Node r = Node::object();
        r.put("ch_mask_cntl", Node::num((d[3] >> 4) & 7));
        r.put("nb_trans", Node::num(d[3] & 15));
        f.put("redundancy", r);
    } else if (cid == 0x03) {
        yes("power_ack", d[0] & 4), yes("data_rate_ack", d[0] & 2), yes("channel_mask_ack", d[0] & 1);
    } else if (cid == 0x04 && !up) {
        num("max_duty_cycle", d[0] & 15);
        f.put("duty_cycle", Node::str("1/" + std::to_string(1 << (d[0] & 15))));
    } else if (cid == 0x05 && !up) {
        num("rx1_dr_offset", (d[0] >> 4) & 7), num("rx2_data_rate", d[0] & 15), num("rx2_freq_hz", le(d + 1, 3) * 100);
    } else if (cid == 0x05) {
        yes("rx1_dr_offset_ack", d[0] & 4), yes("rx2_dr_ack", d[0] & 2), yes("channel_ack", d[0] & 1);
    } else if (cid == 0x06 && up) {
        num("battery", d[0]);
        f.put("battery_text", Node::str(d[0] == 0 ? "external power" : d[0] == 255 ? "unknown" : std::to_string(d[0]) + "/254"));
        f.put("snr_db", Node::num((d[1] & 0x3F) - (d[1] & 0x20 ? 64 : 0)));
    } else if (cid == 0x07 && !up) {
        num("ch_index", d[0]), num("freq_hz", le(d + 1, 3) * 100), num("min_dr", d[4] & 15), num("max_dr", d[4] >> 4);
    } else if ((cid == 0x07 || cid == 0x0A) && up) {
        yes("data_rate_range_ok", d[0] & 2), yes("channel_freq_ok", d[0] & 1);
    } else if (cid == 0x08 && !up) {
        num("rx1_delay_s", d[0] & 15 ? d[0] & 15 : 1);
    } else if (cid == 0x09 && !up) {
        yes("downlink_dwell", d[0] & 0x20), yes("uplink_dwell", d[0] & 0x10), num("max_eirp_idx", d[0] & 15);
    } else if (cid == 0x0A) {
        num("ch_index", d[0]), num("freq_hz", le(d + 1, 3) * 100);
    } else if (cid == 0x0D && !up) {
        num("gps_epoch_s", le(d, 4)), num("fraction_ms", d[4] * 1000 / 256);
    } else if (cid == 0x01 || cid == 0x0B) {
        num("minor_version", d[0] & 15);
    } else if (cid == 0x0C && !up) {
        num("limit_exp", d[0] >> 4), num("delay_exp", d[0] & 15);
    } else if (cid == 0x11 && !up) {
        num("freq_hz", le(d, 3) * 100), num("dr_range", d[3]);
    } else if (cid == 0x12 && !up) {
        num("delay", le(d, 2)), num("channel", d[2]);
    } else if (cid == 0x13 && !up) {
        num("freq_hz", le(d, 3) * 100);
    }
    return f;
}

static Node macCommands(const Bytes& b, bool up) {
    Node out = Node::list();
    for (size_t i = 0; i < b.size();) {
        const int cid = b[i];
        Node& c = out.push(Node::object());
        c.put("cid", Node::num(cid));
        const MacCommand* m = cid >= 1 && cid <= 0x13 ? &kMac[cid - 1] : nullptr;
        const int len = !m ? -1 : up ? m->upLen : m->downLen;
        if (len < 0) {
            const std::string name = m ? std::string(up ? m->up : m->down) + " (not valid " + (up ? "up" : "down") + "link)" : cid >= 0x80 ? "Proprietary/unknown" : "RFU";
            c.put("name", Node::str(name));
            c.put("raw", Node::hex(part(b, i + 1, b.size())));
            c.put("unknown", Node::boolean(true));
            break;
        }
        const Bytes d = part(b, i + 1, i + 1 + static_cast<size_t>(len));
        c.put("name", Node::str(up ? m->up : m->down));
        c.put("raw", Node::hex(d));
        c.put("direction", Node::str(up ? "up" : "down"));
        if (static_cast<int>(d.size()) < len) {
            c.put("truncated", Node::boolean(true));
            break;
        }
        c.put("fields", macFields(cid, up, d.data()));
        i += 1 + d.size();
    }
    return out;
}

// ------------------------------------------------------------------ keys

static Block block(uint8_t first, const uint8_t (&mid)[4], bool up, uint32_t addr, uint32_t fcnt, uint8_t last) {
    Block b{};
    b[0] = first;
    std::copy(mid, mid + 4, b.begin() + 1);
    b[5] = up ? 0 : 1;
    for (int i = 0; i < 4; ++i) b[6 + i] = static_cast<uint8_t>(addr >> (8 * i)), b[10 + i] = static_cast<uint8_t>(fcnt >> (8 * i));
    b[15] = last;
    return b;
}

static Bytes mic(const Bytes& key, const Block* b0, const Bytes& phy) {
    Bytes msg;
    if (b0) msg.assign(b0->begin(), b0->end());
    msg.insert(msg.end(), phy.begin(), phy.end() - 4);
    const Block m = aesCmac(key, msg);
    return Bytes(m.begin(), m.begin() + 4);
}

static Bytes mic10(const Bytes& key, const Bytes& phy, uint32_t addr, uint32_t fcnt, bool up) {
    const Block b = block(0x49, {0, 0, 0, 0}, up, addr, fcnt, static_cast<uint8_t>(phy.size() - 4));
    return mic(key, &b, phy);
}

static Bytes mic11(const Session& s, const Bytes& phy, uint32_t addr, uint32_t fcnt, bool up, int dr) {
    const auto len = static_cast<uint8_t>(phy.size() - 4);
    const Block b1 = block(0x49, {0, 0, static_cast<uint8_t>(up ? dr : 0), 0}, up, addr, fcnt, len);
    Bytes m = mic(s.sNwkSInt, &b1, phy);
    if (up) {
        const Bytes f = mic10(s.fNwkSInt, phy, addr, fcnt, true);
        m[2] = f[0];
        m[3] = f[1];
    }
    return m;
}

static Bytes crypt(const Bytes& key, const Bytes& data, uint32_t addr, uint32_t fcnt, bool up) {
    const Aes aes(key);
    Bytes out(data);
    Block ks{};
    for (size_t i = 0; i < out.size(); ++i) {
        if (i % 16 == 0) ks = aes.encrypt(block(1, {0, 0, 0, 0}, up, addr, fcnt, static_cast<uint8_t>(i / 16 + 1)));
        out[i] ^= ks[i % 16];
    }
    return out;
}

bool LoraWan::setKeys(const std::string& lines) {
    std::map<uint32_t, Session> sessions;
    std::vector<std::pair<std::string, Bytes>> keys;
    std::istringstream in(lines);
    for (std::string line; std::getline(in, line);) {
        line = line.substr(0, line.find('#'));
        for (char& c : line)
            if (c == ',' || c == ';' || c == '\r') c = ' ';
        std::istringstream words(line);
        std::vector<std::string> w;
        for (std::string s; words >> s;) w.push_back(s);
        if (w.empty()) continue;
        const std::optional<Bytes> first = fromHex(w[0]);
        if (!first) return false;
        if (first->size() == 16) {
            std::string label;
            for (size_t i = 1; i < w.size(); ++i) label += (i > 1 ? " " : "") + w[i];
            if (std::none_of(keys.begin(), keys.end(), [&](const auto& k) { return k.second == *first; })) keys.emplace_back(label, *first);
            continue;
        }
        if (first->size() != 4 || w.size() < 2 || w.size() > 6) return false;
        Session s;
        Bytes* const to[] = {&s.nwk, &s.app, &s.fNwkSInt, &s.sNwkSInt, &s.nwkSEnc};
        for (size_t i = 1; i < w.size(); ++i) {
            if (w[i] == "-") continue;
            const std::optional<Bytes> k = fromHex(w[i]);
            if (!k || k->size() != 16) return false;
            *to[i - 1] = *k;
        }
        const Bytes& a = *first;
        sessions[static_cast<uint32_t>(a[0]) << 24 | static_cast<uint32_t>(a[1]) << 16 | static_cast<uint32_t>(a[2]) << 8 | a[3]] = s;
    }
    sessions_ = std::move(sessions);
    appKeys_ = std::move(keys);
    joinKey_.clear();
    last_.clear();
    return true;
}

// ------------------------------------------------------------------ frame counters

std::vector<uint32_t> LoraWan::candidates(uint32_t addr, bool up, uint32_t fcnt16) const {
    const auto it = last_.find({addr, up});
    if (it == last_.end()) return {fcnt16};
    std::vector<uint32_t> c{(it->second & ~0xFFFFu) | fcnt16};
    if (c[0] < it->second) c.push_back(c[0] + 0x10000);                 // it went round
    if (std::find(c.begin(), c.end(), fcnt16) == c.end()) c.push_back(fcnt16);      // the device started again
    return c;
}

Node LoraWan::count(uint32_t addr, bool up, uint32_t fcnt) {
    const auto it = last_.find({addr, up});
    const bool known = it != last_.end();
    const uint32_t last = known ? it->second : 0;
    Node n = Node::object();
    n.put("fcnt32", Node::num(fcnt));
    n.put("previous", known ? Node::num(last) : Node::null());
    n.put("duplicate", Node::boolean(known && fcnt == last));
    n.put("gap", Node::num(known && fcnt > last ? fcnt - last - 1 : 0));
    n.put("reset", Node::boolean(known && fcnt < last));
    n.put("rollover", Node::boolean(known && fcnt > last && fcnt >> 16 > last >> 16));
    if (!known && last_.size() >= 4096) last_.erase(last_.begin());
    last_[{addr, up}] = fcnt;
    return n;
}

// ------------------------------------------------------------------ parser

std::optional<Node> LoraWan::parse(const Bytes& p, double freqHz, int sf, int bw) {
    static const char* const types[] = {"JoinRequest", "JoinAccept", "UnconfirmedDataUp", "UnconfirmedDataDown",
                                        "ConfirmedDataUp", "ConfirmedDataDown", "RejoinRequest", "Proprietary"};
    if (p.size() < 5 || p[0] & 0x1F) return {};
    const int type = p[0] >> 5;
    const size_t n = p.size();
    if ((type == 0 && n != 23) || (type == 1 && n != 17 && n != 33) || type == 6) return {};
    if (type >= 2 && type <= 5 && (n < 12 || 8u + (p[5] & 15) > n - 4)) return {};
    Node f = Node::object();
    f.put("mtype", Node::str(types[type]));
    f.put("mtype_id", Node::num(type));
    f.put("len", Node::num(n));
    f.put("uplink", Node::boolean(type % 2 == 0));
    f.put("mic_status", Node::str("unknown"));
    if (type == 7) {
        f.put("payload_hex", Node::hex(part(p, 1, n)));
    } else if (type < 2) {
        join(f, p);
    } else {
        data(f, p, freqHz, sf, bw);
        return f;
    }
    int dr = -1;
    if (auto plan = planOf(freqHz, sf, bw, dr)) f.put("plan", std::move(*plan));
    return f;
}

void LoraWan::join(Node& f, const Bytes& p) {
    const size_t n = p.size();
    const Bytes tail = part(p, n - 4, n);
    if (p[0] == 0) {
        f.put("join_eui", reversedHex(&p[1], 8));
        f.put("dev_eui", reversedHex(&p[9], 8));
        f.put("dev_nonce", Node::num(le(&p[17], 2)));
        f.put("mic", Node::hex(tail));
    } else {
        f.put("encrypted_hex", Node::hex(part(p, 1, n - 4)));
        f.put("mic_enc", Node::hex(tail));
        f.put("cflist_present", Node::boolean(n == 33));
    }
    for (const auto& [label, key] : appKeys_) {
        if (p[0] == 0) {
            if (mic(key, nullptr, p) != tail) continue;
            joinKey_ = key;
            joinNonce_ = part(p, 17, 19);
        } else {
            Bytes plain = aesEcb(key, part(p, 1, n));                   // the network decrypts, so the device encrypts
            plain.insert(plain.begin(), p[0]);
            // the MIC of 1.1 (OptNeg) needs the join request: not verified
            if (plain[11] & 0x80 || mic(key, nullptr, plain) != part(plain, n - 4, n)) continue;
            const uint32_t addr = le(&plain[7], 4);
            Node j = Node::object();
            j.put("net_id", reversedHex(&plain[4], 3));
            j.put("devaddr", Node::str(hex32(addr)));
            j.put("dl_settings", Node::num(plain[11]));
            j.put("rx1_dr_offset", Node::num((plain[11] >> 4) & 7));
            j.put("rx2_dr", Node::num(plain[11] & 15));
            j.put("rx_delay_s", Node::num(plain[12] & 15 ? plain[12] & 15 : 1));
            j.put("cflist", Node::hex(part(plain, 13, n - 4)));
            j.put("app_nonce", Node::num(le(&plain[1], 3)));
            f.put("join_accept", std::move(j));
            f.put("devaddr", Node::str(hex32(addr)));
            f.put("devaddr_info", addressInfo(addr));
            const bool derived = joinKey_ == key;
            if (derived) {
                Block b{};
                std::copy_n(plain.begin() + 1, 6, b.begin() + 1);       // AppNonce, NetID
                std::copy_n(joinNonce_.begin(), 2, b.begin() + 7);
                const Aes aes(key);
                Session s;
                b[0] = 1;
                const Block nwk = aes.encrypt(b);
                b[0] = 2;
                const Block app = aes.encrypt(b);
                s.nwk.assign(nwk.begin(), nwk.end());
                s.app.assign(app.begin(), app.end());
                if (sessions_.size() < 4096) sessions_[addr] = s;
            } else {
                f.put("note", Node::str("No matching join request seen: DevNonce unknown, session keys not derived."));
            }
            f.put("session_keys_derived", Node::boolean(derived));
        }
        f.put("mic_status", Node::str("ok"));
        f.put("mic_key_label", Node::str(label));
        return;
    }
    if (!appKeys_.empty()) f.put("mic_status", Node::str("bad"));
}

void LoraWan::data(Node& f, const Bytes& p, double freqHz, int sf, int bw) {
    const size_t n = p.size(), opts = p[5] & 15;
    const int type = p[0] >> 5, fc = p[5];
    const bool up = type % 2 == 0;
    const uint32_t addr = le(&p[1], 4), fcnt16 = le(&p[6], 2);
    const Bytes tail = part(p, n - 4, n), rest = part(p, 8 + opts, n - 4), body = part(rest, 1, rest.size());
    f.put("devaddr", Node::str(hex32(addr)));
    const Node& info = f.put("devaddr_info", addressInfo(addr));
    const char* name = networkName(info.text("net_id"));
    f.put("net_name", name ? Node::str(name) : Node::null());
    f.put("confirmed", Node::boolean(type >= 4));
    Node ctrl = Node::object();
    ctrl.put("adr", Node::boolean(fc & 0x80));
    ctrl.put("ack", Node::boolean(fc & 0x20));
    ctrl.put("fopts_len", Node::num(opts));
    if (up) {
        ctrl.put("adr_ack_req", Node::boolean(fc & 0x40));
        ctrl.put("class_b", Node::boolean(fc & 0x10));
    } else {
        ctrl.put("fpending", Node::boolean(fc & 0x10));
    }
    f.put("fctrl", std::move(ctrl));
    f.put("fcnt16", Node::num(fcnt16));
    f.put("fopts_hex", Node::hex(part(p, 8, 8 + opts)));
    f.put("fport", rest.empty() ? Node::null() : Node::num(rest[0]));
    f.put("frm_payload_hex", Node::hex(body));
    f.put("mic", Node::hex(tail));
    int dr = -1;
    if (auto plan = planOf(freqHz, sf, bw, dr)) f.put("plan", std::move(*plan));

    const auto it = sessions_.find(addr);
    const Session* s = it == sessions_.end() ? nullptr : &it->second;
    const std::vector<uint32_t> cands = candidates(addr, up, fcnt16);
    uint32_t fcnt = cands.back();
    bool verified = false;
    if (s && !s->nwk.empty())
        for (size_t i = 0; i < cands.size() && !verified; ++i)
            if (mic10(s->nwk, p, addr, cands[i], up) == tail) fcnt = cands[i], verified = true;
    if (!verified) {                                // the nearest one forward, or else a restart
        const auto last = last_.find({addr, up});
        std::optional<uint32_t> fwd;
        for (uint32_t c : cands)
            if (last != last_.end() && c >= last->second && (!fwd || c < *fwd)) fwd = c;
        if (fwd) fcnt = *fwd;
    }
    f.put("fcnt32", Node::num(fcnt));
    f.put("fcnt_source", Node::str(verified ? "mic" : "inferred"));
    std::string status = "unknown";
    const bool keys11 = s && !s->fNwkSInt.empty() && !s->sNwkSInt.empty();
    if (s && !s->nwk.empty()) {
        status = verified ? "ok" : "bad";
        f.put("mic_expected", Node::hex(mic10(s->nwk, p, addr, fcnt, up)));
        if (!verified && keys11 && mic11(*s, p, addr, fcnt, up, std::max(dr, 0)) == tail) {
            status = "ok";
            f.put("lorawan_version", Node::str("1.1"));
        }
    } else if (keys11) {
        status = mic11(*s, p, addr, fcnt, up, 0) == tail ? "ok" : "bad";
        f.put("lorawan_version", Node::str("1.1"));
    }
    f.put("mic_status", Node::str(status));
    f.put("fcnt_track", count(addr, up, fcnt));
    if (opts) f.put("fopts_commands", macCommands(part(p, 8, 8 + opts), up));
    if (body.empty() || !s || status == "bad") return;
    const Bytes& key = rest[0] ? s->app : s->nwkSEnc.empty() ? s->nwk : s->nwkSEnc;
    if (key.empty()) return;
    const Bytes plain = crypt(key, body, addr, fcnt, up);
    f.put("frm_payload_plain_hex", Node::hex(plain));
    std::string ascii;
    for (uint8_t c : plain) ascii += c >= 32 && c < 127 ? static_cast<char>(c) : '.';
    f.put("frm_payload_ascii", Node::str(ascii));
    if (!rest[0]) f.put("mac_commands", macCommands(plain, up));
}

}  // namespace sdr::lora
