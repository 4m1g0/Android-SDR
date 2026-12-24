// Decoder of ISM sensors: the pulse detector, the slicers and the ~250 device files of rtl_433 (native/third_party/rtl_433),
// fed with complex floats and with JSON messages at the other end.  What rtl_433 does in rtl_433.c and r_api.c is done here.
//
// The signal goes through two receivers and the results are merged:
//   wide     the whole band at ~1 MS/s, the rate rtl_433 uses itself at 868 MHz: it sees everything, wherever the dongle is tuned.
//   narrow   ~250 kS/s around the centre, the rate rtl_433 uses at 433.92 MHz and the one its decoders were tuned with: a quarter of
//            the noise, so weak sensors near the centre are decoded too.
#include "ism.h"

#include <algorithm>
#include <complex>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <unordered_map>

#include "json.h"
#include "rtl433_compat.h"

extern "C" {
#include "baseband.h"
#include "bitbuffer.h"
#include "data.h"
#include "pulse_data.h"
#include "pulse_detect.h"
#include "pulse_detect_fsk.h"
#include "pulse_slicer.h"
#include "r_device.h"
#include "rtl_433_devices.h"
}

namespace sdr {
namespace {

constexpr size_t kBlock = 16384;            // samples of the wide receiver processed at a time, whatever the blocks of the caller are
constexpr double kWideRate = 1.0e6, kNarrowRate = 250e3;
constexpr float kMinLevelDb = -45, kMinSnrDb = 9;
constexpr double kRepeatS = 3, kReportS = 5;    // same data again: a repeat within kRepeatS of the last one, but reported every kReportS
constexpr double kSettleS = 0.3;            // an unknown train waits this long for the other receiver to decode it
constexpr int kUnknownPerSecond = 5;
constexpr size_t kMaxRemembered = 1000;

r_device* const kDevices[] = {
#define DECL(name) &name,
    DEVICES
#undef DECL
};
constexpr int kNumDevices = sizeof kDevices / sizeof *kDevices;

// ---------------------------------------------------------------------------------------------------------------- values

std::string utf8(const char* s) {           // anything that is not UTF-8 becomes '?': Java aborts on it
    std::string o;
    for (const auto* p = reinterpret_cast<const unsigned char*>(s ? s : ""); *p;) {
        const int n = *p < 0x80 ? 1 : *p >= 0xC2 && *p < 0xE0 ? 2 : *p >= 0xE0 && *p < 0xF0 ? 3 : *p >= 0xF0 && *p < 0xF5 ? 4 : 0;
        bool ok = n > 0;
        for (int i = 1; ok && i < n; ++i) ok = (p[i] & 0xC0) == 0x80;
        if (ok && n == 3) ok = !(p[0] == 0xE0 && p[1] < 0xA0) && !(p[0] == 0xED && p[1] >= 0xA0);
        if (ok && n == 4) ok = !(p[0] == 0xF0 && p[1] < 0x90) && !(p[0] == 0xF4 && p[1] >= 0x90);
        if (ok) o.append(reinterpret_cast<const char*>(p), n);
        else o += '?';
        p += ok ? n : 1;
    }
    return o;
}

// The shortest text that gives the same number.  rtl_433 computes most values in single precision: 21.3f is 21.3, not 21.29999924.
std::string number(double v) {
    if (!(std::fabs(v) < 1e300)) return "null";
    char b[40];
    if (static_cast<double>(static_cast<float>(v)) == v) {
        for (int p = 1; p <= 9; ++p) {
            std::snprintf(b, sizeof b, "%.*g", p, v);
            if (std::strtof(b, nullptr) == static_cast<float>(v)) break;
        }
        if (std::strpbrk(b, "en") == nullptr) return b;
    }
    if (std::fabs(v) >= 1e15) return Json::number(v, 0);
    std::string s = Json::number(v, 5);
    s.erase(s.find_last_not_of('0') + 1);
    if (s.back() == '.') s.pop_back();
    return s == "-0" ? "0" : s;
}

struct Field {
    std::string key, json, text;            // text: the value without quotes
    bool isNumber = false;
    double value = 0;
    int decimals = -1;                      // the ones rtl_433 prints, -1 = unknown
};

bool endsWith(const std::string& s, const char* tail) {
    const size_t n = std::strlen(tail);
    return s.size() > n && s.compare(s.size() - n, n, tail) == 0;
}

// Imperial units -> metric, as rtl_433 -C si.
void toMetric(Field& f) {
    static const struct { const char *from, *to; double factor, offset; } kUnits[] = {
        {"_F", "_C", 5 / 9.0, -32}, {"_mi_h", "_km_h", 1.609344, 0}, {"_inHg", "_hPa", 33.8638866667, 0}, {"_in_h", "_mm_h", 25.4, 0},
        {"_in", "_mm", 25.4, 0}, {"_PSI", "_kPa", 6.89475729, 0}, {"_gal", "_m3", 0.003785411784, 0}};
    for (const auto& u : kUnits)
        if (endsWith(f.key, u.from)) {
            f.key.replace(f.key.size() - std::strlen(u.from), std::string::npos, u.to);
            const double scale = std::strcmp(u.to, "_m3") ? 100 : 1000;
            f.value = std::round((f.value + u.offset) * u.factor * scale) / scale;
            f.json = f.text = number(f.value);
            f.decimals = scale == 100 ? 1 : 3;
            return;
        }
}

std::string json(data_type_t type, const data_value_t& v, int depth);

std::string jsonArray(const data_array_t* a, int depth) {
    std::string o = "[";
    for (int i = 0; a && i < a->num_values; ++i) {
        data_value_t v{};
        if (a->type == DATA_INT) v.v_int = static_cast<const int*>(a->values)[i];
        else if (a->type == DATA_DOUBLE) v.v_dbl = static_cast<const double*>(a->values)[i];
        else v.v_ptr = static_cast<void* const*>(a->values)[i];
        o += (i ? "," : "") + json(a->type, v, depth + 1);
    }
    return o + "]";
}

std::string json(data_type_t type, const data_value_t& v, int depth) {
    if (depth > 4) return "null";
    switch (type) {
    case DATA_INT: return std::to_string(v.v_int);
    case DATA_DOUBLE: return number(v.v_dbl);
    case DATA_STRING: return Json::quote(utf8(static_cast<const char*>(v.v_ptr)));
    case DATA_ARRAY: return jsonArray(static_cast<const data_array_t*>(v.v_ptr), depth);
    case DATA_DATA: {
        Json j;
        for (auto* d = static_cast<const data_t*>(v.v_ptr); d; d = d->next) j.raw(utf8(d->key).c_str(), json(d->type, d->value, depth + 1));
        return j.str();
    }
    default: return "null";
    }
}

Field makeField(const data_t* d) {
    Field f;
    f.key = utf8(d->key);
    f.json = json(d->type, d->value, 0);
    f.text = d->type == DATA_STRING ? utf8(static_cast<const char*>(d->value.v_ptr)) : f.json;
    if (d->type == DATA_INT || d->type == DATA_DOUBLE) {
        f.isNumber = true;
        f.value = d->type == DATA_INT ? d->value.v_int : d->value.v_dbl;
        if (const char* p = d->format ? std::strstr(d->format, "%.") : nullptr) f.decimals = d->type == DATA_DOUBLE ? std::atoi(p + 2) : -1;
        toMetric(f);
    }
    return f;
}

// --------------------------------------------------------------------------------------------------------------- summary

// "21.3 °C  45 %  battery low": what a person wants to read; the rest is in the fields.
std::string summarize(const std::vector<Field>& fields) {
    static const struct { const char *suffix, *unit; } kUnits[] = {
        {"_C", " °C"}, {"_km_h", " km/h"}, {"_m_s", " m/s"}, {"_mm_h", " mm/h"}, {"_mm", " mm"}, {"_hPa", " hPa"}, {"_kPa", " kPa"},
        {"_kWh", " kWh"}, {"_mV", " mV"}, {"_VA", " VA"}, {"_V", " V"}, {"_A", " A"}, {"_W", " W"}, {"_klx", " klx"}, {"_lux", " lx"},
        {"_deg", "°"}, {"_ppm", " ppm"}, {"_ppb", " ppb"}, {"_ug_m3", " µg/m³"}, {"_cm", " cm"}, {"_km", " km"}, {"_m3", " m³"},
        {"_Hz", " Hz"}, {"_pct", " %"}};
    static const std::set<std::string> kPlain = {       // the unit says what it is
        "temperature_C", "humidity", "pressure_hPa", "pressure_kPa", "power_W", "energy_kWh", "voltage_V", "current_A", "volume_m3",
        "light_lux", "light_klx", "co2_ppm", "moisture"};
    static const std::set<std::string> kSkip = {
        "model", "id", "channel", "mic", "subtype", "type", "raw", "payload", "data", "flags", "msg_type", "message_type", "seq", "sequence",
        "counter", "count", "test", "startup", "newbattery", "radio_clock", "battery_mV", "battery_raw", "supercap_V", "encrypted", "rolling",
        "extradata", "firmware", "version", "learn", "len", "msg", "repeat", "transmit", "status_hex", "telegram", "ad_raw", "boost", "time",
        "wind_dev_deg", "family", "device_type", "tristate", "raw_message", "msg_counter", "sequence_nr", "mac", "uptime_s"};
    static const std::map<std::string, std::string> kNames = {
        {"wind_avg", "wind"}, {"wind_max", "gust"}, {"wind_dir", "direction"}, {"uvi", "UV"}, {"uv", "UV"}, {"pm2_5", "PM2.5"},
        {"pm10", "PM10"}, {"estimated_pm10_0", "PM10"}, {"strike_count", "strikes"}, {"storm_dist", "storm"}, {"cmd", "command"}, {"lux", "light"}};
    static const std::set<std::string> kFlags = {        // only worth a word when they are set
        "tamper", "alarm", "alert", "pairing", "leaking", "leak", "leaknow", "detect_wet", "opened", "motion", "triggered", "rapid_change",
        "heartbeat", "is_raining", "button", "reed_open", "contact_open", "exception", "backflow", "rain_start", "active", "failed", "flame"};
    std::vector<std::string> parts;
    std::string battery;
    for (const Field& f : fields) {
        if (f.key == "battery_ok") {
            if (f.isNumber && f.value <= 0) battery = "battery low";
            else if (f.isNumber && f.value < 1) battery = "battery " + Json::number(f.value * 100, 0) + " %";
            continue;
        }
        if (kSkip.count(f.key) || f.json[0] == '[' || f.json[0] == '{' || f.text.empty() || f.text == "null" || f.text.size() > 32) continue;
        if (f.key.compare(0, 4, "unkn") == 0 || f.key == "nouse" || (f.key == "status" && f.isNumber) || f.key.compare(0, 5, "flags") == 0) continue;
        std::string name = f.key, unit = f.key == "humidity" || f.key == "moisture" ? " %" : "";
        for (const auto& u : kUnits)
            if (f.isNumber && unit.empty() && endsWith(f.key, u.suffix)) {
                unit = u.unit;
                name.resize(name.size() - std::strlen(u.suffix));
                break;
            }
        if (const auto it = kNames.find(name); it != kNames.end()) name = it->second;
        std::replace(name.begin(), name.end(), '_', ' ');
        if (f.isNumber && kFlags.count(f.key) && (f.value == 0 || f.value == 1)) {
            if (f.value == 1) parts.push_back(name);
            continue;
        }
        if (f.isNumber && f.value == 0 && unit.empty() && name != "UV" && name != "strikes") continue;
        std::string v = f.text;
        if (f.isNumber && f.value != std::floor(f.value)) v = Json::number(f.value, f.decimals >= 0 ? std::min(f.decimals, 3) : 2);
        else if (f.isNumber && f.decimals > 0) v = Json::number(f.value, std::min(f.decimals, 3));
        parts.push_back((kPlain.count(f.key) ? "" : name + " ") + v + unit);
    }
    if (parts.size() > 7) parts.resize(7);
    if (!battery.empty()) parts.push_back(battery);
    std::string o;
    for (const auto& p : parts) o += (o.empty() ? "" : "  ") + p;
    return o;
}

// --------------------------------------------------------------------------------------------------- analysis of a pulse train
// The guess of rtl_433's pulse_analyzer.c, that prints it and so could not be used as it is.

struct Bin {
    int count, mean, max;
    int64_t sum;
};

std::vector<Bin> widths(const int* v, unsigned n) {
    std::vector<Bin> h;
    const auto near = [](int a, int b) { return std::abs(a - b) < 0.2f * static_cast<float>(std::max(a, b)); };
    for (unsigned i = 0; i < n; ++i) {
        auto b = std::find_if(h.begin(), h.end(), [&](const Bin& x) { return near(v[i], x.mean); });
        if (b == h.end()) {
            if (h.size() < 16) h.push_back({1, v[i], v[i], v[i]});
            continue;
        }
        b->sum += v[i];
        b->mean = static_cast<int>(b->sum / ++b->count);
        b->max = std::max(b->max, v[i]);
    }
    for (size_t i = 0; i < h.size(); ++i)
        for (size_t k = i + 1; k < h.size();)
            if (near(h[i].mean, h[k].mean)) {
                h[i].count += h[k].count;
                h[i].sum += h[k].sum;
                h[i].mean = static_cast<int>(h[i].sum / h[i].count);
                h[i].max = std::max(h[i].max, h[k].max);
                h.erase(h.begin() + static_cast<long>(k));
            } else ++k;
    std::sort(h.begin(), h.end(), [](const Bin& a, const Bin& b) { return a.mean < b.mean; });
    if (h.size() > 1 && h[0].mean == 0) h.erase(h.begin());        // an FSK train may start with an empty pulse
    return h;
}

struct Guess {
    const char* name = "unknown";
    r_device dev{};
    std::vector<std::string> rows;
};

Guess guess(const pulse_data_t& p, bool fsk) {
    Guess g;
    const unsigned n = p.num_pulses;
    if (n < 2) return g;
    const auto us = [&](int samples) { return static_cast<float>(samples * 1e6 / p.sample_rate); };
    std::vector<int> period(n - 1);
    for (unsigned i = 0; i + 1 < n; ++i) period[i] = p.pulse[i] + p.gap[i];
    const auto pu = widths(p.pulse, n), ga = widths(p.gap, n - 1), pe = widths(period.data(), n - 1);
    r_device& d = g.dev;
    const auto pwm = [&](const char* name, int shorter, int longer) {
        g.name = name;
        d.modulation = fsk ? FSK_PULSE_PWM : OOK_PULSE_PWM;
        d.short_width = us(shorter), d.long_width = us(longer);
        d.tolerance = (d.long_width - d.short_width) * 0.4f;
        d.reset_limit = us(ga.back().max + 1);
    };
    const auto multiple = [&](const Bin& b, int k) { return std::abs(b.mean - k * pu[0].mean) <= pu[0].mean / 8; };
    if (pu.size() == 1 && ga.size() == 1) {
        g.name = "unmodulated";
    } else if (pu.size() == 1 && ga.size() > 1) {
        g.name = "PPM";
        d.modulation = OOK_PULSE_PPM;
        d.short_width = us(ga[0].mean), d.long_width = us(ga[1].mean);
        d.gap_limit = us(ga[1].max + 1), d.reset_limit = us(ga.back().max + 1);
    } else if (pu.size() == 2 && (ga.size() == 1 || (ga.size() == 2 && pe.size() == 1))) {
        pwm("PWM", pu[0].mean, pu[1].mean);
    } else if (pu.size() == 2 && ga.size() == 2 && pe.size() == 3) {
        g.name = "Manchester";
        d.modulation = fsk ? FSK_PULSE_MANCHESTER_ZEROBIT : OOK_PULSE_MANCHESTER_ZEROBIT;
        d.short_width = us(pu[0].mean), d.reset_limit = us(ga.back().max + 1);
    } else if (pu.size() == 2 && ga.size() >= 3) {
        pwm("PWM", pu[0].mean, pu[1].mean);
        d.gap_limit = us(ga[1].max + 1);
    } else if (pu.size() >= 3 && ga.size() >= 3 && multiple(pu[1], 2) && multiple(pu[2], 3) && multiple(ga[0], 1) && multiple(ga[1], 2) &&
               multiple(ga[2], 3)) {
        g.name = "NRZ";
        d.modulation = fsk ? FSK_PULSE_PCM : OOK_PULSE_PCM;
        d.short_width = d.long_width = us(pu[0].mean);
        d.reset_limit = d.short_width * 1024;
    } else if (pu.size() == 3) {
        size_t rare = 0;
        for (size_t i = 1; i < 3; ++i)
            if (pu[i].count < pu[rare].count) rare = i;
        pwm("PWM", pu[rare == 0 ? 1 : 0].mean, pu[rare == 2 ? 1 : 2].mean);
        d.sync_width = us(pu[rare].mean);
    }
    return g;
}

int keepRows(r_device* d, bitbuffer_t* b) {        // the decode function of the guessed protocol
    auto& rows = *static_cast<std::vector<std::string>*>(d->decode_ctx);
    static const char kHex[] = "0123456789abcdef";
    for (int r = 0; r < b->num_rows && rows.size() < 12; ++r) {
        const unsigned bits = std::min<unsigned>(b->bits_per_row[r], 512);
        if (!bits) continue;
        std::string s = "{" + std::to_string(b->bits_per_row[r]) + "}";
        for (unsigned i = 0; i < (bits + 3) / 4; ++i) s += kHex[b->bb[r][i / 2] >> (i % 2 ? 0 : 4) & 15];
        rows.push_back(s);
    }
    return 0;
}

// -------------------------------------------------------------------------------------------------------------- receiver

// Frequency estimate of rtl_433 (32767 = pi per sample) -> radians per sample.  Its fast atan2 is wrong by up to 4 degrees, 11 kHz at
// 1 MS/s: this undoes the approximation, that is exact in the other direction.
double radians(double estimate) {
    const double a = std::min(std::abs(estimate) / 32767, 1.0) * 4;        // in units of pi / 4
    const double th = a <= 2 ? std::atan2(a, 2 - a) : std::atan2(4 - a, 2 - a);
    return estimate < 0 ? -th : th;
}

struct Event {
    const r_device* dev;
    std::vector<Field> fields;
};

struct SliceJob {
    const pulse_data_t* pulses;
    r_device* dev;
    int events;
};

void slice(void* arg) {
    auto& j = *static_cast<SliceJob*>(arg);
    switch (j.dev->modulation) {
    case OOK_PULSE_PCM:
    case FSK_PULSE_PCM: j.events = pulse_slicer_pcm(j.pulses, j.dev); break;
    case OOK_PULSE_PPM: j.events = pulse_slicer_ppm(j.pulses, j.dev); break;
    case OOK_PULSE_PWM:
    case FSK_PULSE_PWM: j.events = pulse_slicer_pwm(j.pulses, j.dev); break;
    case OOK_PULSE_MANCHESTER_ZEROBIT:
    case FSK_PULSE_MANCHESTER_ZEROBIT: j.events = pulse_slicer_manchester_zerobit(j.pulses, j.dev); break;
    case OOK_PULSE_PIWM_RAW: j.events = pulse_slicer_piwm_raw(j.pulses, j.dev); break;
    case OOK_PULSE_PIWM_DC: j.events = pulse_slicer_piwm_dc(j.pulses, j.dev); break;
    case OOK_PULSE_DMC: j.events = pulse_slicer_dmc(j.pulses, j.dev); break;
    case OOK_PULSE_PWM_OSV1: j.events = pulse_slicer_osv1(j.pulses, j.dev); break;
    case OOK_PULSE_NRZS: j.events = pulse_slicer_nrzs(j.pulses, j.dev); break;
    default: break;
    }
}

void onData(r_device* d, data_t* data) noexcept {
    Event e{d, {}};
    for (const data_t* p = data; p; p = p->next) e.fields.push_back(makeField(p));
    data_free(data);
    static_cast<std::vector<Event>*>(d->output_ctx)->push_back(std::move(e));
}

void onLog(r_device*, int, data_t* data) { data_free(data); }

struct Package {
    bool fsk = false;
    const pulse_data_t* pulses = nullptr;
    double start = 0, end = 0;              // seconds from the first sample
    double freqHz = 0, rssiDb = 0, snrDb = 0;
    std::vector<Event> events;
};

// One chain of rtl_433: magnitude and frequency -> pulse detector -> every slicer and decoder.
class Receiver {
public:
    Receiver(double rate, double centerHz, const std::vector<int>& protocols)
        : rate_(rate), center_(centerHz), newFsk_(centerHz > 800e6), detect_(pulse_detect_create()),
          history_(size_t(1) << (rate > 500e3 ? 19 : 17)) {
        for (int number : protocols) {
            const r_device& proto = *kDevices[number - 1];
            Create c{&proto, nullptr};
            ism_guard([](void* a) {
                auto& c = *static_cast<Create*>(a);
                c.dev = c.proto->create_fn ? c.proto->create_fn(nullptr) : static_cast<r_device*>(std::malloc(sizeof(r_device)));
                if (c.dev && !c.proto->create_fn) *c.dev = *c.proto;
            }, &c);
            if (!c.dev) continue;
            c.dev->protocol_num = static_cast<unsigned>(number);
            c.dev->verbose = c.dev->verbose_bits = 0;
            c.dev->output_fn = onData;
            c.dev->log_fn = onLog;
            c.dev->output_ctx = &events_;
            devices_[c.dev->modulation >= FSK_DEMOD_MIN_VAL][c.dev->priority].push_back(c.dev);
        }
        if (detect_) pulse_detect_set_levels(detect_, 1, 0, kMinLevelDb, kMinSnrDb, 0);
    }
    ~Receiver() {
        for (auto& kind : devices_)
            for (auto& [priority, list] : kind)
                for (r_device* d : list) {
                    std::free(d->decode_ctx);
                    std::free(d);
                }
        pulse_detect_free(detect_);
    }
    Receiver(const Receiver&) = delete;
    Receiver& operator=(const Receiver&) = delete;

