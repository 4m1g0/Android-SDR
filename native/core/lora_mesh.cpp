// Meshtastic frames: header, AES-CTR with the keys of the channels, protobuf (port of websdr/apps/lora/meshtastic.py).
#include <algorithm>
#include <cstring>
#include <sstream>

#include "json.h"
#include "lora.h"

namespace sdr::lora {

static const Bytes kDefaultKey{0xD4, 0xF1, 0xBB, 0x3A, 0x20, 0x29, 0x07, 0x59, 0xF0, 0xBC, 0xFF, 0xAB, 0xCF, 0x4E, 0x69, 0x01};     // public
static const struct {
    const char* name;
    int sf, bw, cr;
} kPresets[] = {{"ShortTurbo", 7, 500000, 1}, {"ShortFast", 7, 250000, 1}, {"ShortSlow", 8, 250000, 1}, {"MediumFast", 9, 250000, 1},
                {"MediumSlow", 10, 250000, 1}, {"LongFast", 11, 250000, 1}, {"LongModerate", 11, 125000, 4}, {"LongSlow", 12, 125000, 4},
                {"LongTurbo", 11, 500000, 4}, {"VeryLongSlow", 12, 62500, 4}};                  // the last one is not received: too narrow
static const struct {
    const char* id;
    double lo, hi;                                  // MHz
} kRegions[] = {{"EU_868", 869.4, 869.65}, {"EU_433", 433.0, 434.0}, {"US", 902.0, 928.0}, {"JP", 920.5, 923.5}, {"ANZ", 915.0, 928.0}, {"CN", 470.0, 510.0},
                {"KR", 920.0, 923.0}, {"TW", 920.0, 925.0}, {"IN", 865.0, 867.0}, {"TH", 920.0, 925.0}, {"RU", 868.7, 869.2}, {"UA_433", 433.0, 434.7},
                {"UA_868", 868.0, 868.6}, {"NZ_865", 864.0, 868.0}, {"MY_433", 433.0, 435.0}, {"MY_919", 919.0, 924.0}, {"SG_923", 917.0, 925.0},
                {"LORA_24", 2400.0, 2483.5}};

std::optional<Slot> meshSlot(const std::string& region, const std::string& preset, const std::string& name, int slot) {
    const auto p = std::find_if(std::begin(kPresets), std::end(kPresets), [&](const auto& x) { return preset == x.name; });
    const auto r = std::find_if(std::begin(kRegions), std::end(kRegions), [&](const auto& x) { return region == x.id; });
    if (p == std::end(kPresets) || r == std::end(kRegions) || slot < 0) return {};
    const double bw = p->bw / 1e6;
    const int n = std::max(static_cast<int>((r->hi - r->lo) / bw + 1e-9), 1);
    uint32_t h = 5381;
    for (unsigned char c : name.empty() ? preset : name) h = h * 33 + c;
    const int i = slot ? (slot - 1) % n : static_cast<int>(h % static_cast<uint32_t>(n));
    return Slot{std::round((r->lo + bw / 2 + i * bw) * 1e6), i + 1, n, p->sf, p->bw, p->cr};
}

std::string meshPresetsJson() {
    std::string s;
    for (const auto& p : kPresets) s += (s.empty() ? "" : ",") + Json().add("name", p.name).add("sf", p.sf).add("bw", p.bw).add("cr", p.cr).str();
    return "[" + s + "]";
}

std::string meshRegionsJson() {
    std::string s;
    for (const auto& r : kRegions) s += (s.empty() ? "" : ",") + Json().add("id", r.id).add("lo", r.lo * 1e6, 0).add("hi", r.hi * 1e6, 0).str();
    return "[" + s + "]";
}

// ------------------------------------------------------------------ keys

static std::optional<Bytes> base64(const std::string& s) {
    if (s.empty() || s.size() % 4) return {};
    Bytes out;
    uint32_t v = 0;
    size_t pad = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        const int d = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
        if (c == '=' && i + 2 >= s.size()) ++pad;
        else if (d < 0 || pad) return {};
        v = v << 6 | static_cast<uint32_t>(std::max(d, 0));
        if (i % 4 == 3) {
            for (size_t k = 0; k < 3 - pad; ++k) out.push_back(static_cast<uint8_t>(v >> (16 - 8 * k)));
            v = 0;
        }
    }
    return out;
}

