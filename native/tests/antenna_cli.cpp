// Test program of the antennas application.
//   antenna_cli info
//   antenna_cli batch           lines on stdin: design|station <TAB> type <TAB> Hz <TAB> tune 0/1 <TAB> name=value;name=value
//                               -> "<ms> <JSON>" per line (station ignores type, Hz and tune)
//   antenna_cli level <iq.c64> <fs> <center_hz> <block> [key=value ...]          see decoder_cli.h
#include <algorithm>
#include <chrono>
#include <iostream>

#include "antenna.h"
#include "decoder_cli.h"

int main(int argc, char** argv) {
    const std::string what = argc > 1 ? argv[1] : "";
    if (what == "info") return puts(sdr::antenna::infoJson().c_str()) < 0;
    if (what == "level") return decoderMain(sdr::makeLevelDecoder(), argc - 1, argv + 1);
    if (what != "batch") return 2;
    for (std::string line; std::getline(std::cin, line);) {
        std::vector<std::string> v(1);
        for (char c : line) {
            if (c == '\t') v.emplace_back();
            else v.back().push_back(c);
        }
        v.resize(5);
        std::replace(v[4].begin(), v[4].end(), ';', '\n');
        const auto t0 = std::chrono::steady_clock::now();
        const std::string r = v[0] == "station" ? sdr::antenna::stationJson(v[4]) : sdr::antenna::designJson(v[1], atof(v[2].c_str()), v[4], v[3] == "1");
        printf("%.1f %s\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), r.c_str());
    }
    return 0;
}
