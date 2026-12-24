#include "rds.h"

#include <array>
#include <map>

#include "json.h"

namespace sdr {
namespace {

constexpr double kBitRate = 1187.5;
constexpr int kFft = 8192, kBlock = 4096;
constexpr uint32_t kPoly = 0x5B9, kWord = 0x3FFFFFF;
constexpr uint32_t kOffset[5] = {0x0FC, 0x198, 0x168, 0x1B4, 0x350};        // A B C D C'
constexpr int kBadRun = 8;
constexpr size_t kHistory = 26 * 24;

uint32_t syndrome(uint32_t w) {
    for (int i = 25; i >= 10; --i)
        if (w >> i & 1) w ^= kPoly << (i - 10);
    return w & 0x3FF;
}

// Syndrome -> error pattern, for one wrong bit or two next to each other (a single error of the line code gives a pair).
const std::map<uint32_t, uint32_t>& corrections() {
    static const std::map<uint32_t, uint32_t> table = [] {
        std::map<uint32_t, uint32_t> t;
        std::map<uint32_t, int> seen;
        for (uint32_t burst : {1u, 3u})
            for (int j = 0; j + (burst == 3) < 26; ++j) {
                const uint32_t s = syndrome(burst << j);
                if (seen[s]++) t.erase(s);
                else t[s] = burst << j;
            }
        return t;
    }();
    return table;
}

std::string rdsChar(int c) {
    static const char* high[128] = {
        "á","à","é","è","í","ì","ó","ò","ú","ù","Ñ","Ç","Ş","ß","¡","Ĳ", "â","ä","ê","ë","î","ï","ô","ö","û","ü","ñ","ç","ş","ǧ","ı","ĳ",
        "ª","α","©","‰","Ǧ","ě","ň","ő","π","€","£","$","←","↑","→","↓", "º","¹","²","³","±","İ","ń","ű","µ","¿","÷","°","¼","½","¾","§",
        "Á","À","É","È","Í","Ì","Ó","Ò","Ú","Ù","Ř","Č","Š","Ž","Đ","Ŀ", "Â","Ä","Ê","Ë","Î","Ï","Ô","Ö","Û","Ü","ř","č","š","ž","đ","ŀ",
        "Ã","Å","Æ","Œ","ŷ","Ý","Õ","Ø","Þ","Ŋ","Ŕ","Ć","Ś","Ź","Ŧ","ð", "ã","å","æ","œ","ŵ","ý","õ","ø","þ","ŋ","ŕ","ć","ś","ź","ŧ"," "};
    if (c >= 0x80) return high[c - 0x80];
    switch (c) {
        case 0x24: return "¤";
        case 0x5E: return "―";
        case 0x60: return "‖";
        case 0x7E: return "¯";
        case 0x0D: return "\r";
        default: return std::string(1, c >= 0x20 && c < 0x7E ? static_cast<char>(c) : ' ');
    }
}

double wrap(double a) { return a - 2 * kPi * std::floor((a + kPi) / (2 * kPi)); }

// Accepted after two equal observations in a row, or after the first one if there is nothing yet.
template <class T>
struct Stable {
    std::optional<T> value, cand;
    bool first = false;
    void update(const T& v) {
        if (!value && first) value = v;
        else if (value && *value == v) cand.reset();
        else if (cand && *cand == v) value = v, cand.reset();
        else cand = v;
    }
};

std::string clockText(uint32_t b, uint32_t c, uint32_t d) {
    const int mjd = static_cast<int>((b & 3) << 15 | c >> 1), hour = static_cast<int>((c & 1) << 4 | d >> 12), minute = d >> 6 & 0x3F;
    const int off = (d & 0x20 ? -1 : 1) * static_cast<int>(d & 0x1F) * 30;
    if (hour > 23 || minute > 59 || std::abs(off) > 720 || mjd < 40000) return "";
    const int64_t local = int64_t{mjd} * 1440 + hour * 60 + minute + off;
    const int64_t z = local / 1440 - 40587 + 719468, era = z / 146097, doe = z - era * 146097;       // days to a civil date
    const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    const int m = static_cast<int>(mp < 10 ? mp + 3 : mp - 9), t = static_cast<int>(local % 1440);
    char s[48];
    snprintf(s, sizeof s, "%04d-%02d-%02dT%02d:%02d%c%02d:%02d", static_cast<int>(yoe + era * 400 + (m <= 2)), m, static_cast<int>(doy - (153 * mp + 2) / 5 + 1),
             t / 60, t % 60, off < 0 ? '-' : '+', std::abs(off) / 60, std::abs(off) % 60);
    return s;
}

}  // namespace

struct Rds::State {
    // front end
    double rate, fsb, sps, mixPh = 0;
    Resampler<cf> down, narrow;
    std::vector<cf> mixed, wide, base, feBuf, work;
    Fft fft{kFft};
    bool feValid = false;
    double fe = 0, ncoPh = 0;
    // clock, carrier
    std::vector<cf> v;
    int64_t v0 = 0;
    double tb = 0, ts, psi = -kPi / 2, th = 0, fr = 0;
    bool clkFirst = true;
    int lastHard = 0;
    // blocks
    int64_t bits = 0, unsync = 0, lastGoodBit = -1000000000, nextEnd = 0, lostEnd = -1, lastGoodEnd = -1, baseEnd = 0;
    uint32_t shift = 0;
    std::deque<uint32_t> words;                                // the 26 bits that end at bit baseEnd + i
    std::deque<std::pair<int64_t, int>> matches;               // ends of the blocks that look good, and their slot
    bool synced = false;
    int slot = 0, badRun = 0;
    std::array<std::optional<std::pair<uint32_t, bool>>, 4> blk;       // data, corrected
    std::deque<int> results;
    // fields
    struct Fields {
        Stable<int> pi, pty;
        Stable<bool> tp, ta, ms;
        std::array<Stable<std::string>, 4> ps;
        std::array<Stable<std::string>, 16> rt;
        int ab = -1, ver = -1, seg0 = 0;
        std::string text, clock;
        Stable<std::vector<int>> af;                           // tenths of MHz
        std::vector<int> afCur;
        size_t afLeft = 0;
        Fields() { for (auto& s : rt) s.first = true; }
    } f;
    std::string shown;

