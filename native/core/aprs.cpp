// APRS station table (latest value of every field, track, digipeaters, distance to the receiver) and the Decoder of the application.
#include "aprs.h"

#include <cstring>

#include "json.h"

namespace sdr::aprs {

constexpr double kDefaultHz = 144.8e6, kBandwidth = 12500;
constexpr size_t kMaxStations = 1000, kMaxTrack = 40;
constexpr int kListBlocks = Chain::kBlocksPerSec, kRefreshBlocks = 5 * kListBlocks;      // when something changed; anyway

// ------------------------------------------------------------------ stations

// Aliases of the path, that are not the name of a station: WIDE2-1, RELAY, TCPIP ...
static bool generic(std::string c) {
    const size_t n = c.size();
    if (n > 2 && c[n - 2] == '-') c.resize(n - 2);
    if (c.size() > 1 && (!c.compare(0, 4, "WIDE") || !c.compare(0, 5, "TRACE")) && c.back() >= '0' && c.back() <= '9') c.pop_back();
    for (const char* g : {"WIDE", "RELAY", "TRACE", "TCPIP", "TCPXX", "RFONLY", "NOGATE", "ECHO", "GATE", "NORD", "SUD", "CANADA"})
        if (c == g) return true;
    return c.size() == 3 && !c.compare(0, 2, "QA");
}

Station& Stations::get(const std::string& call, double t) {
    auto it = all_.find(call);
    if (it == all_.end()) {
        if (all_.size() >= kMaxStations)
            all_.erase(std::min_element(all_.begin(), all_.end(), [](const auto& a, const auto& b) { return a.second.order < b.second.order; }));
        it = all_.emplace(call, Station()).first;
        it->second.first = it->second.seen = t;
    }
    it->second.order = ++order_;
    return it->second;
}

void Stations::update(const Ax25& f, const Parsed& p, double t) {
    for (const Digi& d : f.path)
        if (d.used && !generic(d.call)) {
            Station& via = get(d.call, t);
            via.digi = true;
            via.seenVia = t;
        }
    const bool object = (p.type == "object" || p.type == "item") && !p.object.empty();
    if (object) get(p.object, t);                           // may push out another one: before taking references
    Station& s = get(f.src, t);
    s.seen = t;
    ++s.packets;
    s.dst = f.dst;
    s.path = pathText(f.path);
    s.type = p.type;
    Station& o = object ? all_.find(p.object)->second : s;
    if (object) {
        o.object = true;
        o.owner = f.src;
        o.killed = !p.live;
        o.seen = t;
        ++o.packets;
        o.type = p.type;
    }
    if (p.pos) {
        o.pos = p.pos;
        o.posT = t;
        if (o.track.empty() || std::fabs(o.track.back().lat - p.pos->lat) > 5e-6 || std::fabs(o.track.back().lon - p.pos->lon) > 5e-6) {
            if (o.track.size() >= kMaxTrack) o.track.erase(o.track.begin());
            o.track.push_back(*p.pos);
        }
    }
    if (!p.code.empty()) {
        if (!object && (p.table == "/" || p.table == "\\")) {
            s.digi |= p.code == "#";
            s.igate |= p.code == "&";
        }
        o.table = p.table;
        o.code = p.code;
        o.symbolName = p.symbolName();
        if (!p.overlay.empty()) o.overlay = p.overlay;
    }
    for (const char* k : {"course", "speed_kmh", "altitude_m", "phg", "range_km", "mice_message", "timestamp"})
        if (const std::string* v = p.find(k)) o.fields[k] = *v;
    if (const std::string* v = p.find("telemetry")) s.fields["telemetry"] = *v;
    if (!p.comment.empty()) o.comment = p.comment;
    if (p.type == "status") s.status = p.comment;
    if (const std::string* v = p.find("weather")) {
        o.weather = *v;
        o.weatherT = t;
    }
    if (p.type == "message") ++s.messages;
}

bool Stations::line(const std::string& l, double t) {
    const size_t gt = l.find('>'), colon = l.find(':');
    if (gt == std::string::npos || colon == std::string::npos || !gt || gt > 9 || l[0] == '#' || colon < gt + 2 || colon + 1 >= l.size()) return false;
    for (size_t i = 0; i < colon; ++i)                      // the header is plain ASCII; the information field is any bytes
        if (l[i] <= 32 || l[i] > 126) return false;
    Ax25 f;
    f.src = l.substr(0, gt);
    for (size_t a = gt + 1; a <= colon;) {
        const size_t b = std::min(l.find(',', a), colon);
        if (f.dst.empty()) f.dst = l.substr(a, b - a);
        else f.path.push_back({l.substr(a, b - a), false});     // the '*' stays in the name: the path is shown as it came
        a = b + 1;
    }
    if (f.dst.empty() || f.dst.size() > 9) return false;
    f.info = l.substr(colon + 1);
    update(f, parse(f.dst, f.info), t);
    return true;
}

void Stations::prune(double oldest) {
    for (auto it = all_.begin(); it != all_.end();) it = it->second.seen < oldest ? all_.erase(it) : std::next(it);
}

size_t Stations::located() const {
    return static_cast<size_t>(std::count_if(all_.begin(), all_.end(), [](const auto& s) { return s.second.pos.has_value(); }));
}

std::string Stations::list(double now) const {
    std::vector<const std::pair<const std::string, Station>*> v;
    for (const auto& s : all_) v.push_back(&s);
    std::sort(v.begin(), v.end(), [](const auto* a, const auto* b) { return a->second.order > b->second.order; });
    std::string out = "[";
    for (const auto* e : v) {
        const Station& s = e->second;
        Json j;
        j.add("call", e->first);
        const auto num = [&](const char* key, bool on, double x, int decimals) { on ? j.add(key, x, decimals) : j.null(key); };
        const auto raw = [&](const char* key, const char* field) {
            const auto it = s.fields.find(field);
            it == s.fields.end() ? j.null(key) : j.raw(key, it->second);
        };
        const bool pos = s.pos.has_value(), dist = pos && home_;
        num("lat", pos, pos ? s.pos->lat : 0, 6);
        num("lon", pos, pos ? s.pos->lon : 0, 6);
        num("distance_km", dist, dist ? distanceKm(*home_, *s.pos) : 0, 1);
        num("bearing", dist, dist ? bearingDeg(*home_, *s.pos) : 0, 0);
        raw("course", "course");
        raw("speed", "speed_kmh");
        raw("altitude_m", "altitude_m");
        j.add("symbol", s.code.empty() ? "" : s.table + s.code).add("symbol_name", s.symbolName).add("overlay", s.overlay);
        j.add("comment", s.comment).add("status", s.status).add("ptype", s.type).add("dst", s.dst).add("path", s.path);
        j.add("packets", s.packets).add("messages", s.messages).add("first", s.first, 1).add("seen", s.seen, 1);
        j.add("age", std::max(0.0, now - s.seen), 1);
        num("age_pos", pos, std::max(0.0, now - s.posT), 1);
        j.add("digi", s.digi).add("igate", s.igate).add("object", s.object);
        if (s.seenVia > 0) j.add("seen_via", s.seenVia, 1);
        if (s.object) j.add("owner", s.owner).add("killed", s.killed);
        for (const char* k : {"phg", "range_km", "mice_message", "timestamp", "telemetry"})
            if (s.fields.count(k)) raw(k, k);
        if (!s.weather.empty()) j.raw("weather", s.weather).add("age_weather", std::max(0.0, now - s.weatherT), 1);
        if (s.track.size() > 1) {
            std::string t = "[";
            for (const LatLon& q : s.track) t += (t.size() > 1 ? ",[" : "[") + Json::number(q.lat, 5) + "," + Json::number(q.lon, 5) + "]";
            j.raw("track", t + "]");
        }
        if (out.size() > 1) out += ',';
        out += j.str();
    }
    return out + "]";
}

// ------------------------------------------------------------------ decoder

class AprsDecoder : public Decoder {
public:
    void configure(double centerHz, double sampleRate) override {
        center_ = centerHz;
        fs_ = sampleRate;
        rebuild();
    }

