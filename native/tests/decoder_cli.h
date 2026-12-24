// Shared main of the decoder tests: decoder_main(make, argc, argv).
//   <prog> <iq.c64> <fs> <center_hz> <block> [audio.f32] [key=value ...]
// Prints every JSON message on a line, then "#load <CPU seconds per second of signal>".  Time starts at 1000000000.
#pragma once
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "decoder.h"

inline int decoderMain(std::unique_ptr<sdr::Decoder> d, int argc, char** argv) {
    if (argc < 5) return 2;
    FILE* f = fopen(argv[1], "rb");
    if (!f) return 3;
    const double fs = atof(argv[2]), center = atof(argv[3]);
    const size_t block = strtoul(argv[4], nullptr, 10);
    FILE* audio = nullptr;
    for (int i = 5; i < argc; ++i) {
        if (char* e = strchr(argv[i], '=')) {
            if (!d->set(std::string(argv[i], e), e + 1)) return fprintf(stderr, "rejected: %s\n", argv[i]), 4;
        } else {
            audio = fopen(argv[i], "wb");
        }
    }
    d->configure(center, fs);
    std::vector<sdr::cf> iq(block);
    sdr::DecoderOutput out;
    double total = 0;
    const clock_t t0 = clock();
    while (size_t n = fread(iq.data(), sizeof(sdr::cf), block, f)) {
        total += static_cast<double>(n) / fs;
        d->process(iq.data(), n, 1e9 + total, out);
        for (const std::string& m : out.messages) puts(m.c_str());
        if (audio) fwrite(out.audio.data(), sizeof(float), out.audio.size(), audio);
        out.clear();
    }
    printf("#load %.4f\n", static_cast<double>(clock() - t0) / CLOCKS_PER_SEC / total);
    if (audio) fclose(audio);
    fclose(f);
    return 0;
}
