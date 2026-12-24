#include "scanner.h"

#include "engine.h"
#include "json.h"

namespace sdr {

std::vector<Window> planWindows(std::vector<Channel> channels, double fs) {
    std::stable_sort(channels.begin(), channels.end(), [](const Channel& a, const Channel& b) { return a.freq < b.freq; });
    std::vector<Window> out;
    std::vector<Channel> cur;
    auto flush = [&] {
        if (cur.empty()) return;
        const double lo = static_cast<double>(cur.front().freq) - cur.front().bw / 2, hi = static_cast<double>(cur.back().freq) + cur.back().bw / 2, mid = (lo + hi) / 2;
        double center = mid;
        for (int k = 0; k < 2 * 97 - 1; ++k) {              // nearest centre that keeps the DC spike between two measured bands
            const double cand = mid + (k % 2 ? 1 : -1) * ((k + 1) / 2) * 1250.0;
            if (std::max(hi - cand, cand - lo) <= 0.4 * fs && std::all_of(cur.begin(), cur.end(), [&](const Channel& c) {
                    return std::fabs(static_cast<double>(c.freq) + c.meterShift() - cand) >= c.meterBw() / 2 + 1500;
                })) {
                center = cand;
                break;
            }
        }
        out.push_back({center, std::move(cur)});
        cur.clear();
    };
    for (const Channel& c : channels) {
        if (!cur.empty() && static_cast<double>(c.freq - cur.front().freq) + c.bw / 2 + cur.front().bw / 2 > 0.66 * fs) flush();
        cur.push_back(c);
    }
    flush();
    return out;
}

void ChannelMeter::measure(const cf* iq, size_t n, double center, const std::vector<Channel>& ch, std::vector<float>& snr, std::vector<float>& level) {
    const std::vector<float>& db = an_.spectrum(iq, n);
    const int nf = an_.size(), c = nf / 2;
    const double bin = fs_ / nf;
    double ratio = 0;
    for (const auto& [len, r] : ratio_)
        if (len == n) ratio = r;
    if (ratio == 0) {
        ratio = gammaQuantileRatio(0.25, effectiveAverages(n, nf));
        if (ratio_.size() < 16) ratio_.emplace_back(n, ratio);
    }
    std::vector<float> u;
    for (int i = an_.lo(); i < an_.lo() + an_.usable(); ++i)
        if (std::abs(i - c) > 2) u.push_back(db[i]);
    std::sort(u.begin(), u.end());
    const double pos = 0.25 * static_cast<double>(u.size() - 1), frac = pos - std::floor(pos);
    const size_t k = static_cast<size_t>(pos);
    const double q25 = u[k] + (u[k + 1] - u[k]) * frac, floor = q25 - 10 * std::log10(ratio);
    snr.assign(ch.size(), -99.f);
    level.assign(ch.size(), -130.f);
    for (size_t j = 0; j < ch.size(); ++j) {
        const double off = static_cast<double>(ch[j].freq) + ch[j].meterShift() - center;
        const double a = (off - ch[j].meterBw() / 2) / bin + c, b = (off + ch[j].meterBw() / 2) / bin + c;
        double power = 0, width = 0;
        for (int i = std::max(0, static_cast<int>(std::floor(a))), e = std::min(nf, static_cast<int>(std::ceil(b))); i < e; ++i) {
            const double w = std::max(0.0, std::min(b, i + 1.0) - std::max(a, static_cast<double>(i)));        // part of the bin inside
            power += w * std::pow(10, db[i] / 10.0);
            width += w;
        }
        if (width <= 0) continue;
        level[j] = static_cast<float>(10 * std::log10(std::max(power, 1e-20)));
        snr[j] = level[j] - static_cast<float>(10 * std::log10(std::max(1.0, width)) + floor);
    }
}

Gate::State Gate::update(double now, double snr) {
    if (state_ == End) return End;
    if (now - start >= max_) {
        state_ = End;
        tooLong = true;
    } else if (snr >= (drop_ > 0 ? std::max(close_, ref_ - drop_) : close_)) {
        state_ = Open;
        lastOpen = now;
        smooth_ = smooth_ ? 0.7 * *smooth_ + 0.3 * snr : snr;
        ref_ = std::max(*smooth_, ref_ - 0.1);              // slow decay: a fading signal is followed
    } else {
        state_ = now - lastOpen >= hang_ ? End : Hang;
    }
    return state_;
}

std::optional<double> detectCtcss(const std::vector<float>& audio) {
    static const double tones[] = {67.0, 69.3, 71.9, 74.4, 77.0, 79.7, 82.5, 85.4, 88.5, 91.5, 94.8, 97.4, 100.0, 103.5, 107.2, 110.9, 114.8, 118.8, 123.0, 127.3,
                                   131.8, 136.5, 141.3, 146.2, 151.4, 156.7, 162.2, 167.9, 173.8, 179.9, 186.2, 192.8, 203.5, 210.7, 218.1, 225.7, 233.6, 241.8, 250.3};
    if (audio.size() < 3 * 48000) return std::nullopt;
    std::vector<float> x;
    Resampler<float> down(lowpassTaps(48000, 700, 1000), 1, 24);
    down.process(audio.data(), std::min<size_t>(audio.size(), 6 * 48000), x);                       // 2 kHz
    const size_t blocks = x.size() / 2000;
    constexpr int kProbes = 560;                            // 40 .. 319.5 Hz every 0.5 Hz
    std::vector<std::vector<double>> pw(blocks, std::vector<double>(kProbes));
    for (size_t b = 0; b < blocks; ++b) {
        double mean = 0;
        for (int i = 0; i < 2000; ++i) mean += x[b * 2000 + i] / 2000.0;
        for (int p = 0; p < kProbes; ++p) {
            const double w = 2 * kPi * (40 + 0.5 * p) / 2000, cw = std::cos(w), sw = std::sin(w);
            double re = 0, im = 0, cr = 1, ci = 0;
            for (int i = 0; i < 2000; ++i) {
                const double v = (x[b * 2000 + i] - mean) * (0.5 - 0.5 * std::cos(2 * kPi * i / 1999));
                re += v * cr;
                im += v * ci;
                const double t = cr * cw - ci * sw;
                ci = cr * sw + ci * cw;
                cr = t;
            }
            pw[b][p] = re * re + im * im;
        }
    }
    double best = 0, tone = 0;
    for (double f : tones) {                                // the tone must stand out in every second: speech does not
        const int k = static_cast<int>(std::lround((f - 40) / 0.5));
        double worst = 1e30;
        for (const auto& row : pw) {
            std::vector<double> far;
            for (int p = 0; p < kProbes; ++p) {
                const double d = std::fabs(40 + 0.5 * p - f);
                if (d >= 5 && d <= 40) far.push_back(row[p]);
            }
            std::nth_element(far.begin(), far.begin() + static_cast<std::ptrdiff_t>(far.size() / 2), far.end());
            worst = std::min(worst, std::max({row[k - 1], row[k], row[k + 1]}) / (far[far.size() / 2] + 1e-20));
        }
        if (worst > best) {
            best = worst;
            tone = f;
        }
    }
    if (best < 25) return std::nullopt;
    std::vector<double> amp;                                // and be steady
    for (size_t a = 0; a + 400 <= blocks * 2000; a += 400) {
        double re = 0, im = 0;
        for (int i = 0; i < 400; ++i) {
            re += x[a + i] * std::cos(2 * kPi * tone * i / 2000);
            im += x[a + i] * std::sin(2 * kPi * tone * i / 2000);
        }
        amp.push_back(std::hypot(re, im));
    }
    std::sort(amp.begin(), amp.end());
    return amp.front() >= 0.4 * amp[amp.size() / 2] ? std::optional<double>(tone) : std::nullopt;
}

WavWriter::WavWriter(const std::string& path, int rate) : f_(fopen(path.c_str(), "wb")), rate_(rate) { header(); }

void WavWriter::header() {
    if (!f_) return;
    unsigned char h[44] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 1, 0};
    auto put = [&](int at, uint32_t v, int bytes) {
        for (int i = 0; i < bytes; ++i) h[at + i] = static_cast<unsigned char>(v >> (8 * i));
    };
    put(4, 36 + 2 * n_, 4);
    put(24, static_cast<uint32_t>(rate_), 4);
    put(28, static_cast<uint32_t>(rate_) * 2, 4);
    put(32, 2, 2);
    put(34, 16, 2);
    const char data[] = "data";
    std::copy(data, data + 4, h + 36);
    put(40, 2 * n_, 4);
    fwrite(h, 1, sizeof h, f_);
}