// Key as it is configured -> AES key of 16 or 32 bytes, or empty: not encrypted.
static std::optional<Bytes> expandKey(const std::string& s) {
    std::optional<Bytes> raw;
    if (s.size() == 32 || s.size() == 64 || s.compare(0, 2, "0x") == 0 || s.compare(0, 2, "0X") == 0) raw = fromHex(s);
    if (!raw) raw = base64(s);
    if (!raw) raw = fromHex(s);
    if (!raw || raw->size() > 32) return {};
    if (raw->empty() || (raw->size() == 1 && !raw->front())) return Bytes{};
    if (raw->size() == 1) {                         // N: the default key with its last byte increased by N - 1
        const uint8_t add = raw->front();
        raw = kDefaultKey;
        raw->back() = static_cast<uint8_t>(raw->back() + add - 1);
    }
    raw->resize(raw->size() <= 16 ? 16 : 32);
    return raw;
}

Meshtastic::Channel Meshtastic::make(const std::string& name, const Bytes& key) {
    Channel c{name, key, 0};
    for (char b : name) c.hash ^= static_cast<uint8_t>(b);
    for (uint8_t b : key) c.hash ^= b;
    return c;
}

bool Meshtastic::setKeys(const std::string& lines) {
    std::vector<Channel> own;
    std::istringstream in(lines);
    for (std::string line; std::getline(in, line);) {
        const char* const space = " \t\r";
        const size_t a = line.find_first_not_of(space);
        if (a == std::string::npos || line[a] == '#') continue;
        line = line.substr(a, line.find_last_not_of(space) - a + 1);
        const size_t cut = line.find_last_of(space);
        if (cut == std::string::npos) {
            own.push_back(make(line, kDefaultKey));
            continue;
        }
        const std::optional<Bytes> key = expandKey(line.substr(cut + 1));
        if (!key) return false;
        own.push_back(make(line.substr(0, line.find_last_not_of(space, cut) + 1), *key));
    }
    own_ = std::move(own);
    return true;
}

// ------------------------------------------------------------------ protobuf

struct Raw {
    uint64_t field = 0;
    int wire = 0;                                   // 0 varint, 1 64 bits, 2 bytes, 5 32 bits
    uint64_t v = 0;
    Bytes b;
};

static bool varint(const Bytes& b, size_t& i, uint64_t& v) {
    v = 0;
    for (int shift = 0; shift <= 63 && i < b.size(); shift += 7) {
        const uint8_t c = b[i++];
        v |= static_cast<uint64_t>(c & 0x7F) << shift;
        if (!(c & 0x80)) return true;
    }
    return false;
}

static bool readFields(const Bytes& b, std::vector<Raw>& out) {
    for (size_t i = 0; i < b.size();) {
        Raw f;
        uint64_t key = 0, len = 0;
        if (!varint(b, i, key) || !(key >> 3)) return false;
        f.field = key >> 3;
        f.wire = static_cast<int>(key & 7);
        if (f.wire == 0) {
            if (!varint(b, i, f.v)) return false;
        } else {
            if (f.wire == 1) len = 8;
            else if (f.wire == 5) len = 4;
            else if (f.wire != 2 || !varint(b, i, len)) return false;
            if (len > b.size() - i) return false;
            f.b.assign(b.begin() + static_cast<std::ptrdiff_t>(i), b.begin() + static_cast<std::ptrdiff_t>(i + len));
            i += len;
            for (size_t k = 0; f.wire != 2 && k < len; ++k) f.v |= static_cast<uint64_t>(f.b[k]) << (8 * k);
        }
        out.push_back(std::move(f));
    }
    return true;
}

// Field without a known meaning; bytes are tried as text and as a nested message.
static Node rawField(const Raw& f) {
    static const char* const wires[] = {"varint", "fixed64", "bytes", "", "", "fixed32"};
    Node n = Node::object();
    n.put("field", Node::num(f.field));
    n.put("wire", Node::str(wires[f.wire]));
    if (f.wire) n.put("hex", Node::hex(f.b));
    if (f.wire != 2) {
        n.put("value", Node::num(f.v));
        return n;
    }
    bool clean = false;
    const std::string s = utf8(f.b, &clean);
    if (clean && !s.empty()) {
        n.put("text", Node::str(s));
        return n;
    }
    std::vector<Raw> sub;
    if (f.b.size() > 1 && readFields(f.b, sub)) {
        Node& l = n.put("fields", Node::list());
        for (const Raw& r : sub) l.push(rawField(r));
    }
    return n;
}

