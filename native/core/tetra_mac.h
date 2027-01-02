// Table-driven TETRA MAC / LLC / MLE / CMCE parsing (downlink) and the DMO synchronisation PDUs: port of tetra_sdr/mac.py (web-sdr).
#pragma once
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "json.h"
#include "tetra_coding.h"

namespace sdr::tetra {

// What a PDU says, in the order it was read.  The keys are string literals.
class Fields {
public:
    void set(const char* key, int64_t v) { slot(key) = {key, Int, v, {}}; }
    void setBool(const char* key, bool v) { slot(key) = {key, Bool, v, {}}; }
    void setText(const char* key, std::string v) { slot(key) = {key, Text, 0, std::move(v)}; }
    void setDefault(const char* key, int64_t v) { if (!has(key)) set(key, v); }
    bool has(std::string_view key) const { return find(key) != nullptr; }
    int64_t get(std::string_view key, int64_t def = 0) const {
        const Item* i = find(key);
        return i ? i->num : def;
    }
    std::optional<int64_t> opt(std::string_view key) const {
        const Item* i = find(key);
        return i ? std::optional<int64_t>(i->num) : std::nullopt;
    }
    std::string text(std::string_view key) const {
        const Item* i = find(key);
        return i ? i->str : std::string();
    }
    std::string show(std::string_view key, const char* missing = "?") const {      // number for a message
        const Item* i = find(key);
        return i ? std::to_string(i->num) : missing;
    }
    void write(Json& j) const {
        for (const Item& i : items_) {
            if (i.kind == Text) j.add(i.key, i.str);
            else if (i.kind == Bool) j.add(i.key, i.num != 0);
            else j.add(i.key, i.num);
        }
    }

private:
    enum Kind { Int, Bool, Text };
    struct Item {
        const char* key;
        Kind kind;
        int64_t num;
        std::string str;
    };
    const Item* find(std::string_view key) const {
        for (const Item& i : items_)
            if (key == i.key) return &i;
        return nullptr;
    }
    Item& slot(const char* key) {
        for (Item& i : items_)
            if (std::string_view(key) == i.key) return i;
        items_.push_back({key, Int, 0, {}});
        return items_.back();
    }
    std::vector<Item> items_;                      // bounded by the number of different keys
};

int64_t bitsToInt(const Bits& b, size_t offset, size_t n);     // what is beyond the end is not there (shorter number)
int64_t bandFrequency(int64_t band, int64_t carrier, int64_t offset);
const char* communicationType(int64_t v, const char* missing);
std::string ksgName(int64_t ksg);                  // encryption algorithm: "TEA1" ... (TS 100 392-7, table A.73)
const char* dmoClass(int64_t state);               // security class of a direct mode transmission: "2-A" ...; null if it is clear
std::string dmoMessage(int64_t type);              // "DM-SETUP" ...; empty if unknown

struct Aach { int header = 0, field1 = 0, field2 = 0; const char* channel = "common"; };

class MacParser {
public:
    void reset() { *this = MacParser(); }
    static Fields syncPdu(const Bits& bits);
    static Fields dmoSyncHalf(const Bits& bits, const Fields& sync);
    static Aach aach(const Bits& bits, int frame);
    std::vector<Fields> tmoMac(const Bits& bits, int timeslot);
    static Fields dmoMac(const Bits& bits, int timeslot);

private:
    static constexpr size_t kMaxFragment = 8192;   // bits; a TM-SDU is much shorter
    void resource(const Bits& bits, size_t off, Fields& f, int timeslot);
    void fragment(const Bits& bits, size_t off, Fields& f, int timeslot);
    void macEnd(const Bits& bits, size_t off, Fields& f, int timeslot);
    struct Pending {
        bool used = false;
        Bits bits;
        Fields head;
    } frag_[4];                                    // per timeslot: MAC-RESOURCE start + MAC-FRAG / MAC-END
};

}  // namespace sdr::tetra