    // Calls sink(Package&) for every train of pulses that ends in the block.  Returns the mean magnitude in dBFS.
    template <class Sink>
    double process(const cf* x, size_t n, Sink&& sink) {
        if (!n || !detect_) return -200;
        iq_.resize(2 * n), mag_.resize(n), am_.resize(n), fm_.resize(n);
        const float* f = reinterpret_cast<const float*>(x);
        for (size_t i = 0; i < 2 * n; ++i) {
            const float v = f[i] * 32767.0f;
            iq_[i] = static_cast<int16_t>(v > 32767.0f ? 32767.0f : v > -32767.0f ? v : -32767.0f);      // NaN -> -32767
        }
        const double level = magnitude_est_cs16(iq_.data(), mag_.data(), static_cast<uint32_t>(n));
        baseband_low_pass_filter(&lowpass_, mag_.data(), am_.data(), static_cast<uint32_t>(n));
        baseband_demod_FM_cs16(&fmState_, iq_.data(), fm_.data(), n, static_cast<uint32_t>(rate_ + 0.5), newFsk_ ? 0.2f : 0.1f);
        for (size_t i = 0; i < n; ++i) {
            const size_t at = (position_ + i) % (history_.size() / 2) * 2;
            history_[at] = iq_[2 * i], history_[at + 1] = iq_[2 * i + 1];
        }
        while (const int type = pulse_detect_package(detect_, am_.data(), fm_.data(), static_cast<int>(n), static_cast<uint32_t>(rate_ + 0.5),
                                                     position_, &ook_, &fsk_, newFsk_ ? FSK_PULSE_DETECT_NEW : FSK_PULSE_DETECT_OLD))
            package(type == PULSE_DATA_FSK, sink);
        position_ += n;
        return level;
    }

private:
    struct Create {
        const r_device* proto;
        r_device* dev;
    };