static Node fieldTree(const Bytes& b) {
    Node l = Node::list();
    std::vector<Raw> fields;
    if (readFields(b, fields))
        for (const Raw& r : fields) l.push(rawField(r));
    return l;
}

enum class Type { U32, I32, S32, Bool, Str, Hex, F32, Fx32, SFx32, Msg };
struct Schema {
    int field;
    const char* name;
    Type type;
    bool repeated = false;
    const std::vector<Schema>* msg = nullptr;
};
using T = Type;

static Node number(uint64_t v, Type t) {
    if (t == T::I32 || t == T::SFx32) return Node::num(static_cast<int32_t>(static_cast<uint32_t>(v)));
    if (t == T::S32) return Node::num(static_cast<int64_t>(v >> 1) ^ -static_cast<int64_t>(v & 1));
    if (t == T::Bool) return Node::boolean(v != 0);
    if (t != T::F32) return Node::num(v);
    const auto bits = static_cast<uint32_t>(v);
    if ((bits & 0x7F800000) == 0x7F800000) return Node::null();         // NaN, infinity
    float f;
    std::memcpy(&f, &bits, 4);
    return Node::real(f);
}

static bool decode(const Bytes& b, const std::vector<Schema>& schema, Node& out) {
    std::vector<Raw> fields;
    if (!readFields(b, fields)) return false;
    Node unknown = Node::list();
    out = Node::object();
    for (const Raw& f : fields) {
        const auto s = std::find_if(schema.begin(), schema.end(), [&f](const Schema& x) { return static_cast<uint64_t>(x.field) == f.field; });
        if (s == schema.end()) {
            unknown.push(rawField(f));
            continue;
        }
        const Type t = s->type;
        const bool fixed = t == T::F32 || t == T::Fx32 || t == T::SFx32;
        Node v = Node::null();
        if (t == T::Msg && f.wire == 2) {
            if (!decode(f.b, *s->msg, v)) return false;
        } else if (t == T::Str && f.wire == 2) {
            v = Node::str(utf8(f.b));
        } else if (t == T::Hex && f.wire == 2) {
            v = Node::hex(f.b);
        } else if (t == T::Hex && f.wire == 0) {
            return false;
        } else if (t == T::Str || t == T::Hex || t == T::Msg || t == T::Bool) {
            v = t == T::Bool ? Node::boolean(f.wire ? !f.b.empty() : f.v != 0) : f.wire ? Node::hex(f.b) : Node::num(f.v);
        } else if (f.wire == 2) {                   // packed
            v = Node::list();
            if (t == T::S32 || t == T::SFx32 || (fixed && f.b.size() % 4)) return false;
            for (size_t i = 0; i < f.b.size();) {
                uint64_t x = 0;
                if (!fixed && !varint(f.b, i, x)) return false;
                for (int k = 0; fixed && k < 4; ++k) x |= static_cast<uint64_t>(f.b[i++]) << (8 * k);
                v.push(number(x, t));
            }
        } else {
            if (f.wire != (fixed ? 5 : 0)) return false;
            v = number(f.v, t);
        }
        if (!s->repeated) {
            out.put(s->name, std::move(v));
            continue;
        }
        const Node* have = out.find(s->name);
        Node list = have ? *have : Node::list();
        if (v.kind == 'l') for (Node& x : v.kids) list.push(std::move(x));
        else list.push(std::move(v));
        out.put(s->name, std::move(list));
    }
    if (!unknown.kids.empty()) out.put("_unknown", std::move(unknown));
    return true;
}

// ------------------------------------------------------------------ messages

static const std::vector<Schema> kData{{1, "portnum", T::U32}, {2, "payload", T::Hex}, {3, "want_response", T::Bool}, {4, "dest", T::Fx32},
    {5, "source", T::Fx32}, {6, "request_id", T::Fx32}, {7, "reply_id", T::Fx32}, {8, "emoji", T::Fx32}, {9, "bitfield", T::U32}};
