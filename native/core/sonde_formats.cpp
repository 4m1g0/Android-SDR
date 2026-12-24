// Frame formats of the radiosondes: Vaisala RS41, Graw DFM, Meteomodem M10 / M20, InterMet iMet-4.  Layouts, calibration and sensor
// formulas after rs41mod.c, dfm09mod.c, m10mod.c (rs1729/RS), m20mod.c and imet4iq.c (projecthorus/radiosonde_auto_rx), all GPL-3.
#include <algorithm>
#include <numeric>

#include "sonde.h"

namespace sdr::sonde {

// ------------------------------------------------------------------ numbers

static int u16(const uint8_t* b) { return b[0] | b[1] << 8; }                            // least significant byte first
static int s16(const uint8_t* b) { return static_cast<int16_t>(u16(b)); }
static int u24(const uint8_t* b) { return b[0] | b[1] << 8 | b[2] << 16; }
static uint32_t u32(const uint8_t* b) { return static_cast<uint32_t>(u24(b)) | static_cast<uint32_t>(b[3]) << 24; }
static int be16(const uint8_t* b) { return static_cast<int16_t>(b[0] << 8 | b[1]); }     // most significant byte first
static int be24(const uint8_t* b) { return b[0] << 16 | b[1] << 8 | b[2]; }
static int32_t be32(const uint8_t* b) { return static_cast<int32_t>(static_cast<uint32_t>(be24(b)) << 8 | b[3]); }
static int ones(unsigned v) {
    int n = 0;
    for (; v; v &= v - 1) ++n;
    return n;
}

static double float32(const uint8_t* b, bool& ok) {          // ok: false if it is not a number
    const uint32_t v = u32(b);
    float f = 0;
    if ((v >> 23 & 0xFF) == 0xFF) ok = false;
    else std::memcpy(&f, &v, sizeof f);
    return f;
}

static std::string format(const char* f, int a, int b = 0, int c = 0, int d = 0) {
    char s[64];
    std::snprintf(s, sizeof s, f, a, b, c, d);
    return s;
}

double gpsTime(double week, double seconds) { return 315964800 + week * 604800 + seconds - 18; }      // leap seconds since 2017

// Calendar date (UTC) -> Unix time; nothing if there is no such date.
static std::optional<double> utc(int y, int mo, int d, int h, int mi, double s) {
    static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    if (y < 1 || y > 9999 || mo < 1 || mo > 12 || d < 1 || d > days[mo - 1] + (mo == 2 && leap) || h < 0 || h > 23 || mi < 0 || mi > 59 || s < 0 || s >= 61) return {};
    const int yy = mo <= 2 ? y - 1 : y, era = yy / 400, yoe = yy - era * 400, doy = (153 * (mo > 2 ? mo - 3 : mo + 9) + 2) / 5 + d - 1;
    const int64_t n = static_cast<int64_t>(era) * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
    return static_cast<double>(n * 86400 + h * 3600 + mi * 60) + s;
}

static void velocity(Telemetry& m, double north, double east, double up) {
    m.speed = std::sqrt(north * north + east * east);
    m.course = wrap360(degrees(std::atan2(east, north)));
    m.climb = up;
}

static void place(Telemetry& m, double lat, double lon, double alt) {
    m.lat = lat;
    m.lon = lon;
    m.alt = alt;
}

// ------------------------------------------------------------------ RS41

static const std::string kRs41Header = "0000100001101101010100111000100001000100011010010100100000011111";
static const uint8_t kRs41Start[8] = {0x86, 0x35, 0xF4, 0x40, 0x93, 0xDF, 0x1A, 0x60};
static const uint8_t kMask[64] = {
    0x96, 0x83, 0x3E, 0x51, 0xB1, 0x49, 0x08, 0x98, 0x32, 0x05, 0x59, 0x0E, 0xF9, 0x44, 0xC6, 0x26, 0x21, 0x60, 0xC2, 0xEA, 0x79, 0x5D,
    0x6D, 0xA1, 0x54, 0x69, 0x47, 0x0C, 0xDC, 0xE8, 0x5C, 0xF1, 0xF7, 0x76, 0x82, 0x7F, 0x07, 0x99, 0xA2, 0x2C, 0x93, 0x7C, 0x30, 0x63,
    0xF5, 0x10, 0x2E, 0x61, 0xD0, 0xBC, 0xB4, 0xB6, 0x06, 0xAA, 0xF4, 0x23, 0x78, 0x6E, 0x3B, 0xAE, 0xBF, 0x7B, 0x4C, 0xC1};
constexpr int kStdLen = 320, kExtLen = 518;
constexpr struct { int pos, key; } kFixed[] = {{0x39, 0x7928}, {0x65, 0x7A2A}, {0x93, 0x7C1E}, {0xB5, 0x7D59}, {0x112, 0x7B15}};  // usual blocks
constexpr int kFillPos = 0x12B;
static const uint8_t kFill[21] = {0x76, 0x11, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xEC, 0xC7};                      // empty block at the end

void Calibration::add(int row, const uint8_t* d) {
    if (row >= 51) return;
    std::copy(d, d + 16, data_.begin() + row * 16);
    have_[row] = true;
}

bool Calibration::has(int a, int e) const { return std::all_of(have_.begin() + a / 16, have_.begin() + (e - 1) / 16 + 1, [](bool b) { return b; }); }

bool Calibration::floats(int pos, int n, double* out) const {
    bool ok = has(pos, pos + 4 * n);
    for (int i = 0; ok && i < n; ++i) out[i] = float32(&data_[pos + 4 * i], ok);
    return ok;
}

std::string Calibration::text(int pos, int n) const {
    std::string o;
    if (has(pos, pos + n))
        for (int i = pos; i < pos + n && data_[i]; ++i)
            if (data_[i] >= 32 && data_[i] < 127) o += static_cast<char>(data_[i]);
    return o;
}

Calibration& Calibrations::get(const std::string& serial) {
    for (auto& c : all_)
        if (c.first == serial) return c.second;
    all_.emplace_back(serial, Calibration());
    return all_.back().second;
}

void Calibrations::trim() {
    while (all_.size() > 64) all_.pop_front();
}

// Reed-Solomon over a de-whitened frame, two interleaved words.  weak: reliability per byte.  -> bytes corrected, -1 = not all.
static int correct(Bytes& frame, const std::vector<float>* weak) {
    int total = 0;
    for (int cw = 0; cw < 2; ++cw) {
        std::vector<int> ix;                        // place in the frame of every used byte of the word
        for (int i = 0; i < 24; ++i) ix.push_back(8 + 24 * cw + i);
        for (int i = 56 + cw; i < static_cast<int>(frame.size()); i += 2) ix.push_back(i);
        std::array<uint8_t, 255> word{};
        for (size_t i = 0; i < ix.size(); ++i) word[i] = frame[ix[i]];
        const auto decode = [&](const std::vector<int>& erasures) {                       // the shortened part is known to be zero
            auto r = rsDecode(word, erasures);
            if (r && std::any_of(r->word.begin() + static_cast<std::ptrdiff_t>(ix.size()), r->word.end(), [](uint8_t b) { return b != 0; })) r.reset();
            return r;
        };
        auto r = decode({});
        if (!r && weak) {
            std::vector<int> order(ix.size());
            std::iota(order.begin(), order.end(), 0);
            std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return (*weak)[ix[a]] < (*weak)[ix[b]]; });
            for (int n : {8, 14, 18, 20})           // generalised minimum distance: distrust the weakest bytes
                if ((r = decode({order.begin(), order.begin() + n}))) break;
        }
        if (!r) {
            total = -1;
            continue;
        }
        for (size_t i = 0; i < ix.size(); ++i) frame[ix[i]] = r->word[i];
        if (total >= 0) total += r->changed;
    }
    return total;
}

