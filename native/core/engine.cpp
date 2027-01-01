#include "engine.h"

#include "call_recorder.h"
#include "rds.h"

#include <optional>
#include <ctime>

namespace sdr {

static double threadCpu() {
    timespec t{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return static_cast<double>(t.tv_sec) + static_cast<double>(t.tv_nsec) * 1e-9;
}

bool Engine::start(std::unique_ptr<Source> source, std::unique_ptr<Runner> runner, double centerHz, int sampleRate, AudioSink sink, std::string& error) {
    stop();
    if (!source->start(centerHz, sampleRate, error)) return false;
    source_ = std::move(source);
    sink_ = std::move(sink);
    spawn(std::move(runner), centerHz, sampleRate);
    return true;
}

bool Engine::launch(std::unique_ptr<Runner> runner, double centerHz, int sampleRate, std::string& error) {
    if (!source_) return false;
    halt();
    if ((sampleRate != rate_ && !source_->setRate(sampleRate)) || !source_->tune(centerHz)) {
        error = "The receiver does not answer";
        return false;
    }
    spawn(std::move(runner), centerHz, sampleRate);
    return true;
}

void Engine::spawn(std::unique_ptr<Runner> runner, double centerHz, int sampleRate) {
    runner_ = std::move(runner);
    center_ = centerHz;
    rate_ = sampleRate;
    stop_ = false;
    {
        std::lock_guard<std::mutex> l(mutex_);
        status_ = Status{};
        status_.running = true;
        lines_.clear();
        messages_.clear();
    }
    thread_ = std::thread([this] {
        cpu_ = threadCpu();
        wall_ = std::chrono::steady_clock::now();
        runner_->run(*this);
        std::lock_guard<std::mutex> l(mutex_);
        status_.lost = !stop_;
        status_.running = false;
    });
}

void Engine::halt() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
    runner_.reset();
}

void Engine::stop() {
    stop_ = true;
    if (source_) source_->stop();
    halt();
    source_.reset();
}

bool Engine::read(cf* out, size_t n, double* centerHz) {
    double c = 0;
    if (stop_ || !source_->read(out, n, &c) || stop_) return false;
    if (centerHz) *centerHz = c;
    const auto t = std::chrono::steady_clock::now();
    const double dt = std::chrono::duration<double>(t - wall_).count();
    if (dt > 0.5) {
        const double cpu = threadCpu();
        std::lock_guard<std::mutex> l(mutex_);
        status_.load = (cpu - cpu_) / dt;
        status_.dropped = source_->dropped();
        cpu_ = cpu;
        wall_ = t;
    }
    return true;
}

double Engine::now() const { return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(); }

void Engine::apply(const Settings& s) {
    std::lock_guard<std::mutex> l(mutex_);
    settings_ = s;
}

Settings Engine::settings() const {
    std::lock_guard<std::mutex> l(mutex_);
    return settings_;
}

void Engine::set(const std::string& key, const std::string& value) {
    std::lock_guard<std::mutex> l(mutex_);
    for (auto it = commands_.begin(); it != commands_.end(); ++it)
        if (it->first == key) {                                             // only the last value matters
            commands_.erase(it);
            break;
        }
    commands_.emplace_back(key, value);
}

void Engine::forgetCommands() {
    std::lock_guard<std::mutex> l(mutex_);
    commands_.clear();
}

bool Engine::command(std::string& key, std::string& value) {
    std::lock_guard<std::mutex> l(mutex_);
    if (commands_.empty()) return false;
    key = std::move(commands_.front().first);
    value = std::move(commands_.front().second);
    commands_.pop_front();
    return true;
}

Status Engine::status() const {
    std::lock_guard<std::mutex> l(mutex_);
    return status_;
}

void Engine::signal(double levelDb, bool stereo, bool squelchOpen) {
    std::lock_guard<std::mutex> l(mutex_);
    status_.levelDb = levelDb;
    status_.stereo = stereo;
    status_.squelchOpen = squelchOpen;
}

void Engine::line(double center, double span, const float* db, size_t n, bool partial) {
    if (!n) return;
    Line line{center, span, partial, std::vector<float>(kBins)};
    for (size_t i = 0; i < kBins; ++i) {                                    // the strongest of the bins that share a column
        const size_t a = i * n / kBins, b = std::max(a + 1, (i + 1) * n / kBins);
        line.db[i] = *std::max_element(db + a, db + b);
    }
    std::lock_guard<std::mutex> l(mutex_);
    if (lines_.size() >= 16) lines_.pop_front();                            // nobody is looking
    lines_.push_back(std::move(line));
}

bool Engine::nextLine(Line& out) {
    std::lock_guard<std::mutex> l(mutex_);
    if (lines_.empty()) return false;
    out = std::move(lines_.front());
    lines_.pop_front();
    return true;
}

void Engine::message(std::string json) {
    std::lock_guard<std::mutex> l(mutex_);
    if (messages_.size() >= 1000) messages_.pop_front();
    messages_.push_back(std::move(json));
}

bool Engine::nextMessage(std::string& out) {
    std::lock_guard<std::mutex> l(mutex_);
    if (messages_.empty()) return false;
    out = std::move(messages_.front());
    messages_.pop_front();
    return true;
}

// ------------------------------------------------------------- applications

namespace {

size_t blockSize(int rate) { return rate >= 1500000 ? 65536 : 32768; }      // about 30 ms

class RadioRunner : public Runner {
public:
    explicit RadioRunner(Tape* tape) : tape_(tape) {}

