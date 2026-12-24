// Minimal JSON writer: Json().add("type", "x").add("n", 3).str()
#pragma once
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <type_traits>

namespace sdr {

class Json {
public:
    static std::string quote(const std::string& s) {        // s is UTF-8
        std::string o = "\"";
        for (unsigned char c : s) {
            if (c == '"' || c == '\\') {
                o += '\\';
                o += static_cast<char>(c);
            } else if (c < 0x20) {
                char b[8];
                std::snprintf(b, sizeof b, "\\u%04x", c);
                o += b;
            } else {
                o += static_cast<char>(c);
            }
        }
        return o + "\"";
    }
    static std::string number(double v, int decimals) {     // NaN and infinities become null
        if (!(v > -1e300 && v < 1e300)) return "null";
        char b[340];
        std::snprintf(b, sizeof b, "%.*f", decimals, v);
        return b;
    }

    Json& raw(const char* key, const std::string& json) {   // json: an already formatted value
        if (body_.size() > 1) body_ += ',';
        body_ += quote(key) + ":" + json;
        return *this;
    }
    Json& add(const char* key, const std::string& v) { return raw(key, quote(v)); }
    Json& add(const char* key, const char* v) { return raw(key, quote(v)); }
    Json& add(const char* key, bool v) { return raw(key, v ? "true" : "false"); }
    template <class I, class = std::enable_if_t<std::is_integral_v<I> && !std::is_same_v<I, bool>>>
    Json& add(const char* key, I v) { return raw(key, std::to_string(v)); }
    Json& add(const char* key, double v, int decimals) { return raw(key, number(v, decimals)); }
    Json& null(const char* key) { return raw(key, "null"); }
    std::string str() const { return body_ + "}"; }

private:
    std::string body_ = "{";
};

}  // namespace sdr
