// Symbols -> bytes: Gray, diagonal interleaver, Hamming, whitening, header and CRC (see websdr/apps/lora/phy.py for the sources and
// for what was never checked against a real capture).
#include "json.h"
#include "lora.h"

namespace sdr::lora {

static std::array<uint8_t, 255> makeWhitening() {
    std::array<uint8_t, 255> w{};
    uint8_t s = 0xFF;
    for (uint8_t& v : w) {
        v = s;
        s = static_cast<uint8_t>((s << 1) | (((s >> 7) ^ (s >> 5) ^ (s >> 4) ^ (s >> 3)) & 1));
    }
    return w;
}

static uint16_t crc16(const uint8_t* p, size_t n) {
    uint16_t crc = 0;
    for (size_t i = 0; i < n; ++i) {
        crc = static_cast<uint16_t>(crc ^ (p[i] << 8));
        for (int k = 0; k < 8; ++k) crc = static_cast<uint16_t>((crc << 1) ^ (crc & 0x8000 ? 0x1021 : 0));
    }
    return crc;
}

// Code word of 4 + cr bits, the first transmitted bit (d0) as the most significant.
static int hammingEncode(int n, int cr) {
    const int d0 = n & 1, d1 = (n >> 1) & 1, d2 = (n >> 2) & 1, d3 = (n >> 3) & 1;
    const int data = (d0 << 3) | (d1 << 2) | (d2 << 1) | d3;
    if (cr == 1) return (data << 1) | (d0 ^ d1 ^ d2 ^ d3);
    const int par = ((d0 ^ d1 ^ d2) << 3) | ((d1 ^ d2 ^ d3) << 2) | ((d0 ^ d1 ^ d3) << 1) | (d0 ^ d2 ^ d3);
    return (data << cr) | (par >> (4 - cr));
}

struct Word {
    uint8_t nibble, status;                         // status: 0 right, 1 corrected, 2 wrong
};
using Tables = std::array<std::array<Word, 256>, 5>;

static Tables makeTables() {
    Tables t{};
    for (int cr = 1; cr <= 4; ++cr)
        for (int w = 0; w < 1 << (4 + cr); ++w) {
            const int d = w >> cr;
            Word r{static_cast<uint8_t>(((d >> 3) & 1) | ((d >> 1) & 2) | ((d << 1) & 4) | ((d << 3) & 8)), 2};
            int near = 0, which = 0;
            for (int n = 0; n < 16; ++n) {
                const int diff = hammingEncode(n, cr) ^ w;
                if (!diff) r = {static_cast<uint8_t>(n), 0};
                if (diff && !(diff & (diff - 1))) ++near, which = n;
            }
            if (r.status && cr >= 3 && near == 1) r = {static_cast<uint8_t>(which), 1};
            t[cr][w] = r;
        }
    return t;
}

static int headerCheck(int a, int b, int c) {
    const auto bit = [](int v, int k) { return (v >> k) & 1; };
    const int c4 = bit(a, 3) ^ bit(a, 2) ^ bit(a, 1) ^ bit(a, 0);
    const int c3 = bit(a, 3) ^ bit(b, 3) ^ bit(b, 2) ^ bit(b, 1) ^ bit(c, 0);
    const int c2 = bit(a, 2) ^ bit(b, 3) ^ bit(b, 0) ^ bit(c, 3) ^ bit(c, 1);
    const int c1 = bit(a, 1) ^ bit(b, 2) ^ bit(b, 0) ^ bit(c, 2) ^ bit(c, 1) ^ bit(c, 0);
    const int c0 = bit(a, 0) ^ bit(b, 1) ^ bit(c, 3) ^ bit(c, 2) ^ bit(c, 1) ^ bit(c, 0);
    return (c4 << 4) | (c3 << 3) | (c2 << 2) | (c1 << 1) | c0;
}

bool autoLdro(int sf, double bw) { return (1 << sf) / bw > 0.016; }

int frameSymbols(int sf, int length, int cr, bool crc, bool explicitHeader, bool ldro) {
    const int rest = 2 * length + (crc ? 4 : 0) + (explicitHeader ? 5 : 0) - (sf - 2), per = ldro ? sf - 2 : sf;
    return 8 + (rest > 0 ? (rest + per - 1) / per * (cr + 4) : 0);
}

static int gray(int symbol, int sf, bool reduced) {
    const int v = ((symbol - 1) & ((1 << sf) - 1)) >> (reduced ? 2 : 0);
    return v ^ (v >> 1);
}

static std::array<int, 12> deinterleave(const int* sym, int cr, int sf, bool reduced) {
    const int rows = reduced ? sf - 2 : sf, len = 4 + cr;
    std::array<int, 12> word{};
    for (int i = 0; i < len; ++i) {
        const int g = gray(sym[i], sf, reduced);
        for (int j = 0; j < rows; ++j) word[((i - j - 1) % rows + rows) % rows] |= ((g >> (rows - 1 - j)) & 1) << (len - 1 - i);
    }
    return word;
}

static Word hamming(int word, int cr) {
    static const Tables tables = makeTables();
    return tables[cr][word];
}

static void decodeBlock(const int* sym, int cr, int sf, bool reduced, Coded& r, std::vector<uint8_t>& nibbles) {
    const std::array<int, 12> word = deinterleave(sym, cr, sf, reduced);
    for (int k = 0; k < (reduced ? sf - 2 : sf); ++k) {
        const Word w = hamming(word[k], cr);
        r.corrected += w.status == 1;
        r.uncorrectable += w.status == 2;
        nibbles.push_back(w.nibble);
    }
}

static const std::array<uint8_t, 255>& whitening() {
    static const std::array<uint8_t, 255> white = makeWhitening();
    return white;
}

std::optional<Coded> decodeSymbols(const std::vector<int>& symbols, int sf, bool ldro, const std::optional<Implicit>& implicit) {
    const std::array<uint8_t, 255>& white = whitening();
    if (symbols.size() < 8 || sf < 7 || sf > 12) return {};
    Coded r;
    r.ldro = ldro;
    std::vector<uint8_t> nib;
    decodeBlock(symbols.data(), 4, sf, true, r, nib);
    if (implicit) {
        r.length = implicit->length;
        r.cr = implicit->cr;
        r.crcPresent = implicit->crc;
    } else {
        r.length = (nib[0] << 4) | nib[1];
        r.cr = nib[2] >> 1;
        r.crcPresent = nib[2] & 1;
        r.checkCalc = headerCheck(nib[0], nib[1], nib[2]);
        r.checkRx = ((nib[3] & 1) << 4) | nib[4];
        if (r.checkCalc != r.checkRx) return r;
        nib.erase(nib.begin(), nib.begin() + 5);
    }
    if (r.cr < 1 || r.cr > 4 || r.length < 1 || r.length > 255) return r;
    r.headerOk = true;
    r.symbols = frameSymbols(sf, r.length, r.cr, r.crcPresent, !implicit, ldro);
    const size_t need = 2 * static_cast<size_t>(r.length) + (r.crcPresent ? 4 : 0), step = 4 + static_cast<size_t>(r.cr);
    for (size_t at = 8; nib.size() < need; at += step) {
        if (at + step > symbols.size()) {
            r.truncated = true;
            break;
        }
        decodeBlock(&symbols[at], r.cr, sf, ldro, r, nib);
    }
    nib.resize(std::min(nib.size(), need));
    const auto byte = [&nib](size_t i) { return static_cast<uint8_t>(nib[2 * i] | (nib[2 * i + 1] << 4)); };
    const size_t n = std::min<size_t>(r.length, nib.size() / 2);
    for (size_t i = 0; i < n; ++i) r.whitened.push_back(byte(i)), r.payload.push_back(byte(i) ^ white[i]);
    if (r.crcPresent && !r.truncated) r.crcRx = byte(n) | (byte(n + 1) << 8);
    if (r.crcPresent && !r.truncated && n >= 2) {
        r.crcCalc = crc16(r.payload.data(), n - 2) ^ r.payload[n - 1] ^ (r.payload[n - 2] << 8);
        r.crcOk = r.crcCalc == r.crcRx;
    }
    return r;
}

template <class C, class F>
static std::string jsonList(const C& items, F text) {
    std::string s;
    for (const auto& v : items) s += (s.empty() ? "" : ",") + text(v);
    return "[" + s + "]";
}

std::string stagesJson(const std::vector<int>& symbols, int sf, bool ldro, const std::optional<Implicit>& implicit) {
    const std::optional<Coded> c = decodeSymbols(symbols, sf, ldro, implicit);
    if (!c) return "null";
    const int cr = c->headerOk ? c->cr : implicit ? implicit->cr : 1;
    const auto number = [](int v) { return std::to_string(v); };
    std::string blocks;
    for (size_t at = 0, i = 0; at + (i ? 4 + cr : 8) <= symbols.size(); ++i) {
        const int rate = i ? cr : 4, len = 4 + rate, rows = !i || ldro ? sf - 2 : sf;
        const bool reduced = !i || ldro;
        const std::array<int, 12> word = deinterleave(&symbols[at], rate, sf, reduced);
        std::vector<int> raw(symbols.begin() + static_cast<std::ptrdiff_t>(at), symbols.begin() + static_cast<std::ptrdiff_t>(at) + len), grays, nibbles, status;
        std::vector<std::string> words, fixed;
        const auto bits = [len](int w) {
            std::string s;
            for (int b = len - 1; b >= 0; --b) s += static_cast<char>('0' + ((w >> b) & 1));
            return s;
        };
        for (int v : raw) grays.push_back(gray(v, sf, reduced));
        for (int k = 0; k < rows; ++k) {
            words.push_back(bits(word[k]));
            fixed.push_back(bits(hammingEncode(hamming(word[k], rate).nibble, rate)));
            nibbles.push_back(hamming(word[k], rate).nibble);
            status.push_back(hamming(word[k], rate).status);
        }
        blocks += (i ? "," : "") + Json().add("index", i).add("kind", i ? "payload" : "header").add("cr", rate).add("reduced_rate", reduced)
            .raw("symbols", jsonList(raw, number)).raw("gray", jsonList(grays, number)).raw("codewords", jsonList(words, Json::quote)).raw("fixed", jsonList(fixed, Json::quote))
            .raw("nibbles", jsonList(nibbles, number)).raw("status", jsonList(status, number)).str();
        at += static_cast<size_t>(len);
    }
    Json j;
    j.raw("blocks", "[" + blocks + "]").add("ldro", ldro).add("cr", cr).add("n_symbols", symbols.size()).add("explicit", !implicit);
    j.add("header_ok", c->headerOk).add("length", c->length).add("crc_present", c->crcPresent).add("expected", c->symbols).add("truncated", c->truncated);
    j.add("corrected", c->corrected).add("uncorrectable", c->uncorrectable);
    const auto maybe = [&j](const char* key, int v) { v < 0 ? j.null(key) : j.add(key, v); };
    maybe("check_rx", c->checkRx), maybe("check_calc", c->checkCalc), maybe("crc_rx", c->crcRx), maybe("crc_calc", c->crcCalc);
    c->crcOk ? j.add("crc_ok", *c->crcOk) : j.null("crc_ok");
    j.add("whitened", toHex(c->whitened)).add("whitening", toHex(whitening().data(), c->whitened.size())).add("payload", toHex(c->payload));
    return j.str();
}

}  // namespace sdr::lora
