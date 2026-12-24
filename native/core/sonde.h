// Radiosondes at 400-406 MHz: Vaisala RS41, Graw DFM, Meteomodem M10 / M20, InterMet iMet-4.  Port of websdr/apps/sonde (web-sdr,
// GPL-3.0-or-later), with frame layouts and formulas of rs1729/RS and projecthorus/radiosonde_auto_rx (GPL-3, zilog80, DF9DQ).
// The application uses makeSondeDecoder().
#pragma once
#include <array>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "adsb_geo.h"
#include "decoder.h"

namespace sdr {
std::unique_ptr<Decoder> makeSondeDecoder();
}

namespace sdr::sonde {

using Bytes = std::vector<uint8_t>;

// True if v is a number between both limits, not included.  Looks at the bits: with -ffast-math a comparison does not reject a NaN, and the
// calibration of a sonde can contain anything.
inline bool inside(double v, double lo, double hi) {
    uint64_t b;
    std::memcpy(&b, &v, sizeof b);
    return (b >> 52 & 0x7FF) != 0x7FF && v > lo && v < hi;
}

// ------------------------------------------------------------------ signal processing (sonde_dsp.cpp)

// Complex FFT of any length whose factors are small; not scaled.
class MixedFft {
public:
    explicit MixedFft(int n);
    void forward(cf* x);                            // in place
    void inverse(cf* x);
    int size() const { return n_; }

private:
    int n_;
    std::vector<int> radix_;
    std::vector<cf> tw_;                            // roots of unity
    std::vector<float> first_[6], buf_;             // those of the first stage in order; work space
};

// Overlap-save filter bank: one FFT of the whole band per hop; a channel is an inverse FFT of a few bins.  Works in batches of kBatch
// hops (0.19 s at 2.4 MS/s), counted from the start, so nothing depends on how the input is split.
class Channelizer {
public:
    static constexpr int kBatch = 10, kBins = 1024;  // kBins: of a channel at ~48 kS/s
    explicit Channelizer(double fs);
    size_t push(const cf* iq, size_t n);            // samples taken; stops when a batch is complete: ready()
    bool ready() const { return hop_ == kBatch; }
    void next();                                    // forgets the batch
    int binOf(double offsetHz) const { return static_cast<int>(std::lrint(offsetHz / binHz)); }
    std::vector<cf> filter(double halfHz, int bins) const;
    void extract(int bin, const std::vector<cf>& h, std::vector<cf>& out);      // the batch around a bin at h.size() * binHz
    const cf* spectrum(int hop) const { return &spec_[static_cast<size_t>(hop) * n]; }

    double fs, binHz = 0;
    int n = 0, hopLen = 0;
    int64_t hops = 0;                               // before this batch

private:
    int down_, overlap_, hop_ = 0;
    size_t fill_;
    MixedFft fft_;
    std::map<size_t, MixedFft> inv_;
    std::vector<cf> buf_, spec_, seg_;
};

struct Carrier {
    double offset = 0, width = 0, snr = 0;          // Hz, Hz, dB (peak density over the noise)
};

// Averages the spectra for 1.5 s and lists the carriers as wide as a sonde.
class CarrierFinder {
public:
    explicit CarrierFinder(const Channelizer& ch);
    bool push(const Channelizer& ch);               // true when there is a new spectrum
    std::vector<Carrier> carriers() const;
    double floorDb = -120;                          // noise density, dBFS/Hz

private:
    int need_, count_ = 0;
    double width_, n_, fs_;
    std::vector<double> acc_, excess_;
};

struct Telemetry {
    std::string type, subtype, serial;              // an empty type: a good frame that says nothing yet
    int frame = -1, sats = -1, ecc = 0, firmware = -1;       // ecc: corrected bits or bytes, -1 = not all could be corrected
    int burstTimer = -2;                            // s; -1 = not running, -2 = not told in this frame
    std::optional<double> t, lat, lon, alt, speed, course, climb, temp, humidity, pressure, battery, txFreq;
    std::string xdata, clock;
    bool encrypted = false;
    double freq = 0, level = 0;                     // Hz, dBFS
    std::optional<double> snr;
};

struct FrameResult {
    int need = 0;                                   // more bits are needed: their total
    std::optional<Telemetry> msg;
};

struct Burst {
    Telemetry msg;
    double offset = 0, level = 0;                   // Hz from the centre of the channel, dBFS
};

class AnyModem {
public:
    virtual ~AnyModem() = default;
    virtual void push(const std::vector<cf>& x, std::vector<Burst>& out) = 0;
    virtual void shift(double hz) = 0;              // the samples to come are taken from hz higher
};

// Receiver of (G)FSK frames.  header: chips; a bit is cpb chips (2 = Manchester, 01 = 1).  Finds the header by correlation on the
// discriminator, refines frequency and time with FFTs, decides each bit against templates of the waveform with its neighbours.
class Modem : public AnyModem {
public:
    using Handler = std::function<FrameResult(const std::vector<float>& soft, int polarity)>;       // soft > 0: a one
    Modem(double rate, double baud, double deviation, const std::string& header, int bits, Handler frame, int cpb, double bt, int side, double threshold);
    void push(const std::vector<cf>& x, std::vector<Burst>& out) override;
    void shift(double hz) override;

private:
    struct Pending {
        double pos, freq;                           // absolute position of the header, frequency error
        int sign, bits;
    };
    void scores(int a, int e);                      // -> score_
    Pending refine(int n, int sign);
    double bits(double start, const Pending& p);    // -> soft_; returns the position after the last one