    template <class Sink>
    void package(bool fsk, Sink&& sink) {
        const pulse_data_t& p = fsk ? fsk_ : ook_;
        Package k;
        k.fsk = fsk;
        k.pulses = &p;
        int64_t length = 0;
        for (unsigned i = 0; i < p.num_pulses; ++i) length += p.pulse[i] + (i + 1 < p.num_pulses ? p.gap[i] : 0);
        k.start = static_cast<double>(p.offset) / rate_;
        k.end = k.start + static_cast<double>(length) / rate_;
        k.freqHz = center_ + (fsk ? middle(static_cast<uint64_t>(length)) : carrier()) / (2 * kPi) * rate_;
        k.rssiDb = MAG_TO_DB(static_cast<float>(std::max(p.ook_high_estimate, 1)));
        k.snrDb = k.rssiDb - MAG_TO_DB(static_cast<float>(std::max(p.ook_low_estimate, 1)));
        int decoded = 0;
        events_.clear();
        for (auto& [priority, list] : devices_[fsk]) {
            if (decoded) break;                                         // the later ones only run if nobody knew the signal
            for (r_device* d : list) {
                SliceJob job{&p, d, 0};
                if (ism_guard(slice, &job)) decoded += job.events;
            }
        }
        k.events = std::move(events_);
        events_.clear();
        sink(k);
    }