// Blocks with a correct CRC: id << 8 | length -> data; the 7E blocks are joined.
static std::map<int, Bytes> blocks(const Bytes& b) {
    std::map<int, Bytes> out;
    const size_t size = b.size();
    for (size_t pos = 0x39; pos + 4 <= size;) {
        const size_t n = b[pos + 1];
        int key = b[pos] << 8 | b[pos + 1];
        if (pos + 4 + n <= size && crc16(&b[pos + 2], n) == static_cast<unsigned>(u16(&b[pos + 2 + n]))) {
            Bytes data(b.begin() + static_cast<std::ptrdiff_t>(pos + 2), b.begin() + static_cast<std::ptrdiff_t>(pos + 2 + n));
            if (b[pos] == 0x7E) {
                key = 0x7E00;
                Bytes all = out.count(key) ? out[key] : Bytes();
                if (out.count(key)) all.push_back('#');
                if (n) all.insert(all.end(), data.begin() + 1, data.end());
                data = std::move(all);
            }
            out[key] = std::move(data);
        } else if (std::none_of(std::begin(kFixed), std::end(kFixed), [&](const auto& f) { return f.pos == static_cast<int>(pos) && f.key == key; })) {
            size_t next = 0;                        // the length is not to be trusted: go on at the next usual place
            for (const auto& f : kFixed)
                if (!next && f.pos > static_cast<int>(pos)) next = static_cast<size_t>(f.pos);
            if (!next) break;
            pos = next;
            continue;
        }
        pos += 4 + n;
    }
    return out;
}

// Platinum resistor: counts of the sensor and of the two reference resistors rf -> deg C.
static std::optional<double> rs41Temperature(const int* m, const double* rf, const double* co, const double* cal) {
    const double f = m[0], f1 = m[1], f2 = m[2];
    if (f2 == f1) return {};
    const double g = (f2 - f1) / (rf[1] - rf[0]), r = (f / g - (f1 * rf[1] - f2 * rf[0]) / (f2 - f1)) * cal[0];
    const double t = (co[0] + co[1] * r + co[2] * r * r + cal[1]) * (1 + cal[2]);
    if (!inside(t, -120, 80)) return {};
    return t;
}

static double saturationPressure(double tc) {       // water vapour over liquid water, Pa (Hyland and Wexler)
    const double t = tc + 273.15;
    return std::exp(-5800.2206 / t + 1.3914993 + 6.5459673 * std::log(t) - 4.8640239e-2 * t + 4.1764768e-5 * t * t - 1.4452093e-8 * t * t * t);
}

double standardPressure(double h) {
    constexpr double k = 9.80665 * 0.0289644 / 8.31446;
    if (h > 32000) return 8.6802 * std::pow(1 + 0.0028 * (h - 32000) / 228.65, -k / 0.0028);
    if (h > 20000) return 54.7489 * std::pow(1 + 0.001 * (h - 20000) / 216.65, -k / 0.001);
    if (h > 11000) return 226.321 * std::exp(-k * (h - 11000) / 216.65);
    return 1013.25 * std::pow(1 - 0.0065 * h / 288.15, k / 0.0065);
}

