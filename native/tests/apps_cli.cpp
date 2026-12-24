// Analyzer and scanner kernels on files, for tests/compare_apps.py.
//   spectrum <iq.c64> <fs> <fft>                        -> stdout, one value per line
//   track <lines.f32> <nbins> <start> <bin> <averages>  -> signals after all the sweeps (one per second)
//   plan <start> <stop> <bin> <fs> <cover>              -> plan
//   windows <fs>  (stdin: freq mode bw per line)        -> centre and number of channels of each window
//   meter <iq.c64> <fs> (stdin: offset bw)              -> SNR and level
#include <cstring>

#include "scanner.h"

template <class T>
static std::vector<T> load(const char* p) {
    FILE* f = fopen(p, "rb");
    if (!f) exit(3);
    fseek(f, 0, SEEK_END);
    std::vector<T> v(static_cast<size_t>(ftell(f)) / sizeof(T));
    rewind(f);
    if (fread(static_cast<void*>(v.data()), sizeof(T), v.size(), f) != v.size()) exit(3);
    fclose(f);
    return v;
}

int main(int argc, char** argv) {
    using namespace sdr;
    const std::string what = argc > 1 ? argv[1] : "";
    if (what == "spectrum") {
        const auto iq = load<cf>(argv[2]);
        StepAnalyzer a(atoi(argv[4]), atoi(argv[4]) * 3 / 4);
        for (float v : a.process(iq.data(), iq.size())) printf("%.4f\n", v);
    } else if (what == "track") {
        const auto x = load<float>(argv[2]);
        const size_t nb = strtoul(argv[3], nullptr, 10);
        NoiseFloor nf(atof(argv[6]));
        ActivityTracker t(atof(argv[4]), atof(argv[5]));
        for (size_t s = 0; s * nb < x.size(); ++s) {
            const std::vector<float> db(x.begin() + static_cast<long>(s * nb), x.begin() + static_cast<long>((s + 1) * nb));
            nf.update(db, t.sweeps() ? &t.active() : nullptr);
            t.update(db, nf, static_cast<double>(s));
        }
        for (const auto& [id, s] : t.signals())
            if (s.confirmed) printf("%.1f %.1f %.1f %.1f %d %d\n", s.freq, s.bw, s.peak, s.snr, s.hits, t.isActive(s));
    } else if (what == "plan") {
        const SweepPlan p(atof(argv[2]), atof(argv[3]), atof(argv[4]), atof(argv[5]), atoi(argv[6]));
        printf("%d %d %d %d %d %.3f\n", p.fftSize, p.nbins, p.usable, p.hop, p.steps, p.centre(p.steps - 1));
    } else if (what == "windows" || what == "meter") {
        const bool win = what == "windows";
        std::vector<Channel> ch;
        double a, b, m = 1;
        while (win ? scanf("%lf %lf %lf", &a, &m, &b) == 3 : scanf("%lf %lf", &a, &b) == 2) ch.push_back({std::llround(a), static_cast<Mode>(static_cast<int>(m)), b, false});
        if (win) {
            for (const Window& w : planWindows(ch, atof(argv[2]))) printf("%.1f %zu\n", w.center, w.channels.size());
        } else {
            const auto iq = load<cf>(argv[2]);
            ChannelMeter meter(atof(argv[3]));
            std::vector<float> snr, level;
            meter.measure(iq.data(), iq.size(), 0, ch, snr, level);
            for (size_t i = 0; i < ch.size(); ++i) printf("%.3f %.3f\n", snr[i], level[i]);
        }
    } else {
        return 2;
    }
}