    // Sum of the turns from each sample to the next, from sample `at` of the signal
    std::complex<double> turn(uint64_t at, uint64_t count) const {
        const uint64_t size = history_.size() / 2, newest = position_ + mag_.size();
        if (at + size < newest || at + count >= newest) return {};          // not in the history
        int64_t re = 0, im = 0;
        for (uint64_t j = at + 1; j <= at + count; ++j) {
            const int16_t *a = &history_[(j - 1) % size * 2], *b = &history_[j % size * 2];
            re += int64_t(a[0]) * b[0] + int64_t(a[1]) * b[1];
            im += int64_t(a[0]) * b[1] - int64_t(a[1]) * b[0];
        }
        return {static_cast<double>(re), static_cast<double>(im)};
    }

    // Frequency (radians per sample) inside the pulses of an OOK train.  The estimate of rtl_433 includes the noise after each pulse,
    // that pulls it tens of kHz to the centre.
    double carrier() const {
        uint64_t at = ook_.offset, count = 0;
        std::complex<double> sum;
        for (unsigned i = 0; i < ook_.num_pulses && count < 16384; ++i) {
            const auto width = static_cast<uint64_t>(std::max(ook_.pulse[i], 0));
            const uint64_t margin = std::min<uint64_t>(width / 3, 14), inside = std::min<uint64_t>(width - 2 * margin, 16384);
            if (const auto t = turn(at + margin, inside); t != 0.0) sum += t, count += inside;
            at += width + static_cast<uint64_t>(std::max(ook_.gap[i], 0));
        }
        return sum != 0.0 ? std::arg(sum) : radians(ook_.fsk_f1_est);
    }

