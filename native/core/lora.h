// LoRa: port of websdr/apps/lora (web-sdr, GPL-3.0-or-later).  SF7..12, 125 / 250 / 500 kHz, LoRaWAN and Meshtastic.
// The application uses makeLoraDecoder(); its settings and messages are described in lora.cpp.
#pragma once
#include <array>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "decoder.h"

namespace sdr {
std::unique_ptr<Decoder> makeLoraDecoder();
}

namespace sdr::lora {

using Bytes = std::vector<uint8_t>;
using Block = std::array<uint8_t, 16>;

// ------------------------------------------------------------------ AES (lora_crypto.cpp): only to read captured frames, not constant-time

class Aes {
public:
    explicit Aes(const Bytes& key);                 // 16, 24 or 32 bytes
    Block encrypt(const Block& in) const;

private:
    int rounds_;
    std::array<uint8_t, 240> rk_{};
};
Block aesCmac(const Bytes& key, const Bytes& msg);
Bytes aesCtr(const Bytes& key, Block counter, const Bytes& data);
Bytes aesEcb(const Bytes& key, const Bytes& data);  // whole blocks only: a shorter rest is dropped

// ------------------------------------------------------------------ coding of the symbols (lora_phy.cpp)

struct Implicit {                                   // what a frame without header does not say
    int length = 0, cr = 1;
    bool crc = true;
};
struct Coded {
    bool headerOk = false, crcPresent = false, ldro = false, truncated = false;
    std::optional<bool> crcOk;                      // nothing: no CRC, or incomplete
    int length = 0, cr = 0;                         // cr: 1..4 for 4/5..4/8
    int corrected = 0, uncorrectable = 0;           // code words
    int symbols = 0;                                // that the frame should have
    Bytes payload, whitened;
    int crcRx = -1, crcCalc = -1, checkRx = -1, checkCalc = -1;         // of the payload and of the header; -1: there is none
};
bool autoLdro(int sf, double bw);
int frameSymbols(int sf, int length, int cr, bool crc, bool explicitHeader, bool ldro);
std::optional<Coded> decodeSymbols(const std::vector<int>& symbols, int sf, bool ldro, const std::optional<Implicit>& implicit = {});
// Every step from the symbols to the bytes, as JSON: blocks (symbols, Gray words, code words, nibbles and their status), header, whitening and CRC.
std::string stagesJson(const std::vector<int>& symbols, int sf, bool ldro, const std::optional<Implicit>& implicit = {});

// ------------------------------------------------------------------ receiver (lora_dsp.cpp)

struct Samples {                                    // of a channel, at twice its bandwidth
    int64_t from = 0;                               // position of the first one
    float scale = 1;                                // what an integer is worth
    std::vector<int16_t> v;                         // I, Q, I, Q...
    int64_t size() const { return static_cast<int64_t>(v.size() / 2); }
    cf at(int64_t i) const { return i < 0 || i >= size() ? cf() : cf(v[2 * static_cast<size_t>(i)] * scale, v[2 * static_cast<size_t>(i) + 1] * scale); }
};
Samples pack(const cf* x, size_t n, int64_t from);

struct Frame {
    int channel = 0, sf = 0, preamble = 0;
    double freqHz = 0, t = 0;                       // t: Unix time of the start of the preamble
    bool inverted = false;
    std::optional<int> sync;                        // nothing: unreadable
    double cfoHz = 0, snrDb = 0, rssiDb = 0;        // carrier error; dB in the bandwidth; dBFS
    double clockPpm = 0;
    double start = 0, end = 0;                      // samples of the channel
    double durationMs = 0;
    std::vector<int> symbols;
    std::optional<Coded> coded;
    double sfd = 0, data = 0;                       // samples of the channel: first down-chirp, first symbol
    double tauBins = 0, rate = 0;                   // drift of the symbol clock up to the last symbol, and per symbol
    std::vector<double> at;                         // where the window of each symbol began
    std::vector<float> cfo;                         // carrier error in bins that was taken from each one
    std::shared_ptr<const Samples> iq;              // from one symbol before the preamble to one after the end
};

struct ChannelState {
    double freqHz = 0;
    bool inSpan = false;
    int receivingSf = 0;                            // 0: nothing is being received
    int64_t frames = 0;
    double noiseDb = -130, levelDb = -130, busy = 0;        // busy: share of the time with a frame, about 2 s
    std::array<double, 6> score{};                  // dB over what noise gives, SF7..12
    int bestSf = 0;
    double confidence = 0;
    double lastT = 0, lastSnr = 0;
    int lastSf = 0;
};

struct Options {
    std::vector<double> freqs;
    int bw = 125000;
    std::vector<int> sfs{7, 8, 9, 10, 11, 12};
    bool normal = true, inverted = false;           // chirps to search
    std::optional<int> sync, ldro;                  // only this sync word; forced low data rate optimisation
};

constexpr int kOs = 2;                              // samples per chip

// Spectrum (power of 2^SF bins) of one symbol-long window that begins at the position p of the samples.  up: looks for an up-chirp.
std::vector<float> symbolPower(const Samples& s, double p, int sf, bool inverted, bool up, double cfoBins);

// Picture of the chirps: frequency in rows from the lowest, time in columns; 0..255 from lo to hi dB.
struct Image {
    int rows = 0, cols = 0, win = 0, hop = 0;       // samples of a column, and from one to the next
    double lo = 0, hi = 0;
    std::vector<uint8_t> v;
};
struct ImageOptions {
    int64_t from = 0, to = -1;                      // samples of the first and after the last; -1: all
    int res = 1, maxCols = 2400, maxRows = 512;     // res 0..2: the shorter the window, the better the time
    bool dechirp = false, inverted = false;         // dechirp: a symbol is a tone, rows are 0..bandwidth instead of -half..half
    int64_t grid = 0, split = -1, after = 0;        // where a symbol begins, and where one does from the sample split on
    double lo = 0, hi = 0;                          // both 0: from what there is
};
Image chirpImage(const Samples& s, int sf, const ImageOptions& o);

// Fourier transform of separate real and imaginary parts, written so that the compiler can use vector instructions (3 times as fast as sdr::Fft).
class SplitFft {
public:
    explicit SplitFft(int n);                       // power of two, at least 4
    void forward(std::vector<float>& re, std::vector<float>& im);

private:
    int n_;
    std::vector<float> tw_, re_, im_;               // per stage: cos and sin of 1, 2 and 3 times the angle
};

// All the channels and spreading factors at the same time.
class Receiver {
public:
    Receiver(double centerHz, double sampleRate, const Options& opt);
    ~Receiver();
    // Takes samples until its block of ~50 ms is full, then ready() is true and run() must follow.
    size_t feed(const cf* iq, size_t n);
    bool ready() const { return have_ == block_.size(); }
    void run(double now, std::vector<Frame>& out);  // now: time of the end of the block
    std::vector<ChannelState> channels() const;
    bool outOfSpan() const;                         // some channel is not in the capture
    // For the live view: the samples that run() has added to this channel, or with all of them what it keeps.
    void watch(int channel) { watched_ = channel; }
    const std::vector<cf>& added() const { return added_; }
    const std::vector<cf>& kept(int channel) const;
    int64_t position() const { return end_; }       // after the last sample
    int receiving(int channel, double* grid = nullptr, bool* inverted = nullptr) const;     // SF, or 0; grid: where a symbol begins

private:
    struct Channel;
    struct Job;
    struct Peak {
        float ratio, noise;                         // peak / mean of the rest, that mean
        int bin;
    };
    struct Best {
        double ratio, bin;
    };
    using Unit = std::pair<int, bool>;              // channel, inverted