    void process(const cf* iq, size_t n, double now, DecoderOutput& out) override {
        if (!block_) return;
        for (size_t pos = 0; pos < n;) {
            const size_t k = std::min(n - pos, block_ - buf_.size());
            buf_.insert(buf_.end(), iq + pos, iq + pos + k);
            pos += k;
            if (buf_.size() < block_) break;
            block(now - static_cast<double>(n - pos) / fs_, out);
            buf_.clear();
        }
    }

    bool set(const std::string& key, const std::string& value) override {
        if (key == "home") {
            std::optional<LatLon> home;
            if (!parseHome(value, home)) return false;
            stations_.setHome(home);
            changed_ = true;
            return true;
        }
        if (key != "channel_hz" || value.empty() || value.size() > 20 || value.find_first_not_of("0123456789.") != std::string::npos) return false;
        const double hz = std::strtod(value.c_str(), nullptr);
        if (hz < 1e6 || hz > 6e9) return false;
        if (hz != channel_) {
            channel_ = hz;
            rebuild();
        }
        return true;
    }

private:
    void rebuild() {
        if (chain_) {
            badFcs_ += chain_->afsk.badFcs();
            for (int i = 0; i < Afsk::kVariants; ++i) variants_[i] += chain_->afsk.decoded[i];
        }
        chain_.reset();
        buf_.clear();
        changed_ = true;
        block_ = fs_ >= 48000 ? static_cast<size_t>(fs_ / Chain::kBlocksPerSec) : 0;
        const double offset = channel_ - center_;
        if (block_ && std::fabs(offset) + kBandwidth / 2 <= fs_ / 2 * 0.97) chain_ = std::make_unique<Chain>(fs_, offset, kBandwidth);
    }

