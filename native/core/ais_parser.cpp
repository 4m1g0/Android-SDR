// AIS messages (ITU-R M.1371-5): message bits -> fields and NMEA !AIVDM sentences.  Units: degrees, knots, metres.
#include "ais.h"
#include "json.h"

namespace sdr::ais {

static const char kSixbit[] = "@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_ !\"#$%&'()*+,-./0123456789:;<=>?";

static const char* const kNavStatus[16] = {
    "Under way using engine", "At anchor", "Not under command", "Restricted manoeuvrability", "Constrained by her draught",
    "Moored", "Aground", "Engaged in fishing", "Under way sailing", "Reserved (HSC)", "Reserved (WIG)",
    "Towing astern", "Pushing ahead / towing alongside", "Reserved", "AIS-SART active", nullptr};
static const char* const kEpfd[] = {nullptr, "GPS", "GLONASS", "GPS + GLONASS", "Loran-C", "Chayka", "Integrated navigation", "Surveyed", "Galileo"};
static const char* const kAidTypes[32] = {
    "Aid to navigation", "Reference point", "RACON", "Fixed structure off shore", "Emergency wreck marking buoy",
    "Light, without sectors", "Light, with sectors", "Leading light front", "Leading light rear", "Beacon, cardinal N",
    "Beacon, cardinal E", "Beacon, cardinal S", "Beacon, cardinal W", "Beacon, port hand", "Beacon, starboard hand",
    "Beacon, preferred channel port hand", "Beacon, preferred channel starboard hand", "Beacon, isolated danger",
    "Beacon, safe water", "Beacon, special mark", "Cardinal mark N", "Cardinal mark E", "Cardinal mark S",
    "Cardinal mark W", "Port hand mark", "Starboard hand mark", "Preferred channel port hand",
    "Preferred channel starboard hand", "Isolated danger", "Safe water", "Special mark", "Light vessel / LANBY / rig"};
static const char* const kShip30[] = {"Fishing", "Towing", "Towing (large)", "Dredging", "Diving", "Military", "Sailing", "Pleasure craft"};
static const char* const kShip50[] = {"Pilot vessel", "Search and rescue", "Tug", "Port tender", "Anti-pollution", "Law enforcement",
                                      "Local vessel", "Local vessel", "Medical transport", "Non-combatant"};
static const char* const kShipTens[10] = {nullptr, nullptr, "Wing in ground", nullptr, "High-speed craft", nullptr, "Passenger", "Cargo", "Tanker", "Other"};

// Maritime identification digits: "code,code name|"
static const char kMids[] =
    "201 Albania|202 Andorra|203 Austria|204 Azores (Portugal)|205 Belgium|206 Belarus|207 Bulgaria|208 Vatican City|209,210,212 Cyprus|"
    "211,218 Germany|213 Georgia|214 Moldova|215,229,248,249,256 Malta|216 Armenia|219,220 Denmark|224,225 Spain|226,227,228 France|"
    "230 Finland|231 Faroe Islands|232,233,234,235 United Kingdom|236 Gibraltar|237,239,240,241 Greece|238 Croatia|242 Morocco|"
    "243 Hungary|244,245,246 Netherlands|247 Italy|250 Ireland|251 Iceland|252 Liechtenstein|253 Luxembourg|254 Monaco|"
    "255 Madeira (Portugal)|257,258,259 Norway|261 Poland|262 Montenegro|263 Portugal|264 Romania|265,266 Sweden|267 Slovakia|"
    "268 San Marino|269 Switzerland|270 Czechia|271 Turkey|272 Ukraine|273 Russia|274 North Macedonia|275 Latvia|276 Estonia|"
    "277 Lithuania|278 Slovenia|279 Serbia|301 Anguilla|303 Alaska (USA)|304,305 Antigua and Barbuda|306 Dutch Caribbean|307 Aruba|"
    "308,309,311 Bahamas|310 Bermuda|312 Belize|314 Barbados|316 Canada|319 Cayman Islands|321 Costa Rica|323 Cuba|325 Dominica|"
    "327 Dominican Republic|329 Guadeloupe (France)|330 Grenada|331 Greenland|332 Guatemala|334 Honduras|336 Haiti|"
    "338,366,367,368,369 United States|339 Jamaica|341 Saint Kitts and Nevis|343 Saint Lucia|345 Mexico|347 Martinique (France)|"
    "348 Montserrat|350 Nicaragua|351,352,353,354,355,356,357,370,371,372,373,374 Panama|358 Puerto Rico|359 El Salvador|"
    "361 Saint Pierre and Miquelon|362 Trinidad and Tobago|364 Turks and Caicos Islands|375,376,377 Saint Vincent and the Grenadines|"
    "378 British Virgin Islands|379 US Virgin Islands|401 Afghanistan|403 Saudi Arabia|405 Bangladesh|408 Bahrain|410 Bhutan|"
    "412,413,414 China|416 Taiwan|417 Sri Lanka|419 India|422 Iran|423 Azerbaijan|425 Iraq|428 Israel|431,432 Japan|434 Turkmenistan|"
    "436 Kazakhstan|437 Uzbekistan|438 Jordan|440,441 South Korea|443 Palestine|445 North Korea|447 Kuwait|450 Lebanon|451 Kyrgyzstan|"
    "453 Macao|455 Maldives|457 Mongolia|459 Nepal|461 Oman|463 Pakistan|466 Qatar|468 Syria|470,471 United Arab Emirates|"
    "472 Tajikistan|473,475 Yemen|477 Hong Kong|478 Bosnia and Herzegovina|501 Adelie Land (France)|503 Australia|506 Myanmar|"
    "508 Brunei|510 Micronesia|511 Palau|512 New Zealand|514,515 Cambodia|516 Christmas Island|518 Cook Islands|520 Fiji|"
    "523 Cocos Islands|525 Indonesia|529 Kiribati|531 Laos|533 Malaysia|536 Northern Mariana Islands|538 Marshall Islands|"
    "540 New Caledonia|542 Niue|544 Nauru|546 French Polynesia|548 Philippines|550 Timor-Leste|553 Papua New Guinea|"
    "555 Pitcairn Islands|557 Solomon Islands|559 American Samoa|561 Samoa|563,564,565,566 Singapore|567 Thailand|570 Tonga|572 Tuvalu|"
    "574 Vietnam|576,577 Vanuatu|578 Wallis and Futuna|601 South Africa|603 Angola|605 Algeria|607 Saint Paul and Amsterdam Islands|"
    "608 Ascension Island|609 Burundi|610 Benin|611 Botswana|612 Central African Republic|613 Cameroon|615 Congo|616 Comoros|"
    "617 Cabo Verde|618 Crozet Islands|619 Ivory Coast|620 Comoros|621 Djibouti|622 Egypt|624 Ethiopia|625 Eritrea|626 Gabon|627 Ghana|"
    "629 Gambia|630 Guinea-Bissau|631 Equatorial Guinea|632 Guinea|633 Burkina Faso|634 Kenya|635 Kerguelen Islands|636,637 Liberia|"
    "638 South Sudan|642 Libya|644 Lesotho|645 Mauritius|647 Madagascar|649 Mali|650 Mozambique|654 Mauritania|655 Malawi|656 Niger|"
    "657 Nigeria|659 Namibia|660 Reunion (France)|661 Rwanda|662 Sudan|663 Senegal|664 Seychelles|665 Saint Helena|666 Somalia|"
    "667 Sierra Leone|668 Sao Tome and Principe|669 Eswatini|670 Chad|671 Togo|672 Tunisia|674,677 Tanzania|675 Uganda|676 DR Congo|"
    "678 Zambia|679 Zimbabwe|701 Argentina|710 Brazil|720 Bolivia|725 Chile|730 Colombia|735 Ecuador|740 Falkland Islands|"
    "745 French Guiana|750 Guyana|755 Paraguay|760 Peru|765 Suriname|770 Uruguay|775 Venezuela|";

// Message bits a real transmission of each type can have: noise with a lucky CRC is dropped.
static const int kLengthsOf[28][2] = {{1, 0}, {168, 168}, {168, 168}, {168, 168}, {168, 168}, {420, 426}, {88, 1008}, {72, 168}, {56, 1008}, {168, 168},
                                      {72, 72}, {168, 168}, {72, 1008}, {72, 168}, {40, 1008}, {88, 168}, {96, 168}, {80, 816}, {168, 168}, {312, 312},
                                      {72, 168}, {268, 368}, {168, 168}, {160, 168}, {160, 168}, {40, 168}, {60, 1064}, {96, 168}};

// ------------------------------------------------------------------ names

static std::string digits(uint32_t mmsi) {
    char b[16];
    std::snprintf(b, sizeof b, "%09u", static_cast<unsigned>(mmsi));
    return b;
}

static bool starts(const std::string& s, const char* prefix) { return s.rfind(prefix, 0) == 0; }

static std::string country(uint32_t mmsi) {
    static const std::vector<std::string> names = [] {
        std::vector<std::string> v(1000);
        const std::string all = kMids;
        for (size_t a = 0, e; (e = all.find('|', a)) != std::string::npos; a = e + 1) {
            const size_t sp = all.find(' ', a);
            for (size_t p = a; p < sp; p += 4) v[std::stoul(all.substr(p, 3))] = all.substr(sp + 1, e - sp - 1);
        }
        return v;
    }();
    const std::string s = digits(mmsi);
    if (starts(s, "97")) return "";
    const size_t at = starts(s, "111") ? 3 : starts(s, "00") || starts(s, "99") || starts(s, "98") ? 2 : starts(s, "0") || starts(s, "8") ? 1 : 0;
    return names[std::stoul(s.substr(at, 3))];
}

static const char* kindOf(uint32_t mmsi) {          // what the format of an MMSI says
    static const char* const kPrefix[][2] = {{"970", "sart"}, {"972", "mob"}, {"974", "epirb"}, {"111", "aircraft"}, {"99", "aton"},
                                             {"98", "craft"}, {"00", "base"}, {"0", "group"}, {"8", "handheld"}};
    const std::string s = digits(mmsi);
    for (const auto& p : kPrefix)
        if (starts(s, p[0])) return p[1];
    return "ship";
}

static std::string shipType(int code) {
    if (code <= 0) return "";
    if (code >= 30 && code <= 37) return kShip30[code - 30];
    if (code >= 50 && code <= 59) return kShip50[code - 50];
    const char* name = code < 100 ? kShipTens[code / 10] : nullptr;
    if (!name) return "Type " + std::to_string(code);
    const int k = code % 10;
    return k >= 1 && k <= 4 && code < 90 ? std::string(name) + ", hazardous " + "ABCD"[k - 1] : name;
}

// ------------------------------------------------------------------ fields

const Field* Message::find(const char* key) const {
    for (const Field& f : fields)
        if (!std::char_traits<char>::compare(f.key, key, std::char_traits<char>::length(key) + 1)) return &f;
    return nullptr;
}

std::string Message::text(const char* key) const {
    const Field* f = find(key);
    return f ? f->text : "";
}

namespace {

using Num = std::optional<int>;

class Reader {
public:
    Reader(const std::string& bits, Message& m) : b_(bits), m_(m) {}
    int size() const { return static_cast<int>(b_.size()); }