    void levels(Channel& c, size_t from);
    void search(int sf, std::vector<Frame>& found);
    void feedJob(Job& j, std::vector<Frame>& found);
    bool track(Job& j);
    enum class Sfd { Rejected, Wait, Done };
    Sfd startOfFrame(Job& j, int64_t wd);
    bool demodulate(Job& j, std::vector<Frame>& found);
    void finish(Job& j, bool energyEnd, std::vector<Frame>& found);
    void judge(std::vector<Frame>& found, std::vector<Frame>& out);

    Peak peak(int m);
    void window(const Job& j, int64_t w, int phase, bool up, int pad);
    Best ratioBest(const Job& j, int64_t w, bool up);
    double fracBest(const Job& j, int64_t w, bool up);
    bool canAlign(const Job& j, double p) const;
    void aligned(const Job& j, double p, bool up, int pad);
    double parabolic(int k, int m) const;
    double fracNear(int m, double center, double half) const;

    Options opt_;
    double fs_, outRate_, delay_ = 0, now_ = 0;
    double noiseWidth_ = 1;                         // of the channel filter, in bandwidths
    std::vector<cf> block_, mixed_, res_;
    size_t have_ = 0;
    int watched_ = -1;
    std::vector<cf> added_;
    std::vector<std::unique_ptr<Channel>> ch_;
    std::vector<std::unique_ptr<Job>> jobs_;
    std::map<int, int64_t> pos_;                    // start of the next window of every SF
    int64_t end_ = 0;
    std::map<int, SplitFft> ffts_;
    std::vector<float> zr_, zi_;                    // window being transformed
    std::vector<float> pw_;
    struct Recent {
        int sf = 0, channel = 0;
        bool header = false, inverted = false;
        Bytes payload;
        double start = 0, end = 0;
    };
    std::deque<Recent> recent_;
    std::vector<Frame> doubtful_;
};

// Channel plans of a gateway: id, name, frequencies of 125 kHz channels.
struct Plan {
    std::string id, name;
    std::vector<double> channels;
};
const std::vector<Plan>& plans();
std::string regionsJson();                          // LoRaWAN: data rates, default channels, RX2
// Centre and sample rate of a capture with all the channels in its flat part; rate 0: they do not fit.
std::pair<double, int> tuning(const std::vector<double>& freqs, double bw);

struct Slot {                                       // of Meshtastic: channel of a region
    double freqHz = 0;
    int slot = 0, slots = 0, sf = 0, bw = 0, cr = 0;            // slot counts from 1
};
std::optional<Slot> meshSlot(const std::string& region, const std::string& preset, const std::string& name, int slot);  // slot 0: the one of the name
std::string meshPresetsJson();
std::string meshRegionsJson();

// ------------------------------------------------------------------ contents of the frames

// Value of a parsed frame, with the names of web-sdr.
class Node {
public:
    static Node object() { return Node('o'); }
    static Node list() { return Node('l'); }
    static Node null() { return Node('v'); }
    static Node str(const std::string& s);
    static Node boolean(bool b);
    static Node real(double v, int decimals = 6);
    template <class I>
    static Node num(I v) { return scalar(std::to_string(v)); }
    static Node hex(const Bytes& b, bool upper = false);