    void run(Context& c) override {
        const size_t block = blockSize(c.rate());
        std::vector<cf> iq(block), past(tape_ ? block : 0);
        std::vector<float> audio;
        if (tape_) tape_->begin(c.rate(), block);
        bool live = true;                                                   // what was heard last
        double silence = 0;
        Spectrum spectrum(kBins, 0.5f, 24);
        Settings cur = c.settings();
        Demodulator demod(c.rate(), cur.mode, 0, cur.bandwidthHz);
        std::optional<Rds> rds;
        double lastCenter = 0, center = 0;
        while (c.read(iq.data(), block, &center)) {
            const Settings s = c.settings();
            if (center != lastCenter) spectrum.reset();                     // do not average two bands
            lastCenter = center;
            const float* db = spectrum.process(iq.data(), block).data();
            c.line(center, c.rate(), db, kBins);
            const cf* heard = iq.data();
            double at = center;
            if (tape_) {
                tape_->write(iq.data(), db, center, c.now(), s);
                bool jumped = false;
                const Tape::Now now = tape_->read(past.data(), &at, &jumped);
                const bool away = now == Tape::Now::Block && std::fabs(s.vfoHz - at) > c.rate() / 2.0;       // not in the band of then
                if (now == Tape::Now::Wait || away) {
                    silence += static_cast<double>(block) * kAudioRate / c.rate();
                    audio.assign(2 * static_cast<size_t>(silence), 0);
                    silence -= std::floor(silence);
                    c.audio(audio.data(), audio.size() / 2);
                    if (away) c.signal(-130, false, false);
                    live = false;
                    continue;
                }
                if (jumped || live != (now == Tape::Now::Live)) demod.configure(s.mode, s.bandwidthHz), rds.reset();
                live = now == Tape::Now::Live;
                if (!live) heard = past.data();
            }
            if (s.mode != cur.mode || s.bandwidthHz != cur.bandwidthHz) demod.configure(s.mode, s.bandwidthHz), rds.reset();
            if (s.vfoHz != cur.vfoHz) rds.reset();
            cur = s;
            demod.setOffset(s.vfoHz - at);
            demod.setSquelch(s.squelchOn, s.squelchDb);
            demod.setDeemphasis(s.deemphasisUs);
            demod.process(heard, block, audio);
            if (s.mode == Mode::WFM && demod.multiplexRate() >= 125000) {
                if (!rds) rds.emplace(demod.multiplexRate());
                rds->process(demod.multiplex().data(), demod.multiplex().size());
                if (rds->changed()) c.message(rds->json());
            }
            c.audio(audio.data(), audio.size() / 2);
            c.signal(demod.levelDb(), s.mode == Mode::WFM && demod.stereo(), demod.squelchOpen());
        }
        if (tape_) tape_->end();
    }

private:
    Tape* tape_;
};

class DecoderRunner : public Runner {
public:
    explicit DecoderRunner(std::unique_ptr<Decoder> d) : decoder_(std::move(d)) {}

    void run(Context& c) override {
        const size_t block = blockSize(c.rate());
        std::vector<cf> iq(block);
        Spectrum spectrum(kBins, 0.5f, 12);
        DecoderOutput out;
        Resampler<float> up(lowpassTaps(8000 * 6, 3400, 4600), 6, 1);       // 8 -> 48 kHz
        std::vector<float> audio, stereo;
        std::string key, value;
        double center = c.center();
        CallRecorder calls([&c](std::string m) { c.message(std::move(m)); });
        auto settings = [&] {
            while (c.command(key, value)) {
                if (key == "calls_dir") calls.setDir(value);
                else decoder_->set(key, value);
            }
        };
        settings();
        decoder_->configure(center, c.rate());
        double tuned = center;
        while (c.read(iq.data(), block, &center)) {
            settings();
            if (center != tuned) {
                decoder_->configure(center, c.rate());
                spectrum.reset();
                tuned = center;
            }
            decoder_->process(iq.data(), block, c.now(), out);
            for (std::string& m : out.messages) c.message(std::move(m));
            for (const Clip& x : out.clips) calls.add(x);
            if (!out.audio.empty()) {
                up.process(out.audio.data(), out.audio.size(), audio);
                stereo.resize(audio.size() * 2);
                for (size_t i = 0; i < audio.size(); ++i) stereo[2 * i] = stereo[2 * i + 1] = audio[i];
                c.audio(stereo.data(), audio.size());
            } else if (decoder_->sounds()) {
                c.audio(nullptr, 0);
            }
            out.clear();
            c.line(center, c.rate(), spectrum.process(iq.data(), block).data(), kBins);
        }
    }

private:
    std::unique_ptr<Decoder> decoder_;
};

}  // namespace

std::unique_ptr<Runner> makeRadioRunner(Tape* tape) { return std::make_unique<RadioRunner>(tape); }
std::unique_ptr<Runner> makeDecoderRunner(std::unique_ptr<Decoder> d) { return std::make_unique<DecoderRunner>(std::move(d)); }

}  // namespace sdr
