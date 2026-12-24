// What happens on the two slots: calls, packets, control messages and voice.  Port of websdr/apps/dmr/tracker.py (web-sdr, GPL-3.0-or-later).
#pragma once
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "decoder.h"
#include "dmr_dsp.h"
#include "dmr_parser.h"
#include "dmr_voice.h"

namespace sdr::dmr {

struct Call {
    int id = 0, slot = 0, cc = -1;
    std::string mode, alias, alg, lc, end;                  // empty = null
    double t = 0, tStart = 0, duration = 0, freqHz = 0;     // t: signal time
    std::optional<double> tEnd, levelDb;
    bool who = false, group = false;                        // who: group, dst and src are known
    uint32_t dst = 0, src = 0;
    bool emergency = false, broadcast = false, late = false;
    std::optional<bool> encrypted;
    int keyId = -1;
    std::optional<Lc> gps;
    std::optional<double> ber;
    long offsetHz = 0;
    int64_t samples = 0, errs = 0, bits = 0;                // samples: of clear voice received
    std::string json() const;
};

class Link {
public:
    Link() { reset(); }
    void close(const char* why, std::vector<std::string>& out);          // ends the calls in progress
    void reset();                                           // another channel: forget the signal, keep the numbering
    void handle(Burst& b, std::vector<std::string>& out);
    void poll(double now, const std::vector<int>& lost, std::vector<std::string>& out);      // ends what has timed out; now: signal time
    bool busy() const { return slots_[0].call || slots_[1].call; }
    std::optional<double> ber() const;

    double freqHz = 0, t0 = 0;                              // t0: Unix time of signal time 0
    std::optional<double> levelDb;
    void setListen(int slot) { listen_ = slot, follow_ = 0; }            // slot to hear, 0 = automatic
    int listening() const { return listen_; }
    int hearing() const { return listen_ ? listen_ : follow_; }          // 0 = none
    std::vector<float> audio;                               // new voice of that slot, taken by the caller
    std::vector<Clip> clips;                                // new voice of both, taken by the caller; reset() keeps it

    struct Slot {
        int n = 0;
        std::optional<Call> call;
        double last = 0, lastVoice = 0;                     // signal time of the last burst, end of the last good voice burst
        const char* doing = "";                             // voice, data, control, idle
        std::deque<Burst> first;                            // voice bursts not yet confirmed as a call
        int other = 0;                                      // non-voice bursts in a row during a call
        uint8_t frag[128] = {};                             // embedded LC and which of its four parts have arrived
        unsigned have = 0;
        std::optional<std::array<uint8_t, 9>> cand;         // an embedded LC that contradicts the call, waiting for a second one
        AliasAssembler alias;
        std::optional<bool> clear;                          // empty: not known yet, false: encrypted or unknown service
        std::deque<VoiceFrames> pending;                    // voice kept while it is not known whether the call is encrypted
        std::vector<VoiceFrames> hold;                      // bursts without a readable sync or embedded field
        std::optional<Vocoder> voc;                         // one for each slot, also when nobody hears it: the calls are recorded
        bool recorded = false;                              // the call has a clip
        struct Rx {                                         // packet being received; none if h.blocks is 0
            DataHeader h;
            double t = 0;
            std::map<int, Bytes> blocks;                    // at most 128
            int n = 0;
            bool proprietary = false;
        };
        Rx packet;
        std::optional<std::array<uint8_t, 10>> mbc;
    };
    const Slot& slot(int n) const { return slots_[n == 2]; }

    int cc = -1;
    const char* mode = "";
    std::optional<ShortLc> site;
    struct Activity {
        double t;
        std::string slots[2];
    };
    std::optional<Activity> activity;
    struct Last {
        double t;
        bool sure;
        float offset, dev, evm;
    };
    std::optional<Last> last;                               // latest burst
    int64_t bursts = 0, crcOk = 0, crcBad = 0;

private:
    using Out = std::vector<std::string>;
    struct Event {
        int id = 0, slot = 0, cc = 0, n = 1;
        double t = 0, tLast = 0, sent = 0;
        std::string kind, name, text, key;
        bool who = false, known = false;                    // who: has src and dst; known: they are not null
        uint32_t src = 0, dst = 0;
        std::string json() const;
    };
    struct Message {
        int id = 0, slot = 0, cc = 0, n = 1;
        double t = 0;
        uint32_t src = 0, dst = 0;
        bool group = false;
        std::string text, format;
        std::string json() const;
    };
    struct Who {
        bool known;
        uint32_t src, dst;
    };

    void event(const Burst& b, const char* kind, const std::string& name, const std::string& text, const std::optional<std::string>& key,
               const std::optional<Who>& who, Out& out);
    void start(Slot& s, const Burst& b, double t, bool late);
    void end(Slot& s, const char* why, Out& out);
    void update(Slot& s, const char* what, Out& out);
    void linkControl(Slot& s, const Burst& b, const std::array<uint8_t, 9>& lc, bool embedded, Out& out);
    void privacy(Slot& s);
    void voice(Slot& s, Burst& b, Out& out);
    void speech(Slot& s, Burst& b, const VoiceFrames& f, Out& out);
    void decode(Slot& s, const VoiceFrames* f, size_t n, bool late);
    Clip& clip(const Slot& s, Clip::State state);
    bool check(Burst& b, bool ok, int errs);
    void data(Slot& s, Burst& b, Out& out);
    void csbk(const Burst& b, const uint8_t* p, const uint8_t* ext, Out& out);
    void block(Slot& s, Burst& b, const Bptc* half, Out& out);
    void packet(const Burst& b, const Slot::Rx& k, Out& out);
    void shortLc(const Burst& b, const Burst::CachAt& c, Out& out);

    Slot slots_[2];
    int id_ = 0, listen_ = 0, follow_ = 0;
    std::deque<std::pair<int, int>> quality_;
    std::deque<Event> recent_;
    std::deque<Message> messages_;
    std::vector<std::array<uint8_t, 17>> slc_;
    double slcT_ = -9;
};

}  // namespace sdr::dmr