void WavWriter::write(const std::vector<int16_t>& x) {      // the phone and the PC are little endian, like WAV
    if (f_) n_ += static_cast<uint32_t>(fwrite(x.data(), 2, x.size(), f_));
}

void WavWriter::close() {
    if (!f_) return;
    rewind(f_);
    header();
    fclose(f_);
    f_ = nullptr;
}

namespace {

// 48 kHz -> 16 kHz int16, without the sub-tones (third order Butterworth high-pass, 250 Hz).
class Recorder {
public:
    static constexpr int kRate = 16000;
    Recorder() : down_(lowpassTaps(48000, 0.42 * kRate, 0.5 * kRate - 150, 55), 1, 3) {
        const double k = std::tan(kPi * 250 / 48000), n = 1 / (1 + k + k * k);
        b1_ = 1 / (1 + k);
        a1_ = (k - 1) / (k + 1);
        b2_ = n;
        a21_ = 2 * (k * k - 1) * n;
        a22_ = (1 - k + k * k) * n;
    }
    const std::vector<int16_t>& process(const std::vector<float>& x) {
        hp_.resize(x.size());
        for (size_t i = 0; i < x.size(); ++i) {
            const double y = b1_ * x[i] + z0_;              // first order section, then second order (Q = 1)
            z0_ = -b1_ * x[i] - a1_ * y;
            const double w = b2_ * y + z1_;
            z1_ = -2 * b2_ * y - a21_ * w + z2_;
            z2_ = b2_ * y - a22_ * w;
            hp_[i] = static_cast<float>(w);
        }
        down_.process(hp_.data(), hp_.size(), low_);
        out_.resize(low_.size());
        for (size_t i = 0; i < low_.size(); ++i) out_[i] = static_cast<int16_t>(std::clamp(low_[i] * 32767.f, -32768.f, 32767.f));
        return out_;
    }

private:
    Resampler<float> down_;
    double b1_, a1_, b2_, a21_, a22_, z0_ = 0, z1_ = 0, z2_ = 0;
    std::vector<float> hp_, low_;
    std::vector<int16_t> out_;
};

const char* const kModes[] = {"WFM", "NFM", "AM", "USB", "LSB"};

// Commands: channels "freq|mode 0-4|bw|priority 0/1" one per line; dir (where the recordings go); open_db, close_db, hang_s, min_tx_s,
// max_tx_s; pause 0/1; skip; lock Hz; unlock Hz or "all".
class ScanRunner : public Runner {
public:
    void run(Context& c) override {
        c_ = &c;
        fs_ = c.rate();
        meter_.emplace(fs_);
        tuned_ = -1;
        commands();
        while (step()) {
        }
    }

private:
    struct Hit { Channel ch; const Window* win; };

