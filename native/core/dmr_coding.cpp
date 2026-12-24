#include "dmr_coding.h"

#include <algorithm>
#include <cmath>

namespace sdr::dmr {

uint32_t toInt(const uint8_t* bits, int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; ++i) v = v << 1 | bits[i];
    return v;
}

void toBytes(const uint8_t* bits, int n, uint8_t* out) {
    std::fill(out, out + (n + 7) / 8, uint8_t{0});
    for (int i = 0; i < n; ++i) out[i / 8] = static_cast<uint8_t>(out[i / 8] | bits[i] << (7 - i % 8));
}

std::string toHex(const uint8_t* p, size_t n) {
    static const char d[] = "0123456789abcdef";
    std::string s;
    s.reserve(2 * n);
    for (size_t i = 0; i < n; ++i) (s += d[p[i] >> 4]) += d[p[i] & 15];
    return s;
}

// ------------------------------------------------------------------ systematic block codes

BlockCode::BlockCode(std::vector<uint32_t> parity, int r, int t)
    : k_(static_cast<int>(parity.size())), r_(r), parity_(std::move(parity)), fix_(size_t{1} << r, 0), err_(size_t{1} << r, -1) {
    const int n = k_ + r_;
    err_[0] = 0;
    for (int w = 1; w <= t; ++w) {                          // every pattern of w errors, as the lowest w-bit words of n bits
        for (uint32_t e = (1u << w) - 1; e < 1u << n;) {
            const uint32_t s = syndrome(e);
            if (err_[s] < 0) err_[s] = static_cast<int8_t>(w), fix_[s] = e;
            const uint32_t low = e & (~e + 1), up = e + low;
            e = (((up ^ e) >> 2) / low) | up;
        }
    }
}

uint32_t BlockCode::syndrome(uint32_t word) const {
    uint32_t s = word & ((1u << r_) - 1);
    for (int i = 0; i < k_; ++i)
        if (word >> (k_ + r_ - 1 - i) & 1) s ^= parity_[static_cast<size_t>(i)];
    return s;
}

static const BlockCode& hamming7() {
    static const BlockCode c({0b101, 0b111, 0b110, 0b011}, 3, 1);
    return c;
}
static const BlockCode& hamming13() {
    static const BlockCode c({0b1111, 0b1110, 0b0111, 0b1010, 0b0101, 0b1011, 0b1100, 0b0110, 0b0011}, 4, 1);
    return c;
}
static const BlockCode& hamming15() {
    static const BlockCode c({0b1001, 0b1101, 0b1111, 0b1110, 0b0111, 0b1010, 0b0101, 0b1011, 0b1100, 0b0110, 0b0011}, 4, 1);
    return c;
}
static const BlockCode& hamming16() {
    static const BlockCode c({0b10011, 0b11010, 0b11111, 0b11100, 0b01110, 0b10101, 0b01011, 0b10110, 0b11001, 0b01101, 0b00111}, 5, 1);
    return c;
}
static const BlockCode& hamming17() {
    static const BlockCode c({0b11011, 0b11111, 0b11101, 0b11100, 0b01110, 0b00111, 0b10001, 0b11010, 0b01101, 0b10100, 0b01010, 0b00101}, 5, 1);
    return c;
}
const BlockCode& golay20() {
    static const BlockCode c({0b001111011010, 0b110110011001, 0b011011001101, 0b001101100111, 0b110111000110, 0b101010010111, 0b100100111110,
                              0b100011101011}, 12, 3);
    return c;
}
const BlockCode& qr16() {
    static const BlockCode c({0b001001111, 0b100011110, 0b110110111, 0b111100010, 0b111001001, 0b011100101, 0b001110011}, 9, 2);
    return c;
}
const BlockCode& golay23() {
    static const BlockCode c({0b11000111010, 0b01100011101, 0b11110110100, 0b01111011010, 0b00111101101, 0b11011001100, 0b01101100110, 0b00110110011,
                              0b11011100011, 0b10101001011, 0b10010011111, 0b10001110101}, 11, 3);
    return c;
}