    Num u(int at, int n, int na = -1) const {       // na: value that means "not available"
        if (at + n > size()) return {};
        int v = 0;
        for (int i = at; i < at + n; ++i) v = v << 1 | (b_[i] == '1');
        if (v == na) return {};
        return v;
    }
    Num s(int at, int n) const {
        const Num v = u(at, n);
        return v && *v >> (n - 1) ? Num(*v - (1 << n)) : v;
    }
    std::string text(int at, int n) const {
        std::string t;
        for (int i = at; i + 6 <= std::min(at + n, size()); i += 6) {
            const char c = kSixbit[*u(i, 6) & 63];
            if (c == '@') break;
            t += c;
        }
        t.erase(0, std::min(t.find_first_not_of(' '), t.size()));
        t.erase(t.find_last_not_of(' ') + 1);
        return t;
    }

    void put(const char* key, const Num& v) { m_.fields.push_back({key, v ? std::to_string(*v) : "null", ""}); }
    void put(const char* key, const std::string& v) { m_.fields.push_back({key, v.empty() ? "null" : Json::quote(v), v}); }
    void put(const char* key, const std::optional<double>& v, int decimals) { m_.fields.push_back({key, v ? Json::number(*v, decimals) : "null", ""}); }
    void flag(const char* key, int at) {
        const Num v = u(at, 1);
        m_.fields.push_back({key, v ? (*v ? "true" : "false") : "null", ""});
    }