    // The clock is the number of samples read, so that the tests can run faster than real time.
    bool read(size_t n) {
        if (iq_.size() < n) iq_.resize(n);
        if (!c_->read(iq_.data(), n)) return false;
        c_->audio(nullptr, 0);                                              // silence, unless a signal is being heard
        clock_ += static_cast<double>(n) / fs_;
        return true;
    }
    bool tune(double hz) {
        if (hz == tuned_) return true;
        if (!c_->tune(hz)) return false;
        tuned_ = hz;
        return read(c_->staleSamples() + static_cast<size_t>(0.006 * fs_));
    }

    void commands() {
        std::string key, value;
        while (c_->command(key, value)) {
            const double v = atof(value.c_str());
            if (key == "channels") setChannels(value);
            else if (key == "dir") dir_ = value;
            else if (key == "open_db") open_ = std::clamp(v, 3.0, 40.0);
            else if (key == "close_db") close_ = std::clamp(v, 1.0, 40.0);
            else if (key == "hang_s") hang_ = std::clamp(v, 0.2, 60.0);
            else if (key == "min_tx_s") minTx_ = std::clamp(v, 0.0, 30.0);
            else if (key == "max_tx_s") maxTx_ = std::clamp(v, 1.0, 3600.0);
            else if (key == "pause") paused_ = v != 0;
            else if (key == "skip") skip_ = true;
            else if (key == "lock") locked_.insert(static_cast<int64_t>(v));
            else if (key == "unlock" && value == "all") locked_.clear(), temporary_.clear();
            else if (key == "unlock") locked_.erase(static_cast<int64_t>(v)), temporary_.erase(static_cast<int64_t>(v));
        }
        close_ = std::min(close_, open_);
    }