static std::optional<double> rs41Humidity(const int* m, const double* cf2, const double* calh, const double* matrix, const double* corp, const double* cort,
                                          double t, double th, std::optional<double> p) {
    const double f = m[0], f1 = m[1], f2 = m[2];
    if (f2 == f1) return {};
    double cp = ((cf2[0] + (cf2[1] - cf2[0]) * (f - f1) / (f2 - f1)) / calh[0] - 1) * calh[1];
    const double x = (th - 20) / 180;
    if (p) {
        const double bar = *p / 1000;
        double c = 1, corr = 0;
        for (int j = 0; j < 3; ++j) {
            const double* q = cort + 4 * j;
            corr += corp[j] * (bar / (1 + corp[j] * bar) - c / (1 + corp[j])) * (q[0] + x * (q[1] + x * (q[2] + x * q[3])));
            c *= cp;
        }
        cp -= corr;
    }
    double rh = 0;
    for (int j = 6; j >= 0; --j) {
        double row = 0;
        for (int k = 5; k >= 0; --k) row = row * x + matrix[6 * j + k];
        rh = rh * cp + row;
    }
    if (!p && t < -40) rh += (t + 40) / 12;
    rh *= saturationPressure(th) / saturationPressure(t);
    if (!inside(rh, -1e9, 1e9)) return {};
    return std::clamp(rh, 0.0, 100.0);
}

static std::optional<double> rs41Pressure(const int* m, int tp, const double* coef) {
    static const int order[18] = {0, 4, 8, 12, 16, 20, 24, 1, 5, 9, 13, 2, 6, 10, 14, 3, 7, 11};
    const double f = m[0], f1 = m[1], f2 = m[2], a1 = tp * 0.01;
    if (f1 == f2 || f1 == f) return {};
    double c[25] = {}, p = 0;
    for (int i = 0; i < 18; ++i) c[order[i]] = coef[i];
    const double a0 = c[24] / ((f - f1) / (f2 - f1));
    for (int j = 5; j >= 0; --j) p = p * a0 + c[4 * j] + a1 * (c[4 * j + 1] + a1 * (c[4 * j + 2] + a1 * c[4 * j + 3]));
    if (!inside(p, 0, 1200)) return {};
    return p;
}

// Temperature, humidity and pressure of a measurement block, as far as the calibration is known.
static void rs41Sensors(const Bytes& d, const Calibration& cal, Telemetry& out) {
    int m[12] = {};
    const int n = std::min<int>(12, static_cast<int>(d.size() / 3));
    for (int i = 0; i < n; ++i) m[i] = u24(&d[3 * i]);
    double rf[2], co1[3], c1[3], co2[3], c2[3], cf2[2], calh[2], matrix[42], corp[3], cort[12], cp[18];
    if (n < 9 || !cal.floats(61, 2, rf) || !cal.floats(77, 3, co1) || !cal.floats(89, 3, c1) || rf[0] == rf[1]) return;
    const auto t = rs41Temperature(m, rf, co1, c1);
    if (!t) return;
    out.temp = t;
    std::optional<double> p;
    if (n >= 12 && d.size() >= 40 && cal.floats(606, 18, cp) && !cal.text(0x218, 10).compare(0, 8, "RS41-SGP")) p = rs41Pressure(m + 9, s16(&d[38]), cp);
    if (p) out.pressure = p;
    if (!cal.floats(293, 3, co2) || !cal.floats(305, 3, c2) || !cal.floats(69, 2, cf2) || !cal.floats(117, 2, calh) || !cal.floats(125, 42, matrix) ||
        !cal.floats(678, 3, corp) || !cal.floats(698, 12, cort) || calh[0] == 0) return;
    const auto th = rs41Temperature(m + 6, rf, co2, c2);
    if (!th) return;
    if (!p && out.alt) p = standardPressure(*out.alt);
    if (const auto rh = rs41Humidity(m + 3, cf2, calh, matrix, corp, cort, *t, *th, p)) out.humidity = rh;
}

Place ecefToGeo(double x, double y, double z) {
    constexpr double a = 6378137.0, b = 6356752.31424518, e2 = 1 - (b / a) * (b / a), ep2 = (a / b) * (a / b) - 1;
    const double p = std::sqrt(x * x + y * y), t = std::atan2(z * a, p * b), st = std::sin(t), ct = std::cos(t);
    const double phi = std::atan2(z + ep2 * b * st * st * st, p - e2 * a * ct * ct * ct), s = std::sin(phi), r = a / std::sqrt(1 - e2 * s * s);
    return {degrees(phi), degrees(std::atan2(y, x)), std::fabs(phi) < 1.4 ? p / std::cos(phi) - r : z / s - r * (1 - e2)};
}

void ecefToNeu(double lat, double lon, const double v[3], double out[3]) {
    const double sp = std::sin(radians(lat)), cp = std::cos(radians(lat)), sq = std::sin(radians(lon)), cq = std::cos(radians(lon));
    out[0] = -v[0] * sp * cq - v[1] * sp * sq + v[2] * cp;
    out[1] = -v[0] * sq + v[1] * cq;
    out[2] = v[0] * cp * cq + v[1] * cp * sq + v[2] * sp;
}

static void rs41Position(const uint8_t* d, Telemetry& out) {
    double x[3], v[3], neu[3];
    for (int i = 0; i < 3; ++i) {
        x[i] = static_cast<int32_t>(u32(d + 4 * i)) / 100.0;
        v[i] = s16(d + 12 + 2 * i) / 100.0;
    }
    if (x[0] * x[0] + x[1] * x[1] + x[2] * x[2] < 6.2e6 * 6.2e6) return;
    const Place g = ecefToGeo(x[0], x[1], x[2]);
    if (g.alt <= -1000 || g.alt >= 80000) return;
    ecefToNeu(g.lat, g.lon, v, neu);
    place(out, g.lat, g.lon, g.alt);
    velocity(out, neu[0], neu[1], neu[2]);
}