static const std::vector<Schema> kPosition{{1, "latitude_i", T::SFx32}, {2, "longitude_i", T::SFx32}, {3, "altitude", T::I32}, {4, "time", T::Fx32},
    {5, "location_source", T::U32}, {6, "altitude_source", T::U32}, {7, "timestamp", T::Fx32}, {8, "timestamp_millis_adjust", T::I32},
    {9, "altitude_hae", T::S32}, {10, "altitude_geoidal_separation", T::S32}, {11, "PDOP", T::U32}, {12, "HDOP", T::U32}, {13, "VDOP", T::U32},
    {14, "gps_accuracy", T::U32}, {15, "ground_speed", T::U32}, {16, "ground_track", T::U32}, {17, "fix_quality", T::U32}, {18, "fix_type", T::U32},
    {19, "sats_in_view", T::U32}, {20, "sensor_id", T::U32}, {21, "next_update", T::U32}, {22, "seq_number", T::U32}, {23, "precision_bits", T::U32}};
static const std::vector<Schema> kUser{{1, "id", T::Str}, {2, "long_name", T::Str}, {3, "short_name", T::Str}, {4, "macaddr", T::Hex},
    {5, "hw_model", T::U32}, {6, "is_licensed", T::Bool}, {7, "role", T::U32}, {8, "public_key", T::Hex}, {9, "is_unmessagable", T::Bool}};
static const std::vector<Schema> kDevice{{1, "battery_level", T::U32}, {2, "voltage", T::F32}, {3, "channel_utilization", T::F32},
    {4, "air_util_tx", T::F32}, {5, "uptime_seconds", T::U32}};
static const std::vector<Schema> kEnvironment{{1, "temperature", T::F32}, {2, "relative_humidity", T::F32}, {3, "barometric_pressure", T::F32},
    {4, "gas_resistance", T::F32}, {5, "voltage", T::F32}, {6, "current", T::F32}, {7, "iaq", T::U32}, {8, "distance", T::F32}, {9, "lux", T::F32},
    {10, "white_lux", T::F32}, {11, "ir_lux", T::F32}, {12, "uv_lux", T::F32}, {13, "wind_direction", T::U32}, {14, "wind_speed", T::F32},
    {15, "weight", T::F32}, {16, "wind_gust", T::F32}, {17, "wind_lull", T::F32}};
static const std::vector<Schema> kTelemetry{{1, "time", T::Fx32}, {2, "device_metrics", T::Msg, false, &kDevice},
    {3, "environment_metrics", T::Msg, false, &kEnvironment}};
static const std::vector<Schema> kRoute{{1, "route", T::Fx32, true}, {2, "snr_towards", T::I32, true}, {3, "route_back", T::Fx32, true},
    {4, "snr_back", T::I32, true}};
static const std::vector<Schema> kRouting{{1, "route_request", T::Msg, false, &kRoute}, {2, "route_reply", T::Msg, false, &kRoute},
    {3, "error_reason", T::U32}, {4, "ack_proof", T::Hex}};
static const std::vector<Schema> kNeighbor{{1, "node_id", T::U32}, {2, "snr", T::F32}, {3, "last_rx_time", T::Fx32},
    {4, "node_broadcast_interval_secs", T::U32}};
static const std::vector<Schema> kNeighbors{{1, "node_id", T::U32}, {2, "last_sent_by_id", T::U32}, {3, "node_broadcast_interval_secs", T::U32},
    {4, "neighbors", T::Msg, true, &kNeighbor}};
static const std::vector<Schema> kMapReport{{1, "long_name", T::Str}, {2, "short_name", T::Str}, {3, "role", T::U32}, {4, "hw_model", T::U32},
    {5, "firmware_version", T::Str}, {6, "region", T::U32}, {7, "modem_preset", T::U32}, {8, "has_default_channel", T::Bool},
    {9, "latitude_i", T::SFx32}, {10, "longitude_i", T::SFx32}, {11, "altitude", T::I32}, {12, "position_precision", T::U32},
    {13, "num_online_local_nodes", T::U32}, {14, "has_opted_report_location", T::Bool}};