    void setChannels(const std::string& text) {
        std::vector<Channel> all, pri;
        for (size_t a = 0; a < text.size() && all.size() < 5000;) {
            const size_t e = std::min(text.find('\n', a), text.size());
            long long f = 0;
            int mode = 1, prio = 0;
            double bw = 0;
            if (std::sscanf(text.substr(a, e - a).c_str(), "%lld|%d|%lf|%d", &f, &mode, &bw, &prio) == 4 && f > 0 && mode >= 0 && mode <= 4 && bw >= 1000 && bw <= 250000) {
                all.push_back({f, static_cast<Mode>(mode), bw, prio != 0});
                if (prio) pri.push_back(all.back());
            }
            a = e + 1;
        }
        channels_ = all.size();
        windows_ = planWindows(std::move(all), fs_);
        priority_ = planWindows(std::move(pri), fs_);
        next_ = nextPriority_ = 0;
        changed_ = true;                                    // the hits point into the windows
    }

    bool isLocked(int64_t f) {
        for (auto it = temporary_.begin(); it != temporary_.end();) it = it->second <= clock_ ? temporary_.erase(it) : std::next(it);
        return locked_.count(f) || temporary_.count(f);
    }

    // The channel to listen to: priority ones first, then the strongest.
    // What a very strong transmission leaves in the channels next to it, 43 dB below, is not another transmission.
    bool leaked(const Window& w, size_t i) const {
        for (size_t k = 0; k < w.channels.size(); ++k)
            if (level_[k] > level_[i] + 38 && std::fabs(static_cast<double>(w.channels[k].freq - w.channels[i].freq)) < 1.5 * w.channels[k].bw) return true;
        return false;
    }

    std::optional<Hit> pick(const Window& w, bool onlyPriority = false, int64_t except = 0) {
        std::optional<Hit> best;
        float bestSnr = 0;
        for (size_t i = 0; i < w.channels.size(); ++i) {
            const Channel& ch = w.channels[i];
            if (snr_[i] < open_ || ch.freq == except || (onlyPriority && !ch.priority) || isLocked(ch.freq)) continue;
            if (leaked(w, i)) continue;
            if (!best || std::make_pair(ch.priority, snr_[i]) > std::make_pair(best->ch.priority, bestSnr)) {
                best = Hit{ch, &w};
                bestSnr = snr_[i];
            }
        }
        return best;
    }

    bool look(const Window& w) {
        if (!tune(w.center)) return false;
        const size_t n = meter_->windowSamples();
        if (!read(n)) return false;
        meter_->measure(iq_.data(), n, w.center, w.channels, snr_, level_);
        ++looked_;
        return true;
    }