static std::optional<Telemetry> rs41Decode(const Bytes& b, const std::vector<float>* weak, Calibrations& memory) {
    Bytes fixed = b;
    int ecc = correct(fixed, weak);
    if (ecc < 0 && weak) {                          // once more with the bytes that are always the same
        Bytes c = b;
        std::vector<float> w = *weak;
        for (const auto& f : kFixed) {
            c[f.pos] = static_cast<uint8_t>(f.key >> 8);
            c[f.pos + 1] = static_cast<uint8_t>(f.key & 0xFF);
            w[f.pos] = w[f.pos + 1] = 9;
        }
        if (b.size() == kStdLen) {
            std::copy(std::begin(kFill), std::end(kFill), c.begin() + kFillPos);
            std::fill(w.begin() + kFillPos, w.end(), 9.f);
        }
        const Bytes sent = c;
        ecc = correct(c, &w);
        if (ecc >= 0) {
            fixed = c;
            for (size_t i = 0; i < b.size(); ++i) ecc += sent[i] != b[i];
        }
    }
    const std::map<int, Bytes> bl = blocks(fixed);
    const auto status = bl.find(0x7928);
    if (status == bl.end()) return {};
    const Bytes& st = status->second;
    Telemetry out;
    out.type = "RS41";
    out.serial.assign(st.begin() + 2, st.begin() + 10);
    for (char c : out.serial)
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))) return {};
    Calibration& cal = memory.get(out.serial);
    cal.add(st[23], &st[24]);
    out.subtype = cal.text(0x218, 10);
    if (out.subtype.empty()) out.subtype = "RS41";
    out.frame = u16(&st[0]);
    out.battery = st[10] / 10.0;
    out.ecc = ecc;
    const auto block = [&](int key) -> const Bytes* {
        const auto it = bl.find(key);
        return it == bl.end() ? nullptr : &it->second;
    };
    if (const Bytes* d = block(0x7C1E)) {
        const int week = u16(&(*d)[0]);
        const auto tow = static_cast<int32_t>(u32(&(*d)[2]));
        if (week > 1500 && week < 4000 && tow >= 0 && tow < 604800000) out.t = gpsTime(week, tow / 1000.0);
    }
    if (const Bytes* d = block(0x7B15)) {
        rs41Position(d->data(), out);
        out.sats = (*d)[18];
    }
    if (const Bytes* d = block(0x8226)) {           // firmware with the u-blox M10: position and UTC date in one block
        const uint8_t* q = d->data();
        rs41Position(q, out);
        out.t = utc(u16(q + 18), q[20], q[21], q[22], q[23], q[24] + (q[25] < 100 ? q[25] / 100.0 : 0));
    }
    if (const Bytes* d = block(0x8329)) {
        out.sats = 0;
        for (int i = 25; i < 41; ++i) out.sats += ((*d)[i] & 15 ? 1 : 0) + ((*d)[i] >> 4 ? 1 : 0);
    }
    for (int key : {0x7A2A, 0x7F1B})
        if (const Bytes* d = block(key)) rs41Sensors(*d, cal, out);
    if (std::any_of(bl.begin(), bl.end(), [](const auto& k) { return k.first >> 8 == 0x80; })) {
        out.encrypted = true;
        out.subtype = "RS41-SGM";
    }
    if (const Bytes* d = block(0x7E00))
        for (uint8_t c : *d)
            if (c >= 32 && c < 127) out.xdata += static_cast<char>(c);
    if (cal.has(0, 16)) out.txFreq = 400e6 + cal.byte(3) * 40e3 + (cal.byte(2) >> 6) * 10e3;
    if (cal.has(0x15, 0x17)) out.firmware = cal.byte(0x15) | cal.byte(0x16) << 8;
    if (st[23] == 0x32) {                           // running countdown to switch-off (burst kill)
        out.burstTimer = u16(&st[24]);
        if (out.burstTimer == 0xFFFF) out.burstTimer = -1;
    }
    return out;
}

std::optional<Telemetry> decodeRs41(const Bytes& frame, Calibrations& cal) {
    return frame.size() < static_cast<size_t>(kStdLen) ? std::nullopt : rs41Decode(frame, nullptr, cal);
}

class Rs41 : public Format {
public:
    explicit Rs41(Calibrations& cal) : cal_(cal) {}
    const char* name() const override { return "RS41"; }
    std::unique_ptr<AnyModem> modem(double rate) override {
        return std::make_unique<Modem>(rate, 4800, 2350, kRs41Header, (kStdLen - 8) * 8, [this](const std::vector<float>& s, int) { return frame(s); }, 1, 0.5, 2, 0.55);
    }

private:
    FrameResult frame(const std::vector<float>& soft) {
        const size_t n = soft.size() / 8;
        Bytes b(kRs41Start, kRs41Start + 8);
        std::vector<float> weak(8, 9.f);
        for (size_t i = 0; i < n; ++i) {            // least significant bit first
            int v = 0;
            float w = 1e9f;
            for (int k = 0; k < 8; ++k) {
                v |= (soft[8 * i + k] > 0) << k;
                w = std::min(w, std::fabs(soft[8 * i + k]));
            }
            b.push_back(static_cast<uint8_t>(v ^ kMask[(i + 8) % 64]));
            weak.push_back(w);
        }
        const bool ext = ones(b[0x38]) > 2 * ones(b[0x38] & 15);        // 0xF0: long frame
        FrameResult r{0, rs41Decode(b, &weak, cal_)};
        if (n == kStdLen - 8 && ext && (!r.msg || r.msg->ecc < 0)) return {(kExtLen - 8) * 8, {}};
        return r;
    }
    Calibrations& cal_;
};

