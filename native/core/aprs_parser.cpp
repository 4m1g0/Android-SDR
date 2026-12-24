// AX.25 addresses and the information field of APRS packets (APRS 1.0.1): positions (plain, compressed, Mic-E, NMEA), weather,
// objects, messages, telemetry.  Units: degrees, km/h, metres, hPa, deg C, mm.
#include <cstring>

#include "aprs.h"
#include "json.h"

namespace sdr::aprs {

using std::string;
constexpr double kKnot = 1.852, kMile = 1.609344, kFoot = 0.3048;

// ------------------------------------------------------------------ text

static bool isDigit(char c) { return c >= '0' && c <= '9'; }
static bool isUpper(char c) { return c >= 'A' && c <= 'Z'; }
static bool isAlpha(char c) { return isUpper(c) || (c >= 'a' && c <= 'z'); }
static bool isWord(char c) { return isAlpha(c) || isDigit(c) || c == '_'; }
static int code(char c) { return static_cast<uint8_t>(c); }

static bool validUtf8(const string& s) {
    for (size_t i = 0; i < s.size();) {
        const int c = code(s[i]), n = c < 0x80 ? 0 : c >= 0xC2 && c < 0xE0 ? 1 : c >= 0xE0 && c < 0xF0 ? 2 : c >= 0xF0 && c < 0xF5 ? 3 : -1;
        if (n < 0 || i + static_cast<size_t>(n) >= s.size() + (n ? 0 : 1)) return false;
        for (int k = 1; k <= n; ++k)
            if ((code(s[i + k]) & 0xC0) != 0x80) return false;
        const int d = n ? code(s[i + 1]) : 0;
        if ((c == 0xE0 && d < 0xA0) || (c == 0xED && d > 0x9F) || (c == 0xF0 && d < 0x90) || (c == 0xF4 && d > 0x8F)) return false;
        i += static_cast<size_t>(n) + 1;
    }
    return true;
}

static string text(const string& s) {                       // UTF-8 when it is valid, else Latin-1
    if (validUtf8(s)) return s;
    string o;
    for (char c : s) {
        if (code(c) < 0x80) {
            o += c;
        } else {
            o += static_cast<char>(0xC0 | code(c) >> 6);
            o += static_cast<char>(0x80 | (code(c) & 0x3F));
        }
    }
    return o;
}

static string strip(const string& s, const char* what = " \t\r\n\v\f\x1c\x1d\x1e\x1f") {
    const size_t a = s.find_first_not_of(what);
    return a == string::npos ? "" : s.substr(a, s.find_last_not_of(what) - a + 1);
}

// n digits at i, or -1.
static int digits(const string& s, size_t i, int n) {
    if (i + static_cast<size_t>(n) > s.size()) return -1;
    int v = 0;
    for (int k = 0; k < n; ++k) {
        if (!isDigit(s[i + k])) return -1;
        v = v * 10 + (s[i + k] - '0');
    }
    return v;
}

static string num(double v, int decimals) { return Json::number(v, decimals); }

// ------------------------------------------------------------------ symbols

static const char* const kPrimary[] = {
    "!Police", "#Digipeater", "$Phone", "%DX cluster", "&HF gateway", "'Small aircraft", "(Mobile satellite station", ")Wheelchair", "*Snowmobile",
    "+Red Cross", ",Boy Scouts", "-House (QTH)", ".X", "/Red dot", ":Fire", ";Campground", "<Motorcycle", "=Railroad engine", ">Car", "?File server",
    "@Hurricane", "AAid station", "BBBS", "CCanoe", "EEyeball", "FFarm vehicle", "GGrid square", "HHotel", "ITCP/IP", "KSchool", "MMacAPRS",
    "NNTS station", "OBalloon", "PPolice", "RRecreational vehicle", "SSpace shuttle", "TSSTV", "UBus", "VATV", "WWeather service", "XHelicopter",
    "YYacht", "[Person", "\\DF triangle", "]Post office", "^Large aircraft", "_Weather station", "`Dish antenna", "aAmbulance", "bBicycle",
    "cIncident command post", "dFire department", "eHorse", "fFire truck", "gGlider", "hHospital", "iIOTA", "jJeep", "kTruck", "lLaptop",
    "mMic-E repeater", "nNode", "oEOC", "pRover", "qGrid square", "rAntenna", "sShip", "tTruck stop", "uTruck (18 wheeler)", "vVan", "wWater station",
    "xxAPRS", "yYagi at QTH", "zShelter", "0Numbered circle 0", "1Numbered circle 1", "2Numbered circle 2", "3Numbered circle 3", "4Numbered circle 4",
    "5Numbered circle 5", "6Numbered circle 6", "7Numbered circle 7", "8Numbered circle 8", "9Numbered circle 9"};
static const char* const kAlternate[] = {
    "#Digipeater (overlay)", "&Gateway", "'Crash site", "-House (HF)", "0Circle (overlay)", ">Car (overlay)", "ABox", "WWeather service (overlay)",
    "_Weather station (overlay)", "^Aircraft (overlay)", "aARES/RACES", "kSUV", "nNode (overlay)", "sBoat (overlay)", "uTruck (overlay)",
    "vVan (overlay)", "jJeep", "hHam store", "rRestrooms", "zShelter", "iInformation", "$Bank", "%Power plant", "(Cloud", ")Firewall", "*Snow",
    "+Church", ",Girl Scouts", ".Ambiguous", "/Waypoint", ":Hail", ";Park", "<Advisory", "=APRStt", "?Info kiosk", "@Hurricane", "!Emergency",
    "\"Cloudy", "BBlowing snow", "CCoast Guard", "DDrizzle", "ESmoke", "FFreezing rain", "GSnow shower", "HHaze", "IRain shower", "JLightning",
    "KKenwood", "LLighthouse", "MMARS", "NNavigation buoy", "ORocket", "PParking", "QEarthquake", "RRestaurant", "SSatellite", "TThunderstorm",
    "USunny", "VVORTAC", "XPharmacy", "YYacht club", "ZWalmart"};

string Parsed::symbolName() const {
    if (code.empty()) return "";
    if (table != "/")
        for (const char* s : kAlternate)
            if (code.size() == 1 && s[0] == code[0]) return s + 1;
    for (const char* s : kPrimary)
        if (code.size() == 1 && s[0] == code[0]) return s + 1;
    return "Symbol " + string(table == "/" ? "/" : "\\") + code;
}

// ------------------------------------------------------------------ result

void Parsed::set(const char* key, const string& json) {
    for (Field& f : fields)
        if (!std::strcmp(f.key, key)) {
            f.json = json;
            return;
        }
    fields.push_back({key, json});
}

const string* Parsed::find(const char* key) const {
    for (const Field& f : fields)
        if (!std::strcmp(f.key, key)) return &f.json;
    return nullptr;
}

string Parsed::json() const {
    Json j;
    j.add("type", type);
    if (pos) j.add("lat", pos->lat, 6).add("lon", pos->lon, 6);
    if (!code.empty()) j.add("symbol", symbol()).add("symbol_name", symbolName());
    if (!overlay.empty()) j.add("overlay", overlay);
    if (!object.empty()) j.raw("object", Json().add("name", object).add("live", live).str());
    for (const Field& f : fields) j.raw(f.key, f.json);
    if (!comment.empty()) j.add("comment", comment);
    return j.str();
}

static void place(Parsed& p, double lat, double lon) {      // damaged or invented positions do not count
    if (std::fabs(lat) <= 90 && std::fabs(lon) <= 180) p.pos = LatLon{lat, lon};
}

// ------------------------------------------------------------------ AX.25

std::optional<Ax25> parseFrame(const string& f) {
    std::vector<Digi> a;
    size_t pos = 0;
    for (bool last = false; !last; pos += 7) {
        if (pos + 7 > f.size() || a.size() >= 10) return {};
        string call;
        for (size_t i = pos; i < pos + 6; ++i) {
            if (f[i] & 1) return {};
            call += static_cast<char>(code(f[i]) >> 1);
        }
        while (!call.empty() && call.back() == ' ') call.pop_back();
        if (call.empty()) return {};
        for (char c : call)
            if (!isUpper(c) && !isDigit(c)) return {};
        const int b = code(f[pos + 6]), ssid = b >> 1 & 15;
        if (ssid) call += "-" + std::to_string(ssid);
        a.push_back({call, (b & 0x80) != 0});
        last = b & 1;
    }
    if (a.size() < 2 || pos >= f.size() || (code(f[pos]) & 0xEF) != 0x03) return {};
    Ax25 r;
    r.dst = a[0].call;
    r.src = a[1].call;
    r.path.assign(a.begin() + 2, a.end());
    if (pos + 2 < f.size()) r.info = f.substr(pos + 2);     // after the control and protocol bytes
    return r;
}

string pathText(const std::vector<Digi>& path) {
    string o;
    for (const Digi& d : path) o += (o.empty() ? "" : ",") + d.call + (d.used ? "*" : "");
    return o;
}

string monitorText(const Ax25& f) {
    string o = f.src + ">" + f.dst + (f.path.empty() ? "" : "," + pathText(f.path)) + ":";
    for (char c : text(f.info)) {
        if (c == '\r') continue;
        o += c == '\n' ? ' ' : code(c) >= 0x20 || c == '\t' ? c : '.';
    }
    return o;
}

// ------------------------------------------------------------------ positions

// ddmm.hhN/dddmm.hhW> with spaces for the digits that are not told.
static size_t plainPosition(const string& s, Parsed& p) {
    if (s.size() < 19) return 0;
    const auto field = [&](size_t a, int whole) {           // whole + 2 digits or spaces, a point, 2 digits or spaces
        for (int i = 0; i < whole; ++i)
            if (!isDigit(s[a + i])) return false;
        for (size_t i : {a + whole, a + whole + 1, a + whole + 3, a + whole + 4})
            if (!isDigit(s[i]) && s[i] != ' ') return false;
        return s[a + whole + 2] == '.';
    };
    if (!field(0, 2) || (s[7] != 'N' && s[7] != 'S') || !field(9, 3) || (s[17] != 'E' && s[17] != 'W')) return 0;
    string la = s.substr(0, 4) + s.substr(5, 2), lo = s.substr(9, 5) + s.substr(15, 2);
    const auto spaces = std::count(la.begin(), la.end(), ' ');
    p.table = text(s.substr(8, 1));
    p.code = text(s.substr(18, 1));
    if (spaces) p.set("ambiguity", std::to_string(spaces));
    if (spaces >= 4 || std::count(lo.begin(), lo.end(), ' ') >= 4) {
        p.set("ambiguity", "4");
        return 19;
    }
    for (string* t : {&la, &lo}) {                          // the middle of what is possible
        const size_t i = t->find(' ');
        if (i != string::npos) (*t)[i] = '5';
        std::replace(t->begin(), t->end(), ' ', '0');
    }
    const double lat = digits(la, 0, 2) + (digits(la, 2, 2) + digits(la, 4, 2) / 100.0) / 60, lon = digits(lo, 0, 3) + (digits(lo, 3, 2) + digits(lo, 5, 2) / 100.0) / 60;
    place(p, s[7] == 'S' ? -lat : lat, s[17] == 'W' ? -lon : lon);
    return 19;
}

static int base91(const string& s, size_t i, int n) {
    int v = 0;
    for (int k = 0; k < n; ++k) v = v * 91 + (code(s[i + k]) - 33);
    return v;
}

static size_t compressedPosition(const string& s, Parsed& p) {
    for (int i = 1; i < 9; ++i)
        if (code(s[i]) < 33 || code(s[i]) > 124) return 0;
    const char t = s[0];
    const bool plain = t == '/' || t == '\\';
    place(p, 90 - base91(s, 1, 4) / 380926.0, -180 + base91(s, 5, 4) / 190463.0);
    p.table = plain ? string(1, t) : "\\";
    p.code = text(s.substr(9, 1));
    if (!plain) p.overlay = string(1, t >= 'a' && t <= 'j' ? static_cast<char>(t - 'a' + '0') : t);
    p.set("compressed", "true");
    const int c = code(s[10]) - 33, v = code(s[11]) - 33, kind = code(s[12]) - 33;
    if (s[10] == ' ' || c < 0 || c > 93 || v < 0 || v > 93) return 13;
    if ((kind >> 3 & 3) == 2) {
        p.set("altitude_m", num(std::pow(1.002, c * 91 + v) * kFoot, 1));
    } else if (c <= 89) {
        p.set("course", std::to_string(c * 4));
        p.set("speed_kmh", num((std::pow(1.08, v) - 1) * kKnot, 1));
    } else if (s[10] == '{') {
        p.set("range_km", num(2 * std::pow(1.08, v) * kMile, 1));
    }
    return 13;
}

// Characters used, 0 = there is no position.
static size_t position(const string& s, Parsed& p) {
    if (const size_t n = plainPosition(s, p)) return n;
    return s.size() >= 13 && (s[0] == '/' || s[0] == '\\' || isAlpha(s[0])) ? compressedPosition(s, p) : 0;
}

// "/A=001234" anywhere: altitude in feet; it is cut out.
static void altitude(string& s, Parsed& p) {
    for (size_t i = s.find("/A="); i != string::npos; i = s.find("/A=", i + 1)) {
        const int sign = i + 3 < s.size() && s[i + 3] == '-';
        const int v = digits(s, i + 3 + sign, 6);
        if (v < 0) continue;
        p.set("altitude_m", num((sign ? -v : v) * kFoot, 1));
        s.erase(i, 9 + sign);
        return;
    }
}

// "!wab!": one more digit of the position.
static void precision(string& s, Parsed& p) {
    for (size_t i = s.find('!'); i != string::npos && i + 5 <= s.size(); i = s.find('!', i + 1)) {
        const char k = s[i + 1], a = s[i + 2], b = s[i + 3];
        if (!isAlpha(k) || a == '\n' || b == '\n' || s[i + 4] != '!') continue;
        double da, db;
        if (!isUpper(k)) {
            da = (code(a) - 33) / 91.0 / 6000;
            db = (code(b) - 33) / 91.0 / 6000;
        } else if (isDigit(a) && isDigit(b)) {
            da = (a - '0') / 60000.0;
            db = (b - '0') / 60000.0;
        } else {
            return;
        }
        if (!p.pos) return;
        place(p, p.pos->lat + (p.pos->lat >= 0 ? da : -da), p.pos->lon + (p.pos->lon >= 0 ? db : -db));
        s.erase(i, 5);
        return;
    }
}

// Course and speed, station data or range, altitude, and the comment.
static void extension(string s, Parsed& p) {
    if (!s.compare(0, 3, "PHG") && digits(s, 3, 4) >= 0) {
        const int w = s[3] - '0', h = s[4] - '0', g = s[5] - '0', d = s[6] - '0';
        Json j;
        j.add("power_w", w * w).add("height_m", 10 * (1 << h) * kFoot, 1).add("gain_dbi", g);
        p.set("phg", (d ? j.add("directivity_deg", d * 45) : j.null("directivity_deg")).str());
        s.erase(0, 7);
    } else if (!s.compare(0, 3, "RNG") && digits(s, 3, 4) >= 0) {
        p.set("range_km", num(digits(s, 3, 4) * kMile, 1));
        s.erase(0, 7);
    } else if (digits(s, 0, 3) >= 0 && s[3] == '/' && digits(s, 4, 3) >= 0) {
        if (digits(s, 0, 3) <= 360 && !p.find("course")) {
            p.set("course", std::to_string(digits(s, 0, 3)));
            p.set("speed_kmh", num(digits(s, 4, 3) * kKnot, 1));
        }
        s.erase(0, 7);
    }
    altitude(s, p);
    precision(s, p);
    p.comment = text(strip(s));
}

// ------------------------------------------------------------------ weather

// Value of a weather field: -> 0 = wrong, 1 = not known (points or spaces), 2 = v.
static int weatherValue(const string& s, size_t i, int n, int& v) {
    if (i + static_cast<size_t>(n) > s.size()) return 0;
    const string t = s.substr(i, n);
    if (t.find_first_not_of('.') == string::npos || t.find_first_not_of(' ') == string::npos) return 1;
    const int neg = t[0] == '-';
    v = n > neg ? digits(t, neg, n - neg) : -1;
    if (v < 0) return 0;
    if (neg) v = -v;
    return 2;
}

static void weather(const string& in, Parsed& p) {
    string s = strip(in);
    std::vector<Field> f;
    const auto set = [&](const char* key, const string& json) {
        for (Field& x : f)
            if (!std::strcmp(x.key, key)) {
                x.json = json;
                return;
            }
        f.push_back({key, json});
    };
    int v = 0, w = 0;
    bool wind = false;
    if (s.size() >= 7 && s[3] == '/' && s[0] != '-' && s[4] != '-') {   // direction / speed of the reports with a position
        const int a = weatherValue(s, 0, 3, v), b = weatherValue(s, 4, 3, w);
        if (a && b) {
            if (a == 2) set("wind_dir", std::to_string(v));
            if (b == 2) set("wind_speed_kmh", num(w * kMile, 1));
            wind = b == 2;
            s.erase(0, 7);
        }
    }
    size_t i = 0;
    while (i < s.size()) {
        const char k = s[i];
        const int n = k == 'h' ? 2 : k == 'b' ? 5 : std::strchr("csgtrpPLlF#", k) && k ? 3 : 0;
        const int kind = n ? weatherValue(s, i + 1, n, v) : 0;
        if (!kind) break;
        i += static_cast<size_t>(n) + 1;
        if (kind == 1) continue;
        switch (k) {
            case 'c': set("wind_dir", std::to_string(v)); break;
            case 's':
                set(wind ? "snow_mm" : "wind_speed_kmh", num(v * (wind ? 25.4 : kMile), 1));
                wind = true;
                break;
            case 'g': set("gust_kmh", num(v * kMile, 1)); break;
            case 't': set("temp_c", num((v - 32) * 5 / 9.0, 1)); break;
            case 'r': set("rain_1h_mm", num(v * 0.254, 1)); break;
            case 'p': set("rain_24h_mm", num(v * 0.254, 1)); break;
            case 'P': set("rain_midnight_mm", num(v * 0.254, 1)); break;
            case 'h': set("humidity", std::to_string(v ? v : 100)); break;
            case 'b': set("pressure_hpa", num(v / 10.0, 1)); break;
            case 'L': set("luminosity", std::to_string(v)); break;
            case 'l': set("luminosity", std::to_string(v + 1000)); break;
            default: break;
        }
    }
    const string tail = text(strip(s.substr(i)));
    if (!tail.empty()) p.comment = tail;
    if (f.empty()) return;
    Json j;
    for (const Field& x : f) j.raw(x.key, x.json);
    p.set("weather", j.str());
}

// ------------------------------------------------------------------ Mic-E

static bool micE(const string& dst, const string& info, Parsed& p) {
    static const char* const kStd[] = {"Emergency", "Priority", "Special", "Committed", "Returning", "In Service", "En Route", "Off Duty"};
    static const char* const kCustom[] = {"Emergency", "Custom 6", "Custom 5", "Custom 4", "Custom 3", "Custom 2", "Custom 1", "Custom 0"};
    if (info.size() < 9 || dst.size() < 6) return false;
    int d[6], bits = 0, amb = 0;
    bool custom = false, standard = false;
    for (int i = 0; i < 6; ++i) {
        const char c = dst[i];
        int bit = 1;
        if (isDigit(c)) {
            d[i] = c - '0';
            bit = 0;
        } else if (c >= 'A' && c <= 'J') {
            d[i] = c - 'A';
            custom = true;
        } else if (c == 'K' || c == 'L' || c == 'Z') {      // digit not told
            d[i] = 0;
            bit = c != 'L';
            custom |= c == 'K';
            standard |= c == 'Z';
            ++amb;
        } else if (c >= 'P' && c <= 'Y') {
            d[i] = c - 'P';
            standard = true;
        } else {
            return false;
        }
        if (i < 3) bits = bits << 1 | bit;
    }
    const auto high = [&](int i) { return dst[i] >= 'P' && dst[i] <= 'Z'; };
    const auto raw = [&](int i) { return code(info[i]) - 28; };
    const double lat = d[0] * 10 + d[1] + (d[2] * 10 + d[3] + (d[4] * 10 + d[5]) / 100.0) / 60;
    int deg = raw(1) + (high(4) ? 100 : 0);
    if (deg >= 180 && deg <= 189) deg -= 80;
    else if (deg >= 190 && deg <= 199) deg -= 190;
    const int mn = raw(2) >= 60 ? raw(2) - 60 : raw(2), hu = raw(3), dc = raw(5);
    if (mn < 0 || mn >= 60 || hu < 0 || hu >= 100 || deg < 0 || deg > 180) return false;
    const double lon = deg + (mn + hu / 100.0) / 60;
    const int tens = (dc + 100) / 10 - 10, units = dc - 10 * tens;
    const int speed = raw(4) * 10 + tens, course = units * 100 + raw(6);
    place(p, high(3) ? lat : -lat, high(5) ? -lon : lon);
    p.code = text(info.substr(7, 1));
    p.table = text(info.substr(8, 1));
    p.set("mice_message", Json::quote((custom && !standard ? kCustom : kStd)[bits]));
    if (speed >= 0) {                                       // less: damaged characters
        p.set("speed_kmh", num((speed >= 800 ? speed - 800 : speed) * kKnot, 1));
        if (const int c = course >= 400 ? course - 400 : course) p.set("course", std::to_string(c));
    }
    if (amb) p.set("ambiguity", std::to_string(amb));
    string rest = info.substr(9);
    for (size_t i = rest.find('}', 3); i != string::npos && i >= 3; i = rest.find('}', i + 1)) {
        if (rest.find('\n', i - 3) < i) continue;
        bool ok = true;
        for (size_t k = i - 3; k < i; ++k) ok &= code(rest[k]) >= 33 && code(rest[k]) <= 124;
        if (ok) {
            p.set("altitude_m", std::to_string(base91(rest, i - 3, 3) - 10000));
            rest.erase(i - 3, 4);
        }
        break;
    }
    rest = strip(rest);
    if (!rest.empty() && (rest[0] == '>' || rest[0] == ']')) {          // marks of the maker
        p.set("radio", "\"Kenwood\"");
        rest = strip(rest.substr(1), "\r\n ");
    }
    p.comment = text(rest);
    return true;
}

// ------------------------------------------------------------------ messages, telemetry, NMEA

// 1 to 5 letters or digits from i to the end -> the identifier.
static string ident(const string& s, size_t i) {
    const string t = s.substr(std::min(i, s.size()));
    return !t.empty() && t.size() <= 5 && std::all_of(t.begin(), t.end(), isWord) ? t : "";
}

static string message(const string& body) {
    const string to = strip(body.substr(0, 9));
    string t = body.size() > 10 && body[9] == ':' ? body.substr(10) : "";
    while (!t.empty() && (t.back() == '\r' || t.back() == '\n')) t.pop_back();
    Json j;
    j.add("to", text(to));
    for (const char* k : {"ack", "rej"})
        if (!t.compare(0, 3, k)) {
            const string id = ident(strip(t), 3);
            if (!id.empty()) return j.add("kind", k).add("id", id).str();
        }
    for (size_t i = t.find('{'); i != string::npos; i = t.find('{', i + 1)) {      // {id, or {id}reply
        const size_t e = t.find('}', i);
        const string id = ident(t.substr(0, e), i + 1);
        if (id.empty() || (e != string::npos && e + 1 < t.size() && ident(t, e + 1).empty())) continue;
        j.add("id", id);
        t.resize(i);
        break;
    }
    string head = to.substr(0, 3);
    for (char& c : head) c = c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c;
    const bool bulletin = head == "BLN" || head == "NWS" || head == "SKY" || head == "CWA" || head == "BUL";
    return j.add("kind", bulletin ? "bulletin" : "message").add("text", text(t)).str();
}

static string telemetry(const string& s) {                  // #seq,five values,eight bits, or ""
    size_t i = 1;
    while (i < s.size() && isWord(s[i])) ++i;
    if (i == 1) return "";
    const string seq = s.substr(1, i - 1);
    string analog = "[";
    for (int k = 0; k < 5; ++k) {
        if (i >= s.size() || s[i] != ',') return "";
        size_t e = ++i;
        while (e < s.size() && e < i + 3 && isDigit(s[e])) ++e;
        if (e == i) return "";
        analog += (k ? "," : "") + std::to_string(std::stoi(s.substr(i, e - i)));
        i = e;
    }
    Json j;
    j.add("seq", seq).raw("analog", analog + "]");
    if (i + 9 <= s.size() && s[i] == ',' && s.find_first_not_of("01", i + 1) >= i + 9) {
        j.add("digital", s.substr(i + 1, 8));
        i += 9;
    }
    const string rest = strip(strip(s.substr(i)), ", ");
    if (!rest.empty()) j.add("comment", text(rest));
    return j.str();
}

static bool decimal(const string& s, double& v) {
    const size_t a = !s.empty() && (s[0] == '-' || s[0] == '+');
    if (s.size() > 16 || s.find_first_of("0123456789", a) == string::npos || s.find_first_not_of("0123456789.", a) != string::npos ||
        std::count(s.begin(), s.end(), '.') > 1) return false;
    v = std::strtod(s.c_str(), nullptr);
    return true;
}

static void nmea(const string& line, Parsed& p) {
    std::vector<string> f{""};
    for (char c : line.substr(0, line.find('*'))) {
        if (c == ',') f.emplace_back();
        else f.back() += c;
    }
    const string& id = f[0];
    const string kind = id.size() >= 3 ? id.substr(id.size() - 3) : "";
    const size_t at = kind == "GGA" && f.size() > 9 ? 2 : kind == "RMC" && f.size() > 8 ? 3 : kind == "GLL" && f.size() > 4 ? 1 : 0;
    double la = 0, lo = 0, v = 0, course = 0;
    if (!at || digits(f[at], 0, 2) < 0 || digits(f[at + 2], 0, 3) < 0 || !decimal(f[at].substr(2), la) || !decimal(f[at + 2].substr(3), lo)) return;
    const bool speed = kind == "RMC" && !f[7].empty(), dir = kind == "RMC" && !f[8].empty(), alt = kind == "GGA" && !f[9].empty();
    if ((speed && !decimal(f[7], v)) || (alt && !decimal(f[9], v)) || (dir && !decimal(f[8], course))) return;
    la = digits(f[at], 0, 2) + la / 60;
    lo = digits(f[at + 2], 0, 3) + lo / 60;
    place(p, f[at + 1] == "S" ? -la : la, f[at + 3] == "W" ? -lo : lo);
    if (alt) p.set("altitude_m", num(v, 1));
    if (speed) p.set("speed_kmh", num(v * kKnot, 1));
    if (dir) p.set("course", num(course, 0));
    p.type = "nmea";
    p.comment = text(strip(line).substr(0, 80));
    p.table = "/";
    p.code = ">";
}

// ------------------------------------------------------------------ entry point

// Time stamp at the start: 092345z, 092345/, 092345h or 8 digits; it is cut off.
static bool timestamp(string& s, Parsed& p) {
    size_t n = 0;
    if (s.size() > 6 && digits(s, 0, 6) >= 0 && (s[6] == 'z' || s[6] == 'h' || s[6] == '/')) n = 7;
    else if (digits(s, 0, 8) >= 0) n = 8;
    if (!n) return false;
    p.set("timestamp", Json::quote(s.substr(0, n)));
    s.erase(0, n);
    return true;
}

Parsed parse(const string& dst, const string& info) {
    Parsed p;
    if (info.empty()) return p;
    const char kind = info[0];
    string body = info.substr(1);
    switch (kind) {
        case '!': case '=': case '/': case '@': {
            p.set("messaging", kind == '=' || kind == '@' ? "true" : "false");
            if ((kind == '/' || kind == '@') && !timestamp(body, p)) break;
            const size_t n = position(body, p);
            if (!n) {
                if (!body.empty() && body[0] == '$') nmea(body, p);
                break;
            }
            p.type = "position";
            if (p.code == "_") {
                weather(body.substr(n), p);
                if (p.find("weather")) p.type = "weather";
            } else {
                extension(body.substr(n), p);
            }
            break;
        }
        case '`': case '\'':
            if (!micE(dst, info, p)) break;
            p.type = "mic-e";
            p.set("mice_current", kind == '`' ? "true" : "false");
            break;
        case '_':
            if (digits(body, 0, 8) < 0) break;
            p.set("timestamp", Json::quote(body.substr(0, 8)));
            weather(body.substr(8), p);
            if (p.find("weather")) p.type = "weather";
            break;
        case ':':
            p.set("message", message(body));
            p.type = "message";
            break;
        case ';': case ')': {
            size_t n = 9;
            if (kind == ')') n = std::min(body.find_first_of("!_"), body.size());
            if (n < 3 || n > 9 || n >= body.size() || !std::strchr(kind == ';' ? "*_" : "!_", body[n]) || !body[n]) break;
            p.object = text(strip(body.substr(0, n)));
            p.live = body[n] != '_';
            body.erase(0, n + 1);
            if (kind == ';') timestamp(body, p);
            n = position(body, p);
            if (!n) break;
            p.type = kind == ';' ? "object" : "item";
            if (kind == ';' && p.code == "_") weather(body.substr(n), p);
            else extension(body.substr(n), p);
            break;
        }
        case '>':
            if (digits(body, 0, 6) >= 0 && body.size() > 6 && body[6] == 'z') {
                p.set("timestamp", Json::quote(body.substr(0, 7)));
                body.erase(0, 7);
            }
            p.type = "status";
            p.comment = text(strip(body));
            break;
        case 'T':
            if (!body.empty() && body[0] == '#') {
                const string t = telemetry(body);
                if (t.empty()) break;
                p.set("telemetry", t);
                p.type = "telemetry";
            }
            break;
        case '$':
            nmea(info, p);
            break;
        case '<': case '?': case '}':
            p.type = kind == '<' ? "capabilities" : kind == '?' ? "query" : "thirdparty";
            p.comment = text(strip(body));
            break;
        default:
            break;
    }
    return p;
}

}  // namespace sdr::aprs