    bool step() {
        commands();
        changed_ = false;
        skip_ = false;
        if (paused_ || windows_.empty()) {
            report(nullptr);
            return read(static_cast<size_t>(0.1 * fs_));
        }
        const Window* w;
        if (!priority_.empty() && clock_ - lastPriority_ >= 2) {
            w = &priority_[nextPriority_++ % priority_.size()];
            if (nextPriority_ % priority_.size() == 0) lastPriority_ = clock_;
        } else {
            w = &windows_[next_++ % windows_.size()];
            if (next_ % windows_.size() == 0) ++cycles_;
        }
        if (!look(*w)) return false;
        report(w);
        std::optional<Hit> hit = pick(*w);
        while (hit) {
            std::optional<Hit> then;
            if (!listen(*hit, then)) return false;
            hit = changed_ ? std::nullopt : then;
        }
        return true;
    }

    void report(const Window* w) {
        const double t = c_->now();
        if (t - reported_ < 0.2 && t >= reported_) return;
        const double rate = reported_ > 0 ? (looked_ - lookedThen_) / (t - reported_) : 0;
        reported_ = t;
        lookedThen_ = looked_;
        Json j;
        j.add("type", "scan").add("paused", paused_).add("channels", channels_).add("windows", windows_.size()).add("cycles", cycles_).add("windows_per_s", rate, 1);
        if (w) {
            j.add("lo_hz", w->channels.front().freq).add("hi_hz", w->channels.back().freq);
            j.add("snr_max", *std::max_element(snr_.begin(), snr_.end()), 1);
        }
        c_->message(j.str());
    }

