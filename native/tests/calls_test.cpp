// A decoder and its recorder: <prog> tetra|dmr <iq.c64> <fs> <center_hz> <directory> [audio.f32] [key=value ...]
// engine=1: through the engine, as in the phone; its clock is not the one of the signal, which goes much faster.  Prints the messages; the recordings of the calls stay in the directory.
#include <cstring>

#include "call_recorder.h"
#include "engine.h"

namespace {
class Player : public sdr::Source {
public:
    explicit Player(const char* path) : f_(fopen(path, "rb")) {}
    bool start(double c, int, std::string&) override { return center_ = c, f_ != nullptr; }
    void stop() override {}
    bool read(sdr::cf* out, size_t n, double* c) override { return *c = center_, fread(out, sizeof(sdr::cf), n, f_) == n; }
    bool tune(double c) override { return center_ = c, true; }
    bool setRate(int) override { return true; }
    void setGain(int) override {}
    std::string name() const override { return "tape"; }

private:
    FILE* f_;
    double center_ = 0;
};
}  // namespace

int main(int argc, char** argv) {
    if (argc < 6) return 2;
    FILE* audio = nullptr;
    std::vector<std::pair<std::string, std::string>> settings{{"calls_dir", argv[5]}};
    bool whole = false;
    for (int i = 6; i < argc; ++i) {
        char* eq = strchr(argv[i], '=');
        if (!eq) audio = fopen(argv[i], "wb");
        else if (std::string(argv[i], eq) == "engine") whole = true;
        else settings.emplace_back(std::string(argv[i], eq), eq + 1);
    }
    auto decoder = strcmp(argv[1], "tetra") ? sdr::makeDmrDecoder() : sdr::makeTetraDecoder();
    const int fs = atoi(argv[3]);
    const double center = atof(argv[4]);
    if (whole) {
        sdr::Engine e;
        for (const auto& s : settings) e.set(s.first, s.second);
        std::string error, m;
        auto sink = [&](const float* a, size_t n) { if (audio) fwrite(a, 8, n, audio); };
        if (!e.start(std::make_unique<Player>(argv[2]), sdr::makeDecoderRunner(std::move(decoder)), center, fs, sink, error)) return 3;
        while (e.status().running) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        while (e.nextMessage(m)) puts(m.c_str());
    } else {
        sdr::CallRecorder calls([](std::string m) { puts(m.c_str()); });
        calls.setDir(argv[5]);
        for (size_t i = 1; i < settings.size(); ++i) decoder->set(settings[i].first, settings[i].second);
        decoder->configure(center, fs);
        std::vector<sdr::cf> iq(32768);
        sdr::DecoderOutput out;
        Player p(argv[2]);
        double c = 0, now = 1e9;
        while (p.read(iq.data(), iq.size(), &c)) {
            now += static_cast<double>(iq.size()) / fs;
            decoder->process(iq.data(), iq.size(), now, out);
            for (const std::string& m : out.messages) puts(m.c_str());
            for (const sdr::Clip& x : out.clips) calls.add(x);
            for (float a : out.audio) for (int i = 0; audio && i < 12; ++i) fwrite(&a, 4, 1, audio);      // as long as at 48 kHz stereo
            out.clear();
        }
    }
    if (audio) fclose(audio);
}
