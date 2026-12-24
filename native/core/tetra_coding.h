// TETRA channel coding, receive side (EN 300 392-2 clause 8): port of tetra_sdr/coding.py (web-sdr, GPL-3.0-or-later).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace sdr::tetra {

using Bits = std::vector<uint8_t>;                 // one bit per byte, 0 or 1

constexpr uint32_t kDefaultScrambler = 3;
uint32_t scramblerTmo(int mcc, int mnc, int colour);
uint32_t scramblerDmo(int mnc, int sourceAddress);
void scramble(Bits& bits, uint32_t init);          // symmetric

struct Channel { int type5, interleaver, type1; };
constexpr Channel kSchS{120, 11, 60}, kSchH{216, 101, 124}, kSchF{432, 103, 268};
struct Block {
    Bits bits;                                     // type-1 bits
    bool ok = false;                               // CRC
    double ber = 0;                                // %
};
// descramble -> deinterleave -> depuncture 2/3 -> Viterbi -> CRC.  type5 must have ch.type5 bits (otherwise not ok).
Block decodeBlock(Bits type5, uint32_t scrambler, const Channel& ch);

// RM(30,14) of the AACH: nearest codeword; false if more than 3 bits differ.
bool decodeRm3014(const Bits& bits, Bits& info);

// Text of an SDS message in one of the coding schemes of EN 300 392-2 table 29.29, to UTF-8.
std::string decodeText(int scheme, const std::vector<uint8_t>& data);
void appendUtf8(std::string& out, uint32_t codepoint);

}  // namespace sdr::tetra