    // One transmission, from the hit to the recording.  then: a priority channel to go to at once.  False = finish.
    bool listen(const Hit& hit, std::optional<Hit>& then) {
        const Channel ch = hit.ch;
        const Window& w = *hit.win;
        const size_t idx = static_cast<size_t>(std::find_if(w.channels.begin(), w.channels.end(), [&](const Channel& x) { return x.freq == ch.freq; }) - w.channels.begin());
        const double wall = c_->now();
        const std::string path = dir_ + "/" + std::to_string(static_cast<int64_t>(wall * 1000)) + "_" + std::to_string(ch.freq) + ".wav";
        std::optional<WavWriter> wav;
        if (!dir_.empty()) wav.emplace(path, Recorder::kRate);
        Demodulator demod(fs_, ch.mode, static_cast<double>(ch.freq) - w.center, ch.bw);
        demod.configure(ch.mode, ch.bw, true);
        Recorder rec;
        Gate gate(clock_, close_, hang_, maxTx_, 12);
        const size_t chunk = static_cast<size_t>(0.05 * fs_);
        std::vector<float> stereo, mono, first;             // first: start of the transmission, for the sub-tone
        size_t hangSamples = 0, energyN = 0;
        double snrSum = 0, levelSum = 0, energy = 0, reportedAt = 0, probed = clock_;
        int opened = 0;
        const char* discard = nullptr;
        bool skipped = false, alive = true;
        const auto begin = [&](const char* type) {
            return Json().add("type", type).add("freq_hz", ch.freq).add("mode", kModes[static_cast<int>(ch.mode)]).add("priority", ch.priority).add("t_start", wall, 3);
        };
        while (true) {
            if (!read(chunk)) {
                alive = false;
                break;
            }
            commands();
            if (changed_ || paused_) break;
            meter_->measure(iq_.data(), chunk, w.center, w.channels, snr_, level_);
            demod.process(iq_.data(), chunk, stereo);
            mono.resize(stereo.size() / 2);
            for (size_t i = 0; i < mono.size(); ++i) mono[i] = 0.5f * (stereo[2 * i] + stereo[2 * i + 1]);
            const std::vector<int16_t>& pcm = rec.process(mono);
            const Gate::State state = gate.update(clock_, snr_[idx]);
            if (skip_ || locked_.count(ch.freq)) {
                skipped = skip_;
                skip_ = false;
                break;
            }
            if (state == Gate::Open) {
                if (wav && hangSamples) wav->silence(hangSamples);
                hangSamples = 0;
                if (wav) wav->write(pcm);
                c_->audio(stereo.data(), stereo.size() / 2);
                snrSum += snr_[idx];
                levelSum += level_[idx];
                ++opened;
                if (opened > 2) {                           // not the click of the filters filling up
                    for (int16_t v : pcm) energy += (v / 32768.0) * (v / 32768.0);
                    energyN += pcm.size();
                }
                if (first.size() < 4 * 48000) first.insert(first.end(), mono.begin(), mono.end());
                if (gate.lastOpen - gate.start >= 5 && energyN && std::sqrt(energy / static_cast<double>(energyN)) < 0.004) {
                    discard = "carrier";                    // nobody talks
                    break;
                }
            } else if (state == Gate::Hang) {
                hangSamples += pcm.size();
            } else {
                break;
            }
            if (clock_ - reportedAt >= 0.2) {
                reportedAt = clock_;
                c_->message(begin("tx").add("snr_db", snr_[idx], 1).add("level_db", level_[idx], 1).add("elapsed", clock_ - gate.start, 1)
                    .add("open", state == Gate::Open).str());
            }
            if (state == Gate::Hang && !ch.priority) {
                then = pick(w, true, ch.freq);              // free when it is in this window; a look elsewhere every 2 s
                if (then) break;
                if (!priority_.empty() && clock_ - probed >= 2) {
                    probed = clock_;
                    for (const Window& p : priority_) {
                        if (!look(p)) return finishWav(wav, path), false;
                        if ((then = pick(p))) break;
                    }
                    if (then) break;
                    if (!tune(w.center)) return finishWav(wav, path), false;
                }
            }
        }
        if (wav) wav->close();
        const double openS = opened * 0.05;
        if (skipped) temporary_[ch.freq] = clock_ + 30;
        if (gate.tooLong) temporary_[ch.freq] = clock_ + 60;        // a stuck carrier must not hold the scanner
        if (discard) temporary_[ch.freq] = clock_ + 120;
        if (!discard && openS < minTx_) discard = "short";
        if (discard) {
            if (wav) std::remove(path.c_str());
            c_->message(begin("tx_discard").add("reason", discard).str());
            return alive;
        }
        Json j = begin("tx_end");
        j.add("duration_s", wav ? wav->seconds() : openS, 1).add("snr_db", snrSum / opened, 1).add("level_db", levelSum / opened, 1);
        if (ch.mode == Mode::NFM)
            if (const auto tone = detectCtcss(first)) j.add("ctcss_hz", *tone, 1);
        if (wav) j.add("path", path);
        c_->message(j.str());
        return alive;
    }

    static void finishWav(std::optional<WavWriter>& wav, const std::string& path) {
        if (wav) wav->close();
        std::remove(path.c_str());
    }

    Context* c_ = nullptr;
    double fs_ = 0, tuned_ = -1, clock_ = 0;
    std::optional<ChannelMeter> meter_;
    std::vector<cf> iq_;
    std::vector<float> snr_, level_;
    std::string dir_;
    double open_ = 9, close_ = 6, hang_ = 2, minTx_ = 0.6, maxTx_ = 180;
    bool paused_ = false, skip_ = false, changed_ = false;
    size_t channels_ = 0, next_ = 0, nextPriority_ = 0;
    std::vector<Window> windows_, priority_;
    std::set<int64_t> locked_;
    std::map<int64_t, double> temporary_;
    double lastPriority_ = -1e9, reported_ = 0;
    int64_t cycles_ = 0, looked_ = 0, lookedThen_ = 0;
};

}  // namespace

std::unique_ptr<Runner> makeScanRunner() { return std::make_unique<ScanRunner>(); }

}  // namespace sdr
