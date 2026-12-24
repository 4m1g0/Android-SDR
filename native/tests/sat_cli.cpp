// Test program of the satellite decoder:
//   sat_cli <iq.c64 | iq.cu8> <fs> <center_hz> <block,block,...> [audio.f32] [key=value ...] [doppler:<file>] [again:<seconds>]
// doppler: lines "<seconds> <hz>", each one set at that moment.  again: configure() is called there and 5 ms of signal are lost.
// Prints every JSON message on a line, then "#load <CPU seconds per second of signal> <peak memory in MB> <seconds that finish took>".
// Time starts at 1000000000.
#include <cstdio>
#include <cstring>
#include <ctime>

#include "sat.h"

static double cpu() { return static_cast<double>(clock()) / CLOCKS_PER_SEC; }

int main(int argc, char** argv) {
    if (argc < 5) return 2;
    FILE* f = fopen(argv[1], "rb");
    if (!f) return 3;
    const bool bytes = strstr(argv[1], ".cu8");
    const double fs = atof(argv[2]), center = atof(argv[3]);
    std::vector<size_t> sizes;
    for (char* p = strtok(argv[4], ","); p; p = strtok(nullptr, ",")) sizes.push_back(strtoul(p, nullptr, 10));
    auto d = sdr::makeSatDecoder();
    FILE* audio = nullptr;
    std::vector<std::pair<double, std::string>> events;            // time, shift ("" = configure)
    for (int i = 5; i < argc; ++i) {
        if (!strncmp(argv[i], "again:", 6)) {
            events.emplace_back(atof(argv[i] + 6), "");
        } else if (!strncmp(argv[i], "doppler:", 8)) {
            FILE* t = fopen(argv[i] + 8, "r");
            char hz[64];
            for (double at; t && fscanf(t, "%lf %63s", &at, hz) == 2;) events.emplace_back(at, hz);
            if (t) fclose(t);
        } else if (char* e = strchr(argv[i], '=')) {
            if (!d->set(std::string(argv[i], e), e + 1)) return fprintf(stderr, "rejected: %s\n", argv[i]), 4;
        } else {
            audio = fopen(argv[i], "wb");
        }
    }
    std::stable_sort(events.begin(), events.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    d->configure(center, fs);
    sdr::DecoderOutput out;
    std::vector<sdr::cf> iq;
    std::vector<uint8_t> raw;
    const auto show = [&] {
        for (const std::string& m : out.messages) puts(m.c_str());
        if (audio) fwrite(out.audio.data(), sizeof(float), out.audio.size(), audio);
        out.clear();
    };
    const auto read = [&](size_t n) {
        iq.resize(n);
        if (!bytes) return fread(iq.data(), sizeof(sdr::cf), n, f);
        raw.resize(2 * n);
        const size_t got = fread(raw.data(), 2, n, f);
        for (size_t i = 0; i < got; ++i) iq[i] = {(static_cast<float>(raw[2 * i]) - 127.5f) / 127.5f, (static_cast<float>(raw[2 * i + 1]) - 127.5f) / 127.5f};
        return got;
    };
    int64_t pos = 0;
    size_t next = 0;
    const double t0 = cpu();
    for (size_t k = 0;; ++k) {
        while (next < events.size() && static_cast<int64_t>(events[next].first * fs) <= pos) {
            const std::string& hz = events[next++].second;
            if (!hz.empty()) {
                if (!d->set("doppler_hz", hz)) return 4;
                continue;
            }
            pos += static_cast<int64_t>(read(static_cast<size_t>(fs * 0.005)));
            d->configure(center, fs);
        }
        size_t want = sizes[k % sizes.size()];
        if (next < events.size()) want = std::min(want, static_cast<size_t>(static_cast<int64_t>(events[next].first * fs) - pos));
        const size_t n = read(want);
        if (!n) break;
        pos += static_cast<int64_t>(n);
        d->process(iq.data(), n, 1e9 + static_cast<double>(pos) / fs, out);
        show();
    }
    const double t1 = cpu();
    if (!d->set("finish", "1")) return 4;
    for (bool more = true; more;) {
        d->process(nullptr, 0, 1e9 + static_cast<double>(pos) / fs, out);
        for (const std::string& m : out.messages) more = more && m.find("\"finished\"") == std::string::npos;
        show();
    }
    double peak = 0;                                // getrusage() would count the memory of who started this
    if (FILE* p = fopen("/proc/self/status", "r")) {
        for (char line[256]; fgets(line, sizeof line, p);)
            if (!strncmp(line, "VmHWM:", 6)) peak = atof(line + 6) / 1024;
        fclose(p);
    }
    printf("#load %.4f %.1f %.2f\n", (t1 - t0) / (static_cast<double>(pos) / fs), peak, cpu() - t1);
    if (audio) fclose(audio);
    fclose(f);
    return 0;
}