    void pos(int at, int nlon = 28, double scale = 600000) {
        const Num lon = s(at, nlon), lat = s(at + nlon, nlon - 1);
        if (lon && lat && std::abs(*lon) <= 180 * scale && std::abs(*lat) <= 90 * scale) m_.pos = LatLon{*lat / scale, *lon / scale};
        put("lat", m_.pos ? std::optional<double>(m_.pos->lat) : std::nullopt, 6);                   // 181 / 91 degrees: not available
        put("lon", m_.pos ? std::optional<double>(m_.pos->lon) : std::nullopt, 6);
    }
    void course(int at) { tenths("course", under(u(at, 12), 3600)); }
    void speed(int at) {
        const Num v = u(at, 10, 1023);                                  // 102.2: that or more
        tenths("speed", v);
        if (v) m_.speed = *v / 10.0;
    }
    void knots(const Num& v) {
        put("speed", v);
        if (v) m_.speed = *v;
    }
    void tenths(const char* key, const Num& v) { put(key, v ? std::optional<double>(*v / 10.0) : std::nullopt, 1); }
    void heading(int at) { put("heading", under(u(at, 9), 360)); }
    void second(int at) { put("second", under(u(at, 6), 60)); }
    void status(int at) {
        m_.status = u(at, 4);
        put("status", m_.status);
        put("status_text", text16(kNavStatus, m_.status));
    }
    void epfd(int at) { put("epfd", under(u(at, 4), 9) ? text16(kEpfd, u(at, 4)) : ""); }
    void ship(int at) {
        const Num t = u(at, 8);
        put("ship_type", t);
        put("ship_type_text", shipType(t.value_or(0)));
    }
    void dims(int at) {
        const Num a = u(at, 9), b = u(at + 9, 9), c = u(at + 18, 6), d = u(at + 24, 6);
        if (!a || !b || !c || !d) return;
        m_.fields.push_back({"dim", "[" + std::to_string(*a) + "," + std::to_string(*b) + "," + std::to_string(*c) + "," + std::to_string(*d) + "]", ""});
        put("length", *a + *b ? Num(*a + *b) : Num());
        put("beam", *c + *d ? Num(*c + *d) : Num());
    }