// ------------------------------------------------------------------ DFM: 280 bits, Hamming (8,4); packets 0..8 make a position per second

static const std::string kDfmHeader = "10011010100110010101101001010101";                // 0x45CF in Manchester
constexpr double kNtcDfm[4] = {1.09698417e-03, 2.39564629e-04, 2.48821437e-06, 5.84354921e-08};            // EPCOS B57540G0502, ln(ohm)

static std::optional<double> steinhart(const double* c, double r) {
    if (!inside(r, 0, 1e12)) return {};
    const double x = std::log(r);
    return 1 / (c[0] + c[1] * x + c[2] * x * x + c[3] * x * x * x) - 273.15;
}

static double float24(int v) { return static_cast<double>(v & 0xFFFFF) / (1 << (v >> 20 & 15)); }

class Dfm : public Format {
public:
    const char* name() const override { return "DFM"; }
    std::unique_ptr<AnyModem> modem(double rate) override {
        return std::make_unique<Modem>(rate, 2500, 2700, kDfmHeader, 264, [this](const std::vector<float>& s, int sign) { return frame(s, sign); }, 2, 0, 1, 0.6);
    }

private:
    using Nibbles = std::array<uint8_t, 13>;
    struct Packet {
        bool have = false;
        Nibbles n{};
        int bad = 0;
    };

    static int64_t number(const Nibbles& n, int a, int e, bool sign = false) {
        int64_t v = 0;
        for (int i = a; i < e; ++i) v = v << 4 | n[i];
        const int bits = 4 * (e - a);
        return sign && v >> (bits - 1) ? v - (int64_t{1} << bits) : v;
    }

    FrameResult frame(const std::vector<float>& soft, int sign) {
        polarity_ = sign;
        FrameResult r;
        bool good = false;
        for (const auto& [at, words, limit] : {std::array<int, 3>{0, 7, 2}, {56, 13, 5}, {160, 13, 5}}) {
            Nibbles n{};
            const int bad = hammingDecode(&soft[at], words, n.data());
            if (bad > limit) continue;              // random bits need 1.4 changes per word
            good = true;
            if (words == 7) configuration(n, bad);
            else if (auto m = data(n, bad)) r.msg = std::move(m);
        }
        if (good && !r.msg) r.msg = Telemetry();
        return r;
    }

    std::optional<Telemetry> data(const Nibbles& nib, int bad) {
        const int i = nib[12];
        if (i > 8) return {};
        std::array<Packet, 9> p{};
        bool complete = false;
        if (i == 0) {                               // some seconds go without packet 8 (date, hour, minute)
            p = pck_;
            pck_ = {};
            complete = true;
        }
        pck_[i] = {true, nib, bad};
        if (i == 8) {
            p = pck_;
            pck_ = {};
            complete = true;
        }
        if (!complete || !std::all_of(p.begin(), p.begin() + 5, [](const Packet& q) { return q.have; })) return {};
        const int mode = static_cast<int>(number(p[0].n, 4, 6));
        if (mode > 4) return {};
        const int a = mode <= 2;                    // DFM-06 and DFM-09: one packet later; DFM-17: height over sea level
        const auto ms = a ? number(p[1].n, 8, 12) : number(p[0].n, 0, 4);
        const auto lat = number(p[1 + a].n, 0, 8, true), lon = number(p[2 + a].n, 0, 8, true), alt = number(p[3 + a].n, 0, 8, true);
        const auto vh = number(p[a ? 2 : 0].n, 8, 12, true), crs = number(p[a ? 3 : 1].n, 8, 12), vv = number(p[a ? 4 : 2].n, 8, 12, true);
        if (ms >= 60000) return {};
        if (p[8].have) {
            const auto d = static_cast<uint32_t>(number(p[8].n, 0, 8));
            const auto t = utc(static_cast<int>(d >> 20), d >> 16 & 15, d >> 11 & 31, d >> 6 & 31, d & 63, 0);
            if (!t) return {};
            minute_ = t;
            sats_ = static_cast<int>(number(p[8].n, 8, 10));
        } else if (!minute_ || lastMs_ < 0) {
            return {};
        } else if (lastMs_ - ms > 30000) {
            *minute_ += 60;
        }
        lastMs_ = ms;
        if (serial_.empty()) return {};
        Telemetry m;
        m.type = "DFM";
        m.subtype = subtype();
        m.serial = "DFM-" + serial_;
        m.frame = static_cast<int>(number(p[0].n, 6, 8));
        m.t = *minute_ + static_cast<double>(ms) / 1000;
        for (const Packet& q : p) m.ecc += q.bad;
        int sats = sats_;
        if (!sats && a)
            for (int k = 0; k < 8; ++k) sats += ones(p[1].n[k]);
        if (sats <= 40) m.sats = sats;
        if (std::llabs(lat) <= 900000000 && std::llabs(lon) <= 1800000000 && (lat || lon) && alt > -100000 && alt < 6000000) {
            place(m, static_cast<double>(lat) / 1e7, static_cast<double>(lon) / 1e7, static_cast<double>(alt) / 100);
            m.speed = std::fabs(static_cast<double>(vh)) / 100;
            m.course = std::fmod(static_cast<double>(crs) / 100, 360);
            m.climb = static_cast<double>(vv) / 100;
        }
        sensors(m);
        return m;
    }

