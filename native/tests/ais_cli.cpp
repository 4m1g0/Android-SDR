// Test program of the AIS decoder: see decoder_cli.h, or
//   ais_cli bursts <iq.c64> <fs> <center_hz> <block,block,...>      one line per burst: channel, bits, carrier error, level, SNR, time
//   ais_cli parse                                                   lines of bits on stdin -> the fields as JSON, or null
#include <iostream>

#include "ais.h"
#include "decoder_cli.h"
#include "json.h"

static int parseLines() {
    for (std::string line; std::getline(std::cin, line);) {
        const auto m = sdr::ais::parse(line);
        if (!m) {
            puts("null");
            continue;
        }
        sdr::Json j;
        j.add("type", m->type).add("mmsi", m->mmsi).add("kind", m->kind);
        for (const auto& f : m->fields) j.raw(f.key, f.json);
        std::string lines;
        for (const auto& s : sdr::ais::nmea(line, 'A', 3)) lines += (lines.empty() ? "" : " ") + s;
        puts(j.add("nmea", lines).str().c_str());
    }
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 2 && !strcmp(argv[1], "parse")) return parseLines();
    if (argc != 6 || strcmp(argv[1], "bursts")) return decoderMain(sdr::makeAisDecoder(), argc, argv);
    FILE* f = fopen(argv[2], "rb");
    if (!f) return 3;
    const double fs = atof(argv[3]);
    std::vector<size_t> sizes;
    for (char* p = strtok(argv[5], ","); p; p = strtok(nullptr, ",")) sizes.push_back(strtoul(p, nullptr, 10));
    sdr::ais::Receiver rx(atof(argv[4]), fs);
    std::vector<sdr::ais::Burst> out;
    std::vector<sdr::cf> iq;
    double total = 0;
    const clock_t t0 = clock();
    for (size_t k = 0;; ++k) {
        iq.resize(sizes[k % sizes.size()]);
        const size_t n = fread(iq.data(), sizeof(sdr::cf), iq.size(), f);
        if (!n) break;
        total += static_cast<double>(n) / fs;
        rx.process(iq.data(), n, total, out);
    }
    for (const auto& b : out) printf("%c %s %d %.1f %.1f %.4f\n", b.ch, b.bits.c_str(), b.freqHz, b.levelDb, b.snrDb, b.t);
    printf("# %lld %d %.4f\n", static_cast<long long>(rx.badCrc()), rx.outOfSpan(), static_cast<double>(clock() - t0) / CLOCKS_PER_SEC / total);
    fclose(f);
    return 0;
}