    // Middle of the two tones (radians per sample) of an FSK train: the frequencies of pieces of 8 us, in two groups.  rtl_433 estimates
    // the tones from their extremes, tens of kHz off.
    double middle(uint64_t length) const {
        const uint64_t piece = std::max<uint64_t>(static_cast<uint64_t>(rate_ * 8e-6), 2);
        std::vector<double> f;
        for (uint64_t at = fsk_.offset; at + piece <= fsk_.offset + length && f.size() < 8192; at += piece)
            if (const auto t = turn(at, piece); t != 0.0) f.push_back(std::arg(t));
        if (f.empty()) return (radians(fsk_.fsk_f1_est) + radians(fsk_.fsk_f2_est)) / 2;
        double mid = 0;
        for (double v : f) mid += v / static_cast<double>(f.size());
        for (int round = 0; round < 8; ++round) {
            double sum[2] = {}, n[2] = {};
            for (double v : f) sum[v > mid] += v, ++n[v > mid];
            if (n[0] == 0 || n[1] == 0) break;
            mid = (sum[0] / n[0] + sum[1] / n[1]) / 2;
        }
        return mid;
    }

    double rate_, center_;
    bool newFsk_;
    pulse_detect_t* detect_;
    std::map<unsigned, std::vector<r_device*>> devices_[2];             // OOK and FSK, by priority
    std::vector<Event> events_;
    filter_state_t lowpass_{};
    demodfm_state_t fmState_{};
    std::vector<int16_t> iq_, am_, fm_;
    std::vector<int16_t> history_;                                      // the last ~0.25 s of I and Q
    std::vector<uint16_t> mag_;
    pulse_data_t ook_{}, fsk_{};
    uint64_t position_ = 0;
};

// --------------------------------------------------------------------------------------------------------------- decoder

class IsmDecoder final : public Decoder {
public:
    IsmDecoder() {
        baseband_init();
        ism_reset_statics();
        protocols_ = defaults();
    }

