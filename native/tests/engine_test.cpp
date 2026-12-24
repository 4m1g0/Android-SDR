// Demo source through the whole engine, while another thread tunes and changes mode.
#include <chrono>
#include <cstdio>
#include <cstdlib>

#include "engine.h"

using namespace std::chrono_literals;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

int main() {
    sdr::Engine e;
    std::string err;
    std::atomic<size_t> frames{0};
    std::atomic<float> peak{0};
    auto sink = [&](const float* a, size_t n) {
        frames += n;
        for (size_t i = 0; i < 2 * n; ++i) peak = std::max(peak.load(), std::fabs(a[i]));
    };
    sdr::Settings s;
    e.apply(s);
    CHECK(e.start(sdr::makeDemoSource(), sdr::makeRadioRunner(), 99.5e6, 2400000, sink, err));
    std::this_thread::sleep_for(1500ms);
    sdr::Status st = e.status();
    printf("WFM level %.1f dB, stereo %d, load %.0f %%, %zu frames, peak %.2f\n", st.levelDb, st.stereo, st.load * 100, frames.load(), peak.load());
    CHECK(st.running && st.stereo && st.levelDb > -15 && st.levelDb < -11);
    CHECK(frames > 65000 && frames < 76000 && peak > 0.1f && peak < 1.0f);

    sdr::Line line;
    int lines = 0;
    while (e.nextLine(line)) ++lines;
    const std::vector<float>& db = line.db;
    const double center = line.center;
    CHECK(lines > 1 && center == 99.5e6);
    auto channelDb = [&](double hz) {
        double p = 0;
        for (int i = 0; i < sdr::kBins; ++i)
            if (std::fabs(center + (i - sdr::kBins / 2) * 2.4e6 / sdr::kBins - hz) < 90e3) p += std::pow(10, db[i] / 10);
        return 10 * std::log10(p);
    };
    printf("channel power: 100.1 MHz %.1f dB, 99.5 MHz %.1f dB, empty %.1f dB\n", channelDb(100.1e6), channelDb(99.5e6), channelDb(100.5e6));
    CHECK(channelDb(100.1e6) > channelDb(99.5e6) + 4 && channelDb(99.5e6) > channelDb(100.5e6) + 15);

    for (int i = 0; i < 40; ++i) {
        CHECK(e.retune(99.5e6 + i * 1e5));
        s.mode = static_cast<sdr::Mode>(i % 5);
        e.apply(s);
        std::this_thread::sleep_for(10ms);
    }
    CHECK(e.retune(145.2e6));
    s.mode = sdr::Mode::NFM;
    s.vfoHz = 145.6e6;
    s.squelchOn = true;
    s.squelchDb = -40;
    e.apply(s);
    std::this_thread::sleep_for(700ms);
    CHECK(!e.status().squelchOpen);
    s.vfoHz = 145.5e6;
    e.apply(s);
    std::this_thread::sleep_for(300ms);
    CHECK(e.status().squelchOpen);
    // Another application on the same source: the analyzer finds the stations.
    e.set("range", "97000000,103000000");
    CHECK(e.launch(sdr::makeSweepRunner(), 99e6, 2400000, err));
    std::string m, last;
    for (int i = 0; i < 30; ++i) {
        std::this_thread::sleep_for(100ms);
        while (e.nextMessage(m))
            if (m.find("\"signals\"") != std::string::npos) last = m;
    }
    printf("%.700s\n", last.c_str());
    int stations = 0;
    for (size_t at = 0; (at = last.find("\"freq_hz\":", at)) != std::string::npos; ++stations) {
        const double f = atof(last.c_str() + (at += 10));
        bool known = false;
        for (double x : {97.7e6, 98.9e6, 99.5e6, 100.1e6, 101.6e6}) known |= std::fabs(f - x) < 25e3;
        CHECK(known);
    }
    CHECK(stations == 5);
    e.stop();
    CHECK(!e.status().running && !e.status().lost);
    CHECK(e.start(sdr::makeDemoSource(), sdr::makeRadioRunner(), 118e6, 1024000, sink, err));
    std::this_thread::sleep_for(200ms);
    CHECK(e.status().running);
    puts("ok");
}
