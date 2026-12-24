// DMR channel coding (ETSI TS 102 361-1 annex B): port of websdr/apps/dmr/coding.py (web-sdr, GPL-3.0-or-later).
// Bits are uint8_t 0/1, first bit first; short code words are integers with the first bit as the most significant one.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace sdr::dmr {

using Bytes = std::vector<uint8_t>;

uint32_t toInt(const uint8_t* bits, int n);                 // n <= 32
void toBytes(const uint8_t* bits, int n, uint8_t* out);     // (n + 7) / 8 bytes, padded with zeros
std::string toHex(const uint8_t* p, size_t n);

// Systematic (n, k) code from the parity part of its generator matrix; corrects up to t errors by syndrome.
class BlockCode {
public:
    BlockCode(std::vector<uint32_t> parity, int r, int t);
    uint32_t encode(uint32_t info) const { return info << r_ | syndrome(info << r_); }
    int decode(uint32_t& word) const {                      // corrects word; number of errors, or -1 (word unchanged)
        const uint32_t s = syndrome(word);
        word ^= fix_[s];
        return err_[s];
    }

private:
    uint32_t syndrome(uint32_t word) const;
    int k_, r_;
    std::vector<uint32_t> parity_, fix_;
    std::vector<int8_t> err_;
};

const BlockCode& golay20();
const BlockCode& golay23();
const BlockCode& qr16();

struct Bptc {
    std::array<uint8_t, 12> bytes;
    int errs;                                               // corrected bits
    bool clean;                                             // the result is a code word
};
Bptc bptcDecode(const uint8_t* rx196);

struct EmbLc {
    std::array<uint8_t, 9> lc;
    int errs;
};
std::optional<EmbLc> embLcDecode(const uint8_t* rx128);
std::optional<uint32_t> shortLcDecode(const uint8_t* rx68); // 28 bits

struct Cach {
    int at, tc, lcss, errs;
    std::array<uint8_t, 17> payload;
};
Cach cachDecode(const uint8_t* rx24);

struct Trellis {
    std::array<uint8_t, 18> bytes;
    int errs;                                               // symbols that differ from the re-encoded ones
};
Trellis trellisDecode(const float* sym98);

std::optional<std::array<uint8_t, 9>> rs129Decode(const uint8_t* cw12, int& fixed);

constexpr uint16_t kMaskPi = 0x6969, kMaskCsbk = 0xA5A5, kMaskMbc = 0xAAAA, kMaskData = 0xCCCC;
constexpr uint16_t kMask9R12 = 0x0F0, kMask9R34 = 0x1FF, kMask9R1 = 0x10F;
uint16_t crc16(const uint8_t* p, size_t n, uint16_t mask);
uint16_t crc9(const uint8_t* p, size_t n, int serial, uint16_t mask);
uint32_t crc32(const uint8_t* p, size_t n);                 // sent low byte first

}  // namespace sdr::dmr
