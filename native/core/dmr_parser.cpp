#include "dmr_parser.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>

#include "dmr_tables.h"

namespace sdr::dmr {

static std::string fmt(const char* f, ...) __attribute__((format(printf, 1, 2)));
static std::string fmt(const char* f, ...) {
    char b[320];
    va_list a;
    va_start(a, f);
    vsnprintf(b, sizeof b, f, a);
    va_end(a);
    return b;
}

static uint32_t u24(const uint8_t* p) { return static_cast<uint32_t>(p[0]) << 16 | static_cast<uint32_t>(p[1]) << 8 | p[2]; }

std::string fidName(int fid) {
    static const struct { int id; const char* name; } names[] = {
        {0x00, "ETSI"}, {0x04, "Flyde Micro"}, {0x05, "PROD-EL"}, {0x06, "Trident"}, {0x07, "Radiodata"}, {0x08, "Hytera"}, {0x09, "Aselsan"},
        {0x0A, "Kirisun"}, {0x0B, "DMR Association"}, {0x10, "Motorola"}, {0x13, "EMC"}, {0x1C, "EMC"}, {0x20, "JVC Kenwood"},
        {0x33, "Radio Activity"}, {0x3C, "Radio Activity"}, {0x58, "Tait"}, {0x68, "Hytera"}, {0x77, "Vertex Standard"}};
    for (const auto& n : names)
        if (n.id == fid) return n.name;
    return fmt("FID 0x%02X", static_cast<unsigned>(fid));
}

std::string dataTypeName(int dt) {
    static const char* const names[] = {"PI header", "voice LC header", "terminator with LC", "CSBK", "MBC header", "MBC continuation", "data header",
                                        "rate 1/2 data", "rate 3/4 data", "idle", "rate 1 data", "unified single block data"};
    return dt >= 0 && dt < 12 ? names[dt] : fmt("data type %d", dt);
}

// ------------------------------------------------------------------ text

static bool isText(char32_t c) {
    if (c >= 0x20 && c < 0x7F) return true;
    const auto* end = std::end(kNotText);
    const auto* r = std::upper_bound(std::begin(kNotText), end, c, [](char32_t v, const uint32_t (&x)[2]) { return v < x[0]; });
    return c < 0x110000 && (r == std::begin(kNotText) || c > r[-1][1]);
}

static bool isSpace(char32_t c) {
    return c == 0x20 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

// UTF-8 without control, format or private characters, nor spaces at the ends.
static std::string clean(std::u32string s) {
    for (char32_t& c : s)
        if (!isText(c)) c = ' ';
    size_t a = 0, e = s.size();
    while (a < e && isSpace(s[a])) ++a;
    while (e > a && isSpace(s[e - 1])) --e;
    std::string o;
    const auto put = [&o](uint32_t v) { o += static_cast<char>(v); };
    for (; a < e; ++a) {
        const uint32_t c = s[a];
        if (c < 0x80) put(c);
        else if (c < 0x800) put(0xC0 | c >> 6), put(0x80 | (c & 63));
        else if (c < 0x10000) put(0xE0 | c >> 12), put(0x80 | (c >> 6 & 63)), put(0x80 | (c & 63));
        else put(0xF0 | c >> 18), put(0x80 | (c >> 12 & 63)), put(0x80 | (c >> 6 & 63)), put(0x80 | (c & 63));
    }
    return o;
}

static bool printable(const std::u32string& s) {
    size_t n = s.size();
    while (n && !s[n - 1]) --n;
    return n && std::all_of(s.begin(), s.begin() + static_cast<std::ptrdiff_t>(n), [](char32_t c) { return c == '\r' || c == '\n' || c == '\t' || isText(c); });
}

// The decoders return false if something was wrong; the text then has U+FFFD in its place.
static bool utf8(const uint8_t* p, size_t n, std::u32string& s) {
    bool ok = true;
    for (size_t i = 0; i < n;) {
        const uint8_t b = p[i++];
        if (b < 0x80) {
            s += b;
            continue;
        }
        const int more = b >= 0xC2 && b < 0xE0 ? 1 : b >= 0xE0 && b < 0xF0 ? 2 : b >= 0xF0 && b < 0xF5 ? 3 : 0;
        char32_t c = b & (0x3F >> more);
        int k = 0;
        for (; k < more && i < n; ++k, ++i) {
            const int lo = k ? 0x80 : b == 0xE0 ? 0xA0 : b == 0xF0 ? 0x90 : 0x80, hi = k ? 0xBF : b == 0xED ? 0x9F : b == 0xF4 ? 0x8F : 0xBF;
            if (p[i] < lo || p[i] > hi) break;
            c = c << 6 | (p[i] & 63);
        }
        if (more && k == more) s += c;
        else s += 0xFFFD, ok = false;
    }
    return ok;
}

static bool utf16(const uint8_t* p, size_t n, bool big, std::u32string& s) {
    bool ok = true;
    size_t i = 0;
    const auto unit = [&](size_t j) { return static_cast<uint32_t>(big ? p[j] << 8 | p[j + 1] : p[j + 1] << 8 | p[j]); };
    for (; i + 1 < n; i += 2) {
        const uint32_t u = unit(i);
        if (u < 0xD800 || u > 0xDFFF) {
            s += u;
        } else if (u < 0xDC00 && i + 3 < n && unit(i + 2) >> 10 == 0x37) {
            s += 0x10000 + ((u & 0x3FF) << 10 | (unit(i + 2) & 0x3FF));
            i += 2;
        } else {
            s += 0xFFFD, ok = false;
        }
    }
    if (i < n) s += 0xFFFD, ok = false;
    return ok;
}

static bool utf32(const uint8_t* p, size_t n, bool big, std::u32string& s) {
    if (n % 4) return false;
    for (size_t i = 0; i < n; i += 4) {
        const uint32_t hi = static_cast<uint32_t>(p[i] << 8 | p[i + 1]), lo = static_cast<uint32_t>(p[i + 2] << 8 | p[i + 3]);
        const uint32_t c = big ? hi << 16 | lo : static_cast<uint32_t>(p[i + 3]) << 24 | u24(p + i) >> 16 | (u24(p + i) & 0xFF00) | (u24(p + i) & 0xFF) << 16;
        if (c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) return false;
        s += c;
    }
    return true;
}

static std::u32string ascii7(const uint8_t* p, size_t firstBit, size_t n) {
    std::u32string s;
    for (size_t i = 0; i < n; ++i) {
        uint32_t c = 0;
        for (size_t b = firstBit + 7 * i; b < firstBit + 7 * i + 7; ++b) c = c << 1 | (p[b / 8] >> (7 - b % 8) & 1);
        s += c;
    }
    return s;
}

// Text of a defined short data format (3 and up); false if it is not valid.
static bool shortText(int dd, const uint8_t* p, size_t n, std::u32string& s) {
    if (dd >= 3 && dd <= 17) {                              // ISO 8859: parts 1 to 11, 13 to 16
        const int part = dd <= 13 ? dd - 2 : dd - 1;
        for (size_t i = 0; i < n; ++i) {
            const uint32_t c = p[i] < 0xA0 ? p[i] : kIso8859[part - 1][p[i] - 0xA0];
            if (!c && p[i]) return false;
            s += c;
        }
        return true;
    }
    switch (dd) {
        case 18: return utf8(p, n, s);
        case 19:
            if (n >= 2 && p[0] == 0xFE && p[1] == 0xFF) return utf16(p + 2, n - 2, true, s);
            if (n >= 2 && p[0] == 0xFF && p[1] == 0xFE) return utf16(p + 2, n - 2, false, s);
            return utf16(p, n, false, s);
        case 20: return utf16(p, n, true, s);
        case 21: return utf16(p, n, false, s);
        case 22:
            if (n >= 4 && !p[0] && !p[1] && p[2] == 0xFE && p[3] == 0xFF) return utf32(p + 4, n - 4, true, s);
            if (n >= 4 && p[0] == 0xFF && p[1] == 0xFE && !p[2] && !p[3]) return utf32(p + 4, n - 4, false, s);
            return utf32(p, n, false, s);
        case 23: return utf32(p, n, true, s);
        case 24: return utf32(p, n, false, s);
        default: return false;
    }
}

static std::string ddName(int dd) {
    static const char* const other[] = {"utf-8", "utf-16", "utf-16-be", "utf-16-le", "utf-32", "utf-32-be", "utf-32-le"};
    if (dd == 0) return "binary";
    if (dd == 1) return "BCD";
    if (dd == 2) return "7-bit";
    if (dd <= 17) return fmt("iso8859-%d", dd <= 13 ? dd - 2 : dd - 1);
    return dd <= 24 ? other[dd - 18] : fmt("format 0x%02X", static_cast<unsigned>(dd));
}

// ------------------------------------------------------------------ link control

Lc parseLc(const uint8_t* p) {
    Lc d;
    d.flco = p[0] & 0x3F, d.fid = p[1], d.hex = toHex(p, 9);
    if (p[0] & 0x80) {
        d.type = Lc::kProtected;
    } else if ((d.flco == 0 || d.flco == 3) && (d.fid == 0 || d.fid == 0x10 || d.fid == 0x68)) {      // group / unit to unit voice channel user
        d.type = Lc::kVoice;
        d.group = d.flco == 0, d.dst = u24(p + 3), d.src = u24(p + 6);
        d.emergency = p[2] & 0x80, d.encrypted = p[2] & 0x40, d.broadcast = p[2] & 0x08;
    } else if (d.fid == 0 && d.flco >= 4 && d.flco <= 7) {
        d.type = Lc::kAlias;
        d.block = d.flco - 4;
        std::copy(p + 2, p + 9, d.data.begin());
    } else if (d.fid == 0 && d.flco == 8) {
        d.type = Lc::kGps;
        int32_t lon = static_cast<int32_t>((p[2] & 1u) << 24 | u24(p + 3)), lat = static_cast<int32_t>(u24(p + 6));
        if (lon >> 24) lon -= 1 << 25;
        if (lat >> 23) lat -= 1 << 24;
        d.lat = std::nearbyint(lat * 180.0 / (1 << 24) * 1e6) / 1e6;
        d.lon = std::nearbyint(lon * 360.0 / (1 << 25) * 1e6) / 1e6;
        const int err = p[2] >> 1 & 7;
        if (err < 6) {
            d.errorM = 2;
            for (int i = 0; i < err; ++i) d.errorM *= 10;
        }
    } else if (d.fid == 0 && d.flco == 0x30) {
        d.type = Lc::kDataTerminator;
    }
    return d;
}

std::string AliasAssembler::feed(int block, const std::array<uint8_t, 7>& data) {
    if (block < 0 || block > 3) return {};
    if (blocks_[block] && *blocks_[block] != data)          // another alias (a new talker)
        for (auto& b : blocks_) b.reset();
    blocks_[block] = data;
    if (!blocks_[0]) return {};
    const int format = (*blocks_[0])[0] >> 6, n = (*blocks_[0])[0] >> 1 & 31, nbits = n * (format == 0 ? 7 : format == 3 ? 16 : 8);
    const int need = 1 + (std::max(0, nbits - (format ? 48 : 49)) + 55) / 56;
    if (!n || need > 4) return {};
    uint8_t raw[28];
    for (int i = 0; i < need; ++i) {
        if (!blocks_[i]) return {};
        std::copy(blocks_[i]->begin(), blocks_[i]->end(), raw + 7 * i);
    }
    std::u32string s;
    const size_t bytes = static_cast<size_t>(nbits / 8);
    if (format == 0) s = ascii7(raw, 7, static_cast<size_t>(n));         // 7-bit characters start at the last bit of the first byte
    else if (format == 1) s.assign(raw + 1, raw + 1 + bytes);
    else if (format == 2) utf8(raw + 1, bytes, s);
    else utf16(raw + 1, bytes, true, s);
    return clean(s.substr(0, s.find(U'\0')));
}

Pi parsePi(const uint8_t* p) {
    Pi d;
    if (p[1] == 0x10) {                                     // the layout of the DMR Association radios
        d.alg = p[0] == 0x21 ? "RC4" : p[0] == 0x24 ? "AES-128" : p[0] == 0x25 ? "AES-256" : fmt("0x%02X", p[0]);
        d.keyId = p[2];
    } else {
        d.alg = fmt("0x%02X ", p[0]) + fidName(p[1]);
    }
    return d;
}

// ------------------------------------------------------------------ control signalling blocks

struct SystemCode {
    std::string code, model;
    int net, site;
};

static SystemCode systemCode(uint32_t v) {                  // 14-bit system identity code (network model, network, site)
    static const struct { const char* name; int site; } nets[] = {{"tiny", 3}, {"small", 5}, {"large", 8}, {"huge", 10}};
    const auto& n = nets[v >> 12 & 3];
    return {fmt("%04X", v), n.name, static_cast<int>((v & 0xFFF) >> n.site), static_cast<int>(v & ((1u << n.site) - 1))};
}

static const char* csbkName(int op) {
    switch (op) {
        case 0x04: return "UU_V_Req";
        case 0x05: return "UU_Ans_Rsp";
        case 0x07: return "CT_CSBK";
        case 0x19: return "C_ALOHA";
        case 0x1A: return "C_UDTHD";
        case 0x1B: return "C_UDTHU";
        case 0x1C: return "C_AHOY";
        case 0x1E: return "C_ACKVIT";
        case 0x1F: return "C_RAND";
        case 0x20: return "C_ACKD";
        case 0x21: return "C_ACKU";
        case 0x22: return "P_ACKD";
        case 0x23: return "P_ACKU";
        case 0x24: return "C_DGNAHD";
        case 0x25: return "C_DGNAHU";
        case 0x26: return "NACK_Rsp";
        case 0x28: return "C_BCAST";
        case 0x2A: return "P_MAINT";
        case 0x2E: return "P_CLEAR";
        case 0x2F: return "P_PROTECT";
        case 0x39: return "C_MOVE";
        case 0x3D: return "Preamble";
        default: return nullptr;
    }
}

Csbk parseCsbk(const uint8_t* p, bool ms, const uint8_t* ext) {
    static const struct { const char *name, *what; bool group; } grants[] = {                         // 0x30 to 0x38
        {"PV_GRANT", "private voice", false}, {"TV_GRANT", "talkgroup voice", true}, {"BTV_GRANT", "broadcast talkgroup voice", true},
        {"PD_GRANT", "private data", false}, {"TD_GRANT", "talkgroup data", true}, {"PV_GRANT_DX", "duplex private voice", false},
        {"PD_GRANT_DX", "duplex private data", false}, {"PD_GRANT_MI", "private data, multi-item", false}, {"TD_GRANT_MI", "talkgroup data, multi-item", true}};
    static const char* const announcements[] = {"announce/withdraw control channel", "call timers", "vote now", "local time", "mass registration",
                                                "channel/frequency plan", "adjacent site", "general site parameters"};
    Csbk d;
    const std::string hex = toHex(p, 10);
    const unsigned op = p[0] & 0x3F, fid = p[1];
    const uint32_t a = u24(p + 4), b = u24(p + 7);
    d.op = static_cast<int>(op);
    d.name = fmt("CSBK 0x%02X", op), d.text = hex;
    if (p[0] & 0x40) {
        d.name = "Protected " + d.name;
        return d;
    }
    if (fid) {
        d.name += " " + fidName(static_cast<int>(fid));
        return d;
    }
    const auto addr = [&d](uint32_t src, uint32_t dst) { d.addressed = true, d.src = src, d.dst = dst; };
    if (op == 0x38 && ms) {
        d.name = "BS_Dwn_Act";
        addr(b, a);
        d.text = fmt("%u wakes up the repeater %u", b, a);
        return d;
    }
    if (op >= 0x30 && op <= 0x38) {
        const auto& g = grants[op - 0x30];
        const int ch = p[2] << 4 | p[3] >> 4;
        d.name = g.name;
        addr(b, a);
        std::string where = fmt("channel %d", ch);
        if (ch == 0xFFF) {
            where = "channel given in the next block";
            if (ext && !(ext[2] >> 4)) {                    // receive frequency of the mobile, bits 57 to 79 of the continuation block
                const uint32_t mhz = (ext[7] & 0x7Fu) << 3 | ext[8] >> 5, step = (ext[8] & 0x1Fu) << 8 | ext[9];
                if (mhz) where = fmt("%.6f MHz", mhz + step * 125e-6);
            }
        }
        d.text = fmt("%s: %s%u from %u, %s, slot %d%s", g.what, g.group ? "TG " : "", a, b, where.c_str(), (p[3] >> 3 & 1) + 1, p[3] & 2 ? ", EMERGENCY" : "");
        return d;
    }
    const char* name = csbkName(d.op);
    if (!name) return d;
    d.name = name;
    if (op == 0x3D) {
        addr(b, a);
        d.text = fmt("%s for %s%u from %u follows, %d blocks to go", p[2] & 0x80 ? "data" : "CSBK", p[2] & 0x40 ? "TG " : "", a, b, p[3]);
    } else if (op == 0x04) {
        addr(b, a);
        d.text = fmt("%u asks %u for a voice call", b, a);
    } else if (op == 0x05) {
        addr(b, a);
        d.text = fmt("%u answers %u: ", b, a) + (p[3] == 0x20 ? "proceed" : p[3] == 0x21 ? "deny" : fmt("0x%02X", p[3]));
    } else if (op == 0x26) {
        addr(a, b);
        d.text = fmt("%u refuses %u: service 0x%02X, reason 0x%02X", a, b, p[2] & 0x3Fu, p[3]);
    } else if (op == 0x19 || op == 0x28) {
        const SystemCode s = systemCode((static_cast<uint32_t>(p[5]) << 8 | p[6]) >> 2);
        if (op == 0x19) {
            d.text = fmt("control channel of a %s network %d, site %d (code %s)", s.model.c_str(), s.net, s.site, s.code.c_str());
            if (p[4] & 0x10) d.text += ", registration required";
            if (b) d.text += fmt(", for %u", b);
        } else {
            const unsigned kind = p[2] >> 3;
            d.text = (kind < 8 ? announcements[kind] : fmt("type 0x%02X", kind))
                   + fmt(", %s network %d, site %d, data ", s.model.c_str(), s.net, s.site) + hex.substr(4);
        }
    } else {
        d.text = "data " + hex.substr(4);
    }
    return d;
}

// ------------------------------------------------------------------ short LC (CACH)

ShortLc parseShortLc(uint32_t v) {
    static const char* const act[16] = {"idle", nullptr, "group CSBK", "individual CSBK", nullptr, nullptr, nullptr, nullptr, "group voice", "individual voice",
                                        "individual data", "group data", "group emergency", "individual emergency", nullptr, nullptr};
    ShortLc d;
    d.slco = static_cast<int>(v >> 24 & 15);
    d.hex = fmt("%07X", v);
    if (d.slco == 0) {
        d.type = ShortLc::kNull, d.text = "nothing";
    } else if (d.slco == 1) {
        d.type = ShortLc::kActivity;
        for (int i = 0; i < 2; ++i) {
            const uint32_t a = v >> (20 - 4 * i) & 15;
            d.activity[i] = act[a] ? act[a] : fmt("0x%X", a);
        }
        d.text = "slot 1 " + d.activity[0] + ", slot 2 " + d.activity[1];
    } else if (d.slco <= 3) {
        const SystemCode s = systemCode(v >> 10 & 0x3FFF);
        d.type = ShortLc::kSystem;
        d.syscode = s.code, d.model = s.model, d.net = s.net, d.site = s.site;
        d.text = fmt("%s channel, %s network %d, site %d (%s)", d.slco == 2 ? "control" : "payload", s.model.c_str(), s.net, s.site, s.code.c_str());
    } else {
        d.text = fmt("SLCO 0x%X: %07X", static_cast<unsigned>(d.slco), v);
    }
    return d;
}

// ------------------------------------------------------------------ data headers and packets

std::string sapName(int sap, const char* other) {
    switch (sap) {
        case 0: return "unified data transport";
        case 2: return "TCP/IP compressed";
        case 3: return "UDP/IP compressed";
        case 4: return "IP packet";
        case 5: return "ARP";
        case 9: return "proprietary";
        case 10: return "short data";
        default: return other;
    }
}

DataHeader parseDataHeader(const uint8_t* p) {
    DataHeader d;
    d.dpf = p[0] & 15, d.hex = toHex(p, 10);
    switch (d.dpf) {
        case 0: d.name = "unified data transport"; break;
        case 1: d.name = "response"; break;
        case 2: d.name = "unconfirmed data"; break;
        case 3: d.name = "confirmed data"; break;
        case 13: d.name = "short data, defined"; break;
        case 14: d.name = "short data, raw or status"; break;
        case 15: d.name = "proprietary", d.fid = p[1]; return d;
        default: d.name = fmt("packet format 0x%X", static_cast<unsigned>(d.dpf)); return d;
    }
    d.addressed = true, d.group = p[0] & 0x80, d.sap = p[1] >> 4, d.dst = u24(p + 2), d.src = u24(p + 5);
    if (d.dpf >= 1 && d.dpf <= 3) {
        d.blocks = p[8] & 0x7F;
        if (d.dpf > 1) d.pad = (p[0] & 0x10) | (p[1] & 15), d.confirmed = d.dpf == 3;
    } else if (d.dpf) {
        d.blocks = (p[0] & 0x30) | (p[1] & 15), d.confirmed = p[0] & 0x40;
        if (d.dpf == 13) d.dd = p[8] >> 2, d.pad = p[9] / 8;
    } else {
        d.blocks = (p[8] & 3) + 1;
    }
    return d;
}

static bool utf16Text(const uint8_t* p, size_t n, bool big, std::string& text) {
    std::u32string s;
    if (n < 2 || n % 2 || !utf16(p, n, big, s) || !printable(s)) return false;
    text = clean(std::move(s));
    return true;
}

// Motorola text messaging service PDU: 16-bit length, header, address, sequence number / encoding, UTF-16LE text.
enum class Tms { kNone, kAck, kText };
static Tms parseTms(const uint8_t* d, size_t n, std::string& text) {
    if (n < 4 || static_cast<size_t>(d[0] << 8 | d[1]) + 2 != n) return Tms::kNone;
    size_t i = 4u + d[3];
    if ((d[2] & 0x1F) == 0x1F) return Tms::kAck;
    if (d[2] & 0x1F || i >= n) return Tms::kNone;           // a control message, or nothing left
    int enc = 4;
    if (d[2] >> 7) {
        const bool more = d[i++] >> 7;
        if (more && i < n) enc = d[i++] & 0x1F;
    }
    return enc == 4 && utf16Text(d + i, n - i, false, text) ? Tms::kText : Tms::kNone;
}

Packet parsePacket(const DataHeader& h, const Bytes& data) {
    const uint8_t* d = data.data();
    const size_t n = data.size();
    Packet r;
    r.format = sapName(h.sap, "data") + fmt(", %zu bytes", n);
    r.detail = toHex(d, std::min<size_t>(n, 200));
    if (h.dpf == 13) {
        const std::string name = ddName(h.dd);
        std::u32string s;
        r.format = "short data (" + name + fmt("), %zu bytes", n);
        if (h.dd == 1 && n >= 2 && d[0] == 0 && d[1] == 1 && utf16Text(d + 2, n - 2, false, r.text)) {
            r.format = "short text (UTF-16LE in a BCD packet)";
            return r;
        }
        if (h.dd == 2) s = ascii7(d, 0, n * 8 / 7);
        else if (!shortText(h.dd, d, n, s)) return r;
        if (printable(s)) r.format = "short text (" + name + ")", r.text = clean(std::move(s));
        return r;
    }
    if (h.dpf != 2 && h.dpf != 3) return r;
    const uint8_t* body = nullptr;
    size_t len = 0;
    int port = -1;
    std::string text;
    if (h.sap == 4 && n >= 28 && d[0] >> 4 == 4 && d[9] == 17) {          // IPv4 + UDP
        const size_t i = (d[0] & 15u) * 4;
        if (n >= i + 8 && !(d[6] & 0x3F || d[7])) {
            port = d[i + 2] << 8 | d[i + 3];
            const size_t end = std::min(n, i + static_cast<size_t>(d[i + 4] << 8 | d[i + 5]));
            body = d + i + 8, len = end > i + 8 ? end - i - 8 : 0;
            r.format = fmt("UDP port %d, %zu bytes", port, len);
        }
    } else if (h.sap == 3 && n >= 5 && !((d[3] | d[4]) & 0x80)) {         // compressed UDP/IP header
        const int t = d[4] & 0x7F;
        size_t i = d[3] & 0x7F ? 5 : 7;
        if (!t) port = n > i + 1 ? d[i] << 8 | d[i + 1] : 0, i += 2;
        else if (t <= 2) port = t == 1 ? 5016 : 5017;
        i = std::min(i, n);
        body = d + i, len = n - i;
        r.format = (port > 0 ? fmt("UDP port %d", port) : fmt("UDP port index %d", t)) + fmt(", %zu bytes", len);
        if (port < 0 && parseTms(body, len, text) != Tms::kNone) port = 4007;      // a vendor's port index: believed when the PDU length matches
    }
    if (len && port == 4007) {
        const Tms m = parseTms(body, len, text);
        if (m == Tms::kAck) r.format = "text message acknowledged (TMS)";
        if (m == Tms::kText) r.format = "text message (TMS)", r.text = text;
    } else if (len && port == 5016 && utf16Text(body, len, true, text)) {
        r.format = "text message (UTF-16BE)", r.text = text;
    }
    return r;
}

}  // namespace sdr::dmr
