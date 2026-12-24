#include "sweep.h"

#include "engine.h"
#include "json.h"

namespace sdr {

// Regularised lower incomplete gamma function (series; the shapes used here are below ~1000).
static double gammaP(double a, double x) {
    if (x <= 0) return 0;
    double term = 1 / a, sum = term;
    for (int k = 1; k < 20000; ++k) {
        term *= x / (a + k);
        sum += term;
        if (term < sum * 1e-15) break;
    }
    return std::min(1.0, sum * std::exp(-x + a * std::log(x) - std::lgamma(a)));
}

double gammaQuantileRatio(double q, double shape) {
    double lo = 0, hi = shape + 10 * std::sqrt(shape) + 10;
    for (int i = 0; i < 80; ++i) {
        const double mid = (lo + hi) / 2;
        (gammaP(shape, mid) < q ? lo : hi) = mid;
    }
    return (lo + hi) / 2 / shape;
}

double effectiveAverages(size_t samples, int fftSize) {
    const int64_t n = static_cast<int64_t>(samples) - fftSize;
    const double k = static_cast<double>(std::max<int64_t>(1, (n >= 0 ? n / (fftSize / 2) : -1) + 1));
    return k / (1 + 2.0 / 36 * (k - 1) / k);
}

size_t dwellSamples(double fs, int fftSize, double dwellMs, int minSegments) {
    const int hop = fftSize / 2;
    const int64_t n = std::max<int64_t>(std::llround(dwellMs * 1e-3 * fs), fftSize + (minSegments - 1) * hop);
    return static_cast<size_t>((n + hop - 1) / hop * hop);
}

SweepPlan::SweepPlan(double startHz, double stopHz, double binHz, double fs, bool dcCover, int maxBins) : start(startHz) {
    double span;
    for (double want = binHz;; want *= 2) {
        fftSize = 64;
        while (fs / fftSize > want && fftSize < 65536) fftSize *= 2;
        bin = fs / fftSize;
        span = (stopHz - startHz) / bin;
        if (span + 1 <= maxBins || fftSize == 64) break;
    }
    nbins = static_cast<int>(std::ceil(span - 1e-9)) + 1;
    usable = std::max(2, fftSize * 3 / 4 / 2 * 2);
    hop = usable - (dcCover ? usable / 2 + 2 : 0);          // cover: every DC spike falls inside a neighbour
    steps = (std::max(nbins - usable, 0) + hop - 1) / hop + 1;
}

StepAnalyzer::StepAnalyzer(int fftSize, int usableBins)
    : fft_(fftSize), usable_(usableBins), lo_(fftSize / 2 - usableBins / 2), window_(fftSize), db_(fftSize), psd_(fftSize), seg_(fftSize) {
    double sum = 0;
    for (int i = 0; i < fftSize; ++i) sum += window_[i] = static_cast<float>(0.5 - 0.5 * std::cos(2 * kPi * i / fftSize));
    norm_ = sum * sum;
}

const std::vector<float>& StepAnalyzer::spectrum(const cf* iq, size_t n) {
    const size_t nf = static_cast<size_t>(fft_.size()), hop = nf / 2;
    double re = 0, im = 0;
    for (size_t i = 0; i < n; ++i) {
        re += iq[i].real();
        im += iq[i].imag();
    }
    const cf mean(static_cast<float>(re / static_cast<double>(n)), static_cast<float>(im / static_cast<double>(n)));
    std::fill(psd_.begin(), psd_.end(), 0.0);
    int count = 0;
    for (size_t a = 0; a + nf <= n; a += hop, ++count) {
        for (size_t i = 0; i < nf; ++i) seg_[i] = (iq[a + i] - mean) * window_[i];
        fft_.forward(seg_.data());
        for (size_t i = 0; i < nf; ++i) psd_[i] += std::norm(seg_[i]);
    }
    for (size_t i = 0; i < nf; ++i) db_[i] = static_cast<float>(10 * std::log10(psd_[(i + hop) % nf] / std::max(count, 1) / norm_ + 1e-20));
    return db_;
}

std::vector<float> StepAnalyzer::process(const cf* iq, size_t n) {
    spectrum(iq, n);
    const int c = fft_.size() / 2, a = c - 2, b = c + 2;    // three bins of DC spike
    for (int i = a + 1; i < b; ++i) db_[i] = db_[a] + (db_[b] - db_[a]) * static_cast<float>(i - a) / static_cast<float>(b - a);
    return {db_.begin() + lo_, db_.begin() + lo_ + usable_};
}

constexpr double kQ = 0.25;

NoiseFloor::NoiseFloor(double averages)
    : ratioQ_(gammaQuantileRatio(kQ, std::max(1.0, averages))), ratioMed_(gammaQuantileRatio(0.5, std::max(1.0, averages))),
      bias_(static_cast<float>(-10 * std::log10(ratioQ_))) {}

void NoiseFloor::update(const std::vector<float>& db, const std::vector<uint8_t>* active) {
    const int nb = static_cast<int>(db.size());
    if (t_.size() != db.size()) {                           // first sweep: median of blocks of bins, interpolated
        const int block = std::min(256, std::max(8, nb / 4)), blocks = std::max(1, nb / block);
        std::vector<float> med(blocks), tmp;
        for (int k = 0; k < blocks; ++k) {
            tmp.assign(db.begin() + k * block, db.begin() + std::min(nb, (k + 1) * block));
            std::sort(tmp.begin(), tmp.end());
            med[k] = (tmp[tmp.size() / 2] + tmp[(tmp.size() - 1) / 2]) / 2;
        }
        t_.resize(nb);
        const float shift = static_cast<float>(10 * std::log10(ratioQ_ / ratioMed_));
        for (int i = 0; i < nb; ++i) {
            const double p = std::clamp(static_cast<double>(i) / block - 0.5, 0.0, static_cast<double>(blocks - 1));
            const int k = std::min(static_cast<int>(p), std::max(0, blocks - 2));
            t_[i] = med[k] + (blocks > 1 ? static_cast<float>(p - k) * (med[k + 1] - med[k]) : 0) + shift;
        }
    }
    ++n_;
    const double step = n_ <= 48 ? std::max(0.15, 2 * std::pow(0.8, n_)) : 0.15;
    for (int i = 0; i < nb; ++i) {
        const bool up = db[i] > t_[i];
        t_[i] += static_cast<float>(up ? step * kQ * (active && (*active)[i] ? 0.1 : 1.0) : -step * (1 - kQ));
    }
}

void ActivityTracker::update(const std::vector<float>& db, const NoiseFloor& floor, double now) {
    struct Group { double centre, peak, snr; int lo, hi; };
    ++sweeps_;
    const int nb = static_cast<int>(db.size());
    active_.assign(nb, 0);
    std::vector<Group> groups;
    int first = -1, last = -1;
    auto close = [&] {
        if (first < 0) return;
        double sum = 0, moment = 0;
        int pk = first;
        for (int i = first; i <= last; ++i) {
            const double w = std::max(0.0, std::pow(10, db[i] / 10.0) - std::pow(10, floor.floorDb(i) / 10.0));
            sum += w;
            moment += w * i;
            if (db[i] > db[pk]) pk = i;
        }
        groups.push_back({sum > 0 ? moment / sum : pk, db[pk], db[pk] - floor.floorDb(pk), first, last});
        first = -1;
    };
    for (int i = 0; i < nb; ++i) {
        if (!(db[i] > floor.floorDb(i) + threshold_)) continue;
        active_[i] = 1;
        const double f = start_ + i * bin_;
        if (first >= 0 && i - last > 3 && !(broadcast_ && f > 87.5e6 && f < 108e6 && (i - last) * bin_ < 45e3)) close();
        if (first < 0) first = i;
        last = i;
    }
    close();
    std::sort(groups.begin(), groups.end(), [](const Group& a, const Group& b) { return a.snr > b.snr; });
    if (groups.size() > 400) groups.resize(400);

    std::vector<std::pair<double, int>> known;              // by frequency, as they were before this sweep
    for (const auto& [id, s] : sig_) known.emplace_back(s.freq, id);
    std::sort(known.begin(), known.end());
    std::vector<uint8_t> claimed(known.size(), 0);
    for (const Group& g : groups) {
        const double f = start_ + g.centre * bin_, bw = (g.hi - g.lo + 1) * bin_;
        SweepSignal* hit = nullptr;
        const int i = static_cast<int>(std::lower_bound(known.begin(), known.end(), std::make_pair(f, 0)) - known.begin());
        for (int j : {i - 1, i, i - 2, i + 1}) {
            if (j < 0 || j >= static_cast<int>(known.size()) || claimed[j]) continue;
            SweepSignal& s = sig_[known[j].second];
            if (std::fabs(s.freq - f) <= std::max(2 * bin_, 0.5 * std::max(s.bw, bw))) {
                hit = &s;
                claimed[j] = 1;
                break;
            }
        }
        if (!hit) {
            hit = &sig_[next_];
            hit->id = next_++;
            hit->freq = f;
            hit->bw = bw;
            hit->max = g.peak;
            hit->firstSeen = now;
            hit->firstSweep = sweeps_;
        }
        if (hit->hits) {
            hit->freq += 0.25 * (f - hit->freq);
            hit->bw += 0.25 * (bw - hit->bw);
        }
        hit->peak = g.peak;
        hit->snr = g.snr;
        hit->lastSeen = now;
        hit->lastSweep = sweeps_;
        hit->max = std::max(hit->max, g.peak);
        ++hit->hits;
        if (hit->hits >= 2 || g.snr >= threshold_ + 6 || g.hi > g.lo) hit->confirmed = true;
    }
    for (auto it = sig_.begin(); it != sig_.end();) {       // unconfirmed blips and old signals
        const SweepSignal& s = it->second;
        it = (!s.confirmed && s.lastSweep < sweeps_) || now - s.lastSeen > 900 ? sig_.erase(it) : std::next(it);
    }
    while (sig_.size() > 500)
        sig_.erase(std::min_element(sig_.begin(), sig_.end(), [](const auto& a, const auto& b) {
            return std::make_pair(a.second.lastSweep, a.second.hits) < std::make_pair(b.second.lastSweep, b.second.hits);
        }));
}

// ---------------------------------------------------------------- what is it?

std::vector<Suggestion> suggest(double freqHz, double bw, double duty) {
    const double f = freqHz / 1e6;
    const bool bursty = duty >= 0 && duty < 25, steady = duty >= 70, narrow = bw > 0 && bw <= 16e3, mid = bw > 16e3 && bw <= 32e3, wide = bw >= 100e3;
    std::vector<Suggestion> out;
    auto in = [&](double a, double b) { return f >= a && f <= b; };
    auto add = [&](const char* app, const char* mode, const char* label, double score) {
        for (Suggestion& s : out)
            if (s.app == app && s.mode == mode && (*app || s.label == label)) {
                if (s.score < score) s = {app, mode, label, score};
                return;
            }
        out.push_back({app, mode, label, score});
    };
    // Applications of web-sdr that do not exist here yet (LoRa, APRS, sensors, satellites, radiosondes) are named, without an app.
    if (in(87.5, 108)) {
        if (bw >= 50e3 || bw == 0) add("fm", "wfm", "broadcast", bw > 0 ? 0.95 : 0.7);
        else add("fm", "nfm", "narrow_in_fm", 0.3);
    } else if (in(108, 118)) {
        add("fm", "am", "vor", 0.5);
    } else if (in(118, 137)) {
        add("fm", "am", "airband", 0.9);
        add("fm", "nfm", "voice", 0.15);
    } else if (in(137, 138)) {
        add("", "", "weather_sat", bw >= 20e3 && bw <= 150e3 ? 0.7 : 0.4);
        add("fm", "wfm", "wideband", 0.3);
    } else if (in(144, 146)) {
        if (std::fabs(f - 144.8) <= 0.0125 || std::fabs(f - 144.39) <= 0.0125) {
            add("", "", "aprs", steady ? 0.7 : 0.9);
            add("fm", "nfm", "voice", 0.3);
        } else {
            add("fm", "nfm", "ham2m", 0.85);
        }
    } else if (in(156, 162.1)) {
        if (std::fabs(f - 161.975) <= 0.0125 || std::fabs(f - 162.025) <= 0.0125) add("ais", "", "ais", 0.9);
        add("fm", "nfm", "marine", 0.8);
    } else if (in(380, 400)) {
        add("tetra", "", "tetra_emergency", mid || bw == 0 ? 0.85 : 0.45);
        add("fm", "nfm", "voice", 0.25);
    } else if (in(400, 406)) {
        if (bw < 40e3) add("", "", "sonde", steady || duty < 0 ? 0.8 : 0.6);
        add("fm", "nfm", "voice", 0.2);
    } else if (in(410, 430) || in(450, 470)) {
        if (mid) {
            add("tetra", "", "tetra", steady ? 0.8 : 0.7);
            add("fm", "nfm", "pmr", 0.5);
        } else if (narrow) {
            add("fm", "nfm", "pmr", 0.85);
            add("dmr", "", "dmr", 0.5);
            add("tetra", "", "tetra", 0.1);
        } else {
            add("tetra", "", "tetra", 0.45);
            add("fm", "nfm", "pmr", 0.45);
        }
    } else if (in(430, 440) && !in(433.05, 434.79)) {
        add("fm", "nfm", "ham70", 0.75);
        if (narrow) add("dmr", "", "dmr", 0.4);
        if (mid) add("tetra", "", "tetra", 0.3);
    } else if (in(433.05, 434.79)) {
        if (bw <= 40e3) add("", "", "sensor433", bursty ? 0.9 : 0.7);
        if (bw >= 8e3 && bw <= 16e3 && steady) add("fm", "nfm", "voice", 0.6);
        if (bw > 40e3) add("", "", "lora", 0.6);
    } else if (in(446, 446.2)) {
        add("fm", "nfm", "pmr446", 0.9);
        if (f >= 446.1 && (narrow || bw == 0)) add("dmr", "", "dmr", 0.4);
    } else if (in(470, 790) && bw >= 4e6) {
        add("", "", "dvbt", 0.8);
    } else if (in(863, 870) || in(902, 928)) {
        if (bw >= 100e3 && bw <= 650e3) {
            add("", "", "lora", bursty || duty < 0 ? 0.85 : 0.6);
        } else if (bw <= 100e3) {
            add("", "", "sensor868", 0.65);
            add("", "", "lora", 0.35);
        } else {
            add("", "", "lora", 0.5);
        }
    } else if (in(925, 960) && bw >= 150e3) {
        add("", "", "gsm", 0.8);
    } else if (in(1085, 1095)) {
        add("adsb", "", "adsb", 0.95);
    } else if (in(1029, 1031)) {
        add("", "", "ssr", 0.6);
    } else if (in(1574, 1577)) {
        add("", "", "gps", 0.7);
    }
    if (out.empty()) {
        if (wide) {
            add("fm", "wfm", "wideband", 0.4);
        } else if (narrow) {
            add("fm", "nfm", "voice", 0.5);
            add("fm", "am", "voice_am", 0.25);
        } else if (mid) {
            add("fm", "nfm", "voice", 0.4);
            add("tetra", "", "tetra", 0.2);
        } else {
            add("fm", "nfm", "unknown", 0.3);
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const Suggestion& a, const Suggestion& b) { return a.score > b.score; });
    if (out.size() > 4) out.resize(4);
    return out;
}

// -------------------------------------------------------------- application

namespace {

// Commands: range "start,stop" in Hz; threshold dB; reset.
class SweepRunner : public Runner {
    void run(Context& c) override {
        std::string key, value;
        double start = 88e6, stop = 108e6;
        auto commands = [&] {                               // true = begin again
            bool again = false;
            while (c.command(key, value)) {
                if (key == "threshold") {
                    threshold_ = std::clamp(atof(value.c_str()), 3.0, 40.0);
                } else if (key == "range") {
                    double a = 0, b = 0;
                    if (std::sscanf(value.c_str(), "%lf,%lf", &a, &b) == 2 && a >= 0 && b >= a + 100e3 && b <= 6e9) {
                        start = a;
                        stop = b;
                        again = true;
                    }
                } else if (key == "reset") {
                    again = true;
                }
            }
            return again;
        };
        commands();
        while (sweep(c, start, stop, commands)) {
        }
    }