using Names = std::map<uint64_t, const char*>;
static const Names kPorts{{0, "UNKNOWN_APP"}, {1, "TEXT_MESSAGE_APP"}, {2, "REMOTE_HARDWARE_APP"}, {3, "POSITION_APP"}, {4, "NODEINFO_APP"},
    {5, "ROUTING_APP"}, {6, "ADMIN_APP"}, {7, "TEXT_MESSAGE_COMPRESSED_APP"}, {8, "WAYPOINT_APP"}, {9, "AUDIO_APP"}, {10, "DETECTION_SENSOR_APP"},
    {11, "ALERT_APP"}, {12, "KEY_VERIFICATION_APP"}, {13, "REMOTE_SHELL_APP"}, {32, "REPLY_APP"}, {33, "IP_TUNNEL_APP"}, {34, "PAXCOUNTER_APP"},
    {35, "STORE_FORWARD_PLUSPLUS_APP"}, {36, "NODE_STATUS_APP"}, {37, "MESH_BEACON_APP"}, {38, "PAGING_APP"}, {64, "SERIAL_APP"},
    {65, "STORE_FORWARD_APP"}, {66, "RANGE_TEST_APP"}, {67, "TELEMETRY_APP"}, {68, "ZPS_APP"}, {69, "SIMULATOR_APP"}, {70, "TRACEROUTE_APP"},
    {71, "NEIGHBORINFO_APP"}, {72, "ATAK_PLUGIN"}, {73, "MAP_REPORT_APP"}, {74, "POWERSTRESS_APP"}, {75, "LORAWAN_BRIDGE"},
    {76, "RETICULUM_TUNNEL_APP"}, {77, "CAYENNE_APP"}, {78, "ATAK_PLUGIN_V2"}, {79, "LORA_OTA_APP"}, {112, "GROUPALARM_APP"}, {256, "PRIVATE_APP"},
    {257, "ATAK_FORWARDER"}};
static const Names kHardware{{0, "UNSET"}, {1, "TLORA_V2"}, {2, "TLORA_V1"}, {3, "TLORA_V2_1_1P6"}, {4, "TBEAM"}, {5, "HELTEC_V2_0"}, {6, "TBEAM_V0P7"},
    {7, "T_ECHO"}, {8, "TLORA_V1_1P3"}, {9, "RAK4631"}, {10, "HELTEC_V2_1"}, {11, "HELTEC_V1"}, {12, "LILYGO_TBEAM_S3_CORE"}, {13, "RAK11200"},
    {14, "NANO_G1"}, {15, "TLORA_V2_1_1P8"}, {16, "TLORA_T3_S3"}, {17, "NANO_G1_EXPLORER"}, {18, "NANO_G2_ULTRA"}, {25, "STATION_G1"},
    {26, "RAK11310"}, {31, "STATION_G2"}, {33, "T_ECHO_PLUS"}, {37, "PORTDUINO"}, {39, "DIY_V1"}, {41, "DR_DEV"}, {42, "M5STACK"}, {43, "HELTEC_V3"},
    {44, "HELTEC_WSL_V3"}, {47, "RPI_PICO"}, {48, "HELTEC_WIRELESS_TRACKER"}, {49, "HELTEC_WIRELESS_PAPER"}, {50, "T_DECK"}, {51, "T_WATCH_S3"},
    {52, "PICOMPUTER_S3"}, {53, "HELTEC_HT62"}, {54, "EBYTE_ESP32_S3"}, {55, "ESP32_S3_PICO"}, {69, "HELTEC_MESH_NODE_T114"},
    {70, "SENSECAP_INDICATOR"}, {71, "TRACKER_T1000_E"}, {72, "RAK3172"}, {73, "WIO_E5"}, {80, "M5STACK_CORES3"}, {81, "SEEED_XIAO_S3"},
    {89, "THINKNODE_M1"}, {90, "THINKNODE_M2"}, {110, "HELTEC_V4"}, {255, "PRIVATE_HW"}};
static const Names kRoles{{0, "CLIENT"}, {1, "CLIENT_MUTE"}, {2, "ROUTER"}, {3, "ROUTER_CLIENT"}, {4, "REPEATER"}, {5, "TRACKER"}, {6, "SENSOR"}, {7, "TAK"},
    {8, "CLIENT_HIDDEN"}, {9, "LOST_AND_FOUND"}, {10, "TAK_TRACKER"}, {11, "ROUTER_LATE"}, {12, "CLIENT_BASE"}};