// ------------------------------------------------------------------ BPTC (196,96)

Bptc bptcDecode(const uint8_t* rx) {
    std::array<uint32_t, 13> rx0{}, row;                    // 15-bit rows, column 0 in bit 14
    for (int i = 1; i < 196; ++i) rx0[(i - 1) / 15] |= static_cast<uint32_t>(rx[i * 181 % 196]) << (14 - (i - 1) % 15);
    row = rx0;
    const auto columns = [&row] {                           // decodes the 15 columns in place; true if all were right already
        bool same = true;
        for (int c = 0; c < 15; ++c) {
            uint32_t w = 0;
            for (uint32_t r : row) w = w << 1 | (r >> (14 - c) & 1);
            const uint32_t w0 = w;
            same &= hamming13().decode(w) == 0;
            if (w != w0)
                for (int r = 0; r < 13; ++r) row[r] = (row[r] & ~(1u << (14 - c))) | (w >> (12 - r) & 1) << (14 - c);
        }
        return same;
    };
    const auto rows = [&row] {
        bool same = true;
        for (uint32_t& r : row) same &= hamming15().decode(r) == 0;
        return same;
    };
    Bptc out{};
    for (int k = 0; k < 7 && !out.clean; ++k) {             // six passes, and the check of the last one
        const auto before = row;
        const bool a = rows(), b = columns();
        out.clean = a && b;
        if (k == 6) row = before;
    }
    uint8_t info[96];
    int n = 0;
    for (int c = 3; c < 11; ++c) info[n++] = row[0] >> (14 - c) & 1;
    for (int r = 1; r < 9; ++r)
        for (int c = 0; c < 11; ++c) info[n++] = row[r] >> (14 - c) & 1;
    toBytes(info, 96, out.bytes.data());
    for (int r = 0; r < 13; ++r)
        for (uint32_t d = row[r] ^ rx0[r]; d; d &= d - 1) ++out.errs;
    return out;
}

// ------------------------------------------------------------------ embedded LC (128,77) and short LC (68,36)

std::optional<EmbLc> embLcDecode(const uint8_t* rx) {
    std::array<uint32_t, 8> m0{}, m;                        // 16-bit rows, column 0 in bit 15
    for (int i = 0; i < 128; ++i) m0[i % 8] |= static_cast<uint32_t>(rx[i]) << (15 - i / 8);
    m = m0;
    int bad = -1;
    for (int r = 0; r < 7; ++r) {
        if (hamming16().decode(m[r]) >= 0) continue;
        if (bad >= 0) return {};
        bad = r;
    }
    uint32_t par = 0;
    if (bad >= 0) {                                         // one bad row is rebuilt from the column parity
        m[bad] = 0;
        for (uint32_t r : m) par ^= r;
        m[bad] = par;
        if (hamming16().decode(par) != 0) return {};
    }
    par = 0;
    for (uint32_t r : m) par ^= r;
    if (par & (par - 1)) return {};                         // a single bad parity bit is an error of the parity row itself
    uint8_t info[72];
    int n = 0;
    for (int r = 0; r < 7; ++r)
        for (int c = 0; c < (r < 2 ? 11 : 10); ++c) info[n++] = m[r] >> (15 - c) & 1;
    EmbLc out{};
    toBytes(info, 72, out.lc.data());
    uint32_t cs = 0, sum = 0;
    for (int r = 2; r < 7; ++r) cs = cs << 1 | (m[r] >> 5 & 1);
    for (uint8_t b : out.lc) sum += b;
    if (cs != sum % 31) return {};
    out.errs = par ? 1 : 0;
    for (int r = 0; r < 7; ++r)
        for (uint32_t d = m[r] ^ m0[r]; d; d &= d - 1) ++out.errs;
    return out;
}

