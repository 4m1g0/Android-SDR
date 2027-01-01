// Receiver engine: a source and the application (Runner) that uses it, on the DSP thread.  No Android dependencies.
#pragma once
#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "decoder.h"
#include "dsp.h"

namespace sdr {

class Source {
public:
    virtual ~Source() = default;
    virtual bool start(double centerHz, int sampleRate, std::string& error) = 0;
    virtual void stop() = 0;                        // unblocks read() for good
    // Blocks; false = stopped or lost.  centerHz: what the dongle was tuned to when it took these samples.
    virtual bool read(cf* out, size_t n, double* centerHz) = 0;
    virtual bool tune(double centerHz) = 0;         // forgets the samples already received
    virtual bool setRate(int sampleRate) = 0;
    virtual size_t staleSamples() const { return 0; }           // may still arrive from the old frequency after tune()
    virtual void setGain(int tenthsDb) = 0;         // < 0 = automatic
    virtual void setPpm(int) {}
    virtual void setBias(bool) {}
    virtual std::string name() const = 0;
    virtual std::vector<int> gains() const { return {}; }       // tenths of dB
    virtual int64_t dropped() const { return 0; }               // samples lost because the DSP was late
};

std::unique_ptr<Source> makeDemoSource(bool realtime = true);
// Raw interleaved cu8 recording, played in a loop at the rate of the application; for tests.
std::unique_ptr<Source> makeFileSource(const std::string& path, double centerHz, bool realtime = true);

struct Settings {
    Mode mode = Mode::WFM;
    double vfoHz = 100.1e6, bandwidthHz = 0, squelchDb = -60, deemphasisUs = 50;
    bool squelchOn = false;
};

struct Status {
    bool running = false, lost = false, stereo = false, squelchOpen = true;
    double levelDb = -130, load = 0;                // load: share of one core used by the DSP thread
    int64_t dropped = 0;
};

constexpr int kBins = 2048;

struct Line {
    double center = 0, span = 0;
    bool partial = false;                           // an unfinished sweep: draw the trace, do not add it to the waterfall
    std::vector<float> db;                          // kBins values
};

// What an application sees of the engine.
class Context {
public:
    virtual ~Context() = default;
    virtual bool read(cf* out, size_t n, double* centerHz = nullptr) = 0;          // false = finish
    virtual bool tune(double centerHz) = 0;
    virtual size_t staleSamples() const = 0;
    virtual int rate() const = 0;
    virtual double center() const = 0;              // tuned when the application started
    virtual double now() const = 0;                 // Unix time
    virtual Settings settings() const = 0;
    virtual bool command(std::string& key, std::string& value) = 0;                // next pending one
    virtual void audio(const float* stereo48k, size_t frames) = 0;
    virtual void line(double center, double span, const float* db, size_t n, bool partial = false) = 0;     // any n
    virtual void message(std::string json) = 0;
    virtual void signal(double levelDb, bool stereo, bool squelchOpen) = 0;
};

class Runner {
public:
    virtual ~Runner() = default;
    virtual void run(Context& c) = 0;               // until read() returns false
};

// The recent past of the captured band, for a Runner to hear it instead of the present.  It must never make the DSP thread wait.
class Tape {
public:
    enum class Now { Live, Wait, Block };           // hear the present, nothing (paused), or the block that was read
    virtual ~Tape() = default;
    virtual void begin(int rate, size_t block) = 0;
    virtual void end() = 0;
    // One block, and its spectrum of kBins values.
    virtual void write(const cf* iq, const float* db, double centerHz, double now, const Settings& s) = 0;
    // As Source::read, once for each block written.  jumped: it does not follow the one read before.
    virtual Now read(cf* out, double* centerHz, bool* jumped) = 0;
};

std::unique_ptr<Runner> makeRadioRunner(Tape* tape = nullptr);
std::unique_ptr<Runner> makeDecoderRunner(std::unique_ptr<Decoder> decoder);
std::unique_ptr<Runner> makeSweepRunner();
std::unique_ptr<Runner> makeScanRunner();

class Engine : private Context {
public:
    using AudioSink = std::function<void(const float* stereo, size_t frames)>;

    ~Engine() override { stop(); }
    // start, launch, stop and the hardware settings must come from one thread; the rest can be called from any.
    bool start(std::unique_ptr<Source> source, std::unique_ptr<Runner> runner, double centerHz, int sampleRate, AudioSink sink, std::string& error);
    bool launch(std::unique_ptr<Runner> runner, double centerHz, int sampleRate, std::string& error);      // another application, same source
    void halt();                                    // ends the application, the source goes on: before set() for the next one
    void stop();
    bool retune(double centerHz) { return source_ && source_->tune(centerHz); }
    Source* source() { return source_.get(); }

    void apply(const Settings& s);
    void set(const std::string& key, const std::string& value);     // for the application; before launch() too
    void forgetCommands();
    Status status() const;
    bool nextLine(Line& out);                       // oldest unread
    bool nextMessage(std::string& out);

private:
    bool read(cf* out, size_t n, double* centerHz) override;
    bool tune(double centerHz) override { return source_->tune(centerHz); }
    size_t staleSamples() const override { return source_->staleSamples(); }
    int rate() const override { return rate_; }
    double center() const override { return center_; }
    double now() const override;
    Settings settings() const override;
    bool command(std::string& key, std::string& value) override;
    void audio(const float* stereo, size_t frames) override {
        if (sink_) sink_(stereo, frames);
    }
    void line(double center, double span, const float* db, size_t n, bool partial) override;
    void message(std::string json) override;
    void signal(double levelDb, bool stereo, bool squelchOpen) override;
    void spawn(std::unique_ptr<Runner> runner, double centerHz, int sampleRate);

    std::unique_ptr<Source> source_;
    std::unique_ptr<Runner> runner_;
    AudioSink sink_;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    int rate_ = 0;
    double center_ = 0, cpu_ = 0;                   // cpu_, wall_: of the DSP thread
    std::chrono::steady_clock::time_point wall_;
    mutable std::mutex mutex_;                      // everything below
    Settings settings_;
    Status status_;
    std::deque<Line> lines_;
    std::deque<std::string> messages_;
    std::deque<std::pair<std::string, std::string>> commands_;
};

}  // namespace sdr
