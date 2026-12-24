// Internal parts of the satellite decoder: one ImageDecoder per kind of signal.
#pragma once
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "dsp.h"
#include "json.h"

namespace sdr::sat {

struct ImageInfo {
    std::string mode, title;
    int width = 0, height = 0, channels = 1;        // height 0: not known yet
    std::string extra = "{}";                       // JSON object
};

using RowSource = std::function<void(int y, uint8_t* row)>;

// Where the decoders leave the images.
class Sink {
public:
    virtual ~Sink() = default;
    // The image being received: start, rows in any order that only goes back over the last ones, done.
    virtual void start(const ImageInfo& info) = 0;
    virtual void rows(int y, int count, const uint8_t* px) = 0;
    // last: no better version follows.  discard: too short to be an image.
    virtual void done(int height, bool complete, bool last, bool discard, const std::string& extra) = 0;
    // A finished image, better than the one received live.  Its rows are asked for later, in order.
    virtual void image(const ImageInfo& info, bool complete, RowSource source) = 0;
};

class ImageDecoder {
public:
    virtual ~ImageDecoder() = default;
    // x: baseband with the carrier at 0 Hz, at the input rate.  audio: mono at 48 kHz, for those that have it.
    virtual void process(const cf* x, size_t n, Sink& sink, std::vector<float>& audio) = 0;
    virtual void finish(Sink& sink) = 0;            // end of the pass: closes the image
    virtual void retuned() {}                       // some samples are missing
    virtual bool locked() const = 0;
    virtual double levelDb() const = 0;
    virtual bool snrDb(double& db) const = 0;       // false: not known
    virtual std::string text() const = 0;
    virtual int line() const = 0;                   // rows received of the current image
    virtual int lines() const { return 0; }         // of how many (0: not known)
    virtual void status(Json& j) const = 0;         // fields of its own
    virtual bool setMode(const std::string&) { return false; }
};

// Baseband -> FM audio at 48 kHz (as Demodulator in NFM) and at the rate of the decoder.
class FmFront {
public:
    FmFront(double fs, double bandwidth, int outRate);
    void process(const cf* x, size_t n);
    const std::vector<float>& audio48() const { return audio_; }
    const std::vector<float>& audio() const { return out_; }
    double levelDb() const { return level_; }
    bool snrDb(double& db) const;                   // C/N in the bandwidth of the signal

private:
    Resampler<cf> dec_;
    Resampler<float> to48_, rs_;
    std::vector<cf> chan_;
    std::vector<float> base_, audio_, out_;
    cf prev_{1, 0};
    float gain_ = 0;
    double level_ = -130, m2_ = 0, m4_ = 0, noiseDb_ = 0;     // noiseDb_: noise of the filter against the one of the bandwidth
};

// Band-pass and Hilbert filter in one FIR: real samples -> analytic signal.
class Analytic {
public:
    Analytic(double fs, double lo, double hi, int bandTaps);
    void process(const std::vector<float>& x, std::vector<cf>& out);
    int delay() const { return static_cast<int>(re_.size() - 1) / 2; }

private:
    std::vector<float> re_, im_, hist_;             // taps reversed
};

std::unique_ptr<ImageDecoder> makeApt(double fs);
std::unique_ptr<ImageDecoder> makeSstv(double fs, const std::string& mode);
bool validSstvMode(const std::string& name);

struct LrptOptions {
    std::string modulation = "auto", diff = "auto";
    int symbolRate = 72000;
    bool apids = true;                              // one image per channel at the end
};
std::unique_ptr<ImageDecoder> makeLrpt(double fs, const LrptOptions& opt);

}  // namespace sdr::sat
