// AIS vessel table (latest value of every field, range from the receiver, ageing, emergency beacons) and the Decoder of the application.
#include "ais.h"

#include "json.h"

namespace sdr::ais {

constexpr size_t kMaxVessels = 3000, kMaxAlerts = 100;
constexpr double kFineS = 180;                      // a coarse position (message 27) does not replace a fine one younger than this
constexpr double kAlertS = 600;                     // an alert stays this long after the last message of the device

// Fields copied from the messages.  dynamic: "not available" clears it; the rest only change to a real value.
static const struct { const char* key; bool dynamic; } kTracked[] = {
    {"country", false}, {"callsign", false}, {"imo", false}, {"ship_type", false}, {"ship_type_text", false}, {"dim", false}, {"length", false},
    {"beam", false}, {"destination", true}, {"eta", true}, {"draught", false}, {"epfd", false}, {"status", true}, {"status_text", true}, {"turn", true},
    {"speed", true}, {"course", true}, {"heading", true}, {"altitude", true}, {"utc", true}, {"aid_type_text", false}, {"off_position", true},
    {"virtual", false}, {"text", false}, {"mothership", false}};

static const char* alertTitle(const std::string& kind) {
    return kind == "sart" ? "AIS-SART" : kind == "mob" ? "Man overboard (MOB)" : kind == "epirb" ? "EPIRB-AIS" : nullptr;
}

static void put(Json& j, const char* key, const std::string& v) { v.empty() ? j.null(key) : j.add(key, v); }
static void put(Json& j, const char* key, const std::optional<double>& v, int decimals) { v ? j.add(key, *v, decimals) : j.null(key); }
static void putPos(Json& j, const std::optional<LatLon>& p) {
    put(j, "lat", p ? std::optional<double>(p->lat) : std::nullopt, 6);
    put(j, "lon", p ? std::optional<double>(p->lon) : std::nullopt, 6);
}

void Tracker::setHome(const std::optional<LatLon>& home) {
    home_ = home;
    maxRange_ = 0;
    for (auto& [mmsi, v] : vessels_) range(v);
}

void Tracker::range(Vessel& v) {
    v.dist.reset();
    v.bearing.reset();
    if (!home_ || !v.pos) return;
    v.dist = distanceKm(*home_, *v.pos);
    v.bearing = bearingDeg(*home_, *v.pos);
    if (!v.coarse) maxRange_ = std::max(maxRange_, *v.dist);
}

const Vessel& Tracker::update(const Message& m, const Burst& b, std::string& alertOut) {
    auto it = vessels_.find(m.mmsi);
    if (it == vessels_.end()) {
        if (vessels_.size() >= kMaxVessels)
            vessels_.erase(std::min_element(vessels_.begin(), vessels_.end(), [](const auto& x, const auto& y) { return x.second.seen < y.second.seen; }));
        it = vessels_.emplace(m.mmsi, Vessel()).first;
        it->second.kind = m.kind;
        it->second.cls = m.kind == "ship" ? "A" : "";
        it->second.first = b.t;
        it->second.fields.resize(std::size(kTracked));
    }
    Vessel& v = it->second;
    if (!m.coarse || !v.pos || v.coarse || b.t - v.posT > kFineS) {
        for (size_t i = 0; i < std::size(kTracked); ++i) {
            const Field* f = m.find(kTracked[i].key);
            if (f && (kTracked[i].dynamic || f->json != "null")) v.fields[i] = f->json;
        }
        const std::string name = m.text("name"), text = m.text("text"), cls = m.text("class");
        if (!name.empty()) v.name = name;
        if (!text.empty()) v.text = text;
        if (!cls.empty()) v.cls = cls;
        if (m.pos) {
            v.pos = m.pos;
            v.posT = b.t;
            v.coarse = m.coarse;
            range(v);
        }
    }
    if (m.type == 24 && v.kind == "ship") v.cls = "B";
    v.radio = b;
    v.radio.bits.clear();
    v.radio.bits.shrink_to_fit();
    v.seen = b.t;
    ++v.messages;
    if (alertTitle(m.kind)) alert(m.mmsi, v, m, alertOut);
    return v;
}

std::string Tracker::Alert::json(uint32_t mmsi, bool typed) const {
    Json j;
    if (typed) j.add("type", "alert");
    j.add("mmsi", mmsi).add("kind", kind).add("title", alertTitle(kind));
    (active ? j.add("active", *active) : j.null("active")).add("first", first, 1).add("seen", seen, 1);
    putPos(j, pos);
    put(j, "distance_km", dist, 2);
    put(j, "bearing", bearing, 1);
    put(j, "text", text);
    return j.str();
}

// Emergency beacons.  They say themselves whether it is a test: status 14 / 15 or the text of message 14.
void Tracker::alert(uint32_t mmsi, const Vessel& v, const Message& m, std::string& out) {
    std::optional<bool> active;
    const std::string text = m.text("text");                            // six-bit text: always upper case
    if (m.find("status")) {
        if (m.status == 14) active = true;
        if (m.status == 15) active = false;
    } else if (text.find("ACTIVE") != std::string::npos) {
        active = true;
    } else if (text.find("TEST") != std::string::npos) {
        active = false;
    }
    auto it = alerts_.find(mmsi);
    const bool fresh = it == alerts_.end() || (active && active != it->second.active);
    if (it == alerts_.end()) {
        if (alerts_.size() >= kMaxAlerts)
            alerts_.erase(std::min_element(alerts_.begin(), alerts_.end(), [](const auto& x, const auto& y) { return x.second.seen < y.second.seen; }));
        it = alerts_.emplace(mmsi, Alert()).first;
        it->second.kind = v.kind;
        it->second.first = v.seen;
    }
    Alert& a = it->second;
    if (active) a.active = active;
    a.seen = v.seen;
    a.pos = v.pos;
    a.dist = v.dist;
    a.bearing = v.bearing;
    a.text = v.text;
    if (fresh) out = a.json(mmsi, true);
}

void Tracker::expire(double now) {
    for (auto it = vessels_.begin(); it != vessels_.end();) {
        const bool slow = it->second.kind == "base" || it->second.kind == "aton" || alertTitle(it->second.kind);
        it = now - it->second.seen > (slow ? 3600 : 1800) ? vessels_.erase(it) : std::next(it);
    }
    for (auto it = alerts_.begin(); it != alerts_.end();) it = now - it->second.seen > kAlertS ? alerts_.erase(it) : std::next(it);
}

size_t Tracker::located() const {
    return static_cast<size_t>(std::count_if(vessels_.begin(), vessels_.end(), [](const auto& v) { return v.second.pos.has_value(); }));
}

std::string Tracker::list(double now) const {
    std::string out = "[";
    for (const auto& [mmsi, v] : vessels_) {
        Json j;
        j.add("mmsi", mmsi).add("kind", v.kind);
        put(j, "class", v.cls);
        put(j, "name", v.name);
        putPos(j, v.pos);
        put(j, "distance_km", v.dist, 2);
        put(j, "bearing", v.bearing, 1);
        j.add("age", std::max(0.0, now - v.seen), 1);
        put(j, "age_pos", v.pos ? std::optional<double>(std::max(0.0, now - v.posT)) : std::nullopt, 1);
        j.add("first", v.first, 1).add("seen", v.seen, 1).add("messages", v.messages).add("ch", std::string(1, v.radio.ch));
        j.add("level_db", v.radio.levelDb, 1).add("snr_db", v.radio.snrDb, 1).add("freq_hz", v.radio.freqHz);
        if (v.coarse) j.add("coarse", true);
        for (size_t i = 0; i < std::size(kTracked); ++i)
            if (!v.fields[i].empty()) j.raw(kTracked[i].key, v.fields[i]);
        if (out.size() > 1) out += ',';
        out += j.str();
    }
    return out + "]";
}

std::string Tracker::alerts() const {
    std::string out = "[";
    for (const auto& [mmsi, a] : alerts_) {
        if (out.size() > 1) out += ',';
        out += a.json(mmsi, false);
    }
    return out + "]";
}

// ------------------------------------------------------------------ decoder

// One line about a message for the log.
static std::string info(const Message& m) {
    std::string out;
    char b[64];
    auto part = [&](const std::string& s) {
        if (!s.empty()) out += (out.empty() ? "" : " \xC2\xB7 ") + s;
    };
    if (m.pos) {
        std::snprintf(b, sizeof b, "%.4f, %.4f", m.pos->lat, m.pos->lon);
        part(b);
    }
    if (m.speed) {
        std::snprintf(b, sizeof b, "%g kn", *m.speed);
        part(b);
    }
    for (const char* k : {"utc", "text", "name", "callsign", "destination"}) part(m.text(k));
    return out;
}

class AisDecoder : public Decoder {
public:
    void configure(double centerHz, double sampleRate) override {
        if (rx_) bad_ += rx_->badCrc();
        rx_ = std::make_unique<Receiver>(centerHz, sampleRate);
        offsets_.clear();
    }
    void process(const cf* iq, size_t n, double now, DecoderOutput& out) override {
        bursts_.clear();
        if (rx_) rx_->process(iq, n, now, bursts_);
        for (const Burst& b : bursts_) message(b, out);
        if (now - sent_ >= 0 && now - sent_ < 1) return;
        sent_ = now;
        out.messages.push_back(snapshot(now));
    }
    bool set(const std::string& key, const std::string& value) override {
        std::optional<LatLon> home;
        if (key != "home" || !parseHome(value, home)) return false;
        tracker_.setHome(home);
        return true;
    }

private:
    void message(const Burst& b, DecoderOutput& out) {
        const std::optional<Message> m = parse(b.bits);
        if (!m) return;
        ++count_;
        const std::vector<std::string> lines = nmea(b.bits, b.ch, seq_);
        if (lines.size() > 1) seq_ = (seq_ + 1) % 10;
        times_.emplace_back(b.t, b.ch);
        if (times_.size() > 10000) times_.pop_front();
        offsets_.push_back(b.freqHz);
        if (offsets_.size() > 101) offsets_.pop_front();
        std::string alert, sentences = "[";
        const Vessel& v = tracker_.update(*m, b, alert);
        for (const std::string& s : lines) sentences += (sentences.size() > 1 ? "," : "") + Json::quote(s);
        Json j;
        j.add("type", "message").add("id", count_).add("t", b.t, 2).add("msg", m->type).add("mmsi", m->mmsi);
        put(j, "name", v.name);
        j.add("info", info(*m)).raw("nmea", sentences + "]").add("ch", std::string(1, b.ch));
        j.add("level_db", b.levelDb, 1).add("snr_db", b.snrDb, 1).add("freq_hz", b.freqHz);
        out.messages.push_back(j.str());
        if (!alert.empty()) out.messages.push_back(alert);
    }