static const Names kErrors{{0, "NONE"}, {1, "NO_ROUTE"}, {2, "GOT_NAK"}, {3, "TIMEOUT"}, {4, "NO_INTERFACE"}, {5, "MAX_RETRANSMIT"}, {6, "NO_CHANNEL"},
    {7, "TOO_LARGE"}, {8, "NO_RESPONSE"}, {9, "DUTY_CYCLE_LIMIT"}, {32, "BAD_REQUEST"}, {33, "NOT_AUTHORIZED"}, {34, "PKI_FAILED"},
    {35, "PKI_UNKNOWN_PUBKEY"}, {36, "ADMIN_BAD_SESSION_KEY"}, {37, "ADMIN_PUBLIC_KEY_UNAUTHORIZED"}, {38, "RATE_LIMIT_EXCEEDED"},
    {39, "PKI_SEND_FAIL_PUBLIC_KEY"}};

static void named(Node& n, const char* key, const char* to, const Names& names, const char* prefix) {
    const Node* v = n.find(key);
    if (!v || v->kind != 'v') return;
    const auto it = names.find(std::strtoull(v->plain.c_str(), nullptr, 10));
    n.put(to, Node::str(it != names.end() ? it->second : prefix + v->plain));
}

static std::string nodeId(uint32_t id) {
    char s[16];
    std::snprintf(s, sizeof s, "!%08x", id);
    return s;
}

static void nodeIds(Node& n, const char* key, bool always) {
    const Node* v = n.find(key);
    if (!v && !always) return;
    Node l = Node::list();
    for (size_t i = 0; v && i < v->kids.size(); ++i) l.push(Node::str(nodeId(static_cast<uint32_t>(std::strtoull(v->kids[i].plain.c_str(), nullptr, 10)))));
    n.put(key, std::move(l));
}

static void degrees(Node& n, const char* key, const char* to) {
    if (const Node* v = n.find(key)) n.put(to, Node::real(std::strtol(v->plain.c_str(), nullptr, 10) * 1e-7, 7));
}

static bool decodePort(uint64_t port, const Bytes& p, Node& d) {
    switch (port) {
        case 1:
            d.put("text", Node::str(utf8(p)));
            return true;
        case 3:
        case 73:
            if (!decode(p, port == 3 ? kPosition : kMapReport, d)) return false;
            degrees(d, "latitude_i", "latitude");
            degrees(d, "longitude_i", "longitude");
            return true;
        case 4: {
            if (!decode(p, kUser, d)) return false;
            const std::string mac = d.text("macaddr");
            std::string dotted;
            for (size_t i = 0; i + 1 < mac.size(); i += 2) dotted += (i ? ":" : "") + mac.substr(i, 2);
            if (d.find("macaddr")) d.put("macaddr", Node::str(dotted));
            named(d, "hw_model", "hw_model_name", kHardware, "HW_");
            named(d, "role", "role_name", kRoles, "ROLE_");
            return true;
        }
        case 5:
            if (!decode(p, kRouting, d)) return false;
            named(d, "error_reason", "error_name", kErrors, "ERR_");
            for (const char* k : {"route_request", "route_reply"})
                if (const Node* r = d.find(k)) {
                    if (r->kind != 'o') continue;
                    Node copy = *r;
                    nodeIds(copy, "route", true);
                    d.put(k, std::move(copy));
                }
            return true;
        case 70:
            if (!decode(p, kRoute, d)) return false;
            nodeIds(d, "route", false);
            nodeIds(d, "route_back", false);
            for (const auto& [from, to] : {std::pair{"snr_towards", "snr_towards_db"}, {"snr_back", "snr_back_db"}}) {
                Node l = Node::list();
                if (const Node* v = d.find(from))
                    for (const Node& x : v->kids) l.push(Node::real(static_cast<double>(std::strtol(x.plain.c_str(), nullptr, 10)) / 4));
                d.put(to, std::move(l));
            }
            return true;
        case 67: return decode(p, kTelemetry, d);
        case 71: return decode(p, kNeighbors, d);
        case 6: d.put("note", Node::str("AdminMessage (not decoded: configuration/command traffic)")); [[fallthrough]];
        default: d.put("fields", fieldTree(p)); return true;
    }
}

