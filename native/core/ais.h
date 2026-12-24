// AIS, 161.975 and 162.025 MHz: port of websdr/apps/ais (web-sdr, GPL-3.0-or-later).  The application uses makeAisDecoder().
#pragma once
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "adsb_geo.h"
#include "decoder.h"

namespace sdr::ais {

// ------------------------------------------------------------------ modem (ais_modem.cpp)

struct Burst {
    char ch = 'A';
    std::string bits;                               // message without CRC, as '0' / '1'
    int64_t at = 0;                                 // start of the synchronism in the 48 kS/s stream of the channel
    int freqHz = 0;                                 // carrier error
    double levelDb = 0, snrDb = 0, corr = 0, t = 0; // dBFS; dB in ~20 kHz; Unix time when it was decoded
    bool coherent = true;
};

// Finds and decodes the bursts of one channel at 48 kS/s.
class ChannelDecoder {
public:
    ChannelDecoder();
    void process(const std::vector<cf>& x, std::vector<Burst>& out);        // same block sizes -> same results
    int64_t badCrc = 0;

private:
    struct Peak {
        double rho, freq;                           // correlation 0..1; rad / sample
        int at;
    };
    struct Result {
        std::string bits;
        int symbols = 0, freqHz = 0;
        double power = 0;
        bool coherent = true;
    };
    void detect(int first, int last);
    std::optional<Result> decode(int i, double f0, double rho);
    void cut(int i, int nsym, double f);            // -> seg_
    void symbols(int nsym, int row, std::vector<cf>& z) const;
    std::pair<double, double> quality(const std::vector<uint8_t>& a, int row, int used) const;

    std::vector<cf> buf_, seg_, z_, z2_, spec_;
    std::vector<float> tr_, ti_, dr_, di_;          // correlator template and differential signal: real, imaginary
    std::vector<float> rho_, mf_, smooth_, long_, short_;
    std::vector<cf> peak_;
    std::vector<Peak> peaks_;
    double norm_ = 0;
    int64_t t0_ = 0, skip_ = 0;                     // index of buf_[0]; samples used by decoded bursts
    std::deque<double> power_;                      // of the last pieces of 10 ms: the quiet ones are the noise
    Fft fft_;
};

// Frequency shifter whose output does not depend on the block sizes.
class Mixer {
public:
    explicit Mixer(double cyclesPerSample = 0);
    void process(const cf* x, size_t n, std::vector<cf>& out);

private:
    std::vector<cf> table_;
    double step_ = 0, phase_ = 0;                   // cycles per table, cycles
    size_t pos_ = 0;
    cf base_{1, 0};
};

class Receiver {
public:
    Receiver(double centerHz, double sampleRate);
    void process(const cf* iq, size_t n, double now, std::vector<Burst>& out);
    bool outOfSpan() const { return outOfSpan_; }   // the capture does not contain both channels: nothing is decoded
    int64_t badCrc() const { return ch_[0].dec.badCrc + ch_[1].dec.badCrc; }

private:
    struct Channel {
        Mixer mix;
        Resampler<cf> rs;
        std::vector<cf> pending;
        ChannelDecoder dec;
    };
    double fs_;
    bool outOfSpan_ = true, shift_ = false, first_ = false;
    size_t block_ = 0, have_ = 0;                   // input samples per block of 50 ms
    Mixer mix_;
    Resampler<cf> dec_;
    Channel ch_[2];
    std::vector<cf> a_, b_, c_, d_;
};

// ------------------------------------------------------------------ messages (ais_parser.cpp)

struct Field {
    const char* key;
    std::string json;                               // formatted value; "null" = not available
    std::string text;                               // the same of a text field, without quotes
};

struct Message {
    int type = 0;
    uint32_t mmsi = 0;
    std::string kind;
    std::vector<Field> fields;                      // the ones the message has
    std::optional<LatLon> pos;
    std::optional<double> speed;
    std::optional<int> status;
    bool coarse = false;                            // message 27: position of 1/10 minute
    const Field* find(const char* key) const;
    std::string text(const char* key) const;        // "" if there is none
};

std::optional<Message> parse(const std::string& bits);          // nothing: not a plausible message
std::vector<std::string> nmea(const std::string& bits, char channel, int seq);

// ------------------------------------------------------------------ tracker

struct Vessel {
    std::string kind, cls;
    std::vector<std::string> fields;                // JSON per tracked field, "" = never received
    std::string text, name;
    double first = 0, seen = 0, posT = 0;
    std::optional<LatLon> pos;
    std::optional<double> dist, bearing;
    bool coarse = false;
    int64_t messages = 0;
    Burst radio;                                    // of the last message, without bits
};

class Tracker {
public:
    void setHome(const std::optional<LatLon>& home);
    const Vessel& update(const Message& m, const Burst& b, std::string& alert);     // alert: JSON when one starts or changes
    void expire(double now);
    std::string list(double now) const;
    std::string alerts() const;
    size_t size() const { return vessels_.size(); }
    size_t located() const;
    double maxRangeKm() const { return maxRange_; }

private:
    struct Alert {
        std::string kind;
        std::optional<bool> active;
        double first = 0, seen = 0;
        std::optional<LatLon> pos;
        std::optional<double> dist, bearing;
        std::string text;
        std::string json(uint32_t mmsi, bool typed) const;
    };
    void range(Vessel& v);
    void alert(uint32_t mmsi, const Vessel& v, const Message& m, std::string& out);

    std::optional<LatLon> home_;
    std::map<uint32_t, Vessel> vessels_;
    std::map<uint32_t, Alert> alerts_;
    double maxRange_ = 0;
};

}  // namespace sdr::ais