std::optional<uint32_t> shortLcDecode(const uint8_t* rx) {
    std::array<uint32_t, 4> m{};                            // 17-bit rows
    for (int i = 0; i < 68; ++i) m[i / 17] = m[i / 17] << 1 | rx[i < 67 ? i * 4 % 67 : 67];
    for (int r = 0; r < 3; ++r)
        if (hamming17().decode(m[r]) < 0) return {};
    const uint32_t par = m[0] ^ m[1] ^ m[2] ^ m[3];
    if (par & (par - 1)) return {};
    const uint64_t v = static_cast<uint64_t>(m[0] >> 5) << 24 | (m[1] >> 5) << 12 | m[2] >> 5;
    const uint32_t info = static_cast<uint32_t>(v >> 8);
    uint32_t crc = 0;
    for (int i = 27; i >= 0; --i) crc = (crc << 1 & 0xFF) ^ ((crc >> 7 ^ (info >> i & 1)) ? 0x07 : 0);
    if (crc != (v & 0xFF)) return {};
    return info;
}

// ------------------------------------------------------------------ CACH

Cach cachDecode(const uint8_t* rx) {
    Cach c{};
    uint32_t w = 0;
    int n = 0;
    for (int i = 0; i < 24; ++i) {
        if (i == 0 || i == 4 || i == 8 || i == 12 || i == 14 || i == 18 || i == 22) w = w << 1 | rx[i];
        else c.payload[n++] = rx[i];
    }
    c.errs = hamming7().decode(w);
    c.at = w >> 6 & 1, c.tc = w >> 5 & 1, c.lcss = w >> 3 & 3;
    return c;
}

// ------------------------------------------------------------------ rate 3/4 trellis

Trellis trellisDecode(const float* sym) {
    static const uint8_t next[8][8] = {                     // constellation point for (state, tribit); state = last tribit
        {0, 8, 4, 12, 2, 10, 6, 14}, {4, 12, 2, 10, 6, 14, 0, 8}, {1, 9, 5, 13, 3, 11, 7, 15}, {5, 13, 3, 11, 7, 15, 1, 9},
        {3, 11, 7, 15, 1, 9, 5, 13}, {7, 15, 1, 9, 5, 13, 3, 11}, {2, 10, 6, 14, 0, 8, 4, 12}, {6, 14, 0, 8, 4, 12, 2, 10}};
    static const int8_t point[16][2] = {{1, -1}, {-1, -1}, {3, -3}, {-3, -3}, {-3, -1}, {3, -1}, {-1, -3}, {1, -3},
                                        {-3, 3}, {3, 3}, {-1, 1}, {1, 1}, {1, 3}, {-1, 3}, {3, 1}, {-3, 1}};
    int il[98], n = 0;
    for (int b = 0; b < 8; b += 2)
        for (int i = 0; i < (b ? 12 : 13); ++i) il[n] = b + 8 * i, il[n + 1] = b + 8 * i + 1, n += 2;
    float d[98];
    for (int i = 0; i < 98; ++i) d[il[i]] = sym[i];
    float m[8];
    std::fill(m, m + 8, 1e9f);
    m[0] = 0;
    uint8_t back[49][8], tri[49];
    for (int i = 0; i < 49; ++i) {
        float dist[16], best[8];
        for (int p = 0; p < 16; ++p) {
            const float a = d[2 * i] - point[p][0], b = d[2 * i + 1] - point[p][1];
            dist[p] = a * a + b * b;
        }
        for (int t = 0; t < 8; ++t) {
            back[i][t] = 0;
            best[t] = m[0] + dist[next[0][t]];
            for (int s = 1; s < 8; ++s) {
                const float c = m[s] + dist[next[s][t]];
                if (c < best[t]) best[t] = c, back[i][t] = static_cast<uint8_t>(s);
            }
        }
        std::copy(best, best + 8, m);
    }
    uint8_t s = 0;                                          // the last tribit is the flushing zero
    for (int i = 48; i >= 0; --i) tri[i] = s, s = back[i][s];
    uint8_t bits[144];
    for (int i = 0; i < 144; ++i) bits[i] = tri[i / 3] >> (2 - i % 3) & 1;
    Trellis out{};
    toBytes(bits, 144, out.bytes.data());
    for (int i = 0; i < 98; ++i) {
        const int k = il[i] / 2, tx = point[next[k ? tri[k - 1] : 0][tri[k]]][il[i] % 2];
        const int rx = (sym[i] >= 0 ? 1 : -1) * (std::fabs(sym[i]) >= 2 ? 3 : 1);
        out.errs += tx != rx;
    }
    return out;
}

