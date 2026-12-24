#include "tetra_coding.h"

#include <algorithm>
#include <array>
#include <cstdlib>

namespace sdr::tetra {

static inline int popcount(uint32_t v) { return __builtin_popcount(v); }

uint32_t scramblerTmo(int mcc, int mnc, int colour) {
    return ((static_cast<uint32_t>(mcc) & 0x3FF) << 22) | ((static_cast<uint32_t>(mnc) & 0x3FFF) << 8) | ((static_cast<uint32_t>(colour) & 0x3F) << 2) | 3;
}

uint32_t scramblerDmo(int mnc, int sourceAddress) {
    return ((static_cast<uint32_t>(mnc) & 0x3F) << 26) | ((static_cast<uint32_t>(sourceAddress) & 0xFFFFFF) << 2) | 3;
}

void scramble(Bits& bits, uint32_t init) {
    for (uint8_t& b : bits) {
        const uint32_t bit = popcount(init & 0xDB710641u) & 1;
        init = (init >> 1) | (bit << 31);
        b ^= static_cast<uint8_t>(bit);
    }
}

// Rate-1/4 mother code: 5-bit register, newest input in bit 4.  outputs()[state]: four coded bits as -1/+1.
static const std::array<std::array<int8_t, 4>, 32>& outputs() {
    static const auto table = [] {
        std::array<std::array<int8_t, 4>, 32> t{};
        constexpr uint32_t taps[4] = {0b11001, 0b10111, 0b11101, 0b11011};
        for (uint32_t s = 0; s < 32; ++s)
            for (int k = 0; k < 4; ++k) t[s][k] = popcount(s & taps[k]) & 1 ? 1 : -1;
        return t;
    }();
    return table;
}

Block decodeBlock(Bits type5, uint32_t scrambler, const Channel& ch) {
    Block out;
    const int n = ch.type5;
    if (static_cast<int>(type5.size()) != n) return out;
    scramble(type5, scrambler);
    const int steps = n * 2 / 3;                   // 3 transmitted bits per 8 mother bits
    std::vector<int8_t> soft(static_cast<size_t>(steps) * 4, 0);
    constexpr int kPuncture[3] = {0, 1, 4};
    for (int i = 0; i < n; ++i)                    // deinterleaver: out[i-1] = in[(a*i mod K)]
        soft[static_cast<size_t>(i / 3) * 8 + kPuncture[i % 3]] = type5[static_cast<size_t>(ch.interleaver * (i + 1) % n)] ? 1 : -1;
    const auto& tab = outputs();
    std::array<int, 32> pm, next;
    pm.fill(1000000);
    pm[0] = 0;
    std::vector<uint32_t> back(steps);
    for (int t = 0; t < steps; ++t) {
        const int8_t* r = &soft[static_cast<size_t>(t) * 4];
        uint32_t choice = 0;
        for (uint32_t s = 0; s < 32; ++s) {
            int cost = 0;
            for (int k = 0; k < 4; ++k) cost += std::abs(tab[s][k] - r[k]);
            const int c0 = pm[2 * (s & 15)], c1 = pm[2 * (s & 15) + 1];
            if (c1 < c0) choice |= 1u << s;
            next[s] = std::min(c0, c1) + cost;
        }
        back[t] = choice;
        pm = next;
    }
    uint32_t state = pm[0] <= pm[1] ? 0 : 1;       // the tail clears the memory; bit 0 still holds the last information bit
    Bits dec(steps);
    for (int t = steps - 1; t >= 0; --t) {
        dec[t] = static_cast<uint8_t>(state >> 4);
        state = 2 * (state & 15) + ((back[t] >> state) & 1);
    }
    const int erased = steps * 4 - n;              // every erasure costs 1 and is not an error
    out.ber = std::max(0, std::min(pm[0], pm[1]) - erased) * 100.0 / n;
    uint32_t crc = 0xFFFF;
    for (int i = 0; i < ch.type1 + 16; ++i) {
        const uint32_t x = (dec[i] ^ crc) & 1;
        crc >>= 1;
        if (x) crc ^= 0x8408;
    }
    out.ok = crc == 0xF0B8;
    dec.resize(ch.type1);
    out.bits = std::move(dec);
    return out;
}

bool decodeRm3014(const Bits& bits, Bits& info) {
    static const std::vector<uint32_t> words = [] {
        // Generator of the shortened RM(30,14) code (EN 300 392-2 8.2.3.2): parity part, the rows are information bits.
        constexpr uint16_t parity[14] = {0b1001101101100000, 0b0010110111100000, 0b1111110000100000, 0b1110000000111100, 0b1001100000111010,
                                         0b0101010000110110, 0b0010110000101110, 0b1111111111011111, 0b1000001100111001, 0b0100001010110101,
                                         0b0010000110101101, 0b0001001001110011, 0b0000100101101011, 0b0000010011100111};
        std::vector<uint32_t> w(1 << 14);
        for (uint32_t i = 0; i < w.size(); ++i) {
            w[i] = i << 16;
            for (int b = 0; b < 14; ++b)
                if ((i >> (13 - b)) & 1) w[i] ^= parity[b];
        }
        return w;
    }();
    if (bits.size() != 30) return false;
    uint32_t rx = 0;
    for (uint8_t b : bits) rx = (rx << 1) | b;
    uint32_t best = 0;
    int dist = 99;
    for (uint32_t i = 0; i < words.size(); ++i) {
        const int d = popcount(words[i] ^ rx);
        if (d < dist) {
            dist = d;
            best = i;
        }
    }
    info.resize(14);
    for (int b = 0; b < 14; ++b) info[b] = (best >> (13 - b)) & 1;
    return dist <= 3;
}

}  // namespace sdr::tetra
