// Frames kept for looking at them, and the answers about them (port of websdr/apps/lora/debug.py and of the chirp view of app.py).
#include "lora_debug.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>

#include "json.h"

namespace sdr::lora {

constexpr size_t kPackets = 1000, kWithSamples = 24;
constexpr int64_t kSamples = 6000000;               // of all the packets: 24 MB
constexpr size_t kPictures = 60, kWaves = 20, kFhssLines = 700;       // of LR-FHSS
constexpr int kLiveSymbols = 40;
constexpr int64_t kLive = static_cast<int64_t>(kLiveSymbols) * kOs << 12;

// ------------------------------------------------------------------ store

Store& store() {
    static Store s;
    return s;
}

Store::Entry Store::add(const Frame& f, int bw, std::optional<int> ldro, const std::optional<Implicit>& implicit) {
    auto k = std::make_shared<Kept>();
    k->f = f;
    k->bw = bw;
    k->ldro = ldro ? *ldro != 0 : autoLdro(f.sf, bw);
    k->implicit = implicit;
    if (implicit) k->f.coded = decodeSymbols(f.symbols, f.sf, k->ldro, implicit);
    const std::optional<Coded>& c = k->f.coded;
    k->airMs = c && c->headerOk ? (f.preamble + 4.25 + c->symbols) * (1 << f.sf) * 1000.0 / bw : f.durationMs;
    return keep(std::move(k));
}

Store::Entry Store::add(fhss::Frame f) {
    auto k = std::make_shared<Kept>();
    k->f.freqHz = f.freqHz;
    k->f.t = f.t;
    k->f.snrDb = f.snrDb, k->f.rssiDb = f.rssiDb, k->f.cfoHz = f.cfoHz;
    k->f.durationMs = k->airMs = f.airMs;
    k->bw = static_cast<int>(std::lround(fhss::widthHz(f.p.bw)));
    Coded c;
    c.headerOk = c.crcPresent = true;
    c.crcOk = f.data.ok;
    c.length = f.length;
    c.payload = f.data.payload;
    c.crcRx = f.data.rx, c.crcCalc = f.data.calc;
    k->f.coded = std::move(c);
    k->hop = std::make_shared<fhss::Frame>(std::move(f));
    return keep(std::move(k));
}

Store::Entry Store::keep(std::shared_ptr<Kept> k) {
    const std::lock_guard<std::mutex> hold(lock_);
    k->id = next_++;
    Entry e{k, describe(*k, wan_, mesh_)};
    all_.push_back(e);
    if (all_.size() > kPackets) all_.pop_front();
    size_t count = 0, hops = 0;
    int64_t total = 0;
    for (auto i = all_.rbegin(); i != all_.rend(); ++i) {
        if (const auto& h = i->kept->hop) {
            const bool picture = ++hops <= kPictures, waves = hops <= kWaves;
            if ((picture || h->picture.v.empty()) && (waves || h->waves.empty())) continue;
            auto bare = std::make_shared<Kept>(*i->kept);
            auto less = std::make_shared<fhss::Frame>(*h);
            if (!picture) less->picture = {};
            less->waves.clear();
            bare->hop = std::move(less);
            i->kept = std::move(bare);
            continue;
        }
        if (!i->kept->f.iq) continue;
        total += i->kept->f.iq->size();
        if (++count <= kWithSamples && (total <= kSamples || count == 1)) continue;
        auto bare = std::make_shared<Kept>(*i->kept);
        bare->f.iq.reset();
        i->kept = bare;
    }
    return e;
}

std::optional<Store::Entry> Store::find(int64_t id) {
    const std::lock_guard<std::mutex> hold(lock_);
    for (auto i = all_.rbegin(); i != all_.rend(); ++i)
        if (i->kept->id == id) return *i;
    return {};
}

Layers Store::again(const Kept& k, bool ignoreCrc) {
    std::unique_lock<std::mutex> hold(lock_);
    LoraWan wan = wan_;
    const Meshtastic mesh = mesh_;
    hold.unlock();
    return describe(k, wan, mesh, ignoreCrc);
}

void Store::clear() {
    const std::lock_guard<std::mutex> hold(lock_);
    all_.clear();
    wan_.setKeys(wanLines_);
}

void Store::replay() {                              // from the first one: the counters and the sessions of the joins too
    wan_.setKeys(wanLines_);
    for (Entry& e : all_) e.layers = describe(*e.kept, wan_, mesh_);
}

bool Store::setWanKeys(const std::string& lines) {
    const std::lock_guard<std::mutex> hold(lock_);
    if (lines == wanLines_) return true;
    if (!LoraWan().setKeys(lines)) return false;
    wanLines_ = lines;
    replay();
    return true;
}

bool Store::setMeshKeys(const std::string& lines) {
    const std::lock_guard<std::mutex> hold(lock_);
    if (lines == meshLines_) return true;
    if (!mesh_.setKeys(lines)) return false;
    meshLines_ = lines;
    replay();
    return true;
}

std::string Store::keysJson() {
    const std::lock_guard<std::mutex> hold(lock_);
    return Json().add("sessions", wan_.sessions()).add("app_keys", wan_.appKeys()).add("mesh_channels", mesh_.channels()).str();
}

std::string Store::packetsJson() {
    std::unique_lock<std::mutex> hold(lock_);
    const std::deque<Entry> all = all_;
    hold.unlock();
    std::string s;
    for (const Entry& e : all) s += (s.empty() ? "" : ",") + packetJson(*e.kept, e.layers);
    return "{\"packets\":[" + s + "]}";
}

// ------------------------------------------------------------------ live

void Store::fhssLines(fhss::Receiver::Lines l, bool restart) {
    if (l.v.empty() && !restart) return;
    const std::lock_guard<std::mutex> hold(liveLock_);
    if (restart) lines_.l.v.clear();
    lines_.since += static_cast<int64_t>(l.v.size());
    std::vector<Bytes>& v = lines_.l.v;
    v.insert(v.end(), std::make_move_iterator(l.v.begin()), std::make_move_iterator(l.v.end()));
    if (v.size() > kFhssLines) v.erase(v.begin(), v.end() - static_cast<std::ptrdiff_t>(kFhssLines));
    lines_.l.low = l.low, lines_.l.high = l.high;
}

Store::Lines Store::fhssLinesCopy(int64_t since) {
    const std::lock_guard<std::mutex> hold(liveLock_);
    Lines o;
    o.since = lines_.since, o.l.low = lines_.l.low, o.l.high = lines_.l.high;
    const std::vector<Bytes>& v = lines_.l.v;
    const int64_t n = std::min(static_cast<int64_t>(v.size()), std::max<int64_t>(0, lines_.since - since));
    o.l.v.assign(v.end() - static_cast<std::ptrdiff_t>(n), v.end());
    return o;
}

void Store::live(const std::vector<cf>& added, const std::vector<cf>& kept, int64_t end, const Live& info, bool restart) {
    const std::lock_guard<std::mutex> hold(liveLock_);
    std::vector<cf> x = std::move(live_.x);
    const int64_t run = live_.run + restart;
    const std::vector<cf>& more = restart ? kept : added;
    if (restart) x.clear();
    x.insert(x.end(), more.begin(), more.end());
    if (static_cast<int64_t>(x.size()) > kLive + kLive / 4) x.erase(x.begin(), x.end() - kLive);        // not every time
    live_ = info;
    live_.x = std::move(x);
    live_.run = run;
    live_.from = end - static_cast<int64_t>(live_.x.size());
}

void Store::liveOff() {
    const std::lock_guard<std::mutex> hold(liveLock_);
    live_.x = {};
    ++live_.run;
}

Store::Live Store::liveCopy(int64_t since, int64_t atMost) {
    const std::lock_guard<std::mutex> hold(liveLock_);
    Live l;
    l.run = live_.run, l.channel = live_.channel, l.bw = live_.bw, l.sf = live_.sf, l.receiving = live_.receiving, l.inverted = live_.inverted;
    l.freqHz = live_.freqHz, l.grid = live_.grid;
    const int64_t end = live_.from + static_cast<int64_t>(live_.x.size());
    l.from = std::min(end, std::max({since, live_.from, end - atMost}));
    l.x.assign(live_.x.begin() + static_cast<std::ptrdiff_t>(l.from - live_.from), live_.x.end());
    return l;
}

// ------------------------------------------------------------------ answers

namespace {

struct Args {
    std::map<std::string, std::string> v;
    explicit Args(const std::string& s) {
        for (size_t a = 0; a < s.size();) {
            const size_t b = std::min(s.find(';', a), s.size()), e = s.find('=', a);
            if (e < b) v[s.substr(a, e - a)] = s.substr(e + 1, b - e - 1);
            a = b + 1;
        }
    }
    bool has(const char* k) const { return v.count(k) != 0; }
    std::string text(const char* k) const { return has(k) ? v.at(k) : ""; }
    double num(const char* k, double other = 0) const { return has(k) ? std::atof(v.at(k).c_str()) : other; }
    int integer(const char* k, int other = 0) const { return has(k) ? std::atoi(v.at(k).c_str()) : other; }
};

std::string error(const char* code) { return Json().add("error", code).str(); }

template <class C, class F>
std::string list(const C& items, F text) {
    std::string s;
    for (const auto& x : items) s += (s.empty() ? "" : ",") + text(x);
    return "[" + s + "]";
}

std::string number(int v) { return std::to_string(v); }

// dB under the highest of all the symbols, 0..255 for 40 dB: rows of 2^SF values.
std::vector<uint8_t> spectra(const Kept& k) {
    const Frame& f = k.f;
    std::vector<float> db;
    for (size_t i = 0; i < f.symbols.size(); ++i)
        for (float p : symbolPower(*f.iq, f.at[i], f.sf, f.inverted, true, f.cfo[i])) db.push_back(10 * std::log10(std::max(p, 1e-30f)));
    std::vector<uint8_t> out(db.size());
    if (db.empty()) return out;
    const float top = *std::max_element(db.begin(), db.end());
    for (size_t i = 0; i < db.size(); ++i) out[i] = static_cast<uint8_t>(std::min(255.f, std::max(0.f, (db[i] - top + 40) / 40 * 255)));
    return out;
}

// How much the peak of a symbol stands out over any other bin that is not next to it.
int margin(const uint8_t* row, int n) {
    const int k = static_cast<int>(std::max_element(row, row + n) - row);
    int other = 0;
    for (int i = 0; i < n; ++i)
        if (i != k && i != (k + 1) % n && i != (k + n - 1) % n) other = std::max<int>(other, row[i]);
    return row[k] - other;
}

std::string fields(const Layers& l, size_t n) {     // the bytes of the frame and the kind of each: mac, addr, ctr, mic, enc, pl
    std::string s;
    const auto add = [&s](size_t a, size_t b, const char* name, const char* cls) {
        s += (s.empty() ? "" : ",") + Json().add("start", a).add("end", b).add("name", name).add("cls", cls).str();
    };
    if (l.wan) {
        const std::string type = l.wan->text("mtype_id");
        add(0, 1, "MHDR", "mac");
        if (type == "0") {
            add(1, 9, "JoinEUI", "addr"), add(9, 17, "DevEUI", "addr"), add(17, 19, "DevNonce", "ctr"), add(19, 23, "MIC", "mic");
        } else if (type == "1") {
            add(1, n - 4, "encrypted join-accept body", "enc"), add(n - 4, n, "MIC (encrypted)", "mic");
        } else if (!l.wan->find("fopts_hex")) {
            add(1, n, "payload", "pl");
        } else {
            const size_t p = 8 + l.wan->text("fopts_hex").size() / 2;
            add(1, 5, "DevAddr", "addr"), add(5, 6, "FCtrl", "mac"), add(6, 8, "FCnt", "ctr");
            if (p > 8) add(8, p, "FOpts", "mac");
            if (p < n - 4) add(p, p + 1, "FPort", "mac");
            if (p + 1 < n - 4) add(p + 1, n - 4, "FRMPayload", "pl");
            add(n - 4, n, "MIC", "mic");
        }
    } else if (l.mesh) {
        add(0, 4, "dest", "addr"), add(4, 8, "sender", "addr"), add(8, 12, "packet id", "ctr"), add(12, 13, "flags", "mac");
        add(13, 14, "channel hash", "mac"), add(14, 15, "next hop", "mac"), add(15, 16, "relay node", "mac");
        if (n > 16) add(16, n, "encrypted Data", "enc");
    }
    return "[" + s + "]";
}

void layers(Json& j, const Kept& k, const Layers& l) {
    j.add("network", l.network).add("summary", l.summary).add("text", l.text);
    j.raw("fields", fields(l, k.f.coded ? k.f.coded->payload.size() : 0));
    if (l.wan) j.raw("wan", l.wan->json());
    if (l.mesh) j.raw("mesh", l.mesh->json());
}

void coded(Json& j, const std::optional<Coded>& c) {
    j.add("header_ok", c && c->headerOk).add("length", c ? c->length : 0).add("cr", c ? c->cr : 0).add("crc_present", c && c->crcPresent);
    c && c->crcOk ? j.add("crc_ok", *c->crcOk) : j.null("crc_ok");
    j.add("corrected", c ? c->corrected : 0).add("uncorrectable", c ? c->uncorrectable : 0).add("truncated", c && c->truncated);
    j.add("expected", c ? c->symbols : 0).add("payload", c ? toHex(c->payload) : "");
}

// Where things are, in samples from the first one that is kept.
void layout(Json& j, const Kept& k) {
    const Frame& f = k.f;
    const double from = f.iq ? static_cast<double>(f.iq->from) : f.start - (kOs << f.sf);
    j.add("sf", f.sf).add("bw", k.bw).add("symbol_samples", kOs << f.sf).add("samples", f.iq ? f.iq->size() : 0).add("inverted", f.inverted);
    j.add("preamble", f.preamble).add("cfo_hz", f.cfoHz, 2).add("freq_hz", f.freqHz, 0);
    f.sync ? j.add("sync", *f.sync) : j.null("sync");
    j.add("start", f.start - from, 2).add("sync_at", f.start - from + f.preamble * (kOs << f.sf), 2).add("sfd", f.sfd - from, 2);
    j.add("data", f.data - from, 2).add("end", f.end - from, 2);
    j.raw("symbols", list(f.symbols, number)).raw("at", list(f.at, [from](double p) { return Json::number(p - from, 1); }));
}

std::string inspect(const Store::Entry& e, bool ignoreCrc) {
    const Kept& k = *e.kept;
    const Frame& f = k.f;
    Json j;
    if (k.hop) {
        j.add("id", k.id).add("iq", false);
        j.raw("stages", Json().raw("blocks", "[]").add("payload", toHex(f.coded->payload)).str());
        layers(j, k, ignoreCrc ? store().again(k, true) : e.layers);
        return j.str();
    }
    j.add("id", k.id).add("t", f.t, 3).add("iq", f.iq != nullptr).add("ldro", k.ldro).add("implicit", k.implicit.has_value());
    layout(j, k);
    j.add("snr_db", f.snrDb, 1).add("rssi_db", f.rssiDb, 1).add("cfo_ppm", f.cfoHz / f.freqHz * 1e6, 3).add("clock_ppm", f.clockPpm, 2);
    j.add("sto_bins", f.tauBins, 3).add("sto_us", f.tauBins / k.bw * 1e6, 3).add("sfo_ppm", f.rate / (1 << f.sf) * 1e6, 2).add("airtime_ms", k.airMs, 3);
    if (f.iq) {
        const std::vector<uint8_t> m = spectra(k);
        std::vector<int> margins;
        for (size_t i = 0; i < f.symbols.size(); ++i) margins.push_back(margin(&m[i << f.sf], 1 << f.sf));
        j.raw("margins", list(margins, number));
    }
    j.raw("stages", stagesJson(f.symbols, f.sf, k.ldro, k.implicit));
    layers(j, k, ignoreCrc ? store().again(k, true) : e.layers);
    return j.str();
}

std::string chirps(const Args& a) {
    ImageOptions o;
    o.res = std::min(2, std::max(0, a.integer("res", 1)));
    o.dechirp = a.integer("dechirp") != 0;
    o.from = static_cast<int64_t>(a.num("from"));
    o.to = static_cast<int64_t>(a.num("to", -1));
    o.lo = a.num("lo");
    o.hi = a.num("hi");
    o.maxRows = std::min(1024, std::max(16, a.integer("rows", 512)));
    o.maxCols = std::min(2400, std::max(16, a.integer("cols", 2400)));
    Json j;
    Samples live;
    std::optional<Store::Entry> e;
    int sf = 0;
    if (a.text("id") == "live") {
        const Store::Live l = store().liveCopy(0, kLive);
        if (!l.sf) return error("no_sf");
        const int64_t n = std::min<int64_t>(static_cast<int64_t>(l.x.size()), static_cast<int64_t>(kLiveSymbols * kOs) << l.sf);
        if (n < kOs << l.sf) return error("no_iq");
        live = pack(&l.x[l.x.size() - static_cast<size_t>(n)], static_cast<size_t>(n), l.from + static_cast<int64_t>(l.x.size()) - n);
        sf = l.sf;
        o.inverted = l.inverted;
        o.grid = l.receiving ? std::llround(l.grid) - live.from : 0;
        j.add("sf", sf).add("bw", l.bw).add("symbol_samples", kOs << sf).add("samples", n).add("inverted", l.inverted).add("freq_hz", l.freqHz, 0);
        j.add("receiving", l.receiving).add("grid", o.grid);
    } else {
        e = store().find(static_cast<int64_t>(a.num("id")));
        if (!e) return error("no_packet");
        if (!e->kept->f.iq) return error("no_iq");
        const Frame& f = e->kept->f;
        sf = f.sf;
        o.inverted = f.inverted;
        const double from = static_cast<double>(f.iq->from);
        o.grid = std::llround(f.start - from);
        o.split = o.after = std::llround(f.data - from);        // there are two and a quarter down-chirps before the data
        layout(j, *e->kept);
    }
    const Image g = chirpImage(e ? *e->kept->f.iq : live, sf, o);
    j.add("rows", g.rows).add("cols", g.cols).add("win", g.win).add("hop", g.hop).add("from", o.from).add("lo", g.lo, 2).add("hi", g.hi, 2);
    return j.add("dechirp", o.dechirp).str() + "\n" + std::string(g.v.begin(), g.v.end());
}

std::string symbols(const Kept& k) {
    const int n = 1 << k.f.sf, bins = std::min(n, 512), join = n / bins;
    const std::vector<uint8_t> m = spectra(k);
    std::string pic(m.size() / static_cast<size_t>(join), '\0');
    for (size_t i = 0; i < pic.size(); ++i)
        pic[i] = static_cast<char>(*std::max_element(m.begin() + static_cast<std::ptrdiff_t>(i) * join, m.begin() + static_cast<std::ptrdiff_t>(i + 1) * join));
    return Json().add("rows", k.f.symbols.size()).add("cols", bins).add("bins", n).str() + "\n" + pic;
}

std::string symbol(const Kept& k, int i) {          // dB over the mean of the other bins: 0..255 for -20..60
    const Frame& f = k.f;
    if (i < 0 || i >= static_cast<int>(f.symbols.size())) return error("no_symbol");
    const std::vector<float> p = symbolPower(*f.iq, f.at[static_cast<size_t>(i)], f.sf, f.inverted, true, f.cfo[static_cast<size_t>(i)]);
    const int n = 1 << f.sf, top = static_cast<int>(std::max_element(p.begin(), p.end()) - p.begin());
    double sum = 0;
    int second = -1;
    for (int b = 0; b < n; ++b) {
        if (b == top || b == (top + 1) % n || b == (top + n - 1) % n) continue;
        sum += p[static_cast<size_t>(b)];
        if (second < 0 || p[static_cast<size_t>(b)] > p[static_cast<size_t>(second)]) second = b;
    }
    const double mean = std::max(sum / (n - 3), 1e-30);
    const auto db = [&](int b) { return 10 * std::log10(std::max<double>(p[static_cast<size_t>(b)], 1e-30) / mean); };
    std::string pic;
    for (int b = 0; b < n; ++b) pic += static_cast<char>(static_cast<uint8_t>(std::min(255.0, std::max(0.0, (db(b) + 20) / 80 * 255))));
    return Json().add("index", i).add("value", f.symbols[static_cast<size_t>(i)]).add("peak", top).add("peak_db", db(top), 1).add("second", second)
        .add("second_db", db(second), 1).add("cfo_bins", static_cast<double>(f.cfo[static_cast<size_t>(i)]), 3).add("bins", n).str() + "\n" + pic;
}

// Receives the samples of a packet again, with another spreading factor or direction.
std::optional<Frame> redetect(const Kept& k, int sf, bool inverted, std::optional<int> ldro) {
    const Samples& s = *k.f.iq;
    const double rate = kOs * k.bw;
    Options o;
    o.freqs = {k.f.freqHz};
    o.bw = k.bw;
    o.sfs = {sf};
    o.normal = !inverted;
    o.inverted = inverted;
    o.ldro = ldro;
    Receiver rx(k.f.freqHz, rate, o);
    std::vector<Frame> found;
    double power = 0;
    const int64_t head = std::min<int64_t>(s.size(), 2 * (kOs << sf));
    for (int64_t i = 0; i < head; ++i) power += std::norm(s.at(i));
    std::mt19937 random(1);
    std::normal_distribution<float> gauss(0, static_cast<float>(std::sqrt(power / static_cast<double>(std::max<int64_t>(1, head)) / 2)));
    const int64_t after = 24 * static_cast<int64_t>(kOs << sf) + static_cast<int64_t>(0.3 * rate);
    std::vector<cf> x;
    for (int64_t i = 0; i < s.size() + after;) {
        x.clear();
        for (; x.size() < 4096 && i < s.size() + after; ++i) x.push_back(i < s.size() ? s.at(i) : cf(gauss(random), gauss(random)));
        for (size_t a = 0; a < x.size();) {
            a += rx.feed(&x[a], x.size() - a);
            if (rx.ready()) rx.run(k.f.t + static_cast<double>(i) / rate, found);
        }
    }
    const auto best = std::max_element(found.begin(), found.end(), [](const Frame& a, const Frame& b) { return a.symbols.size() < b.symbols.size(); });
    return best == found.end() ? std::nullopt : std::optional<Frame>(*best);
}

std::string decodeOther(const Store::Entry& e, const Args& a) {
    Kept k = *e.kept;
    const int sf = a.integer("sf", k.f.sf);
    const bool inverted = a.has("inverted") ? a.integer("inverted") != 0 : k.f.inverted;
    if (sf < 7 || sf > 12) return error("bad_settings");
    k.ldro = a.has("ldro") && a.text("ldro") != "auto" ? a.integer("ldro") != 0 : autoLdro(sf, k.bw);
    if (sf != k.f.sf || inverted != k.f.inverted) {
        if (!k.f.iq) return error("no_iq");
        const auto f = redetect(k, sf, inverted, k.ldro);
        if (!f) return error("nothing_found");
        k.f = *f;
    }
    k.implicit.reset();
    if (a.integer("explicit", 1) == 0) {
        const Implicit i{a.integer("length"), a.integer("cr", 1), a.integer("crc", 1) != 0};
        if (i.length < 1 || i.length > 255 || i.cr < 1 || i.cr > 4) return error("bad_settings");
        k.implicit = i;
    }
    k.f.coded = decodeSymbols(k.f.symbols, k.f.sf, k.ldro, k.implicit);
    Json j;
    j.add("id", k.id).add("sf", k.f.sf).add("inverted", k.f.inverted).add("ldro", k.ldro).raw("symbols", list(k.f.symbols, number));
    coded(j, k.f.coded);
    j.raw("stages", stagesJson(k.f.symbols, k.f.sf, k.ldro, k.implicit));
    layers(j, k, store().again(k, a.integer("ignore_crc") != 0));
    return j.str();
}

struct Try {
    int sf;
    bool inverted, ldro;
    std::optional<Implicit> implicit;
    std::optional<Coded> c;
    int score;
    bool usual;
};

int score(const std::optional<Coded>& c) {
    if (!c || !c->headerOk) return 0;
    if (c->crcOk == false) return 5;
    LoraWan wan;
    return 10 + (c->crcOk ? 100 : 0) - (c->uncorrectable ? 5 : 0) - (c->crcPresent ? 0 : 5) + (wan.parse(c->payload, 0, 7, 125000) ? 20 : 0);
}

std::vector<Try> trySymbols(const Frame& f, int bw, size_t limit) {
    std::vector<Try> out;
    const bool automatic = autoLdro(f.sf, bw);
    const auto add = [&](bool ldro, const std::optional<Implicit>& i, bool usual) {
        std::optional<Coded> c = decodeSymbols(f.symbols, f.sf, ldro, i);
        if (!c) return;
        const int s = score(c) - (i && !i->crc);
        out.push_back({f.sf, f.inverted, ldro, i, std::move(c), s, usual});
    };
    add(automatic, {}, true);
    add(!automatic, {}, false);
    // the end of a frame without header is guessed by its energy: up to 3 symbols of noise may follow it
    const auto good = [&out] { return std::any_of(out.begin(), out.end(), [](const Try& t) { return t.c->headerOk && t.c->crcOk != false && t.c->crcPresent; }); };
    const bool header = out.size() && (out[0].c->headerOk || (out.size() > 1 && out[1].c->headerOk));
    for (int extra = 0; extra <= (header ? 0 : 3) && (!extra || !good()); ++extra)
        for (bool ldro : {false, true})
            for (int cr = 1; cr <= 4; ++cr)
                for (bool crc : {true, false})
                    for (int n = 1; n < 256; ++n)
                        if (frameSymbols(f.sf, n, cr, crc, false, ldro) == static_cast<int>(f.symbols.size()) - extra) add(ldro, Implicit{n, cr, crc}, false);
    std::stable_sort(out.begin(), out.end(), [](const Try& a, const Try& b) { return a.score > b.score; });
    if (out.size() > limit) out.resize(limit);
    return out;
}

std::string tryAll(const Kept& k, bool iq) {
    std::vector<Try> all;
    if (iq) {
        if (!k.f.iq) return error("no_iq");
        for (bool inverted : {false, true})
            for (int sf = 7; sf <= 12; ++sf)
                if (const auto f = redetect(k, sf, inverted, {}))
                    for (Try& t : trySymbols(*f, k.bw, 3)) all.push_back(std::move(t));
        std::stable_sort(all.begin(), all.end(), [](const Try& a, const Try& b) { return a.score > b.score; });
        if (all.size() > 12) all.resize(12);
    } else {
        all = trySymbols(k.f, k.bw, 12);
    }
    return "{\"results\":" + list(all, [](const Try& t) {
        Json j;
        j.add("sf", t.sf).add("inverted", t.inverted).add("ldro", t.ldro).add("explicit", !t.implicit).add("score", t.score).add("usual", t.usual);
        if (t.implicit) j.raw("implicit", Json().add("length", t.implicit->length).add("cr", t.implicit->cr).add("crc", t.implicit->crc).str());
        coded(j, t.c);
        return j.str();
    }) + "}";
}

std::string writeIq(const Kept& k, const std::string& path) {
    const std::vector<int16_t>& v = k.f.iq->v;
    int top = 1;
    for (int x : v) top = std::max(top, std::abs(x));
    std::vector<uint8_t> out(v.size());
    for (size_t i = 0; i < v.size(); ++i) out[i] = static_cast<uint8_t>(std::min(255.0, std::max(0.0, std::nearbyint(v[i] * 127.0 / top + 127.5))));
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return error("no_file");
    const bool ok = std::fwrite(out.data(), 1, out.size(), f) == out.size();
    if (std::fclose(f) != 0 || !ok) return error("no_file");
    return Json().add("path", path).add("rate", kOs * k.bw).add("samples", v.size() / 2).str();
}

std::string probe(const Args& a) {
    const double rate = a.num("rate"), center = a.num("center"), freq = a.num("freq");
    if (!(rate > 0)) return error("bad_settings");
    std::string s;
    for (int bw : {125000, 250000, 500000}) {
        std::FILE* f = std::fopen(a.text("path").c_str(), "rb");
        if (!f) return error("no_file");
        Options o;
        o.freqs = {freq};
        o.bw = bw;
        o.normal = o.inverted = true;
        Receiver rx(center, rate, o);
        std::vector<uint8_t> b(65536);
        std::vector<cf> x(b.size() / 2);
        std::vector<Frame> found;
        double t = 0, confidence = 0, top = 0;
        int sf = 0;
        while (const size_t n = std::fread(b.data(), 2, x.size(), f)) {
            for (size_t i = 0; i < n; ++i) x[i] = cf((b[2 * i] - 127.5f) / 127.5f, (b[2 * i + 1] - 127.5f) / 127.5f);
            for (size_t i = 0; i < n;) {
                i += rx.feed(&x[i], n - i);
                if (!rx.ready()) continue;
                rx.run(t += 0.05, found);
                const ChannelState c = rx.channels()[0];
                if (c.confidence > confidence) confidence = c.confidence, sf = c.bestSf;
                top = std::max(top, *std::max_element(c.score.begin(), c.score.end()));
            }
        }
        std::fclose(f);
        s += (s.empty() ? "" : ",") + Json().add("bw", bw).add("sf", sf).add("confidence", confidence, 2).add("score", top, 1).add("frames", found.size())
            .add("in_span", !rx.outOfSpan()).str();
    }
    return "{\"results\":[" + s + "]}";
}

// Lines of the waterfall of the channel, 100 a second (dB = v / 2 - 130), and dechirped symbols (0 at the median, 255 40 dB over it).
std::string liveLines(const Args& a) {
    const auto run = static_cast<int64_t>(a.num("run", -1));
    Store::Live l = store().liveCopy(static_cast<int64_t>(a.num("since")), kLive);
    if (l.run != run) l = store().liveCopy(0, kLive);
    const int bins = !l.sf || l.sf <= 8 ? 64 : l.sf <= 10 ? 128 : 256, nfft = bins * kOs, step = kOs * l.bw / 100;
    const auto size = static_cast<int64_t>(l.x.size());
    const int64_t ns = l.sf ? static_cast<int64_t>(kOs) << l.sf : 0;
    // both begin at the same position, so what is left for the next time is at least a whole symbol or line
    const int64_t unit = std::max<int64_t>(step, ns), take = size / unit * unit;
    std::string lines, windows;
    int count = 0, symbols = 0;
    SplitFft fft(nfft);
    std::vector<float> re(static_cast<size_t>(nfft)), im(re), hann(re), sum(static_cast<size_t>(bins));
    float weight = 0;
    for (int i = 0; i < nfft; ++i) weight += hann[static_cast<size_t>(i)] = static_cast<float>(0.5 - 0.5 * std::cos(2 * kPi * i / nfft));
    for (int64_t p = 0; p + step <= take; p += step, ++count) {
        std::fill(sum.begin(), sum.end(), 0.f);
        int parts = 0;
        for (int64_t q = p; q + nfft <= p + std::max(step, nfft) && q + nfft <= size; q += nfft, ++parts) {
            re.resize(static_cast<size_t>(nfft)), im.resize(static_cast<size_t>(nfft));
            for (int i = 0; i < nfft; ++i) {
                const cf z = l.x[static_cast<size_t>(q + i)] * hann[static_cast<size_t>(i)];
                re[static_cast<size_t>(i)] = z.real(), im[static_cast<size_t>(i)] = z.imag();
            }
            fft.forward(re, im);
            for (int b = 0; b < bins; ++b) {
                const auto k = static_cast<size_t>((b - bins / 2 + nfft) % nfft);
                sum[static_cast<size_t>(b)] += re[k] * re[k] + im[k] * im[k];
            }
        }
        for (float s : sum) {
            const double db = 10 * std::log10(s / std::max(1, parts) / (weight * weight) + 1e-14);
            lines += static_cast<char>(static_cast<uint8_t>(std::min(255.0, std::max(0.0, (db + 130) * 2))));
        }
    }
    const int n = 1 << l.sf, wide = std::min(n, 256);
    if (ns && take >= ns) {
        const Samples s = pack(l.x.data(), l.x.size(), l.from);
        int64_t p = 0;
        if (l.receiving) p = ((std::llround(l.grid) - l.from) % ns + ns) % ns;
        for (; p + ns <= size && p < take; p += ns, ++symbols) {
            std::vector<float> w = symbolPower(s, static_cast<double>(l.from + p), l.sf, l.inverted, true, 0), sorted(w);
            std::nth_element(sorted.begin(), sorted.begin() + n / 2, sorted.end());
            const float mid = std::max(sorted[static_cast<size_t>(n / 2)], 1e-30f);
            for (int b = 0; b < wide; ++b) {
                const auto i = w.begin() + static_cast<std::ptrdiff_t>(b) * (n / wide);
                const float db = 10 * std::log10(std::max(*std::max_element(i, i + n / wide), 1e-30f) / mid);
                windows += static_cast<char>(static_cast<uint8_t>(std::min(255.f, std::max(0.f, db / 40 * 255))));
            }
        }
    }
    Json j;
    j.add("run", l.run).add("since", l.from + take).add("channel", l.channel).add("freq_hz", l.freqHz, 0).add("bw", l.bw).add("sf", l.sf);
    j.add("receiving", l.receiving).add("inverted", l.inverted).add("lines", count).add("bins", bins).add("symbols", symbols).add("symbol_bins", l.sf ? wide : 0);
    return j.str() + "\n" + lines + windows;
}

std::string wave(const std::optional<fhss::Wave>& w) {
    if (!w) return "null";
    Json j;
    j.raw("hz", list(w->hz, number)).raw("deg", list(w->deg, number)).add("bits", w->bits).raw("soft", list(w->soft, [](float v) { return Json::number(v, 1); }));
    w->sent.empty() ? j.null("sent") : j.add("sent", w->sent);
    return j.str();
}

std::string plansJson() {
    const std::string all = list(plans(), [](const Plan& p) {
        const auto [center, rate] = tuning(p.channels, 125000);
        return Json().add("id", p.id).add("name", p.name).raw("channels", list(p.channels, [](double f) { return Json::number(f, 0); }))
            .add("center_hz", center, 0).add("rate", rate).str();
    });
    return Json().raw("plans", all).raw("regions", regionsJson()).raw("mesh_presets", meshPresetsJson()).raw("mesh_regions", meshRegionsJson()).str();
}

}  // namespace

std::string query(const std::string& what, const std::string& args) {
    if (what == "wan_keys") return store().setWanKeys(args) ? store().packetsJson() : error("bad_keys");
    if (what == "mesh_keys") return store().setMeshKeys(args) ? store().packetsJson() : error("bad_keys");
    if (what == "packets") return store().packetsJson();
    if (what == "clear") return store().clear(), "{}";
    if (what == "plans") return plansJson();
    const Args a(args);
    if (what == "live") return liveLines(a);
    if (what == "fhss_lines") {
        const Store::Lines s = store().fhssLinesCopy(a.integer("since"));
        std::string o = Json().add("since", s.since).add("lines", s.l.v.size()).add("bins", s.l.v.empty() ? 0 : s.l.v[0].size()).add("low_hz", s.l.low, 0)
                            .add("high_hz", s.l.high, 0).str() + "\n";
        for (const Bytes& b : s.l.v) o.append(b.begin(), b.end());
        return o;
    }
    if (what == "chirps") return chirps(a);
    if (what == "probe") return probe(a);
    if (what == "slot") {
        const std::optional<Slot> s = meshSlot(a.text("region"), a.text("preset"), a.text("name"), a.integer("slot"));
        if (!s) return error("bad_settings");
        return Json().add("freq_hz", s->freqHz, 0).add("slot", s->slot).add("slots", s->slots).add("sf", s->sf).add("bw", s->bw).add("cr", s->cr).str();
    }
    const std::optional<Store::Entry> e = store().find(static_cast<int64_t>(a.num("id")));
    if (!e) return error("no_packet");
    if (what == "inspect") return inspect(*e, a.integer("ignore_crc") != 0);
    if (what == "fhss_map" || what == "fhss_waves") {
        const std::shared_ptr<const fhss::Frame> f = e->kept->hop;
        if (!f || (what == "fhss_map" ? f->picture.v.empty() : f->waves.empty())) return error("no_packet");
        if (what == "fhss_waves") return Json().raw("hops", list(f->waves, wave)).str();
        const fhss::Picture& p = f->picture;
        std::string o = Json().add("rows", p.rows).add("cols", p.cols).add("t0_ms", p.t0, 2).add("t1_ms", p.t1, 2).add("f0_hz", p.f0, 1).add("f1_hz", p.f1, 1).str() + "\n";
        return o.append(p.v.begin(), p.v.end());
    }
    if (e->kept->hop) return error("no_iq");
    if (what == "decode") return decodeOther(*e, a);
    if (what == "try") return tryAll(*e->kept, a.integer("iq") != 0);
    if (!e->kept->f.iq) return error("no_iq");
    if (what == "symbols") return symbols(*e->kept);
    if (what == "symbol") return symbol(*e->kept, a.integer("index"));
    if (what == "iq") return writeIq(*e->kept, a.text("path"));
    return error("unknown");
}

}  // namespace sdr::lora