// ------------------------------------------------------------------ RS (12,9) over GF(256), 0x11D, roots a, a^2, a^3

std::optional<std::array<uint8_t, 9>> rs129Decode(const uint8_t* cw, int& fixed) {
    struct Gf {
        uint8_t exp[510];
        int log[256] = {};
        Gf() {
            int v = 1;
            for (int i = 0; i < 255; ++i) {
                exp[i] = exp[i + 255] = static_cast<uint8_t>(v);
                log[v] = i;
                v = v << 1 ^ (v & 0x80 ? 0x11D : 0);
            }
        }
        int mul(int a, int b) const { return a && b ? exp[log[a] + log[b]] : 0; }
    };
    static const Gf gf;
    std::array<uint8_t, 9> out;
    std::copy(cw, cw + 9, out.begin());
    fixed = 0;
    int s[3] = {0, 0, 0};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 12; ++j) s[i] = gf.mul(s[i], gf.exp[i + 1]) ^ cw[j];
    if (!s[0] && !s[1] && !s[2]) return out;
    if (!s[0] || !s[1] || !s[2] || gf.mul(s[1], s[1]) != gf.mul(s[0], s[2])) return {};
    const int x = (gf.log[s[1]] - gf.log[s[0]] + 255) % 255;             // position from the end
    if (x >= 12) return {};
    if (x >= 3) out[static_cast<size_t>(11 - x)] ^= gf.exp[(gf.log[s[0]] - x + 255) % 255];
    fixed = 1;
    return out;
}

// ------------------------------------------------------------------ CRCs

uint16_t crc16(const uint8_t* p, size_t n, uint16_t mask) {
    uint32_t v = 0;
    for (size_t i = 0; i < n; ++i) {
        v ^= static_cast<uint32_t>(p[i]) << 8;
        for (int k = 0; k < 8; ++k) v = (v << 1 ^ (v & 0x8000 ? 0x1021 : 0)) & 0xFFFF;
    }
    return static_cast<uint16_t>(v ^ 0xFFFF ^ mask);
}

uint16_t crc9(const uint8_t* p, size_t n, int serial, uint16_t mask) {
    uint32_t v = 0;
    const auto bit = [&v](uint32_t x) { v = (v << 1 & 0x1FF) ^ ((v >> 8 ^ x) ? 0x059 : 0); };
    for (size_t i = 0; i < 8 * n; ++i) bit(p[i / 8] >> (7 - i % 8) & 1);
    for (int i = 6; i >= 0; --i) bit(static_cast<uint32_t>(serial) >> i & 1);
    return static_cast<uint16_t>(v ^ 0x1FF ^ mask);
}

uint32_t crc32(const uint8_t* p, size_t n) {
    uint32_t v = 0;
    for (size_t i = 0; i < n; ++i) {                        // the bytes are taken in swapped pairs
        const size_t j = i ^ 1;
        v ^= static_cast<uint32_t>(p[j < n ? j : i]) << 24;
        for (int k = 0; k < 8; ++k) v = v << 1 ^ (v & 0x80000000u ? 0x04C11DB7u : 0);
    }
    return v;
}

}  // namespace sdr::dmr
