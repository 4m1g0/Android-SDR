// DMR messages (ETSI TS 102 361-1/-2/-3/-4): port of websdr/apps/dmr/parser.py (web-sdr, GPL-3.0-or-later).
// What the standard does not define for the received opcode and manufacturer (FID) is reported as hexadecimal, never guessed.
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>

#include "dmr_coding.h"

namespace sdr::dmr {

std::string fidName(int fid);
std::string dataTypeName(int dt);

struct Lc {                                                 // full link control
    enum Type { kVoice, kAlias, kGps, kDataTerminator, kProtected, kUnknown } type = kUnknown;
    int flco = 0, fid = 0;
    std::string hex;
    bool group = false, emergency = false, encrypted = false, broadcast = false;
    uint32_t dst = 0, src = 0;
    int block = 0;                                          // alias
    std::array<uint8_t, 7> data{};
    double lat = 0, lon = 0;                                // gps, rounded to 1e-6
    int errorM = -1;                                        // -1 = unknown
};
Lc parseLc(const uint8_t* lc9);

// Talker alias from its header (block 0) and up to three more blocks, in any order.
class AliasAssembler {
public:
    std::string feed(int block, const std::array<uint8_t, 7>& data);     // the text once all of it has arrived, else empty

private:
    std::optional<std::array<uint8_t, 7>> blocks_[4];
};

struct Pi {                                                 // privacy indicator header
    std::string alg;
    int keyId = -1;                                         // -1 = unknown
};
Pi parsePi(const uint8_t* p10);

struct Csbk {
    int op = 0;
    std::string name, text;
    bool addressed = false;                                 // src and dst are valid
    uint32_t src = 0, dst = 0;
};
Csbk parseCsbk(const uint8_t* p10, bool ms, const uint8_t* ext);         // ext: first MBC continuation block (10 bytes) or null

struct ShortLc {
    enum Type { kNull, kActivity, kSystem, kUnknown } type = kUnknown;
    int slco = 0;
    std::string hex, text, activity[2], syscode, model;
    int net = 0, site = 0;
};
ShortLc parseShortLc(uint32_t info28);

struct DataHeader {
    int dpf = 0, sap = -1, blocks = 0, pad = 0, fid = 0, dd = 0;
    bool confirmed = false, group = false, addressed = false;
    uint32_t dst = 0, src = 0;
    std::string name, hex;
};
DataHeader parseDataHeader(const uint8_t* p10);
std::string sapName(int sap, const char* other);

struct Packet {
    std::string format, detail, text;                       // text: empty if there is none
};
Packet parsePacket(const DataHeader& h, const Bytes& d);    // user data of a complete packet, padding and CRC removed

}  // namespace sdr::dmr