    void configure(double centerHz, double sampleRate) override {
        center_ = centerHz, fs_ = sampleRate;
        rebuild();
    }

    void process(const cf* iq, size_t n, double now, DecoderOutput& out) override {
        if (!wide_) return;
        in_ += n;
        base_ = now - static_cast<double>(in_) / fs_;
        if (decimate_ > 1) toWide_.process(iq, n, buf_);
        else buf_.insert(buf_.end(), iq, iq + n);
        size_t at = 0;
        for (; buf_.size() - at >= kBlock; at += kBlock) block(buf_.data() + at, out);
        buf_.erase(buf_.begin(), buf_.begin() + static_cast<long>(at));
    }

    bool set(const std::string& key, const std::string& value) override {
        if (key == "analyze") {
            if (value != "0" && value != "1") return false;
            analyze_ = value == "1";
            return true;
        }
        if (key != "protocols") return false;
        std::set<int> list;
        for (size_t i = 0; i < value.size();) {
            if (value[i] == ',' || value[i] == ' ') {
                ++i;
                continue;
            }
            int number = 0;
            const size_t from = i;
            for (; i < value.size() && value[i] >= '0' && value[i] <= '9' && i - from < 5; ++i) number = number * 10 + value[i] - '0';
            if (i == from || number < 1 || number > kNumDevices) return false;
            list.insert(number);
        }
        protocols_ = list.empty() ? defaults() : std::vector<int>(list.begin(), list.end());
        if (wide_) rebuild();
        return true;
    }

private:
    struct Unknown {
        double start, end;
        std::string json;
    };
    struct Seen {
        double last, reported;
    };

