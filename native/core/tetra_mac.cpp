#include "tetra_mac.h"

#include <algorithm>

namespace sdr::tetra {

enum Kind : uint8_t { Direct, Options, Presence, More, Switch, SwitchNot, JumpNot };
// Direct: value.  Options: 0 ends the PDU.  Presence: 0 skips the next `skip` rules.  More: end.  Switch / SwitchNot: value that is only
// there if cond == / != val.  JumpNot: skips `skip` rules if cond != val.
struct Rule {
    const char* name;
    uint8_t n;                                     // bits
    Kind kind;
    const char* cond;
    int val, skip;
};

// ------------------------------------------------------------------------------------------------ rule tables (EN 300 392-2, EN 300 396-3)

static const Rule kSyncTmo[] = {
    {"colour_code", 6, Direct, "", 0, 0}, {"timeslot", 2, Direct, "", 0, 0}, {"frame", 5, Direct, "", 0, 0},
    {"multiframe", 6, Direct, "", 0, 0}, {"sharing_mode", 2, Direct, "", 0, 0}, {"ts_reserved_frames", 3, Direct, "", 0, 0},
    {"uplane_dtx", 1, Direct, "", 0, 0}, {"frame18_extension", 1, Direct, "", 0, 0}, {"reserved", 1, Direct, "", 0, 0},
    {"mcc", 10, Direct, "", 0, 0}, {"mnc", 14, Direct, "", 0, 0}, {"neighbour_cell_broadcast", 2, Direct, "", 0, 0},
    {"cell_service_level", 2, Direct, "", 0, 0}, {"late_entry_info", 1, Direct, "", 0, 0},
};
static const Rule kDmacSyncSchS[] = {
    {"communication_type", 2, Direct, "", 0, 0}, {"master_slave_link", 1, Direct, "", 0, 0}, {"gateway_msg", 1, Direct, "", 0, 0},
    {"ab_channel_usage", 2, Direct, "", 0, 0}, {"timeslot", 2, Direct, "", 0, 0}, {"frame", 5, Direct, "", 0, 0},
    {"air_interface_encryption", 2, Direct, "", 0, 0}, {"reserved", 39, Direct, "", 0, 0},
};
static const Rule kDmacSyncSchH[] = {
    {"repeater_address", 10, Direct, "", 0, 0}, {"fill_bit", 1, Direct, "", 0, 0}, {"fragmentation_flag", 1, Direct, "", 0, 0},
    {"number_of_slots", 4, Switch, "fragmentation_flag", 1, 0}, {"frame_countdown", 2, Direct, "", 0, 0},
    {"dst_address_type", 2, Direct, "", 0, 0}, {"dst_address", 24, SwitchNot, "dst_address_type", 2, 0},
    {"src_address_type", 2, Direct, "", 0, 0}, {"src_address", 24, SwitchNot, "src_address_type", 2, 0}, {"mcc", 10, Direct, "", 0, 0},
    {"mnc", 14, Direct, "", 0, 0}, {"message_type", 5, Direct, "", 0, 0},
};
static const Rule kSysinfo[] = {
    {"main_carrier", 12, Direct, "", 0, 0}, {"frequency_band", 4, Direct, "", 0, 0}, {"offset", 2, Direct, "", 0, 0},
    {"duplex_spacing", 3, Direct, "", 0, 0}, {"reverse_operation", 1, Direct, "", 0, 0}, {"number_common_sc", 2, Direct, "", 0, 0},
    {"ms_txpwr_max_cell", 3, Direct, "", 0, 0}, {"rxlevel_access_min", 4, Direct, "", 0, 0}, {"access_parameter", 4, Direct, "", 0, 0},
    {"radio_downlink_timeout", 4, Direct, "", 0, 0}, {"hyperframe_or_key_flag", 1, Direct, "", 0, 0},
    {"hyperframe", 16, Switch, "hyperframe_or_key_flag", 0, 0}, {"cipher_key", 16, Switch, "hyperframe_or_key_flag", 1, 0},
    {"optional_field_flag", 2, Direct, "", 0, 0}, {"optional_value", 20, Switch, "optional_field_flag", 0, 0},
    {"optional_value", 20, Switch, "optional_field_flag", 1, 0}, {"optional_value", 20, Switch, "optional_field_flag", 2, 0},
    {"auth_required", 1, Switch, "optional_field_flag", 3, 0}, {"sec_class1", 1, Switch, "optional_field_flag", 3, 0},
    {"sec_class3", 1, Switch, "optional_field_flag", 3, 0}, {"optional_value", 17, Switch, "optional_field_flag", 3, 0},
    {"location_area", 14, Direct, "", 0, 0}, {"subscriber_class", 16, Direct, "", 0, 0}, {"registration_required", 1, Direct, "", 0, 0},
    {"deregistration_required", 1, Direct, "", 0, 0}, {"priority_cell", 1, Direct, "", 0, 0}, {"no_minimum_mode", 1, Direct, "", 0, 0},
    {"migration_supported", 1, Direct, "", 0, 0}, {"system_wide_services", 1, Direct, "", 0, 0}, {"voice_service", 1, Direct, "", 0, 0},
    {"circuit_data_service", 1, Direct, "", 0, 0}, {"reserved", 1, Direct, "", 0, 0}, {"sndcp_service", 1, Direct, "", 0, 0},
    {"air_interface_encryption", 1, Direct, "", 0, 0}, {"advanced_link", 1, Direct, "", 0, 0},
};
static const Rule kAccessDefine[] = {
    {"common_or_assigned", 1, Direct, "", 0, 0}, {"access_code", 2, Direct, "", 0, 0}, {"imm", 4, Direct, "", 0, 0},
    {"wt", 4, Direct, "", 0, 0}, {"nu", 4, Direct, "", 0, 0}, {"frame_length_factor", 1, Direct, "", 0, 0},
    {"timeslot_pointer", 4, Direct, "", 0, 0}, {"minimum_priority", 3, Direct, "", 0, 0}, {"optional_field_flag", 2, Direct, "", 0, 0},
    {"subscriber_class", 16, Switch, "optional_field_flag", 1, 0}, {"gssi", 24, Switch, "optional_field_flag", 2, 0},
    {"filler_bits", 3, Direct, "", 0, 0},
};
static const Rule kMacResource[] = {
    {"fill_bit", 1, Direct, "", 0, 0}, {"position_of_grant", 1, Direct, "", 0, 0}, {"encryption_mode", 2, Direct, "", 0, 0},
    {"random_access_flag", 1, Direct, "", 0, 0}, {"length_indication", 6, Direct, "", 0, 0}, {"address_type", 3, Direct, "", 0, 0},
    {"ssi", 24, Switch, "address_type", 1, 0}, {"event_label", 10, Switch, "address_type", 2, 0},
    {"ussi", 24, Switch, "address_type", 3, 0}, {"smi", 24, Switch, "address_type", 4, 0}, {"ssi", 24, Switch, "address_type", 5, 0},
    {"event_label", 10, Switch, "address_type", 5, 0}, {"ssi", 24, Switch, "address_type", 6, 0},
    {"usage", 6, Switch, "address_type", 6, 0}, {"smi", 24, Switch, "address_type", 7, 0},
    {"event_label", 10, Switch, "address_type", 7, 0}, {"p", 1, Presence, "", 0, 1}, {"power_control_element", 4, Direct, "", 0, 0},
    {"p", 1, Presence, "", 0, 1}, {"slot_granting_element", 8, Direct, "", 0, 0},
};
static const Rule kMacEnd[] = {
    {"fill_bit", 1, Direct, "", 0, 0}, {"position_of_grant", 1, Direct, "", 0, 0}, {"length_indication", 6, Direct, "", 0, 0},
    {"p", 1, Presence, "", 0, 1}, {"slot_granting_element", 8, Direct, "", 0, 0},
};
static const Rule kChannelAllocation[] = {
    {"channel_allocation_flag", 1, Options, "", 0, 0}, {"allocation_type", 2, Direct, "", 0, 0}, {"timeslot_assigned", 4, Direct, "", 0, 0},
    {"uplink_downlink_assigned", 2, Direct, "", 0, 0}, {"clch_permission", 1, Direct, "", 0, 0}, {"cell_change_flag", 1, Direct, "", 0, 0},
    {"carrier_number", 12, Direct, "", 0, 0}, {"p", 1, Presence, "", 0, 4}, {"ext_frequency_band", 4, Direct, "", 0, 0},
    {"ext_offset", 2, Direct, "", 0, 0}, {"ext_duplex_spacing", 3, Direct, "", 0, 0}, {"ext_reverse_operation", 1, Direct, "", 0, 0},
    {"monitoring_pattern", 2, Direct, "", 0, 0}, {"frame18_monitoring_pattern", 2, Switch, "monitoring_pattern", 0, 0},
    {"_", 0, JumpNot, "uplink_downlink_assigned", 0, 99},
};
static const Rule kDmacData[] = {
    {"fill_bit", 1, Direct, "", 0, 0}, {"second_half_slot_stolen", 1, Direct, "", 0, 0}, {"fragmentation_flag", 1, Direct, "", 0, 0},
    {"null_pdu", 1, Direct, "", 0, 0}, {"frame_countdown", 2, Direct, "", 0, 0}, {"air_interface_encryption", 2, Direct, "", 0, 0},
    {"dst_address_type", 2, Direct, "", 0, 0}, {"dst_address", 24, SwitchNot, "dst_address_type", 2, 0},
    {"src_address_type", 2, Direct, "", 0, 0}, {"src_address", 24, SwitchNot, "src_address_type", 2, 0}, {"mcc", 10, Direct, "", 0, 0},
    {"mnc", 14, Direct, "", 0, 0}, {"message_type", 5, Direct, "", 0, 0},
};
static const Rule kDSetup[] = {
    {"call_id", 14, Direct, "", 0, 0}, {"call_timeout", 4, Direct, "", 0, 0}, {"hook_method", 1, Direct, "", 0, 0},
    {"simplex_duplex", 1, Direct, "", 0, 0}, {"circuit_mode_type", 3, Direct, "", 0, 0}, {"encryption_flag", 1, Direct, "", 0, 0},
    {"communication_type", 2, Direct, "", 0, 0}, {"slots_per_frame", 2, SwitchNot, "circuit_mode_type", 0, 0},
    {"speech_service", 2, Switch, "circuit_mode_type", 0, 0}, {"transmission_grant", 2, Direct, "", 0, 0},
    {"transmission_request_permission", 1, Direct, "", 0, 0}, {"call_priority", 4, Direct, "", 0, 0}, {"opt", 1, Options, "", 0, 0},
    {"p", 1, Presence, "", 0, 1}, {"notification_indicator", 6, Direct, "", 0, 0}, {"p", 1, Presence, "", 0, 1},
    {"temporary_address", 24, Direct, "", 0, 0}, {"p", 1, Presence, "", 0, 3}, {"calling_party_type", 2, Direct, "", 0, 0},
    {"calling_party_ssi", 24, Direct, "", 0, 0}, {"calling_party_ext", 24, Switch, "calling_party_type", 2, 0}, {"more", 1, More, "", 0, 0},
};
static const Rule kDConnect[] = {
    {"call_id", 14, Direct, "", 0, 0}, {"call_timeout", 4, Direct, "", 0, 0}, {"hook_method", 1, Direct, "", 0, 0},
    {"simplex_duplex", 1, Direct, "", 0, 0}, {"transmission_grant", 2, Direct, "", 0, 0},
    {"transmission_request_permission", 1, Direct, "", 0, 0}, {"call_ownership", 1, Direct, "", 0, 0}, {"opt", 1, Options, "", 0, 0},
    {"p", 1, Presence, "", 0, 1}, {"call_priority", 4, Direct, "", 0, 0}, {"p", 1, Presence, "", 0, 5},
    {"circuit_mode_type", 3, Direct, "", 0, 0}, {"encryption_flag", 1, Direct, "", 0, 0}, {"communication_type", 2, Direct, "", 0, 0},
    {"slots_per_frame", 2, SwitchNot, "circuit_mode_type", 0, 0}, {"speech_service", 2, Switch, "circuit_mode_type", 0, 0},
    {"p", 1, Presence, "", 0, 1}, {"temporary_address", 24, Direct, "", 0, 0}, {"p", 1, Presence, "", 0, 1},
    {"notification_indicator", 6, Direct, "", 0, 0}, {"more", 1, More, "", 0, 0},
};
static const Rule kDTxGranted[] = {
    {"call_id", 14, Direct, "", 0, 0}, {"transmission_grant", 2, Direct, "", 0, 0},
    {"transmission_request_permission", 1, Direct, "", 0, 0}, {"encryption_control", 1, Direct, "", 0, 0},
    {"reserved", 1, Direct, "", 0, 0}, {"opt", 1, Options, "", 0, 0}, {"p", 1, Presence, "", 0, 1},
    {"notification_indicator", 6, Direct, "", 0, 0}, {"p", 1, Presence, "", 0, 3}, {"transmitting_party_type", 2, Direct, "", 0, 0},
    {"transmitting_party_ssi", 24, Direct, "", 0, 0}, {"transmitting_party_ext", 24, Switch, "transmitting_party_type", 2, 0},
    {"more", 1, More, "", 0, 0},
};
static const Rule kDTxCeased[] = {
    {"call_id", 14, Direct, "", 0, 0}, {"transmission_request_permission", 1, Direct, "", 0, 0}, {"opt", 1, Options, "", 0, 0},
    {"p", 1, Presence, "", 0, 1}, {"notification_indicator", 6, Direct, "", 0, 0}, {"more", 1, More, "", 0, 0},
};
static const Rule kDRelease[] = {
    {"call_id", 14, Direct, "", 0, 0}, {"disconnect_cause", 5, Direct, "", 0, 0}, {"opt", 1, Options, "", 0, 0},
    {"p", 1, Presence, "", 0, 1}, {"notification_indicator", 6, Direct, "", 0, 0}, {"more", 1, More, "", 0, 0},
};
static const Rule kDSdsData[] = {
    {"calling_party_type", 2, Direct, "", 0, 0}, {"calling_party_ssi", 24, Direct, "", 0, 0},
    {"calling_party_ext", 24, Switch, "calling_party_type", 2, 0}, {"short_data_type", 2, Direct, "", 0, 0},
    {"udata16", 16, Switch, "short_data_type", 0, 0}, {"udata32", 32, Switch, "short_data_type", 1, 0},
    {"udata64a", 32, Switch, "short_data_type", 2, 0}, {"udata64b", 32, Switch, "short_data_type", 2, 0},
    {"udata_length", 11, Switch, "short_data_type", 3, 0},
};
static const Rule kSdsSimpleText[] = {
    {"timestamp_used", 1, Direct, "", 0, 0}, {"text_coding_scheme", 7, Direct, "", 0, 0},
    {"timeframe_type", 2, Switch, "timestamp_used", 1, 0}, {"reserved", 2, Switch, "timestamp_used", 1, 0},
    {"month", 4, Switch, "timestamp_used", 1, 0}, {"day", 5, Switch, "timestamp_used", 1, 0}, {"hour", 5, Switch, "timestamp_used", 1, 0},
    {"minute", 6, Switch, "timestamp_used", 1, 0},
};

// ------------------------------------------------------------------------------------------------ names

static const char* const kMle[8] = {"0", "MM", "CMCE", "reserved", "SNDCP", "MLE", "TETRA-mgmt", "testing"};
static const char* const kLlc[8] = {"BL-ADATA", "BL-DATA", "BL-UDATA", "BL-ACK", "BL-ADATA+FCS", "BL-DATA+FCS", "BL-UDATA+FCS", "BL-ACK+FCS"};
static const char* const kCmce[17] = {"D-ALERT", "D-CALL-PROCEEDING", "D-CONNECT", "D-CONNECT-ACK", "D-DISCONNECT", "D-INFO", "D-RELEASE",
                                      "D-SETUP", "D-STATUS", "D-TX-CEASED", "D-TX-CONTINUE", "D-TX-GRANTED", "D-TX-WAIT", "D-TX-INTERRUPT",
                                      "D-CALL-RESTORE", "D-SDS-DATA", "D-FACILITY"};
static const char* const kDmo[19] = {"DM-RESERVED", "DM-SETUP", "DM-SETUP PRES", "DM-CONNECT", "DM-DISCONNECT", "DM-CONNECT ACK", "DM-OCCUPIED",
                                     "DM-RELEASE", "DM-TX CEASED", "DM-TX REQUEST", "DM-TX ACCEPT", "DM-PREEMPT", "DM-PRE ACCEPT", "DM-REJECT",
                                     "DM-INFO", "DM-SDS UDATA", "DM-SDS DATA", "DM-SDS ACK", "DM-GW-AVAILABLE"};

const char* communicationType(int64_t v, const char* missing) {
    static const char* const names[4] = {"point-to-point", "point-to-multipoint (group)", "point-to-multipoint ack", "broadcast"};
    return v >= 0 && v < 4 ? names[v] : missing;
}

std::string dmoMessage(int64_t type) { return type >= 0 && type < 19 ? kDmo[type] : ""; }

int64_t bandFrequency(int64_t band, int64_t carrier, int64_t offset) {
    static const int kOffset[4] = {0, 6250, -6250, 12500};
    return band * 100000000 + carrier * 25000 + kOffset[offset & 3];
}

// ------------------------------------------------------------------------------------------------ parser

int64_t bitsToInt(const Bits& b, size_t offset, size_t n) {
    int64_t v = 0;
    for (size_t i = offset, e = std::min(b.size(), offset + std::min<size_t>(n, 62)); i < e; ++i) v = (v << 1) | b[i];
    return v;
}

template <size_t N>
static size_t parse(const Bits& bits, size_t off, const Rule (&rules)[N], Fields& out) {
    int skip = 0;
    for (const Rule& r : rules) {
        if (off >= bits.size()) {
            out.setDefault("out_of_buffer", 1);
            return off;
        }
        if (skip) {
            --skip;
            continue;
        }
        const int64_t value = bitsToInt(bits, off, r.n);
        const bool match = *r.cond && out.get(r.cond) == r.val;
        bool store = false;
        switch (r.kind) {
            case Direct: store = true; break;
            case Options:
                off += r.n;
                if (!value) return off;
                break;
            case Presence:
                off += r.n;
                if (!value) skip = r.skip;
                break;
            case More: return off + r.n;
            case Switch: store = match; break;
            case SwitchNot: store = !match; break;
            case JumpNot:
                if (!match) skip = r.skip;
                break;
        }
        if (store) {
            if (std::string_view(r.name) != "reserved") out.set(r.name, value);
            off += r.n;
        }
    }
    return off;
}

// Length of [start, end) without the fill bits (a 1 followed by zeros).  Negative if the range is.
static int64_t stripFill(const Bits& bits, size_t start, size_t end) {
    int64_t pos = static_cast<int64_t>(end) - 1;
    while (pos > static_cast<int64_t>(start) && !bits[static_cast<size_t>(pos)]) --pos;
    return pos - static_cast<int64_t>(start);
}

static bool fcsOk(const Bits& bits, size_t off) {
    uint32_t r = 0xFFFFFFFF;
    for (size_t i = off; i < bits.size(); ++i) {
        const uint32_t x = bits[i] ^ (r & 1);
        r >>= 1;
        if (x) r ^= 0xEDB88320u;
    }
    return r == 0xDEBB20E3u;
}

static Bits slice(const Bits& b, size_t from, size_t to) {
    to = std::min(to, b.size());
    return from < to ? Bits(b.begin() + static_cast<std::ptrdiff_t>(from), b.begin() + static_cast<std::ptrdiff_t>(to)) : Bits();
}

Fields MacParser::syncPdu(const Bits& bits) {
    Fields f;
    const int64_t code = bitsToInt(bits, 0, 4);
    f.set("system_code", code);
    if (code < 8) {
        parse(bits, 4, kSyncTmo, f);
        f.setText("mode", "TMO");
    } else {
        f.setText("mode", "DMO");
        f.set("sync_pdu_type", bitsToInt(bits, 4, 2));
        if (!f.get("sync_pdu_type")) parse(bits, 6, kDmacSyncSchS, f);
        if (f.get("air_interface_encryption")) {   // the 39 reserved bits are then: time variant parameter (29), reserved (1), ...
            f.set("ksg", bitsToInt(bits, 51, 4));
            f.set("key_number", bitsToInt(bits, 55, 5) + 1);
        }
    }
    return f;
}

Fields MacParser::dmoSyncHalf(const Bits& bits, const Fields& sync) {
    Fields f;
    if (sync.has("sync_pdu_type") && !sync.get("sync_pdu_type")) parse(bits, 0, kDmacSyncSchH, f);
    return f;
}

Aach MacParser::aach(const Bits& bits, int frame) {
    Aach a;
    a.header = static_cast<int>(bitsToInt(bits, 0, 2));
    a.field1 = static_cast<int>(bitsToInt(bits, 2, 6));
    a.field2 = static_cast<int>(bitsToInt(bits, 8, 6));
    if (frame != 18 && a.header)
        a.channel = a.field1 == 0 ? "unallocated" : a.field1 == 1 ? "assigned" : a.field1 == 2 ? "common" : a.field1 == 3 ? "reserved" : "traffic";
    return a;
}

static void sds(const Bits& bits, Fields& f) {
    if (bits.size() < 8) return;
    const int64_t proto = bitsToInt(bits, 0, 8);
    f.set("sds_protocol", proto);
    size_t off = 8;
    if (proto > 127) {                             // SDS-TL: PDU type, then the transfer / report header
        const int64_t type = bitsToInt(bits, 8, 4);
        f.set("sds_tl_type", type);
        off = 12;
        if (type == 0) {                           // SDS-TRANSFER: delivery report request (2), service selection (1), S/F control (1), reference (8)
            f.set("message_reference", bitsToInt(bits, off + 4, 8));
            if (bitsToInt(bits, off + 3, 1)) return;                                // store-and-forward addressing not decoded
            off += 12;
        } else {
            if (type == 1) {                       // SDS-REPORT: ack (1), reserved (2), S/F (1), status (8), reference (8)
                f.set("delivery_status", bitsToInt(bits, off + 4, 8));
                f.set("message_reference", bitsToInt(bits, off + 12, 8));
            }
            return;
        }
    }
    if (proto != 2 && proto != 9 && proto != 0x82 && proto != 0x89) return;
    off = parse(bits, off, kSdsSimpleText, f);
    const int64_t scheme = f.get("text_coding_scheme");
    std::string text;
    if (scheme == 0) {                             // 7-bit packed (GSM alphabet, ASCII approximation)
        for (; off + 7 <= bits.size(); off += 7) {
            const int64_t c = bitsToInt(bits, off, 7);
            text += c >= 32 && c < 127 ? static_cast<char>(c) : '.';
        }
    } else {
        std::vector<uint8_t> data;
        for (; off + 8 <= bits.size(); off += 8) data.push_back(static_cast<uint8_t>(bitsToInt(bits, off, 8)));
        text = decodeText(static_cast<int>(scheme), data);
    }
    f.setText("sds_text", std::move(text));
}

std::string ksgName(int64_t ksg) {
    return ksg < 7 ? "TEA" + std::to_string(ksg + 1) : ksg > 7 ? "proprietary (KSG " + std::to_string(ksg) + ")" : "reserved (KSG 7)";
}

const char* dmoClass(int64_t state) {              // EN 300 396-6, table 4.2
    return state == 2 ? "2-A" : state == 3 ? "2-B" : state == 1 ? "2-C" : nullptr;
}

// Registration and key messages: only which encryption algorithm they name (EN 300 392-2 clause 16.9.2, TS 100 392-7 annex A).
static void mm(const Bits& bits, size_t off, Fields& f) {
    static const char* const kMm[16] = {"D-OTAR", "D-AUTHENTICATION", "D-CK-CHANGE-DEMAND", "D-DISABLE", "D-ENABLE", "D-LOCATION-UPDATE-ACCEPT",
                                        "D-LOCATION-UPDATE-COMMAND", "D-LOCATION-UPDATE-REJECT", nullptr, "D-LOCATION-UPDATE-PROCEEDING",
                                        "D-ATTACH-DETACH-GROUP-IDENTITY", "D-ATTACH-DETACH-GROUP-IDENTITY-ACK", "D-MM-STATUS", nullptr, nullptr,
                                        "MM-NOT-SUPPORTED"};
    auto u = [&](size_t at, size_t n) { return at + n <= bits.size() ? bitsToInt(bits, at, n) : 0; };                    // 0 if it is not there
    const int64_t type = u(off, 4);
    f.setText("mm", kMm[type & 15] ? kMm[type & 15] : "MM-" + std::to_string(type));
    off += 4;
    size_t at = 0;                                 // where the KSG number is
    bool params = false;                           // the security class and the key follow it
    if (type == 6 && u(off + 1, 1)) {              // group identity report (1), cipher control (1), ciphering parameters (10)
        at = off + 2, params = true;
    } else if (type == 7 && u(off + 8, 1)) {       // location update type (3), reject cause (5), cipher control (1), ciphering parameters (10)
        at = off + 9, params = true;
    } else if (type == 0 && u(off, 4) == 15) {     // keys for TEA5 to TEA7: CCKX provide, and NEWCELL-X with the DCK forwarding result first
        const int64_t ext = u(off + 4, 4);
        if (ext == 0 && u(off + 8, 1)) at = off + 9;
        else if (ext == 4 && u(off + 9, 1)) at = off + 10;
    } else if (type == 5 && u(off + 3, 1)) {       // accept type (3), O-bit, optional elements of fixed length, and then those with an identifier
        off += 4;
        for (size_t n : {24, 24, 16, 14, 6}) off += 1 + (u(off, 1) ? n : 0);
        while (u(off, 1)) {
            const size_t size = static_cast<size_t>(u(off + 5, 11)), body = off + 16;
            if (u(off + 1, 4) == 3) {              // security downlink: 5 flags, additional security (1), CK provision (1), KSG number
                if (size >= 11 && u(body + 5, 2) == 3) at = body + 7;
                break;
            }
            off = body + size;
        }
    }
    if (!at || at + (params ? 10 : 4) > bits.size()) return;
    f.set("ksg", bitsToInt(bits, at, 4));
    if (!params) return;
    f.set("security_class", bits[at + 4] ? 3 : 2);
    if (!bits[at + 4]) f.set("key_number", bitsToInt(bits, at + 5, 5) + 1);
}

static void mle(const Bits& bits, size_t off, Fields& f) {
    const int64_t proto = bitsToInt(bits, off, 3);
    off += 3;
    f.setText("mle_protocol", kMle[proto & 7]);
    if (proto == 1) mm(bits, off, f);
    if (proto != 2) return;
    const int64_t type = bitsToInt(bits, off, 5);
    off += 5;
    f.setText("cmce", type < 17 ? kCmce[type] : "CMCE-" + std::to_string(type));
    switch (type) {
        case 2: parse(bits, off, kDConnect, f); break;
        case 5: f.set("call_id", bitsToInt(bits, off, 14)); break;
        case 6: parse(bits, off, kDRelease, f); break;
        case 7: parse(bits, off, kDSetup, f); break;
        case 9: parse(bits, off, kDTxCeased, f); break;
        case 11: parse(bits, off, kDTxGranted, f); break;
        case 15:
            off = parse(bits, off, kDSdsData, f);
            if (f.has("udata_length")) sds(slice(bits, off, off + static_cast<size_t>(f.get("udata_length"))), f);
            break;
        default: break;
    }
}

static void llc(const Bits& bits, size_t off, Fields& f) {
    const int64_t type = bitsToInt(bits, off, 4);
    off += 4;
    if (type > 7) {
        f.setText("llc_pdu", std::to_string(type));
        f.set("unknown_data", 1);
        return;
    }
    f.setText("llc_pdu", kLlc[type]);
    off += (type & 3) == 0 ? 2 : (type & 3) == 2 ? 0 : 1;
    if (type >= 4 && !fcsOk(bits, off)) {
        f.set("unknown_data", 1);
        f.setText("fcs", "bad");
        return;
    }
    mle(type >= 4 ? slice(bits, 0, bits.size() - std::min<size_t>(32, bits.size())) : bits, off, f);
}

std::vector<Fields> MacParser::tmoMac(const Bits& bits, int timeslot) {
    static const char* const kMac[4] = {"MAC-RESOURCE", "MAC-FRAG/END", "MAC-BROADCAST", "MAC-U-SIGNAL"};
    std::vector<Fields> pdus;
    size_t block = 0;
    for (int k = 0; k < 5; ++k) {
        Fields f;
        f.set("timeslot", timeslot);
        size_t off = block + 2;
        const int64_t type = bitsToInt(bits, block, 2);
        f.setText("mac_pdu", kMac[type & 3]);
        bool end = false;
        if (type == 2) {                           // broadcast
            const int64_t sub = bitsToInt(bits, off, 2);
            off += 2;
            f.set("broadcast_type", sub);
            if (sub == 0) {
                block = parse(bits, off, kSysinfo, f);
                f.set("dl_frequency", bandFrequency(f.get("frequency_band"), f.get("main_carrier"), f.get("offset")));
            } else if (sub == 1) {
                block = parse(bits, off, kAccessDefine, f);
            } else {
                end = true;
            }
        } else if (type == 0) {
            resource(bits, off, f, timeslot);
            block += static_cast<size_t>(f.get("length_indication")) * 8;
        } else if (type == 3) {
            end = true;
            if (bits.size() == 124) f.set("second_half_slot_stolen", bitsToInt(bits, off, 1));
        } else if (!bitsToInt(bits, off, 1)) {
            f.setText("mac_pdu", "MAC-FRAG");
            fragment(bits, off + 1, f, timeslot);
            end = true;
        } else {
            f.setText("mac_pdu", "MAC-END");
            macEnd(bits, off + 1, f, timeslot);
            block += static_cast<size_t>(f.get("length_indication")) * 8;
        }
        if (f.has("null_pdu") || f.has("out_of_buffer")) end = true;
        else pdus.push_back(std::move(f));
        if (end || block + 16 >= bits.size()) break;
    }
    return pdus;
}

void MacParser::resource(const Bits& bits, size_t off, Fields& f, int timeslot) {
    const size_t start = off - 2;
    off = parse(bits, off, kMacResource, f);
    const int64_t li = f.get("length_indication");
    f.setBool("half_slot_stolen", li == 62 || li == 63);
    if ((li > 58 && li < 62) || li == 0 || !f.get("address_type")) {
        f.set("null_pdu", 1);
        return;
    }
    if (f.get("encryption_mode")) {
        f.setBool("encrypted", true);
        return;
    }
    off = parse(bits, off, kChannelAllocation, f);
    if (li != 63) {
        size_t end = std::min(start + static_cast<size_t>(li) * 8, bits.size());
        if (f.get("fill_bit")) end = off + static_cast<size_t>(std::max<int64_t>(stripFill(bits, off, end), 0));
        llc(slice(bits, 0, end), off, f);
        return;
    }
    int64_t real = std::min(li * 8 - static_cast<int64_t>(off - start), static_cast<int64_t>(bits.size()) - static_cast<int64_t>(off));
    if (real >= 0 && f.get("fill_bit")) real = stripFill(bits, off, off + static_cast<size_t>(real));
    if (real >= 0) {
        frag_[(timeslot - 1) & 3] = {true, slice(bits, off, off + static_cast<size_t>(real)), f};
        f.set("fragmented_start", 1);
    } else {
        f.set("unknown_data", 1);
    }
}

void MacParser::fragment(const Bits& bits, size_t off, Fields& f, int timeslot) {
    Pending& p = frag_[(timeslot - 1) & 3];
    if (!p.used) {
        f.set("null_pdu", 1);
        return;
    }
    const bool fill = bitsToInt(bits, off, 1);
    ++off;
    const int64_t real = fill ? stripFill(bits, off, bits.size()) : static_cast<int64_t>(bits.size()) - static_cast<int64_t>(off);
    if (real < 0) return;
    const Bits more = slice(bits, off, off + static_cast<size_t>(real));
    if (p.bits.size() + more.size() > kMaxFragment) p = Pending();
    else p.bits.insert(p.bits.end(), more.begin(), more.end());
}

void MacParser::macEnd(const Bits& bits, size_t off, Fields& f, int timeslot) {
    const size_t start = off - 3;
    off = parse(bits, off, kMacEnd, f);
    Pending& p = frag_[(timeslot - 1) & 3];
    if (!p.used) {
        f.set("null_pdu", 1);
        return;
    }
    off = parse(bits, off, kChannelAllocation, f);
    const int64_t li = f.get("length_indication");
    if (li > 58) {
        f.set("null_pdu", 1);
        return;
    }
    const size_t end = std::min(start + static_cast<size_t>(li) * 8, bits.size());
    const int64_t real = f.get("fill_bit") ? stripFill(bits, off, end) : static_cast<int64_t>(end) - static_cast<int64_t>(off);
    if (real < 0) {
        f.set("unknown_data", 1);
        return;
    }
    const Bits more = slice(bits, off, off + static_cast<size_t>(real));
    Bits full = std::move(p.bits);
    full.insert(full.end(), more.begin(), more.end());
    for (const char* k : {"encryption_mode", "address_type", "ssi", "ussi", "smi", "event_label"})
        if (p.head.has(k)) f.set(k, p.head.get(k));
    p = Pending();
    f.set("defragmented", static_cast<int64_t>(full.size()));
    llc(full, 0, f);
}

Fields MacParser::dmoMac(const Bits& bits, int timeslot) {
    static const char* const kMac[4] = {"DMAC-DATA", "DMAC-FRAG/END", "reserved", "DMAC-U-SIGNAL"};
    Fields f;
    f.set("timeslot", timeslot);
    const int64_t type = bitsToInt(bits, 0, 2);
    f.setText("mac_pdu", kMac[type & 3]);
    if (type == 0) {
        parse(bits, 2, kDmacData, f);
        if (const auto m = f.opt("message_type")) {
            const std::string name = dmoMessage(*m);
            f.setText("message", name.empty() ? "type " + std::to_string(*m) : name);
        }
    }
    return f;
}

}  // namespace sdr::tetra