    static Num under(const Num& v, int limit) { return v && *v < limit ? v : Num(); }
    static std::string text16(const char* const* table, const Num& v) { return v && table[*v] ? table[*v] : ""; }

private:
    const std::string& b_;
    Message& m_;
};

void positionA(Reader& b) {
    b.status(38);
    const Num r = b.s(42, 8);                       // rate of turn: degrees per minute; +-127: turning, no sensor
    std::optional<double> turn;
    if (r && *r != -128) turn = std::abs(*r) == 127 ? 10.0 : std::pow(std::abs(*r) / 4.733, 2);
    b.put("turn", turn ? std::optional<double>(*r < 0 ? -*turn : *turn) : turn, 1);
    b.speed(50);
    b.flag("accuracy", 60);
    b.pos(61);
    b.course(116);
    b.heading(128);
    b.second(137);
    b.flag("raim", 148);
}

void base(Reader& b) {
    const int y = b.u(38, 14).value_or(0), mo = b.u(52, 4).value_or(0), d = b.u(56, 5).value_or(0), h = b.u(61, 5).value_or(24), mi = b.u(66, 6).value_or(60),
              s = b.u(72, 6).value_or(60);
    char t[96] = "";
    if (y && mo >= 1 && mo <= 12 && d && h < 24 && mi < 60 && s < 60) std::snprintf(t, sizeof t, "%04d-%02d-%02dT%02d:%02d:%02dZ", y, mo, d, h, mi, s);
    b.put("utc", std::string(t));
    b.flag("accuracy", 78);
    b.pos(79);
    b.epfd(134);
}

void voyage(Reader& b) {
    b.put("imo", b.u(40, 30, 0));
    b.put("callsign", b.text(70, 42));
    b.put("name", b.text(112, 120));
    b.ship(232);
    b.dims(240);
    b.epfd(270);
    const int mo = b.u(274, 4).value_or(0), d = b.u(278, 5).value_or(0), h = b.u(283, 5).value_or(24), mi = b.u(288, 6).value_or(60);
    char t[64] = "";
    if (mo >= 1 && mo <= 12 && d) {
        if (h < 24 && mi < 60) std::snprintf(t, sizeof t, "%02d-%02d %02d:%02d", mo, d, h, mi);
        else std::snprintf(t, sizeof t, "%02d-%02d", mo, d);
    }
    b.put("eta", std::string(t));
    b.tenths("draught", b.u(294, 8, 0));
    b.put("destination", b.text(302, 120));
}

void aircraft(Reader& b) {
    b.put("altitude", b.u(38, 12, 4095));           // metres; 4094: that or more
    b.knots(b.u(50, 10, 1023));
    b.flag("accuracy", 60);
    b.pos(61);
    b.course(116);
    b.second(128);
}

void positionB(Reader& b) {
    b.speed(46);
    b.flag("accuracy", 56);
    b.pos(57);
    b.course(112);
    b.heading(124);
    b.second(133);
}

void extendedB(Reader& b) {
    positionB(b);
    b.put("name", b.text(143, 120));
    b.ship(263);
    b.dims(271);
    b.epfd(301);
}

void aid(Reader& b) {
    const Num t = b.u(38, 5);
    b.put("aid_type", t);
    b.put("aid_type_text", Reader::text16(kAidTypes, t));
    b.put("name", b.text(43, 120) + b.text(272, (b.size() - 272) / 6 * 6));
    b.flag("accuracy", 163);
    b.pos(164);
    b.dims(219);
    b.epfd(249);
    b.second(253);
    b.flag("off_position", 259);
    b.flag("virtual", 269);
}

bool staticB(Reader& b, const std::string& kind) {
    const int part = b.u(38, 2).value_or(3);
    if (part > 1) return false;
    b.put("part", std::string(1, "AB"[part]));
    if (part == 0) {
        b.put("name", b.text(40, 120));
        return true;
    }
    b.ship(40);
    b.put("vendor", b.text(48, 18));
    b.put("callsign", b.text(90, 42));
    if (kind == "craft") b.put("mothership", b.u(132, 30, 0));          // auxiliary craft: the MMSI of the mother ship instead
    else b.dims(132);
    return true;
}

void longRange(Reader& b, Message& m) {
    b.flag("accuracy", 38);
    b.flag("raim", 39);
    b.status(40);
    b.pos(44, 18, 600);
    b.knots(b.u(79, 6, 63));
    b.put("course", Reader::under(b.u(85, 9), 360));
    m.coarse = true;
}

}  // namespace

std::optional<Message> parse(const std::string& bits) {
    if (bits.size() < 38) return {};
    Message m;
    Reader b(bits, m);
    m.type = *b.u(0, 6);
    m.mmsi = static_cast<uint32_t>(*b.u(8, 30));
    if (m.type < 1 || m.type > 27 || b.size() < kLengthsOf[m.type][0] || b.size() > kLengthsOf[m.type][1] || m.mmsi > 999999999) return {};
    m.kind = kindOf(m.mmsi);
    b.put("country", country(m.mmsi));
    switch (m.type) {
        case 1: case 2: case 3: positionA(b); break;
        case 4: case 11: base(b); break;
        case 5: voyage(b); break;
        case 9: aircraft(b); break;
        case 14: b.put("text", b.text(40, 966)); break;
        case 18: positionB(b); break;
        case 19: extendedB(b); break;
        case 21: aid(b); break;
        case 24: if (!staticB(b, m.kind)) return {}; break;
        case 27: longRange(b, m); break;
        default: break;                                                 // only counted
    }
    if (m.type == 18 || m.type == 19) b.put("class", std::string("B"));
    return m;
}

std::vector<std::string> nmea(const std::string& bits, char channel, int seq) {
    std::string chars;
    for (size_t i = 0; i < bits.size(); i += 6) {
        int v = 0;
        for (size_t k = i; k < i + 6; ++k) v = v << 1 | (k < bits.size() && bits[k] == '1');
        chars += static_cast<char>(v < 40 ? v + 48 : v + 56);
    }
    const size_t fill = (6 - bits.size() % 6) % 6, parts = std::max<size_t>(1, (chars.size() + 59) / 60);
    std::vector<std::string> out;
    for (size_t i = 0; i < parts; ++i) {
        std::string s = "AIVDM," + std::to_string(parts) + "," + std::to_string(i + 1) + "," + (parts > 1 ? std::to_string(seq % 10) : "") + "," + channel + "," +
                        chars.substr(i * 60, 60) + "," + std::to_string(i + 1 == parts ? fill : 0);
        unsigned sum = 0;
        for (char c : s) sum ^= static_cast<unsigned char>(c);
        char cs[8];
        std::snprintf(cs, sizeof cs, "*%02X", sum & 0xFF);
        out.push_back("!" + s + cs);
    }
    return out;
}

}  // namespace sdr::ais