    static std::vector<int> defaults() {
        std::vector<int> v;
        for (int i = 0; i < kNumDevices; ++i)
            if (!kDevices[i]->disabled) v.push_back(i + 1);
        return v;
    }

    void rebuild() {
        wide_.reset(), narrow_.reset();
        buf_.clear();
        waiting_.clear(), decoded_.clear(), seen_.clear();
        in_ = blocks_ = 0;
        nextState_ = 0, credit_ = kUnknownPerSecond;
        std::fill(std::begin(quietest_), std::end(quietest_), kNoLevel);
        if (!(fs_ >= 100e3 && fs_ <= 20e6)) return;                     // rtl_433 needs 10 samples per pulse: nothing to do below this
        decimate_ = std::max(1, static_cast<int>(fs_ / kWideRate));
        rate_ = fs_ / decimate_;
        if (decimate_ > 1) toWide_ = Resampler<cf>(lowpassTaps(fs_, 0.42 * rate_, 0.58 * rate_, 50), 1, decimate_);
        wide_ = std::make_unique<Receiver>(rate_, center_, protocols_);
        const int m = static_cast<int>(rate_ / kNarrowRate + 0.5);
        if (m < 2) return;
        toNarrow_ = Resampler<cf>(lowpassTaps(rate_, 0.36 * rate_ / m, 0.64 * rate_ / m, 50), 1, m);
        narrow_ = std::make_unique<Receiver>(rate_ / m, center_, protocols_);
    }

    void block(const cf* x, DecoderOutput& out) {
        const double t = static_cast<double>(++blocks_ * kBlock) / rate_;       // signal time at the end of the block
        ism_set_clock(base_ + t);
        levelDb_ = wide_->process(x, kBlock, [&](Package& k) { package(k, 0, out); });
        if (narrow_) {
            slow_.clear();
            toNarrow_.process(x, kBlock, slow_);
            narrow_->process(slow_.data(), slow_.size(), [&](Package& k) { package(k, 1, out); });
        }
        quietest_[0] = std::min(quietest_[0], levelDb_);
        settle(t, out);
        if (t >= nextState_) {
            if (nextState_ > 0) state(t, out);
            for (int i = 3; i > 0; --i) quietest_[i] = quietest_[i - 1];
            quietest_[0] = kNoLevel;
            nextState_ = std::floor(t) + 1;
            credit_ = kUnknownPerSecond;
        }
    }

    void package(Package& k, int receiver, DecoderOutput& out) {
        ++packages_[receiver];
        pulses_[receiver] += k.pulses->num_pulses;
        if (!k.events.empty()) {
            decoded_.push_back({k.start, k.end});
            for (const Event& e : k.events) event(k, e, out);
        } else if (k.pulses->num_pulses >= PD_MIN_PULSES) {
            waiting_.push_back({k.start, k.end, analyze_ ? describe(k) : std::string()});
        }
    }

    void event(const Package& k, const Event& e, DecoderOutput& out) {
        std::string model = e.dev->name ? e.dev->name : "", id = "null", channel = "null", idText, channelText, fields;
        for (const Field& f : e.fields) {
            if (f.key == "model") model = f.text;
            else if (f.key == "id") id = f.json, idText = f.text;
            else if (f.key == "channel") channel = f.json, channelText = f.text;
            else fields += (fields.empty() ? "[" : ",[") + Json::quote(f.key) + "," + f.json + "]";
        }
        const std::string key = model + "|" + idText + "|" + channelText;
        const auto [it, fresh] = seen_.try_emplace(key + fields, Seen{k.start, k.start});
        Seen& s = it->second;
        const bool again = !fresh && k.start <= s.last;                 // the other receiver, or another row of the same train
        const bool repeat = !fresh && k.start - s.last <= kRepeatS && k.start - s.reported < kReportS;
        s.last = std::max(s.last, k.end);
        if (again || repeat) {
            repeats_ += !again;
            return;
        }
        s.reported = k.start;
        ++reported_;
        const std::string summary = summarize(e.fields);
        out.messages.push_back(Json().add("type", "device").add("t", base_ + k.start, 3).add("model", model).raw("id", id).raw("channel", channel)
                                   .add("protocol", e.dev->protocol_num).add("name", utf8(e.dev->name)).add("mod", k.fsk ? "FSK" : "OOK")
                                   .add("freq_hz", k.freqHz, 0).add("rssi_db", k.rssiDb, 1).add("snr_db", k.snrDb, 1).add("key", key)
                                   .add("summary", summary.empty() ? utf8(e.dev->name) : summary).raw("fields", "[" + fields + "]").str());
        if (seen_.size() > kMaxRemembered)
            for (auto i = seen_.begin(); i != seen_.end();) i = k.start - i->second.last > kRepeatS ? seen_.erase(i) : std::next(i);
        if (seen_.size() > 2 * kMaxRemembered) seen_.clear();
    }

