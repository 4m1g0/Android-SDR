// State per sonde: position, track, launch and burst, wind seen on the way up and an estimate of the landing point.  Computed on the
// clock of the sonde; only the ageing uses the time of reception.
#include <algorithm>

#include "json.h"
#include "sonde.h"

namespace sdr::sonde {

constexpr size_t kMaxSondes = 50, kMaxPoints = 4000, kSentPoints = 100;         // points kept, then every second one of the older half is dropped
constexpr double kForgetS = 6 * 3600, kNewFlightS = 2 * 3600;                    // jump of the clock that means another flight
constexpr double kLayer = 250, kChute = 5;          // m; m/s near the ground, until the real descent is measured

static double densityRatio(double h) {              // air density over that at sea level (standard atmosphere)
    const double t = h < 11000 ? 288.15 - 0.0065 * h : h < 20000 ? 216.65 : h < 32000 ? 216.65 + 0.001 * (h - 20000) : 228.65 + 0.0028 * (h - 32000);
    return standardPressure(h) / 1013.25 * 288.15 / t;
}

static int layer(double h) { return static_cast<int>(std::floor(h / kLayer)); }

// ------------------------------------------------------------------ one sonde

void Sonde::newFlight() {
    track_.clear();
    now_.reset(), top_.reset(), launch_.reset(), burst_.reset(), landing_.reset(), rate_.reset();
    phase_ = "unknown";
    wind_.clear();
    sink_.clear();
    recent_.clear();
    still_ = odd_ = 0;
    ground_ = false;
}

void Sonde::update(const Telemetry& m, double now) {
    ++frames_;
    last_ = now;
    Telemetry i = m;                                // what this frame does not tell stays as it was
    const auto keep = [](auto& v, const auto& old) {
        if (!v) v = old;
    };
    keep(i.temp, info_.temp), keep(i.humidity, info_.humidity), keep(i.pressure, info_.pressure), keep(i.battery, info_.battery), keep(i.txFreq, info_.txFreq);
    if (i.frame < 0) i.frame = info_.frame;
    if (i.sats < 0) i.sats = info_.sats;
    if (i.firmware < 0) i.firmware = info_.firmware;
    if (i.burstTimer == -2) i.burstTimer = info_.burstTimer;
    if (i.xdata.empty()) i.xdata = info_.xdata;
    if (i.clock.empty()) i.clock = info_.clock;
    i.encrypted |= info_.encrypted;
    i.t = info_.t;
    info_ = std::move(i);
    if (!m.lat || !m.lon || !m.alt) return;
    Point p;
    p.lat = *m.lat, p.lon = *m.lon, p.alt = *m.alt;
    p.t = m.t.value_or(now);
    p.speed = m.speed, p.course = m.course, p.climb = m.climb;
    if (now_) {
        const double dt = p.t - now_->t;
        if (std::fabs(dt) > kNewFlightS) {
            newFlight();
        } else if (dt > -60 && dt <= 0) {
            return;                                 // the same second again, or the clock was corrected
        } else if (dt < 0 || distanceKm({now_->lat, now_->lon}, {p.lat, p.lon}) * 1000 + std::fabs(p.alt - now_->alt) > 3000 + 700 * dt) {
            if (++odd_ < 5) return;                 // impossible jump: a damaged frame, unless it insists
            newFlight();
        }
        odd_ = 0;
    }
    info_.t = p.t;
    now_ = p;
    track_.push_back({p.t, static_cast<float>(p.lat), static_cast<float>(p.lon), static_cast<float>(p.alt)});
    if (track_.size() > kMaxPoints) {
        size_t n = 0;
        for (size_t k = 0; k < track_.size(); ++k)
            if (k >= kMaxPoints / 2 || k % 2 == 0) track_[n++] = track_[k];
        track_.resize(n);
    }
    flight(p);
}

void Sonde::flight(const Point& p) {
    const std::string phase = phase_;
    recent_.erase(std::remove_if(recent_.begin(), recent_.end(), [&](const auto& r) { return p.t - r.first <= 0 || p.t - r.first > 90; }), recent_.end());
    while (recent_.size() > 60) recent_.pop_front();
    const auto old = std::find_if(recent_.rbegin(), recent_.rend(), [&](const auto& r) { return p.t - r.first >= 8; });
    const bool known = old != recent_.rend();
    rate_ = known ? std::optional<double>((p.alt - old->second) / (p.t - old->first)) : p.climb;
    recent_.emplace_back(p.t, p.alt);
    if (!rate_) return;
    const double r = *rate_, speed = p.speed.value_or(0);
    if (!top_ || p.alt > top_->alt) top_ = p;
    const bool before = phase == "unknown" || phase == "ground";
    if (before && std::fabs(r) < 0.7 && speed < 2) {
        if (++still_ >= 5 && p.alt < 6000) {
            phase_ = "ground";
            ground_ = true;
            top_ = launch_ = p;
        }
    } else if ((before || phase == "ascent") && r > 1) {
        phase_ = "ascent";
        still_ = 0;
    } else if ((before || phase == "ascent") && r < -2 && known && p.alt < top_->alt - 100) {
        if (phase == "ascent") burst_ = top_;
        phase_ = "descent";
        still_ = 0;
    } else if (phase == "descent" && std::fabs(r) < 0.7 && speed < 1.5) {
        if (++still_ >= 5) phase_ = "landed";
    } else {
        still_ = 0;
    }
    const std::string after = phase_;
    if (p.speed && p.course && after == "ascent") {
        Wind& w = wind_[layer(p.alt)];
        w.north += *p.speed * std::cos(radians(*p.course));
        w.east += *p.speed * std::sin(radians(*p.course));
        ++w.n;
    }
    if (after == "descent" && r < -1) {
        sink_.push_back(-r * std::sqrt(densityRatio(p.alt)));
        if (sink_.size() > 40) sink_.pop_front();
    }
    landing_ = after == "ascent" || after == "descent" ? predict() : std::nullopt;
}

// Descent under the parachute through the wind seen on the way up.  Nothing without enough data.
std::optional<Landing> Sonde::predict() const {
    if (wind_.size() < 8) return {};
    const double ground = launch_ ? launch_->alt : 0, alt = now_->alt;
    const int lo = layer(ground), hi = layer(alt);
    if (hi <= lo) return {};
    const auto first = wind_.lower_bound(lo), end = wind_.upper_bound(hi);
    const auto have = std::distance(first, end);
    if (have <= 0 || first->first * kLayer - ground > 1500 ||
        (static_cast<double>(have) < 0.6 * (hi - lo + 1) && (alt - ground) / static_cast<double>(have) > 3 * kLayer)) return {};
    std::vector<double> s(sink_.begin(), sink_.end());
    std::sort(s.begin(), s.end());
    Landing l;
    l.measured = s.size() >= 5;
    l.sink = l.measured ? s[s.size() / 2] : kChute;
    l.ifNow = std::string(phase_) == "ascent";
    l.lat = now_->lat;
    l.lon = now_->lon;
    l.alt = ground;
    for (double h = alt; h > ground + 1;) {
        const int k = static_cast<int>(std::floor((h - 0.5) / kLayer));
        const double step = h > k * kLayer ? std::min(h - ground, h - k * kLayer) : kLayer, v = l.sink / std::sqrt(densityRatio(h - step / 2));
        auto b = wind_.lower_bound(k), a = b;       // layers known above and below
        if (b == wind_.end()) a = b = std::prev(b);
        else if (b->first != k && b != wind_.begin()) a = std::prev(b);
        const double f = b->first > a->first ? static_cast<double>(k - a->first) / (b->first - a->first) : 0;
        const double north = a->second.north / a->second.n * (1 - f) + b->second.north / b->second.n * f;
        const double east = a->second.east / a->second.n * (1 - f) + b->second.east / b->second.n * f;
        const double lat = l.lat;
        l.lat += north * step / v / 111195.0;
        l.lon = wrap360(l.lon + east * step / v / (111195.0 * std::max(0.01, std::cos(radians(lat)))) + 180) - 180;
        l.seconds += step / v;
        h -= step;
    }
    l.t = now_->t + l.seconds;
    return l;
}

// Distance, bearing, elevation and straight distance from the receiver.
static void look(Json& j, const Place& home, const Place& p) {
    const auto ecef = [](const Place& q, double* x) {
        constexpr double a = 6378137.0, b = 6356752.31424518, e2 = 1 - (b / a) * (b / a);
        const double sp = std::sin(radians(q.lat)), cp = std::cos(radians(q.lat)), r = a / std::sqrt(1 - e2 * sp * sp);
        x[0] = (r + q.alt) * cp * std::cos(radians(q.lon));
        x[1] = (r + q.alt) * cp * std::sin(radians(q.lon));
        x[2] = (r * (1 - e2) + q.alt) * sp;
    };
    double h[3], x[3], n[3];
    ecef(home, h);
    ecef(p, x);
    for (int i = 0; i < 3; ++i) x[i] -= h[i];
    ecefToNeu(home.lat, home.lon, x, n);
    const double slant = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    j.add("distance_km", distanceKm({home.lat, home.lon}, {p.lat, p.lon}), 1).add("bearing", wrap360(degrees(std::atan2(n[1], n[0]))), 0);
    j.add("elevation", slant > 0 ? degrees(std::asin(std::clamp(n[2] / slant, -1.0, 1.0))) : 90, 1).add("slant_km", slant / 1000, 1);
}

std::string Sonde::json(double now, const std::optional<Place>& home) const {
    Json j;
    const auto num = [&](const char* key, const std::optional<double>& v, int decimals) { v ? j.add(key, *v, decimals) : j.null(key); };
    const auto place = [](const Place& p, double t) { return Json().add("lat", p.lat, 5).add("lon", p.lon, 5).add("alt_m", p.alt, 1).add("t", t, 1); };
    const Telemetry& m = info_;
    j.add("serial", serial_).add("type", m.type).add("subtype", m.subtype).add("freq_hz", m.freq, 0);
    const auto pos = [&](double Place::*v) { return now_ ? std::optional<double>((*now_).*v) : std::nullopt; };
    num("lat", pos(&Place::lat), 5);
    num("lon", pos(&Place::lon), 5);
    num("alt_m", pos(&Place::alt), 1);
    num("climb", now_ ? now_->climb : std::nullopt, 2);
    num("speed", now_ ? now_->speed : std::nullopt, 2);
    num("heading", now_ ? now_->course : std::nullopt, 1);
    num("temp", m.temp, 1);
    num("humidity", m.humidity, 1);
    num("pressure", m.pressure, 2);
    num("battery", m.battery, 2);
    m.sats < 0 ? j.null("sats") : j.add("sats", m.sats);
    m.frame < 0 ? j.null("frame") : j.add("frame", m.frame);
    num("t", m.t, 1);
    j.add("phase", phase_);
    num("rate", rate_, 1);
    num("max_alt", top_ ? std::optional<double>(top_->alt) : std::nullopt, 0);
    j.add("first", first_, 1).add("seen", last_, 1).add("age", std::max(0.0, now - last_), 1).add("frames", frames_).add("points", track_.size());
    j.add("level_db", m.level, 1);
    num("snr_db", m.snr, 1);
    j.add("ecc", m.ecc);
    if (home && now_) look(j, *home, *now_);
    if (launch_ && std::string(phase_) != "ground") j.raw("launch", place(*launch_, launch_->t).str());
    if (burst_) j.raw("burst", place(*burst_, burst_->t).str());
    if (landing_)
        j.raw("landing", place(*landing_, landing_->t).add("in_s", landing_->seconds, 0).add("sink", landing_->sink, 1).add("measured", landing_->measured).add("if_now", landing_->ifNow).str());
    if (m.txFreq) j.add("tx_freq_hz", *m.txFreq, 0);
    if (m.firmware >= 0) j.add("firmware", m.firmware);
    if (m.burstTimer >= 0) j.add("burst_timer", m.burstTimer);
    if (m.encrypted) j.add("encrypted", true);
    if (!m.xdata.empty()) j.add("xdata", m.xdata);
    if (!m.clock.empty()) j.add("clock", m.clock);
    if (!track_.empty()) {
        std::string t = "[";
        const size_t step = (track_.size() + kSentPoints - 1) / kSentPoints;
        for (size_t i = 0; i < track_.size(); i = i + 1 == track_.size() ? i + 1 : std::min(i + step, track_.size() - 1)) {
            const Slim& q = track_[i];
            t += (t.size() > 1 ? ",[" : "[") + Json::number(q.t, 0) + "," + Json::number(q.lat, 5) + "," + Json::number(q.lon, 5) + "," + Json::number(q.alt, 0) + "]";
        }
        j.raw("track", t + "]");
    }
    return j.str();
}

// ------------------------------------------------------------------ all of them

// Formats with weak checks must repeat the serial number; a damaged RS41 frame opens nothing.
bool Tracker::update(const Telemetry& m, double now) {
    auto it = all_.find(m.serial);
    if (it == all_.end()) {
        if (m.type == "RS41") {
            if (m.ecc < 0) return false;
        } else {
            const auto o = std::find_if(once_.begin(), once_.end(), [&](const auto& s) { return s.first == m.serial; });
            const bool again = o != once_.end() && now - o->second <= 60;
            if (o != once_.end()) once_.erase(o);
            if (!again) {
                once_.emplace_back(m.serial, now);
                if (once_.size() > 100) once_.pop_front();
                return false;
            }
        }
        if (all_.size() >= kMaxSondes)
            all_.erase(std::min_element(all_.begin(), all_.end(), [](const auto& a, const auto& b) { return a.second.last() < b.second.last(); }));
        it = all_.emplace(m.serial, Sonde(m.serial, now)).first;
    }
    it->second.update(m, now);
    return true;
}

void Tracker::expire(double now) {
    for (auto it = all_.begin(); it != all_.end();) it = now - it->second.last() > kForgetS ? all_.erase(it) : std::next(it);
}

std::string Tracker::list(double now) const {
    std::string out = "[";
    for (const auto& s : all_) out += (out.size() > 1 ? "," : "") + s.second.json(now, home);
    return out + "]";
}

}  // namespace sdr::sonde
