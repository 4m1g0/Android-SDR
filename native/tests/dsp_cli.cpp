// Runs the C++ DSP on a complex64 file, for tests/compare.py and for timing.
//   dsp_cli demod <iq> <out.f32> <fs> <mode 0-4> <offset> <bw> <block>     dsp_cli spectrum <iq> <out.f32> <fs> <nbins> <block>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "dsp.h"

int main(int argc, char** argv) {
    if (argc < 7) return 2;
    FILE* f = fopen(argv[2], "rb");
    if (!f) return 3;
    fseek(f, 0, SEEK_END);
    std::vector<sdr::cf> iq(static_cast<size_t>(ftell(f)) / sizeof(sdr::cf));
    rewind(f);
    if (fread(iq.data(), sizeof(sdr::cf), iq.size(), f) != iq.size()) return 3;
    fclose(f);
    FILE* o = fopen(argv[3], "wb");
    if (!o) return 3;
    const double fs = atof(argv[4]);
    const size_t block = strtoul(argv[argc - 1], nullptr, 10);
    const bool demod = !strcmp(argv[1], "demod");
    if (demod && argc != 9) return 2;
    sdr::Demodulator d(fs, demod ? static_cast<sdr::Mode>(atoi(argv[5])) : sdr::Mode::NFM, demod ? atof(argv[6]) : 0, demod ? atof(argv[7]) : 0);
    sdr::Spectrum s(demod ? 16 : atoi(argv[5]));
    std::vector<float> audio;
    const auto t0 = std::chrono::steady_clock::now();
    for (size_t a = 0; a < iq.size(); a += block) {
        const size_t n = std::min(block, iq.size() - a);
        if (demod) d.process(&iq[a], n, audio);
        const std::vector<float>& r = demod ? audio : s.process(&iq[a], n);
        fwrite(r.data(), sizeof(float), r.size(), o);
    }
    const double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    fclose(o);
    printf("%.4f %.2f %d\n", dt / (static_cast<double>(iq.size()) / fs), d.levelDb(), d.stereo());      // load, level, stereo
}