    void block(double t, DecoderOutput& out) {
        if (chain_) {
            frames_.clear();
            chain_->process(buf_.data(), buf_.size(), frames_, out.audio);
            for (const Frame& f : frames_) packet(f, t, out);
        }
        if (++blocks_ < (changed_ ? kListBlocks : kRefreshBlocks)) return;
        blocks_ = 0;
        changed_ = false;
        out.messages.push_back(snapshot(t));
    }

    void packet(const Frame& f, double t, DecoderOutput& out) {
        const std::optional<Ax25> a = parseFrame(f.data);
        if (!a) {
            ++failed_;
            return;
        }
        const Parsed p = parse(a->dst, a->info);
        stations_.update(*a, p, t);
        changed_ = true;
        times_.push_back(t);
        if (times_.size() > 5000) times_.pop_front();
        Json j;
        j.add("type", "packet").add("id", ++count_).add("t", t, 2).add("raw", monitorText(*a)).add("src", a->src).add("dst", a->dst);
        j.add("path", pathText(a->path)).add("variant", std::string(1, f.variant)).add("ptype", p.type).add("level_db", chain_->levelDb, 1);
        // What the gate to APRS-IS sends: the information field untouched (raw is text). Only of UI frames with PID 0xF0, the only ones it may pass on.
        const size_t control = 7 * (2 + a->path.size());
        if (control + 1 < f.data.size() && static_cast<uint8_t>(f.data[control + 1]) == 0xF0) {
            std::string hex;
            for (const unsigned char c : a->info) hex += {"0123456789abcdef"[c >> 4], "0123456789abcdef"[c & 15]};
            j.add("info_hex", hex);
        }
        out.messages.push_back(j.raw("aprs", p.json()).str());
    }

    std::string snapshot(double now) {
        while (!times_.empty() && now - times_.front() > 60) times_.pop_front();
        Json s, v;
        s.add("channel_hz", channel_, 0).add("out_of_span", !chain_);
        if (chain_) s.add("level_db", chain_->levelDb, 1).add("noise_db", chain_->noiseDb, 1).add("carrier", chain_->carrier).add("afc_hz", chain_->afcHz, 0);
        else s.null("level_db").null("noise_db").add("carrier", false).null("afc_hz");
        s.add("decoded", count_).add("failed", failed_).add("bad_fcs", badFcs_ + (chain_ ? chain_->afsk.badFcs() : 0));
        for (int i = 0; i < Afsk::kVariants; ++i) {
            const char name[] = {static_cast<char>('A' + i), 0};
            v.add(name, variants_[i] + (chain_ ? chain_->afsk.decoded[i] : 0));
        }
        s.add("packets_per_min", times_.size()).raw("by_variant", v.str()).add("stations", stations_.size()).add("with_position", stations_.located());
        return Json().add("type", "stations").add("now", now, 1).raw("list", stations_.list(now)).raw("stats", s.str()).str();
    }

    double center_ = 0, fs_ = 0, channel_ = kDefaultHz;
    std::unique_ptr<Chain> chain_;
    size_t block_ = 0;                              // samples of 50 ms
    std::vector<cf> buf_;
    std::vector<Frame> frames_;
    Stations stations_;
    std::deque<double> times_;                      // packets of the last minute
    int64_t count_ = 0, failed_ = 0, badFcs_ = 0, variants_[Afsk::kVariants] = {};
    int blocks_ = 0;
    bool changed_ = true;
};

}  // namespace sdr::aprs

std::unique_ptr<sdr::Decoder> sdr::makeAprsDecoder() { return std::make_unique<sdr::aprs::AprsDecoder>(); }
