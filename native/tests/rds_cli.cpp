// RDS from a float32 multiplex, for tests/compare_rds.py.   rds_cli <mpx> <rate> <block>
// Prints each change with its time, and the CPU load.
#include <chrono>
#include <cstdio>
#include <cstdlib>

#include "rds.h"

int main(int argc, char** argv) {
    if (argc != 4) return 2;
    FILE* f = fopen(argv[1], "rb");
    if (!f) return 3;
    const double rate = atof(argv[2]);
    std::vector<float> x(strtoul(argv[3], nullptr, 10));
    sdr::Rds rds(rate);
    double total = 0, busy = 0;
    while (const size_t n = fread(x.data(), 4, x.size(), f)) {
        const auto t = std::chrono::steady_clock::now();
        rds.process(x.data(), n);
        busy += std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
        total += static_cast<double>(n) / rate;
        if (rds.changed()) printf("%.2f %s\n", total, rds.json().c_str());
    }
    fclose(f);
    printf("%.4f %s\n", busy / total, rds.json().c_str());
}