    static std::string describe(const Package& k) {
        Guess g = guess(*k.pulses, k.fsk);
        if (g.dev.modulation) {
            pulse_data_t p = *k.pulses;
            p.gap[p.num_pulses - 1] = static_cast<int>(g.dev.reset_limit * 1e-6 * p.sample_rate) + 2;      // the train ends here
            g.dev.name = "guess";
            g.dev.decode_fn = keepRows;
            g.dev.decode_ctx = &g.rows;
            SliceJob job{&p, &g.dev, 0};
            ism_guard(slice, &job);
        }
        Json j;
        j.add("mod", k.fsk ? "FSK" : "OOK").add("freq_hz", k.freqHz, 0).add("rssi_db", k.rssiDb, 1).add("snr_db", k.snrDb, 1);
        j.add("pulses", k.pulses->num_pulses).add("duration_ms", (k.end - k.start) * 1e3, 1).add("guess", g.name);
        const auto width = [&](const char* key, float v) { v > 0 ? j.add(key, v, 0) : j.null(key); };
        width("short_us", g.dev.short_width), width("long_us", g.dev.long_width), width("gap_us", g.dev.gap_limit);
        width("reset_us", g.dev.reset_limit), width("sync_us", g.dev.sync_width);
        std::string rows;
        for (const auto& r : g.rows) rows += (rows.empty() ? "" : ",") + Json::quote(r);
        return j.raw("rows", "[" + rows + "]").str();
    }

    // Trains that nobody decoded: counted when the other receiver has had the time to decode or to report the same one.
    void settle(double t, DecoderOutput& out) {
        while (!waiting_.empty() && waiting_.front().end + kSettleS < t) {
            const Unknown u = std::move(waiting_.front());
            waiting_.pop_front();
            if (std::any_of(decoded_.begin(), decoded_.end(), [&](const auto& d) { return d.first < u.end && u.start < d.second; })) continue;
            decoded_.push_back({u.start, u.end});
            ++unknown_;
            if (u.json.empty()) continue;
            if (credit_ > 0) {
                --credit_;
                out.messages.push_back("{\"type\":\"unknown\",\"t\":" + Json::number(base_ + u.start, 3) + "," + u.json.substr(1));
            } else {
                ++dropped_;
            }
        }
        while (!decoded_.empty() && decoded_.front().second + 10 < t) decoded_.pop_front();
    }

    void state(double t, DecoderOutput& out) {
        // both receivers see the strong signals: the larger count is the closest to what is on the air
        out.messages.push_back(Json().add("type", "state").add("t", base_ + t, 3).add("noise_db", *std::min_element(std::begin(quietest_), std::end(quietest_)), 1).add("level_db", levelDb_, 1)
                                   .add("pulses", std::max(pulses_[0], pulses_[1])).add("packages", std::max(packages_[0], packages_[1]))
                                   .add("decoded", reported_).add("repeats", repeats_).add("unknown", unknown_).add("dropped", dropped_)
                                   .add("protocols", protocols_.size()).add("rate", rate_, 0).add("analyze", analyze_).str());
    }

    double center_ = 0, fs_ = 0, rate_ = 0, base_ = 0;
    int decimate_ = 1;
    std::vector<int> protocols_;
    bool analyze_ = false;
    Resampler<cf> toWide_, toNarrow_;
    std::unique_ptr<Receiver> wide_, narrow_;
    std::vector<cf> buf_, slow_;
    uint64_t in_ = 0, blocks_ = 0;
    static constexpr double kNoLevel = 200;
    double levelDb_ = 0, nextState_ = 0;
    double quietest_[4];                    // the lowest level of a block in this second and in the three before: the noise
    int credit_ = 0;
    std::deque<Unknown> waiting_;
    std::deque<std::pair<double, double>> decoded_;
    std::unordered_map<std::string, Seen> seen_;
    int64_t pulses_[2] = {}, packages_[2] = {}, reported_ = 0, repeats_ = 0, unknown_ = 0, dropped_ = 0;
};

}  // namespace

std::unique_ptr<Decoder> makeIsmDecoder() { return std::make_unique<IsmDecoder>(); }

std::vector<IsmProtocol> ismProtocols() {
    std::vector<IsmProtocol> v;
    for (int i = 0; i < kNumDevices; ++i) v.push_back({i + 1, utf8(kDevices[i]->name), !kDevices[i]->disabled});
    return v;
}

}  // namespace sdr