    explicit State(double r) : rate(r) {
        const int d = std::max(1, static_cast<int>(std::lround(rate / 19000)));
        fsb = rate / d;
        ts = sps = fsb / kBitRate;
        down = Resampler<cf>(lowpassTaps(rate, 2600, fsb - 3000, 55), 1, d);
        narrow = Resampler<cf>(lowpassTaps(fsb, 2300, 3800, 55), 1, 1);
    }

    bool locked() const { return synced && static_cast<double>(bits - lastGoodBit) < 2 * kBitRate; }

    void estimate(const std::vector<cf>& u) {                  // frequency of the suppressed carrier: line of z^2 at twice it
        feBuf.insert(feBuf.end(), u.begin(), u.end());
        const double df = fsb / kFft;
        const int k0 = static_cast<int>(1600 / df);
        size_t at = 0;
        for (; feBuf.size() - at >= kBlock; at += kBlock) {
            work.assign(kFft, cf{});
            for (int i = 0; i < kBlock; ++i) work[i] = feBuf[at + i] * feBuf[at + i] * static_cast<float>(0.5 - 0.5 * std::cos(2 * kPi * i / kBlock));
            fft.forward(work.data());
            std::vector<float> m(2 * k0 + 1);
            for (int k = -k0; k <= k0; ++k) m[k + k0] = std::abs(work[(k + kFft) % kFft]);
            const int k = static_cast<int>(std::max_element(m.begin(), m.end()) - m.begin());
            std::vector<float> sorted = m;
            std::nth_element(sorted.begin(), sorted.begin() + k0, sorted.end());
            const double conf = m[k] / (sorted[k0] + 1e-30);
            if (conf < 5 || k == 0 || k == 2 * k0) continue;
            const double a = std::log(m[k - 1] + 1e-30), b = std::log(m[k] + 1e-30), c = std::log(m[k + 1] + 1e-30), den = a - 2 * b + c;
            const double now = (k - k0 + (den < 0 ? 0.5 * (a - c) / den : 0)) * df / 2;
            if (!feValid) fe = now, feValid = true;
            else if (std::fabs(now - fe) > 20) fe = conf > 10 ? now : fe;
            else fe += 0.5 * (now - fe);
        }
        feBuf.erase(feBuf.begin(), feBuf.begin() + static_cast<std::ptrdiff_t>(at));
    }

    cf at(double pos) const {
        const double i = std::floor(pos);
        const float x = static_cast<float>(pos - i);
        const size_t k = static_cast<size_t>(i);
        return v[k] * (1 - x) + v[k + 1] * x;
    }