    void configuration(const Nibbles& n, int bad) {
        const int ch = n[0], v = static_cast<int>(number(n, 1, 7));
        if (ch > 4 && !(v & 0xFFFFF)) nul_ = static_cast<int>(number(n, 0, 2));
        if (ch > 5 && ch > top_ && bad == 0 && n[1] == 0xC) top_ = ch;
        if (ch > 5 && (ch == (nul_ >> 4) + 1 || ch == top_)) {
            if ((nul_ & 0x58) == 0x58) {            // DFM-06: six decimal digits
                found(format("%X", v), ch);
            } else if ((n[1] == 0xC || n[1] == 0) && (v & 15) < 2) {        // two halves of 16 bits
                if (snCh_ != ch) {
                    snCh_ = ch;
                    half_[0] = half_[1] = -1;
                }
                half_[v & 1] = v >> 4 & 0xFFFF;
                if (half_[0] >= 0 && half_[1] >= 0) {
                    found(std::to_string(static_cast<uint32_t>(half_[0]) << 16 | static_cast<uint32_t>(half_[1])), ch);
                    half_[0] = half_[1] = -1;
                }
            }
        }
        if (ch <= 8 && bad == 0) meas_[ch] = v;
    }

    void found(const std::string& sn, int ch) {     // a serial number counts when it is read twice in a row
        if (sn == lastSn_ && sn.size() >= 5 && sn.find_first_not_of("0123456789") == std::string::npos && sn != serial_) {
            serial_ = sn;
            kind_ = ch;
            meas_.fill(-1);
        }
        lastSn_ = sn;
    }

    bool pressureLayout() const {                   // sensors with pressure use other channels
        return kind_ == 13 || kind_ == 8 || (kind_ == 12 && float24(std::max(0, meas_[6])) < 220e3);
    }

    std::string subtype() const {
        switch (kind_) {
            case 6: return "DFM-06";
            case 7: return "PS-15";
            case 8: return (nul_ & 0x58) == 0x58 ? "DFM-06P" : "PS-15";
            case 10: return polarity_ < 0 && std::strtoul(serial_.c_str(), nullptr, 10) >= 23000000 ? "DFM-17" : "DFM-09";
            case 11: return "DFM-17";
            case 12: return pressureLayout() ? "DFM-09P" : "DFM-17";
            case 13: return "DFM-17P";
            default: return "DFM";
        }
    }

    void sensors(Telemetry& m) const {
        const int need = kind_ >= 8 ? 9 : 6;
        if (kind_ < 6 || kind_ == 7 || kind_ == 9 || kind_ > 13 || std::any_of(meas_.begin(), meas_.begin() + need, [](int v) { return v < 0; })) return;
        const bool p = pressureLayout();
        const double f = float24(meas_[p ? 1 : 0]), f1 = float24(meas_[p ? 5 : 3]), f2 = float24(meas_[p ? 6 : 4]);
        const double rf = kind_ == 13 || ((kind_ == 11 || kind_ == 12) && !p) || subtype() == "DFM-17" ? 332e3 : 220e3;
        if (f > 0 && f1 > 0 && f2 > 0) {
            const auto t = steinhart(kNtcDfm, (f - f1) / f2 * rf);
            if (t && inside(*t, -120, 80)) m.temp = t;
        }
        if (kind_ >= 10) {
            const double v = (meas_[p ? 7 : 5] >> 4 & 0xFFFF) / 1000.0;
            if (v > 1 && v < 20) m.battery = v;
        }
    }

    std::array<Packet, 9> pck_{};
    std::optional<double> minute_;
    int64_t lastMs_ = -1;
    int sats_ = 0, polarity_ = 1;
    int nul_ = 0, top_ = 0, snCh_ = 0, half_[2] = {-1, -1};
    int kind_ = 0;                                  // channel of the serial number: 6 DFM-06, 10 DFM-09, 11 DFM-17 ...
    std::string lastSn_, serial_;
    std::array<int, 9> meas_ = {-1, -1, -1, -1, -1, -1, -1, -1, -1};
};

// ------------------------------------------------------------------ Meteomodem

static const std::string kM10Header = "10011001100110010100110010011001";
constexpr double kNtcM10[4] = {1.07303516e-03, 2.41296733e-04, 2.26744154e-06, 6.52855181e-08};            // Shibaura PB5-41E
constexpr int kWeak = 12;                           // uncertain symbols that are tried the other way round

static std::optional<double> dividerTemperature(int adc, int scale) {
    static const double rs[3] = {12.1e3, 36.5e3, 475.0e3}, rp[3] = {1e20, 330.0e3, 2000.0e3};
    if (adc <= 0 || adc >= 4095 || scale > 2) return {};
    const double x = (4095.0 - adc) / adc - rs[scale] / rp[scale];
    const auto t = x > 0 ? steinhart(kNtcM10, rs[scale] / x) : std::nullopt;
    return t && inside(*t, -120, 60) ? t : std::nullopt;
}

static int gpsWeek(int w) { return w < 1304 ? w + 1024 : w; }

static bool validPlace(double lat, double lon, double alt) {
    return std::fabs(lat) < 89.9 && std::fabs(lon) <= 180 && (lat != 0 || lon != 0) && alt > -1000 && alt < 60000;
}