// Data message: nothing if it is not one with a known port and a payload, that is, the key was not the right one.
static std::optional<Node> parseData(const Bytes& b) {
    Node d = Node::object();
    if (!decode(b, kData, d) || d.find("_unknown")) return {};
    const Node *port = d.find("portnum"), *payload = d.find("payload");
    if (!port || !payload || port->kind != 'v') return {};
    const uint64_t n = std::strtoull(port->plain.c_str(), nullptr, 10);
    const auto name = kPorts.find(n);
    const std::optional<Bytes> p = fromHex(payload->plain);
    if (name == kPorts.end() || !p) return {};
    Node dec = Node::object();
    if (!decodePort(n, *p, dec)) {
        dec = Node::object();
        dec.put("error", Node::str(std::string("payload did not parse as ") + name->second));
        dec.put("fields", fieldTree(*p));
    }
    d.put("portnum_name", Node::str(name->second));
    d.put("decoded", std::move(dec));
    return d;
}

std::optional<Node> Meshtastic::parse(const Bytes& p) const {
    if (p.size() < 16) return {};
    const auto u32 = [&p](size_t i) { return p[i] | p[i + 1] << 8 | p[i + 2] << 16 | static_cast<uint32_t>(p[i + 3]) << 24; };
    const uint32_t dest = u32(0), sender = u32(4);
    const int limit = p[12] & 7, start = p[12] >> 5;
    Node h = Node::object();
    h.put("dest", Node::num(dest));
    h.put("dest_str", Node::str(dest == 0xFFFFFFFF ? "broadcast" : nodeId(dest)));
    h.put("sender", Node::num(sender));
    h.put("sender_str", Node::str(nodeId(sender)));
    h.put("packet_id", Node::num(u32(8)));
    h.put("flags", Node::num(static_cast<int>(p[12])));
    h.put("hop_limit", Node::num(limit));
    h.put("hop_start", Node::num(start));
    h.put("hops_away", start >= limit && start > 0 ? Node::num(start - limit) : Node::null());
    h.put("want_ack", Node::boolean(p[12] & 8));
    h.put("via_mqtt", Node::boolean(p[12] & 16));
    h.put("channel_hash", Node::num(static_cast<int>(p[13])));
    h.put("next_hop", Node::num(static_cast<int>(p[14])));
    h.put("relay_node", Node::num(static_cast<int>(p[15])));
    h.put("payload_len", Node::num(p.size() - 16));
    const Bytes body(p.begin() + 16, p.end());
    Node out = Node::object();
    out.put("header", std::move(h));
    out.put("encrypted_hex", Node::hex(body));
    out.put("decrypted", Node::boolean(false));
    out.put("status", Node::str("no matching channel (hash " + toHex(&p[13], 1, true) + ")"));
    if (body.empty()) return out;
    if (!p[13]) out.put("status", Node::str("channel hash 0: probably a PKI-encrypted direct message (not decryptable here)"));
    static const std::vector<Channel> defaults = [] {
        std::vector<Channel> v;
        for (const auto& p : kPresets) v.push_back(make(p.name, kDefaultKey));
        return v;
    }();
    Block nonce{};
    std::copy_n(p.begin() + 8, 4, nonce.begin());
    std::copy_n(p.begin() + 4, 4, nonce.begin() + 8);
    std::string tried;
    for (const auto* list : {&own_, &defaults})
        for (const Channel& c : *list) {
            if (c.hash != p[13]) continue;
            if (std::optional<Node> d = parseData(c.key.empty() ? body : aesCtr(c.key, nonce, body))) {
                out.put("decrypted", Node::boolean(true));
                out.put("channel", Node::str(c.name));
                out.put("status", Node::str("decrypted with channel '" + c.name + "'"));
                out.put("data", std::move(*d));
                return out;
            }
            tried += (tried.empty() ? "" : ", ") + c.name;
        }
    if (!tried.empty()) out.put("status", Node::str("hash matches channel(s) " + tried + " but the key did not decrypt to valid protobuf"));
    return out;
}

}  // namespace sdr::lora