    template <class Commands>
    bool sweep(Context& c, double start, double stop, Commands& commands) {        // false = finished; true = new range
        const double fs = c.rate();
        const SweepPlan p(start, stop, 2500, fs, stop - start > 1.7e6 && stop - start < 100e6);
        StepAnalyzer an(p.fftSize, p.usable);
        const bool live = p.steps == 1;
        const size_t dwell = dwellSamples(fs, p.fftSize, live ? 40 : 6), skip = c.staleSamples() + static_cast<size_t>(0.006 * fs);
        std::vector<cf> iq(std::max(dwell, skip));
        NoiseFloor floor(effectiveAverages(dwell, p.fftSize));
        ActivityTracker tracker(p.start, p.bin, threshold_);
        tracker.joinBroadcast(true);
        std::vector<float> db(p.nbins, -130.f), dist(p.nbins);
        double lastList = 0, lastPartial = c.now(), sweepTime = 0, center = 0;
        if (live && !c.tune(p.centre(0))) return false;
        if (live && !c.read(iq.data(), skip, &center)) return false;
        const double span = p.nbins * p.bin, mid = p.start + span / 2;
        while (true) {
            const double t0 = c.now();
            std::fill(dist.begin(), dist.end(), 1e9f);
            for (int s = 0; s < p.steps; ++s) {
                if (commands()) return true;
                if (!live && (!c.tune(p.centre(s)) || !c.read(iq.data(), skip, &center))) return false;
                if (!c.read(iq.data(), dwell, &center)) return false;
                const std::vector<float> part = an.process(iq.data(), dwell);
                const int g0 = p.firstBin(s), n = std::min(p.usable, p.nbins - g0);
                for (int i = 0; i < n; ++i) {               // in overlaps the bin closest to its step centre wins, except the DC spike
                    const int fromDc = std::abs(i - p.usable / 2);
                    const float d = fromDc <= 1 ? 1e6f : static_cast<float>(fromDc);
                    if (d < dist[g0 + i]) {
                        dist[g0 + i] = d;
                        db[g0 + i] = part[i];
                    }
                }
                const double t = c.now();
                if (!live && t - lastPartial > 0.25 && s + 1 < p.steps) {
                    lastPartial = t;
                    c.line(mid, span, db.data(), db.size(), true);
                    c.message(Json().add("type", "progress").add("done", s + 1).add("steps", p.steps).str());
                }
            }
            const double now = c.now();
            sweepTime = now - t0;
            floor.update(db, tracker.sweeps() ? &tracker.active() : nullptr);
            tracker.setThreshold(threshold_);
            tracker.update(db, floor, now);
            c.line(mid, span, db.data(), db.size());
            lastPartial = now;
            if (now - lastList > 0.7) {
                lastList = now;
                c.message(list(tracker, p, sweepTime));
            }
        }
    }