Telemetry decodeM10(const Bytes& f) {
    Telemetry m;
    if (f.size() < 0x65) return m;
    const uint8_t *b = f.data(), *sn = b + 0x5D;
    const int w = u16(sn + 3);
    m.type = "M10";
    m.subtype = b[1] == 0xAF ? "M10+" : "M10";
    m.frame = b[0x62];
    m.serial = format("M10-%X%02d-%X-", sn[2] >> 4, sn[2] & 15, sn[0] & 15) + format("%d%04d", w >> 13 & 7, w & 0x1FFF);
    double lat, lon, alt, k;
    int ve, vn, vu;
    bool fix = true;
    if (b[1] == 0x9F) {                             // Trimble packet 8F-20
        ve = be16(b + 4), vn = be16(b + 6), vu = be16(b + 8);
        const int32_t tow = be32(b + 10);
        lat = be32(b + 14) * 90.0 / (1 << 30);
        lon = be32(b + 18) * 90.0 / (1 << 30);
        alt = be32(b + 22) / 1000.0;
        k = 200;
        m.sats = b[0x1E];
        fix = b[0x1E] >= 3 && !(b[0x1D] & 1);
        if (fix && tow >= 0 && tow < 604800000) m.t = gpsTime(gpsWeek(b[0x20] << 8 | b[0x21]), tow / 1000.0);
    } else {                                        // Gtop GPS
        lat = be32(b + 4) / 1e6;
        lon = be32(b + 8) / 1e6;
        const int h = be24(b + 0x0C);
        alt = (h & 0x800000 ? h - 0x1000000 : h) / 100.0;
        ve = be16(b + 0x0F), vn = be16(b + 0x11), vu = be16(b + 0x13);
        k = 100;
        const int hms = be24(b + 0x15), dmy = be24(b + 0x18);
        m.t = utc(2000 + dmy % 100, dmy / 100 % 100, dmy / 10000, hms / 10000, hms / 100 % 100, hms % 100);
        fix = m.t.has_value();
    }
    if (fix && validPlace(lat, lon, alt)) {
        place(m, lat, lon, alt);
        velocity(m, vn / k, ve / k, vu / k);
    }
    m.temp = dividerTemperature(u16(b + 0x3F) - 0xA000, b[0x3E]);
    const int ref = u24(b + 0x32), count = u24(b + 0x35);
    if (ref && m.temp) {                            // capacitive sensor against its 55 % reference; empirical below 0 C
        const double t = *m.temp;
        double rh = (static_cast<double>(count) / ref - 0.8955) / 0.002;
        if (t < 0) rh -= t / 5.5;
        if (t < -30) rh *= 1 + (-30 - t) / 75;
        m.humidity = std::clamp(rh, 0.0, 100.0);
    }
    m.battery = 2.709 * u16(b + 0x45) * 2.5 / 1023;
    return m;
}

static Telemetry decodeM20(const Bytes& f) {
    Telemetry m;
    const uint8_t* b = f.data();
    const int id = f.size() < 0x46 ? 0 : u24(b + 0x12);
    if (!id) return m;                              // not programmed: nothing to tell sondes apart
    const int ym = id & 0x7F, fw = b[0] >= 0x45 || b[0] < 2 ? b[0x43] : b[b[0] - 2];
    m.type = m.subtype = "M20";
    m.frame = b[0x15];
    m.serial = format("M20-%d%02d-%d-", ym / 12, ym % 12 + 1, (id >> 7 & 7) + 1) + format("%d%04d", id >> 23, id >> 10 & 0x1FFF);
    const double alt = be24(b + 8) / 100.0, lat = be32(b + 0x1C) / 1e6, lon = be32(b + 0x20) / 1e6;
    const int tow = be24(b + 0x0F), week = b[0x1A] << 8 | b[0x1B];
    if (validPlace(lat, lon, alt) && tow < 604800 && week < 4000) {
        m.t = gpsTime(gpsWeek(week), tow);
        place(m, lat, lon, alt);
        velocity(m, be16(b + 0x0D) / 100.0, be16(b + 0x0B) / 100.0, be16(b + 0x18) / 100.0);
    }
    const int hum = u16(b + 2), adc = u16(b + 4), nt = u16(b + 6);
    m.temp = dividerTemperature(adc & 0xFFF, adc < 12288 ? adc >> 12 : 0);
    if (nt > 0 && nt < 4095 && hum < 48000) {
        const double tu = 1 / (1 / 298.15 + std::log(22.1e3 / ((4095.0 - nt) / nt) / 2.2e3) / 3650) - 273.15;
        const double x = 4.16e9 / ((hum + 80000.0) * 6.4e8 / (u16(b + 0x2F) + 80000.0) * (1 - 5.8e-4 * (tu - 25)));
        const double rh = 10.087 * x * x * x - 211.62 * x * x + 1388.2 * x - 2797;
        if (inside(rh, -20, 120)) m.humidity = std::clamp(rh, 0.0, 100.0);
    }
    const double p = (b[0x24] << 8 | b[0x25] << 16 | (fw >= 7 && fw <= 0x20 ? b[0x16] : 0)) / 4096.0;
    if (p > 0 && p <= 1200) m.pressure = p;
    m.battery = b[0x26] * 3.3 / 255;
    return m;
}

class Meteomodem : public Format {                  // differential Manchester, 16-bit check
public:
    const char* name() const override { return "M10/M20"; }
    std::unique_ptr<AnyModem> modem(double rate) override {        // M20 measured 9600.0 Bd, M10 9615.3
        return std::make_unique<Modem>(rate, 9608, 6100, kM10Header, 16, [this](const std::vector<float>& s, int) { return frame(s); }, 2, 1.0, 1, 0.7);
    }

private:
    static Bytes pack(const std::vector<uint8_t>& raw) {
        Bytes b(raw.size() / 8);
        for (size_t i = 0; i < raw.size(); ++i) b[i / 8] = static_cast<uint8_t>(b[i / 8] | (1 ^ raw[i] ^ (i ? raw[i - 1] : 1)) << (7 - i % 8));
        return b;
    }
    static unsigned syndrome(const Bytes& b) { return m10Check(b.data(), b.size() - 2) ^ static_cast<unsigned>(b[b.size() - 2] << 8 | b.back()); }