    void demodulate(const std::vector<cf>& u) {
        estimate(u);
        const double w = 2 * kPi * fe / fsb;
        for (const cf& x : u) {
            v.push_back(x * cf(static_cast<float>(std::cos(ncoPh)), static_cast<float>(-std::sin(ncoPh))));
            ncoPh = std::fmod(ncoPh + w, 2 * kPi);
        }
        const double end = static_cast<double>(v0 + static_cast<int64_t>(v.size()) - 2);
        const int nb = static_cast<int>(std::floor((end - tb) / ts - 1)) + 1;
        if (nb <= 0) return;
        std::vector<cf> y(nb);                                 // each bit is two half bits of opposite sign
        for (int i = 0; i < nb; ++i) y[i] = at(tb + (i + 0.5) * ts - static_cast<double>(v0)) - at(tb + (i + 1) * ts - static_cast<double>(v0));
        const int64_t n0 = static_cast<int64_t>(std::ceil(tb)), n1 = static_cast<int64_t>(std::floor(tb + nb * ts));
        double re = 0, im = 0, total = 1e-30;                  // line of the bit clock in the power
        for (int64_t i = n0; i < n1; ++i) {
            const double p = std::norm(v[static_cast<size_t>(i - v0)]), a = 2 * kPi / ts * (static_cast<double>(i) - tb);
            re += p * std::cos(a), im -= p * std::sin(a), total += p;
        }
        if (n1 - n0 > 8 && std::hypot(re, im) / total > 0.02) {
            const double d = -wrap(std::atan2(im, re) - psi) / (2 * kPi) * ts;
            tb += (clkFirst ? 1 : 0.2) * d;
            clkFirst = false;
            ts = std::clamp(ts + 0.002 * d, sps * 0.997, sps * 1.003);
        }
        tb += nb * ts;
        const int64_t keep = static_cast<int64_t>(std::floor(tb)) - 2;
        if (keep > v0) {
            v.erase(v.begin(), v.begin() + std::min<std::ptrdiff_t>(keep - v0, static_cast<std::ptrdiff_t>(v.size())));
            v0 = keep;
        }
        for (const cf& c : y) {
            const double cc = std::cos(th), ss = std::sin(th), zr = c.real() * cc + c.imag() * ss, zi = c.imag() * cc - c.real() * ss;
            const int hard = zr > 0;
            const double e = (hard ? zi : -zi) / (std::hypot(zr, zi) + 1e-20);
            fr = std::clamp(fr + 0.0025 * e, -0.3, 0.3);
            th = std::fmod(th + fr + 0.07 * e, 2 * kPi);
            bit(hard ^ lastHard);
            lastHard = hard;
        }
        if (synced) unsync = 0;
        else if ((unsync += nb) > 8 * kBitRate && feValid) psi = wrap(psi + kPi), unsync = 0;       // try the other half bit
    }

    void bit(int b) {
        shift = (shift << 1 | static_cast<uint32_t>(b)) & kWord;
        const int64_t end = bits++;
        words.push_back(shift);
        if (end >= 25) {
            const uint32_t s = syndrome(shift);
            for (int k = 0; k < 5; ++k)
                if (s == kOffset[k]) matches.emplace_back(end, k == 4 ? 2 : k);
        }
        if (words.size() > kHistory) words.pop_front(), ++baseEnd;
        while (!matches.empty() && matches.front().first < baseEnd) matches.pop_front();
        while ((synced || findSync()) && nextEnd <= end) {
            block(words[static_cast<size_t>(nextEnd - baseEnd)], nextEnd);
            nextEnd += 26;
        }
    }

    bool findSync() {                                          // two good blocks at the right distance
        for (size_t j = 0; j < matches.size(); ++j)
            for (size_t i = 0; i < j; ++i) {
                const auto [a, sa] = matches[i];
                const auto [b, sb] = matches[j];
                const int64_t d = b - a, k = d / 26;
                if (a <= lostEnd || d % 26 || k > 6 || (sb - sa + 4) % 4 != k % 4) continue;
                synced = true, nextEnd = a, slot = sa, badRun = 0, blk = {};
                return true;
            }
        return false;
    }

    void block(uint32_t word, int64_t end) {
        const uint32_t s = syndrome(word);
        blk[slot].reset();
        const uint32_t expect[2] = {kOffset[slot], slot == 2 ? kOffset[4] : kOffset[slot]};
        if (s == expect[0] || s == expect[1]) blk[slot] = {word >> 10, false};
        else
            for (uint32_t o : expect) {
                const auto fix = corrections().find(s ^ o);
                if (fix == corrections().end()) continue;
                blk[slot] = {(word ^ fix->second) >> 10, true};
                break;
            }
        const bool ok = blk[slot].has_value();
        results.push_back(!ok);
        if (results.size() > 64) results.pop_front();
        if (ok) badRun = 0, lastGoodEnd = end, lastGoodBit = bits;
        else ++badRun;
        if (slot == 3) group(), blk = {};
        slot = (slot + 1) % 4;
        if (badRun >= kBadRun) synced = false, lostEnd = lastGoodEnd, blk = {};
    }