    double rate_, dev_, sps_, thr_;
    int bits_, cpb_, side_, k_, step_, box_, nfft_, w_, half_;
    Handler frame_;
    std::vector<float> h_;
    std::vector<int> off_;
    std::vector<cf> ref_;
    std::vector<float> tr_, ti_;                    // templates: first those of a zero, then those of a one
    MixedFft fft_;
    std::vector<cf> x_, seg_;                       // samples not finished with
    std::vector<float> d_, c_;                      // discriminator, mean over a chip
    std::vector<float> score_, s1_, s2_, soft_, xr_, xi_;
    std::vector<double> sum_;
    int64_t base_ = 0, scan_ = 1;                   // absolute index of x_[0]; next header position to test
    std::optional<Pending> pend_;
};

// AFSK 1200 bd in narrow FM with 8N1 bytes (iMet-4).
class ImetModem : public AnyModem {
public:
    explicit ImetModem(double rate);
    void push(const std::vector<cf>& x, std::vector<Burst>& out) override;
    void shift(double hz) override;

private:
    std::optional<Telemetry> bytes(double& pos) const;
    double rate_, sps_;
    int n_;                                         // samples of a bit
    std::vector<float> h_, d_, s_, score_;
    std::vector<cf> x_;
    int64_t base_ = 0, scan_ = 1;
};

// ------------------------------------------------------------------ checks (sonde_fec.cpp)

struct Corrected {
    std::array<uint8_t, 255> word;                  // parity (24 bytes) first
    int changed = 0;
};
std::optional<Corrected> rsDecode(const std::array<uint8_t, 255>& word, const std::vector<int>& erasures = {});
unsigned crc16(const uint8_t* d, size_t n, unsigned init = 0xFFFF);     // polynomial 0x1021
unsigned m10Check(const uint8_t* d, size_t n);
int hammingDecode(const float* soft, int words, uint8_t* nibbles);      // interleaved (8,4) words; returns the bits that had to change

// ------------------------------------------------------------------ formats (sonde_formats.cpp)

class Calibration {                                 // table of 51 x 16 bytes that an RS41 repeats, one row per frame
public:
    void add(int row, const uint8_t* d);
    bool has(int a, int e) const;
    bool floats(int pos, int n, double* out) const; // false: not received yet, or not numbers
    std::string text(int pos, int n) const;
    int byte(int i) const { return data_[i]; }

private:
    std::array<uint8_t, 51 * 16> data_{};
    std::array<bool, 51> have_{};
};

class Calibrations {                                // of the last sondes; outlives a retune
public:
    Calibration& get(const std::string& serial);
    void trim();

private:
    std::deque<std::pair<std::string, Calibration>> all_;
};

class Format {                                      // frames of one kind of sonde
public:
    virtual ~Format() = default;
    virtual const char* name() const = 0;
    virtual std::unique_ptr<AnyModem> modem(double rate) = 0;       // it may use this object: do not outlive it
};
constexpr int kFormats = 4;
constexpr struct { double halfHz; int rate; } kFormat[kFormats] = {{6e3, 1}, {6e3, 1}, {14e3, 2}, {8e3, 1}};      // pass band, x 48 kS/s
std::unique_ptr<Format> makeFormat(int i, Calibrations& cal);       // RS41, DFM, M10/M20, iMet-4

std::optional<Telemetry> decodeRs41(const Bytes& frame, Calibrations& cal);             // de-whitened
Telemetry decodeM10(const Bytes& frame);
std::optional<Telemetry> decodeImet(const Bytes& data);
double standardPressure(double h);                  // hPa
double gpsTime(double week, double seconds);

// ------------------------------------------------------------------ receiver (sonde_receiver.cpp)

struct ChannelInfo {
    double freq = 0;
    std::string type, serial;                       // empty: not known yet
    bool manual = false;
    std::optional<double> snr, width;
};

// Looks for carriers in the band and decodes up to kMaxChannels at once.  A new one tries all the formats.
class Receiver {
public:
    static constexpr size_t kMaxChannels = 8;
    Receiver(double centerHz, double fs, Calibrations& cal, bool automatic, std::optional<double> manualHz);
    ~Receiver();
    // batch(samples of this block used so far) after each batch, with its messages.
    void process(const cf* iq, size_t n, const std::function<void(size_t, std::vector<Telemetry>&)>& batch);
    void setManual(std::optional<double> hz);
    void setAuto(bool on);
    std::vector<ChannelInfo> channels() const;
    size_t carriers() const { return carriers_.size(); }
    double floorDb() const { return finder_.floorDb; }
    double batchSeconds() const { return Channelizer::kBatch * ch_.hopLen / ch_.fs; }

private:
    struct Channel;
    bool room();
    void drop(size_t i);
    void manage(int64_t now);
    void allFormats(Channel& c);
    void tune(Channel& c, double freq);
    void run(Channel& c, std::vector<Telemetry>& out);
    double center_, perSecond_;
    Calibrations& cal_;
    bool auto_;
    Channelizer ch_;
    CarrierFinder finder_;
    std::vector<cf> filters_[kFormats], cut_[kFormats];
    std::vector<std::unique_ptr<Channel>> channels_;
    std::vector<Carrier> carriers_;                 // offset: absolute frequency
    std::deque<std::pair<double, int64_t>> tried_;  // frequency and time (hops) of carriers that were not sondes
    std::vector<Burst> bursts_;
    std::vector<Telemetry> msgs_;
};

// ------------------------------------------------------------------ flights (sonde_tracker.cpp)

struct Place {
    double lat = 0, lon = 0, alt = 0;
};

struct Point : Place {
    double t = 0;
    std::optional<double> speed, course, climb;
};

struct Landing : Place {                            // alt: of the ground
    double t = 0, seconds = 0, sink = 0;
    bool measured = false, ifNow = false;           // descent rate measured; "if it burst now"
};

class Sonde {
public:
    Sonde(const std::string& serial, double now) : serial_(serial), first_(now), last_(now) {}
    void update(const Telemetry& m, double now);
    std::string json(double now, const std::optional<Place>& home) const;
    double last() const { return last_; }

private:
    struct Slim {
        double t;
        float lat, lon, alt;
    };
    struct Wind {
        double north = 0, east = 0;
        int n = 0;
    };
    void newFlight();
    void flight(const Point& p);
    std::optional<Landing> predict() const;

    std::string serial_;
    double first_, last_;
    int64_t frames_ = 0;
    Telemetry info_;                                // latest value of every field
    std::vector<Slim> track_;
    std::optional<Point> now_, top_, launch_, burst_;
    std::optional<Landing> landing_;
    const char* phase_ = "unknown";
    std::optional<double> rate_;                    // climb rate over the last seconds
    std::map<int, Wind> wind_;                      // per layer of height
    std::deque<double> sink_;                       // descent rates reduced to sea level
    std::deque<std::pair<double, double>> recent_;  // time, height
    int still_ = 0, odd_ = 0;
    bool ground_ = false;
};

class Tracker {
public:
    bool update(const Telemetry& m, double now);    // false while the serial number is not trustworthy
    void expire(double now);
    std::string list(double now) const;
    size_t size() const { return all_.size(); }
    std::optional<Place> home;

private:
    std::map<std::string, Sonde> all_;
    std::deque<std::pair<std::string, double>> once_;       // serial numbers seen a single time
};

Place ecefToGeo(double x, double y, double z);
void ecefToNeu(double lat, double lon, const double v[3], double out[3]);

}  // namespace sdr::sonde
