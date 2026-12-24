// Test program of the ADS-B decoder: see decoder_cli.h, or
//   adsb_cli frames <iq.c64> <block,block,...>          one line per accepted frame: hexadecimal, corrected bits, time
#include "adsb.h"
#include "decoder_cli.h"

int main(int argc, char** argv) {
    if (argc != 4 || strcmp(argv[1], "frames")) return decoderMain(sdr::makeAdsbDecoder(), argc, argv);
    FILE* f = fopen(argv[2], "rb");
    if (!f) return 3;
    std::vector<size_t> sizes;
    for (char* p = strtok(argv[3], ","); p; p = strtok(nullptr, ",")) sizes.push_back(strtoul(p, nullptr, 10));
    sdr::adsb::Receiver rx;
    std::vector<sdr::adsb::Frame> out;
    std::vector<sdr::cf> iq;
    double total = 0;
    for (size_t k = 0;; ++k) {
        iq.resize(sizes[k % sizes.size()]);
        const size_t n = fread(iq.data(), sizeof(sdr::cf), iq.size(), f);
        if (!n) break;
        total += static_cast<double>(n) / sdr::adsb::kRate;
        rx.process(iq.data(), n, total, out);
    }
    for (const auto& x : out) {
        for (int i = 0; i < x.bytes; ++i) printf("%02X", x.msg[i]);
        printf(" %d %.6f\n", x.corrected, x.t);
    }
    fclose(f);
}
