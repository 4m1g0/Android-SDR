// Mode S receiver at 2.0 MS/s, aircraft table and the Decoder of the application.
#include "adsb.h"

#include "json.h"

namespace sdr::adsb {

// ------------------------------------------------------------------ receiver
// |IQ| -> preamble pattern (pulses at 0, 1, 3.5 and 4.5 us) -> bits: is the first or the second half of each microsecond higher.
// Two sample phases are examined: the raw samples, and the points between them (complex interpolation, then magnitude), so a
// pulse that straddles two samples is seen by one of them.  Works on a fixed grid of windows: the block sizes do not matter.

constexpr int kStep = 16384;                        // starts examined per window
constexpr int kPre = 16, kFrame = kPre + 2 * 112;   // samples of the preamble, and of the longest frame
constexpr int kHist = 3, kAhead = 4;                // extra samples for the interpolator before and after
constexpr int kWindow = kHist + kStep + kFrame - 1 + kAhead;
constexpr float kMinSnr = 1.6f;                     // mean preamble pulse / median magnitude
// Interpolator of web-sdr: sinc centred half a sample before x[3], under a Kaiser window (beta 4) centred half a sample after it.  The
// centred one decodes ~1 % fewer frames near the limit.
constexpr float kHalfTaps[8] = {0.0130265327f, -0.0902168453f, 0.529111981f, 0.710524976f, -0.236841649f, 0.105822399f, -0.0386643596f, 0.00723696267f};
constexpr double kKnownS = 120;
constexpr size_t kMaxKnown = 4096;

Receiver::Receiver() : interp_(2 * kWindow), raw_(kWindow), half_(kWindow), mask_(kStep) {}

void Receiver::reset() {
    buf_.clear();
    base_ = skip_ = 0;
    noise = 0;
}

void Receiver::process(const cf* iq, size_t n, double now, std::vector<Frame>& out) {
    buf_.insert(buf_.end(), iq, iq + n);
    size_t at = 0;
    for (; buf_.size() - at >= static_cast<size_t>(kWindow); at += kStep) {
        window(&buf_[at], now - static_cast<double>(buf_.size() - at) / kRate, out);
        base_ += kStep;
    }
    buf_.erase(buf_.begin(), buf_.begin() + static_cast<std::ptrdiff_t>(at));
}

void Receiver::window(const cf* x, double t0, std::vector<Frame>& out) {
    const float* v = reinterpret_cast<const float*>(x);
    const float* h = kHalfTaps;
    float *y = interp_.data(), *raw = raw_.data(), *half = half_.data();
    for (int i = 0; i < kWindow; ++i) raw[i] = std::sqrt(v[2 * i] * v[2 * i] + v[2 * i + 1] * v[2 * i + 1]);
    const int m = kWindow - 7;
    for (int i = 0; i < 2 * m; ++i)
        y[i] = h[0] * v[i] + h[1] * v[i + 2] + h[2] * v[i + 4] + h[3] * v[i + 6] + h[4] * v[i + 8] + h[5] * v[i + 10] + h[6] * v[i + 12] + h[7] * v[i + 14];
    for (int i = 0; i < m; ++i) half[i + kHist] = std::sqrt(y[2 * i] * y[2 * i] + y[2 * i + 1] * y[2 * i + 1]);

    sorted_.clear();
    for (int i = 0; i < kWindow; i += 7) sorted_.push_back(raw[i]);
    std::nth_element(sorted_.begin(), sorted_.begin() + static_cast<std::ptrdiff_t>(sorted_.size() / 2), sorted_.end());
    const double med = sorted_[sorted_.size() / 2];
    noise = noise > 0 ? noise + 0.0131 * (med - noise) : med;          // time constant 0.6 s

    cand_.clear();
    detect(raw, false);
    detect(half, true);
    candidates += static_cast<int64_t>(cand_.size());
    std::sort(cand_.begin(), cand_.end(), [](const Candidate& a, const Candidate& b) { return a.start != b.start ? a.start < b.start : a.half < b.half; });
    for (const Candidate& c : cand_) {
        if (base_ + c.start < skip_) continue;
        Frame f;
        const float* b = (c.half ? half : raw) + c.start + kPre;
        for (int i = 0; i < 112; ++i) f.msg[i >> 3] = static_cast<uint8_t>(f.msg[i >> 3] << 1 | (b[2 * i] > b[2 * i + 1]));
        f.t = t0 + static_cast<double>(c.start) / kRate;
        if (!decodeFrame(f, [&](uint32_t a) { return known(a, f.t); })) {
            ++bad;
            continue;
        }
        learn(f.icao, f.t);
        skip_ = base_ + c.start + kPre + f.bytes * 16;
        f.rssi = 20 * std::log10(std::max(c.level, 1e-6f));
        ++good;
        corrected += f.corrected;
        ++df[f.df];
        out.push_back(std::move(f));
    }
}

void Receiver::detect(const float* m, bool half) {
    const float floor4 = 4 * kMinSnr * std::max(static_cast<float>(noise), 1e-6f);
    uint8_t* mask = mask_.data();
    for (int i = 0; i < kStep; ++i) {
        const float* p = m + kHist + i;
        const float s4 = p[0] + p[2] + p[7] + p[9], high = s4 * (1.f / 6);
        mask[i] = (p[0] > p[1]) & (p[1] < p[2]) & (p[2] > p[3]) & (p[3] < p[0]) & (p[4] < p[0]) & (p[5] < p[0]) & (p[6] < p[0]) & (p[7] > p[8]) &
                  (p[8] < p[9]) & (p[9] > p[6]) & (p[4] < high) & (p[5] < high) & (p[11] < high) & (p[12] < high) & (p[13] < high) & (p[14] < high) &
                  (s4 > floor4);
    }
    for (int i = 0; i < kStep; ++i) {
        if (!mask[i]) continue;
        const float *p = m + kHist + i, *b = p + kPre;
        int f = 0;
        for (int k = 0; k < 5; ++k) f = f << 1 | (b[2 * k] > b[2 * k + 1]);
        if (validDf(f)) cand_.push_back({kHist + i, half, (p[0] + p[2] + p[7] + p[9]) / 4});
    }
}

bool Receiver::known(uint32_t addr, double t) const {
    const auto it = known_.find(addr);
    return it != known_.end() && t - it->second <= kKnownS;
}

void Receiver::learn(uint32_t addr, double t) {
    known_[addr] = t;
    if (known_.size() <= kMaxKnown) return;
    std::vector<double> age;                                            // full: forget the older half
    for (const auto& k : known_) age.push_back(k.second);
    std::nth_element(age.begin(), age.begin() + kMaxKnown / 2, age.end());
    const double cut = age[kMaxKnown / 2];
    for (auto it = known_.begin(); it != known_.end();) it = it->second <= cut && it->first != addr ? known_.erase(it) : std::next(it);
}

// ------------------------------------------------------------------ tracker

constexpr double kExpireS = 90, kPairS = 10, kMaxJumpKmS = 0.6;        // faster than ~2100 km/h is a decoding error
constexpr size_t kMaxAircraft = 1000, kMaxTimes = 100000;

static std::string hexIcao(uint32_t icao, bool upper) {
    char b[12];
    std::snprintf(b, sizeof b, upper ? "%06X" : "%06x", static_cast<unsigned>(icao & 0xFFFFFF));
    return b;
}

static const char* emergencySquawk(const std::string& s) {
    return s == "7500" ? "Hijack" : s == "7600" ? "Radio failure" : s == "7700" ? "Emergency" : nullptr;
}

void Tracker::setHome(const std::optional<LatLon>& home) {
    home_ = home;
    maxRange_ = 0;
    maxRangeIcao_ = 0;
    for (auto& [icao, a] : aircraft_) updateGeo(icao, a);
}

void Tracker::ingest(const Frame& f, std::vector<std::string>& alerts) {
    if (aircraft_.size() >= kMaxAircraft && !aircraft_.count(f.icao))
        aircraft_.erase(std::min_element(aircraft_.begin(), aircraft_.end(), [](const auto& x, const auto& y) { return x.second.last < y.second.last; }));
    Aircraft& a = aircraft_[f.icao];
    a.last = f.t;
    ++a.messages;
    ++messages_;
    times_.push_back(f.t);
    if (times_.size() > kMaxTimes) times_.pop_front();
    a.rssi = a.rssi ? 0.8 * *a.rssi + 0.2 * f.rssi : f.rssi;
    switch (f.kind) {
        case Kind::Ident:
            if (!f.callsign.empty()) a.callsign = f.callsign;
            a.category = f.category;
            break;
        case Kind::Velocity:
            if (f.gs) a.gs = f.gs;
            if (f.track) a.track = f.track;
            if (f.vrate) a.vrate = f.vrate;
            break;
        case Kind::Squawk:
            a.squawk = f.squawk;
            if (const char* reason = emergencySquawk(f.squawk)) {
                if (a.emergency != f.squawk) {
                    a.emergency = f.squawk;
                    Json j;
                    j.add("type", "alert").add("kind", "emergency").add("hex", hexIcao(f.icao, false));
                    (a.callsign.empty() ? j.null("flight") : j.add("flight", a.callsign)).add("squawk", f.squawk).add("reason", reason).add("t", f.t, 1);
                    alerts.push_back(j.str());
                }
            } else if (emergencySquawk(a.emergency)) {
                a.emergency.clear();
            }
            break;
        case Kind::Altitude:
            if (f.alt) a.alt = f.alt;
            break;
        case Kind::Position:
            if (f.alt) a.alt = f.alt;
            a.surface = false;
            position(a, f, false);
            break;
        case Kind::Surface:
            a.surface = true;
            if (f.gs) a.gs = f.gs;
            if (f.track) a.track = f.track;
            a.alt = 0;
            position(a, f, true);
            break;
        case Kind::Status: {
            static const char* const kText[] = {"", "general", "medical", "minimum fuel", "no comms", "unlawful interference", "downed"};
            if (f.emergency) a.emergency = kText[std::clamp(f.emergency, 0, 6)];
            break;
        }
        case Kind::Other: case Kind::AllCall: break;
    }
}

void Tracker::position(Aircraft& a, const Frame& f, bool surface) {
    (f.odd ? a.odd : a.even) = Aircraft::Cpr{f.latCpr, f.lonCpr, f.t};
    std::optional<LatLon> res, ref = a.pos && f.t - a.posT < 60 ? a.pos : home_;
    if (a.even && a.odd && std::fabs(a.even->t - a.odd->t) <= kPairS) {
        const bool oddLatest = a.odd->t > a.even->t;
        if (!surface) res = cprGlobal(a.even->lat, a.even->lon, a.odd->lat, a.odd->lon, oddLatest);
        else if (ref) res = cprSurface(a.even->lat, a.even->lon, a.odd->lat, a.odd->lon, oddLatest, *ref);
        global_ += res.has_value();
    }
    if (!res && ref && !surface) {                                      // one message: valid within ~180 NM of the reference
        const LatLon p = cprLocal(f.latCpr, f.lonCpr, f.odd, *ref);
        if (distanceKm(*ref, p) < 300) {
            res = p;
            ++local_;
        }
    }
    if (!res || std::fabs(res->lat) > 90) return;
    if (home_ && !surface && distanceKm(*home_, *res) > 800) {
        ++rejected_;
        return;
    }
    if (a.pos) {
        const double dt = std::max(f.t - a.posT, 0.2);
        if (distanceKm(*a.pos, *res) > 15 + kMaxJumpKmS * dt) {
            ++rejected_;
            if (dt > 30) a.pos.reset();                                 // stale: start again from the next pair
            return;
        }
    }
    a.pos = res;
    a.posT = f.t;
    positions_.push_back(f.t);
    if (positions_.size() > kMaxTimes) positions_.pop_front();
    updateGeo(f.icao, a);
}

void Tracker::updateGeo(uint32_t icao, Aircraft& a) {
    a.dist.reset();
    a.bearing.reset();
    if (!home_ || !a.pos) return;
    a.dist = distanceKm(*home_, *a.pos);
    a.bearing = bearingDeg(*home_, *a.pos);
    if (*a.dist > maxRange_) maxRange_ = *a.dist, maxRangeIcao_ = icao;
}

static void put(Json& j, const char* key, const std::string& v) { v.empty() ? j.null(key) : j.add(key, v); }
static void put(Json& j, const char* key, const std::optional<int>& v) { v ? j.add(key, *v) : j.null(key); }
static void put(Json& j, const char* key, const std::optional<double>& v, int decimals = 1) { v ? j.add(key, *v, decimals) : j.null(key); }

std::string Tracker::snapshot(double now, const Receiver& rx, bool outOfSpan) {
    for (auto it = aircraft_.begin(); it != aircraft_.end();) it = now - it->second.last > kExpireS ? aircraft_.erase(it) : std::next(it);
    while (!positions_.empty() && now - positions_.front() > 60) positions_.pop_front();
    while (!times_.empty() && now - times_.front() > 10) times_.pop_front();

    std::string list = "[";
    int located = 0;
    for (const auto& [icao, a] : aircraft_) {
        Json j;
        j.add("hex", hexIcao(icao, false));
        put(j, "flight", a.callsign);
        put(j, "squawk", a.squawk);
        put(j, "category", a.category);
        put(j, "alt_baro", a.alt);
        put(j, "gs", a.gs);
        put(j, "track", a.track);
        put(j, "baro_rate", a.vrate);
        std::optional<double> lat, lon, posAge;
        if (a.pos) ++located, lat = a.pos->lat, lon = a.pos->lon, posAge = std::max(0.0, now - a.posT);
        put(j, "lat", lat, 5);
        put(j, "lon", lon, 5);
        j.add("seen", std::max(0.0, now - a.last), 1);
        put(j, "seen_pos", posAge);
        j.add("messages", a.messages);
        put(j, "rssi", a.rssi);
        put(j, "distance_km", a.dist);
        put(j, "bearing", a.bearing);
        put(j, "emergency", a.emergency);
        j.add("surface", a.surface);
        if (list.size() > 1) list += ',';
        list += j.str();
    }
    Json dfs, s;
    for (const auto& [df, n] : rx.df) dfs.add(std::to_string(df).c_str(), n);
    const double span = times_.empty() ? 10 : std::clamp(now - times_.front(), 1.0, 10.0);
    s.add("aircraft", aircraft_.size()).add("with_position", located).add("msg_per_s", static_cast<double>(times_.size()) / span, 1);
    s.add("positions_per_min", positions_.size()).add("max_range_km", maxRange_, 1);
    put(s, "max_range_icao", maxRange_ > 0 ? hexIcao(maxRangeIcao_, true) : "");
    s.add("messages", messages_).add("cpr_global", global_).add("cpr_local", local_).add("cpr_rejected", rejected_).raw("df", dfs.str());
    s.add("crc_corrected", rx.corrected).add("preambles_good", rx.good).add("preambles_bad", rx.bad).add("candidates", rx.candidates);
    s.add("noise_dbfs", 20 * std::log10(std::max(rx.noise, 1e-7)), 1).add("out_of_span", outOfSpan);
    return Json().add("type", "aircraft").add("now", now, 1).raw("list", list + "]").raw("stats", s.str()).str();
}

// ------------------------------------------------------------------ decoder

class AdsbDecoder : public Decoder {
public:
    void configure(double centerHz, double sampleRate) override {
        outOfSpan_ = std::fabs(sampleRate - kRate) > 100 || std::fabs(centerHz - 1090e6) > 500e3;
        rx_.reset();
    }
    void process(const cf* iq, size_t n, double now, DecoderOutput& out) override {
        frames_.clear();
        if (!outOfSpan_) rx_.process(iq, n, now, frames_);
        for (const Frame& f : frames_) tracker_.ingest(f, out.messages);
        if (now - sent_ >= 0 && now - sent_ < 1) return;
        sent_ = now;
        out.messages.push_back(tracker_.snapshot(now, rx_, outOfSpan_));
    }
    bool set(const std::string& key, const std::string& value) override {
        std::optional<LatLon> home;
        if (key != "home" || !parseHome(value, home)) return false;
        tracker_.setHome(home);
        return true;
    }

private:
    Receiver rx_;
    Tracker tracker_;
    std::vector<Frame> frames_;
    double sent_ = -1e9;
    bool outOfSpan_ = true;
};

}  // namespace sdr::adsb

std::unique_ptr<sdr::Decoder> sdr::makeAdsbDecoder() { return std::make_unique<sdr::adsb::AdsbDecoder>(); }