    static std::string list(const ActivityTracker& t, const SweepPlan& p, double sweepTime) {
        std::vector<const SweepSignal*> v;
        for (const auto& [id, s] : t.signals())
            if (s.confirmed) v.push_back(&s);
        std::sort(v.begin(), v.end(), [&](const SweepSignal* a, const SweepSignal* b) {
            return std::make_pair(t.isActive(*a), a->snr) > std::make_pair(t.isActive(*b), b->snr);
        });
        const size_t total = v.size();
        if (v.size() > 100) v.resize(100);
        std::string items;
        for (const SweepSignal* s : v) {
            std::string sug;
            for (const Suggestion& g : suggest(s->freq, s->bw, t.sweeps() >= 5 ? t.duty(*s) : -1))
                sug += (sug.empty() ? "" : ",") + Json().add("app", g.app).add("mode", g.mode).add("label", g.label).add("score", g.score, 2).str();
            items += (items.empty() ? "" : ",") + Json().add("id", s->id).add("freq_hz", s->freq, 0).add("bw_hz", s->bw, 0).add("peak_db", s->peak, 1)
                .add("snr_db", s->snr, 1).add("duty", t.duty(*s), 0).add("last_seen", s->lastSeen, 1).add("active", t.isActive(*s))
                .raw("suggestions", "[" + sug + "]").str();
        }
        return Json().add("type", "signals").add("sweeps", t.sweeps()).add("sweep_s", sweepTime, 2).add("steps", p.steps).add("bin_hz", p.bin, 0)
            .add("total", total).raw("list", "[" + items + "]").str();
    }

    double threshold_ = 8;
};

}  // namespace

std::unique_ptr<Runner> makeSweepRunner() { return std::make_unique<SweepRunner>(); }

}  // namespace sdr