    void group() {
        if (blk[0] && !blk[0]->second) {
            const auto old = f.pi.value;
            f.pi.update(static_cast<int>(blk[0]->first));
            if (old && f.pi.value != old) {                    // another station: forget everything else
                const auto pi = f.pi;
                f = Fields();
                f.pi = pi;
            }
        }
        if (!blk[1]) return;
        const uint32_t b = blk[1]->first;
        const int type = b >> 12, ver = b >> 11 & 1;
        const auto &c = blk[2], &d = blk[3];
        f.tp.update(b >> 10 & 1);
        f.pty.update(b >> 5 & 0x1F);
        const auto pair = [](uint32_t x) { return rdsChar(x >> 8 & 255) + rdsChar(x & 255); };
        if (type == 0) {
            f.ta.update(b >> 4 & 1);
            f.ms.update(b >> 3 & 1);
            if (d) f.ps[b & 3].update(pair(d->first));
            if (!ver && c) alternative(c->first >> 8), alternative(c->first & 255);
        } else if (type == 2) {
            const int ab = b >> 4 & 1;
            if (f.ver != ver || (f.ab >= 0 && ab != f.ab)) {   // a new text
                for (auto& s : f.rt) s = {}, s.first = true;
                f.text.clear();
                f.seg0 = 0;
            }
            f.ab = ab, f.ver = ver;
            if (!d || (!ver && !c)) return;
            f.seg0 += (b & 15) == 0;
            f.rt[b & 15].update((ver ? "" : pair(c->first)) + pair(d->first));
            text();
        } else if (type == 4 && !ver && c && d) {
            const std::string t = clockText(b, c->first, d->first);
            if (!t.empty()) f.clock = t;
        } else if (type == 15 && ver) {
            f.ta.update(b >> 4 & 1);
        }
    }

    void alternative(uint32_t code) {
        if (code >= 225 && code <= 249) {
            f.afCur.clear();
            f.afLeft = code - 224;
        } else if (f.afLeft) {
            if (code >= 1 && code <= 204) {
                f.afCur.push_back(875 + static_cast<int>(code));
                if (--f.afLeft == 0) f.af.update(f.afCur), f.afCur.clear();
            } else if (code != 205 && code != 224) {
                f.afLeft = 0;
            }
        }
    }

    void text() {
        std::string t;
        int parts = 0;
        for (const auto& s : f.rt) {
            if (!s.value) break;
            t += *s.value;
            ++parts;
        }
        const size_t cr = t.find('\r');
        if (cr != std::string::npos) t.resize(cr);
        else if (parts < 16 && (parts < 2 || f.seg0 < 3)) return;
        t.erase(t.find_last_not_of(" \r") + 1);
        f.text = t;
    }

    std::string fields() const {
        Json j;
        j.add("type", "rds").add("locked", locked());
        if (f.pi.value) {
            char s[8];
            snprintf(s, sizeof s, "%04X", *f.pi.value);
            j.add("pi", s);
        }
        std::string ps;
        bool all = true;
        for (const auto& s : f.ps) all = all && s.value, ps += s.value.value_or("");
        if (all) j.add("ps", ps);
        if (f.pty.value) j.add("pty", *f.pty.value);
        j.add("tp", f.tp.value.value_or(false)).add("ta", f.ta.value.value_or(false));
        if (f.ms.value) j.add("ms", *f.ms.value ? "music" : "speech");
        if (!f.text.empty()) j.add("rt", f.text);
        if (!f.clock.empty()) j.add("clock", f.clock);
        std::string af;
        if (f.af.value)
            for (int x : *f.af.value) af += (af.empty() ? "" : ",") + Json::number(x / 10.0, 1);
        return j.raw("af", "[" + af + "]").str();
    }
};

Rds::Rds(double mpxRate) : s_(std::make_unique<State>(mpxRate)) {}
Rds::~Rds() = default;

void Rds::process(const float* mpx, size_t n) {
    State& s = *s_;
    s.mixed.resize(n);
    const double w = 2 * kPi * 57000 / s.rate;
    const cf step(static_cast<float>(std::cos(w)), static_cast<float>(-std::sin(w)));
    cf rot;
    for (size_t i = 0; i < n; ++i) {
        if (i % 256 == 0) rot = cf(static_cast<float>(std::cos(s.mixPh + w * static_cast<double>(i))), static_cast<float>(-std::sin(s.mixPh + w * static_cast<double>(i))));
        s.mixed[i] = rot * mpx[i];
        rot *= step;
    }
    s.mixPh = std::fmod(s.mixPh + w * static_cast<double>(n), 2 * kPi);
    s.down.process(s.mixed.data(), n, s.wide);
    s.narrow.process(s.wide.data(), s.wide.size(), s.base);
    if (!s.base.empty()) s.demodulate(s.base);
}

bool Rds::changed() {
    std::string now = s_->fields();
    if (now == s_->shown) return false;
    s_->shown = std::move(now);
    return true;
}

std::string Rds::json() const {
    int bad = 0;
    for (int r : s_->results) bad += r;
    std::string j = s_->fields();
    j.pop_back();
    return j + ",\"ber\":" + Json::number(s_->results.empty() ? 1.0 : static_cast<double>(bad) / static_cast<double>(s_->results.size()), 3) + "}";
}

}  // namespace sdr