    std::string snapshot(double now) {
        tracker_.expire(now);
        while (!times_.empty() && now - times_.front().first > 60) times_.pop_front();
        const auto a = std::count_if(times_.begin(), times_.end(), [](const auto& t) { return t.second == 'A'; });
        Json per, s;
        per.add("A", a).add("B", static_cast<int64_t>(times_.size()) - a);
        s.add("messages", count_).raw("per_min", per.str()).add("vessels", tracker_.size()).add("with_position", tracker_.located());
        s.add("bad_crc", bad_ + (rx_ ? rx_->badCrc() : 0)).add("max_range_km", tracker_.maxRangeKm(), 1);
        if (offsets_.empty()) {
            s.null("freq_offset_hz");
        } else {
            std::vector<int> o(offsets_.begin(), offsets_.end());
            std::sort(o.begin(), o.end());
            s.add("freq_offset_hz", (o[(o.size() - 1) / 2] + o[o.size() / 2]) / 2);
        }
        s.add("out_of_span", !rx_ || rx_->outOfSpan());
        return Json().add("type", "vessels").add("now", now, 1).raw("list", tracker_.list(now)).raw("alerts", tracker_.alerts()).raw("stats", s.str()).str();
    }

    std::unique_ptr<Receiver> rx_;
    Tracker tracker_;
    std::vector<Burst> bursts_;
    std::deque<std::pair<double, char>> times_;     // messages of the last minute
    std::deque<int> offsets_;
    int64_t count_ = 0, bad_ = 0;
    int seq_ = 0;
    double sent_ = -1e9;
};

}  // namespace sdr::ais

std::unique_ptr<sdr::Decoder> sdr::makeAisDecoder() { return std::make_unique<sdr::ais::AisDecoder>(); }