    Node& put(const std::string& key, Node v);      // replaces
    Node& push(Node v);
    const Node* find(const std::string& key) const;
    std::string text(const std::string& key) const; // "" if there is none
    std::string json() const;

    char kind;                                      // v value, o object, l list
    std::string value = "null", plain;              // JSON and text of a value
    std::vector<std::string> keys;
    std::vector<Node> kids;

private:
    explicit Node(char k) : kind(k) {}
    static Node scalar(const std::string& s);
};

std::string toHex(const uint8_t* p, size_t n, bool upper = false);
std::string toHex(const Bytes& b, bool upper = false);
std::optional<Bytes> fromHex(std::string s);        // with or without 0x
std::string utf8(const Bytes& b, bool* clean = nullptr);    // bad bytes become U+FFFD; clean: there were none, nor control characters

struct Session {
    Bytes nwk, app, fNwkSInt, sNwkSInt, nwkSEnc;    // empty: not known; the last three are of LoRaWAN 1.1
};

// LoRaWAN 1.0.x / 1.1 (lora_wan.cpp).
class LoraWan {
public:
    // Lines "DevAddr NwkSKey AppSKey [FNwkSIntKey SNwkSIntKey NwkSEncKey]" ("-" = unknown) or "AppKey [label]"; "#" starts a comment.
    bool setKeys(const std::string& lines);
    size_t sessions() const { return sessions_.size(); }
    size_t appKeys() const { return appKeys_.size(); }
    std::optional<Node> parse(const Bytes& phy, double freqHz, int sf, int bw);     // nothing: not a LoRaWAN frame

private:
    void data(Node& f, const Bytes& phy, double freqHz, int sf, int bw);
    void join(Node& f, const Bytes& phy);
    std::vector<uint32_t> candidates(uint32_t addr, bool up, uint32_t fcnt16) const;
    Node count(uint32_t addr, bool up, uint32_t fcnt);

    std::map<uint32_t, Session> sessions_;
    std::vector<std::pair<std::string, Bytes>> appKeys_;
    Bytes joinKey_, joinNonce_;                     // of the last join request that was verified
    std::map<std::pair<uint32_t, bool>, uint32_t> last_;    // frame counters
};

// Meshtastic (lora_mesh.cpp).
class Meshtastic {
public:
    // Lines "channel name PSK": base64 as in the application ("AQ==" = default key), hexadecimal, or 0x and hexadecimal.  A single word is
    // a name with the default key.
    bool setKeys(const std::string& lines);
    size_t channels() const { return own_.size(); }
    std::optional<Node> parse(const Bytes& p) const;        // nothing: shorter than a header

private:
    struct Channel {
        std::string name;
        Bytes key;
        uint8_t hash;
    };
    static Channel make(const std::string& name, const Bytes& key);
    std::vector<Channel> own_;
};

}  // namespace sdr::lora
