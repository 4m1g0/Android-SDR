// Finds sondes in the captured band and decodes several at once.  Everything is counted in batches of the filter bank, never in wall
// time, so the outcome only depends on the samples.  A new channel tries all formats; the first that decodes keeps it.
#include <algorithm>

#include "sonde.h"

namespace sdr::sonde {

constexpr double kBandLo = 400.05e6, kBandHi = 406.1e6;
constexpr double kTrySeconds = 15, kRetrySeconds = 60, kLostSeconds = 45;

struct Receiver::Channel {
    struct Entry {
        int format;
        std::unique_ptr<Format> dec;
        std::unique_ptr<AnyModem> modem;            // uses dec
        int count = 0;                              // good frames
    };
    double freq = 0;
    bool manual = false;
    int64_t born = 0, last = 0;                     // hops
    std::optional<double> snr, width;
    std::string serial, locked;
    std::vector<Entry> dec;
};

Receiver::Receiver(double centerHz, double fs, Calibrations& cal, bool automatic, std::optional<double> manualHz)
    : center_(centerHz), cal_(cal), auto_(automatic), ch_(fs), finder_(ch_) {
    perSecond_ = ch_.fs / ch_.hopLen;
    for (int i = 0; i < kFormats; ++i) filters_[i] = ch_.filter(kFormat[i].halfHz, Channelizer::kBins * kFormat[i].rate);
    setManual(manualHz);
}

Receiver::~Receiver() = default;

void Receiver::allFormats(Channel& c) {
    c.locked.clear();
    c.dec.clear();
    for (int i = 0; i < kFormats; ++i) {
        Channel::Entry e{i, makeFormat(i, cal_), nullptr, 0};
        e.modem = e.dec->modem(ch_.binHz * Channelizer::kBins * kFormat[i].rate);
        c.dec.push_back(std::move(e));
    }
}

void Receiver::setManual(std::optional<double> hz) {
    channels_.erase(std::remove_if(channels_.begin(), channels_.end(), [](const auto& c) { return c->manual; }), channels_.end());
    if (!hz || std::fabs(*hz - center_) >= ch_.fs * 0.48) return;
    for (const auto& c : channels_)
        if (std::fabs(c->freq - *hz) < 5e3) {
            c->manual = true;
            return;
        }
    room();
    auto c = std::make_unique<Channel>();
    c->freq = *hz;
    c->manual = true;
    c->born = c->last = ch_.hops;
    allFormats(*c);
    channels_.push_back(std::move(c));
}

void Receiver::setAuto(bool on) {
    auto_ = on;
    if (!on) channels_.erase(std::remove_if(channels_.begin(), channels_.end(), [](const auto& c) { return !c->manual; }), channels_.end());
}

void Receiver::tune(Channel& c, double freq) {
    const int dk = ch_.binOf(freq - center_) - ch_.binOf(c.freq - center_);
    c.freq = freq;
    if (dk)
        for (Channel::Entry& e : c.dec) e.modem->shift(dk * ch_.binHz);
}

void Receiver::run(Channel& c, std::vector<Telemetry>& out) {
    const int k = ch_.binOf(c.freq - center_);
    const double base = center_ + k * ch_.binHz;
    std::optional<double> error;
    int cut[kFormats];                              // RS41 and DFM share the same cut
    for (int i = 0; i < kFormats; ++i) cut[i] = -1;
    for (Channel::Entry& e : c.dec) {
        const int same = e.format == 1 && cut[0] == 0 ? 0 : e.format;
        if (cut[same] < 0) ch_.extract(k, filters_[same], cut_[same]);
        cut[same] = same;
        bursts_.clear();
        e.modem->push(cut_[same], bursts_);
        for (Burst& b : bursts_) {
            ++e.count;
            c.last = ch_.hops;
            error = base + b.offset;
            Telemetry& m = b.msg;
            if (e.count >= 2 || (e.format == 0 && m.ecc >= 0)) c.locked = e.dec->name();
            if (m.type.empty()) continue;
            if (m.serial.empty()) {                 // iMet: channels of 100 kHz
                char s[32];
                std::snprintf(s, sizeof s, "IMET-%.1f", *error / 1e6);
                m.serial = s;
            }
            c.serial = m.serial;
            m.freq = *error;
            m.level = b.level;
            m.snr = c.snr;
            out.push_back(std::move(m));
        }
    }
    if (!c.locked.empty() && c.dec.size() > 1)
        c.dec.erase(std::remove_if(c.dec.begin(), c.dec.end(), [&](const Channel::Entry& e) { return c.locked != e.dec->name(); }), c.dec.end());
    if (error && std::fabs(*error - c.freq) > 500) tune(c, *error);     // follows the drift of the transmitter
}

void Receiver::process(const cf* iq, size_t n, const std::function<void(size_t, std::vector<Telemetry>&)>& batch) {
    for (size_t pos = 0; pos < n;) {
        pos += ch_.push(iq + pos, n - pos);
        if (!ch_.ready()) break;
        msgs_.clear();
        for (const auto& c : channels_) run(*c, msgs_);
        const bool spectrum = finder_.push(ch_);
        ch_.next();
        if (spectrum) manage(ch_.hops);
        cal_.trim();
        batch(pos, msgs_);
    }
}

bool Receiver::room() {
    if (channels_.size() < kMaxChannels) return true;
    size_t old = channels_.size();
    for (size_t i = 0; i < channels_.size(); ++i)
        if (!channels_[i]->manual && channels_[i]->locked.empty() && (old == channels_.size() || channels_[i]->born < channels_[old]->born)) old = i;
    if (old == channels_.size() || static_cast<double>(ch_.hops - channels_[old]->born) <= 8 * perSecond_) return false;
    drop(old);
    return true;
}

void Receiver::drop(size_t i) {
    if (channels_[i]->locked.empty()) tried_.emplace_back(channels_[i]->freq, ch_.hops);
    channels_.erase(channels_.begin() + static_cast<std::ptrdiff_t>(i));
}

void Receiver::manage(int64_t now) {
    carriers_ = finder_.carriers();
    for (Carrier& c : carriers_) c.offset += center_;
    tried_.erase(std::remove_if(tried_.begin(), tried_.end(), [&](const auto& t) { return static_cast<double>(now - t.second) >= kRetrySeconds * perSecond_; }), tried_.end());
    while (tried_.size() > 200) tried_.pop_front();
    std::vector<Carrier> free;
    for (const Carrier& c : carriers_)
        if (c.offset >= kBandLo && c.offset <= kBandHi) free.push_back(c);
    for (size_t i = 0; i < channels_.size();) {
        Channel& c = *channels_[i];
        const double reach = c.manual && c.locked.empty() ? 9e3 : 6e3;
        const Carrier* best = nullptr;
        for (const Carrier& q : carriers_)
            if (std::fabs(q.offset - c.freq) < reach && (!best || q.snr > best->snr)) best = &q;
        free.erase(std::remove_if(free.begin(), free.end(), [&](const Carrier& q) { return std::fabs(q.offset - c.freq) < reach; }), free.end());
        c.snr.reset();
        if (best) {
            c.snr = best->snr;
            c.width = best->width;
        }
        const double quiet = static_cast<double>(now - c.last) / perSecond_;
        if (c.locked.empty() && best && std::fabs(best->offset - c.freq) > 900) tune(c, best->offset);
        if (!c.locked.empty() && quiet > kLostSeconds) {
            if (!c.manual) {
                drop(i);
                continue;
            }
            allFormats(c);
            c.last = now;
        } else if (c.locked.empty() && !c.manual && quiet > kTrySeconds) {
            drop(i);
            continue;
        }
        ++i;
    }
    std::vector<Channel*> order;                    // the same sonde twice (skirts, images): the strongest stays
    for (const auto& c : channels_) order.push_back(c.get());
    std::stable_sort(order.begin(), order.end(), [](const Channel* a, const Channel* b) {
        return a->manual != b->manual ? a->manual : a->snr.value_or(0) > b->snr.value_or(0);
    });
    std::vector<std::string> seen;
    for (const Channel* c : order) {
        if (c->serial.empty()) continue;
        if (!c->locked.empty() && !c->manual && std::find(seen.begin(), seen.end(), c->serial) != seen.end())
            channels_.erase(std::find_if(channels_.begin(), channels_.end(), [&](const auto& p) { return p.get() == c; }));
        else
            seen.push_back(c->serial);
    }
    if (!auto_) return;
    std::stable_sort(free.begin(), free.end(), [](const Carrier& a, const Carrier& b) { return a.snr > b.snr; });
    for (const Carrier& q : free) {
        if (std::any_of(tried_.begin(), tried_.end(), [&](const auto& t) { return std::fabs(q.offset - t.first) < 4e3; }) ||
            std::any_of(channels_.begin(), channels_.end(), [&](const auto& c) { return std::fabs(q.offset - c->freq) < 6e3; })) continue;
        if (!room()) break;
        auto c = std::make_unique<Channel>();
        c->freq = q.offset;
        c->born = c->last = now;
        c->snr = q.snr;
        c->width = q.width;
        allFormats(*c);
        channels_.push_back(std::move(c));
    }
}

std::vector<ChannelInfo> Receiver::channels() const {
    std::vector<ChannelInfo> out;
    for (const auto& c : channels_) out.push_back({c->freq, c->locked, c->serial, c->manual, c->snr, c->width});
    return out;
}

}  // namespace sdr::sonde