    // Change of the syndrome when the received symbol i of a frame of n bytes is inverted: the check is linear.
    const std::vector<unsigned>& flips(size_t n) {
        std::vector<unsigned>& f = flips_[n];
        if (f.empty()) {
            for (size_t i = 0; i < 8 * n; ++i) {
                Bytes b(n);
                b[i / 8] = static_cast<uint8_t>(0x80 >> i % 8);
                f.push_back(syndrome(b));
            }
            for (size_t i = 0; i + 1 < 8 * n; ++i) f[i] ^= f[i + 1];                      // differential: two bits change
        }
        return f;
    }

    // Symbols -> frame with a correct check, inverting up to two of the weakest.
    std::optional<Bytes> repair(std::vector<uint8_t> raw, const std::vector<float>& soft, int& fixed) {
        const Bytes b = pack(raw);
        const unsigned s = syndrome(b);
        fixed = 0;
        if (!s) return b;
        std::vector<int> w(raw.size());
        std::iota(w.begin(), w.end(), 0);
        std::partial_sort(w.begin(), w.begin() + kWeak, w.end(), [&](int i, int j) { return std::fabs(soft[i]) < std::fabs(soft[j]); });
        const std::vector<unsigned>& d = flips(b.size());
        for (int i = 0; i < kWeak; ++i)
            if (d[w[i]] == s) {
                raw[w[i]] ^= 1;
                fixed = 1;
                return pack(raw);
            }
        for (int i = 0; i < kWeak; ++i)
            for (int j = i + 1; j < kWeak; ++j)
                if ((d[w[i]] ^ d[w[j]]) == s) {
                    raw[w[i]] ^= 1;
                    raw[w[j]] ^= 1;
                    fixed = 2;
                    return pack(raw);
                }
        return {};
    }

    FrameResult frame(const std::vector<float>& soft) {
        std::vector<uint8_t> raw;
        for (float v : soft) raw.push_back(v > 0);
        if (soft.size() == 16) {                    // length and type first
            const Bytes h = pack(raw);
            int n = h[0];
            const int usual = h[1] == 0x9F || h[1] == 0xAF ? 0x64 : h[1] == 0x20 ? 0x45 : 0;
            if (n != usual && !(usual && n > usual && n - usual <= 0x40)) {                // longer with instrument data
                n = 0;
                for (const auto& [v, len] : {std::pair<unsigned, int>{0x649F, 0x64}, {0x64AF, 0x64}, {0x4520, 0x45}})
                    if (!n && ones(static_cast<unsigned>(h[0] << 8 | h[1]) ^ v) <= 3) n = len;
            }
            return {n ? (n + 1) * 8 : 0, {}};
        }
        int fixed = 0;
        const auto b = repair(raw, soft, fixed);
        if (!b) return {};
        const int kind = (*b)[1];
        FrameResult r{0, (kind == 0x9F || kind == 0xAF) && (*b)[0] >= 0x64 ? decodeM10(*b) : kind == 0x20 ? decodeM20(*b) : Telemetry()};
        if (!r.msg->type.empty()) r.msg->ecc = fixed;
        return r;
    }
    std::map<size_t, std::vector<unsigned>> flips_;
};

// ------------------------------------------------------------------ iMet-4

std::optional<Telemetry> decodeImet(const Bytes& d) {
    Telemetry m;
    for (size_t pos = 0; pos + 2 < d.size() && d[pos] == 1;) {
        const uint8_t* p = &d[pos];
        const int k = p[1];
        const size_t n = k == 1 ? 14 : k == 2 ? 18 : k == 4 ? 20 : k == 3 ? p[2] + 5u : 0;
        if (!n || pos + n > d.size()) break;
        if (crc16(p, n - 2, 0x1D0F) == static_cast<unsigned>(p[n - 2] << 8 | p[n - 1])) {
            if (k == 1 || k == 4) {
                m.frame = u16(p + 2);
                m.pressure = u24(p + 4) / 100.0;
                m.temp = s16(p + 7) / 100.0;
                m.humidity = u16(p + 9) / 100.0;
                m.battery = p[11] / 10.0;
            } else if (k == 2) {
                bool ok = true;
                const double lat = float32(p + 2, ok), lon = float32(p + 6, ok);
                m.sats = p[12];
                if (p[13] < 24 && p[14] < 60 && p[15] < 61) m.clock = format("%02d:%02d:%02d", p[13], p[14], p[15]);
                if (ok && std::fabs(lat) <= 90 && std::fabs(lon) <= 180 && (lat != 0 || lon != 0) && m.sats) place(m, lat, lon, u16(p + 10) - 5000.0);
            } else {
                m.xdata.clear();
                for (size_t i = 3; i + 2 < n; ++i) m.xdata += format("%02X", p[i]);
            }
        } else if (k == 3) {
            break;
        }
        pos += n;
    }
    if (m.frame < 0 && m.sats < 0) return {};
    m.type = "iMet";
    m.subtype = "iMet-4";
    return m;
}

class Imet : public Format {
public:
    const char* name() const override { return "iMet-4"; }
    std::unique_ptr<AnyModem> modem(double rate) override { return std::make_unique<ImetModem>(rate); }
};

std::unique_ptr<Format> makeFormat(int i, Calibrations& cal) {
    if (i == 0) return std::make_unique<Rs41>(cal);
    if (i == 1) return std::make_unique<Dfm>();
    if (i == 2) return std::make_unique<Meteomodem>();
    return std::make_unique<Imet>();
}

}  // namespace sdr::sonde
