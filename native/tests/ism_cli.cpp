// Test program of the ISM decoder: see decoder_cli.h, or
//   ism_cli protocols                                               number, enabled by default (0/1), name
//   ism_cli bits                                                    lines "<protocol> {len}hex/{len}hex..." on stdin -> [events] of that decoder
//   ism_cli cycles <iq.c64> <fs> <center_hz> <count>                messages, cycles that differed, growth of the heap (B) and of the RSS (kB)
#include <malloc.h>
#include <iostream>
#include <thread>

#include "decoder_cli.h"
#include "ism.h"
#include "rtl433_compat.h"

extern "C" {
#include "bitbuffer.h"
#include "data.h"
#include "rtl_433_devices.h"
}

// The decoders alone, without pulses and without ism.cpp.
static int bits() {
    r_device* const all[] = {
#define DECL(name) &name,
        DEVICES
#undef DECL
    };
    for (std::string line; std::getline(std::cin, line);) {
        const size_t sp = line.find(' ');
        const int number = atoi(line.c_str());
        if (sp == std::string::npos || number < 1 || number > static_cast<int>(sizeof all / sizeof *all)) return 2;
        r_device* d = all[number - 1]->create_fn ? all[number - 1]->create_fn(nullptr) : new r_device(*all[number - 1]);
        std::string events;
        d->output_ctx = &events;
        d->verbose = 0;
        d->log_fn = [](r_device*, int, data_t* data) { data_free(data); };
        d->output_fn = [](r_device* dev, data_t* data) {
            static char b[65536];
            data_print_jsons(data, b, sizeof b);
            auto& e = *static_cast<std::string*>(dev->output_ctx);
            e += (e.empty() ? "" : ",") + std::string(b);
            data_free(data);
        };
        static bitbuffer_t bb;
        bitbuffer_parse(&bb, line.c_str() + sp + 1);
        d->decode_fn(d, &bb);
        printf("[%s]\n", events.c_str());
    }
    return 0;
}

static long rssKb() {
    long pages = 0, rss = 0;
    if (FILE* f = fopen("/proc/self/statm", "r")) {
        if (fscanf(f, "%ld %ld", &pages, &rss) != 2) rss = 0;
        fclose(f);
    }
    return rss * 4;
}

// Creates and destroys a decoder many times, each on its own thread, with signal inside.  Every cycle must say the same.
static int cycles(const char* path, double fs, double center, int count) {
    std::vector<sdr::cf> iq;
    FILE* f = fopen(path, "rb");
    if (!f) return 3;
    iq.resize(size_t(1) << 22);
    iq.resize(fread(iq.data(), sizeof(sdr::cf), iq.size(), f));
    fclose(f);
    std::string first;
    int different = 0;
    size_t heap = 0, messages = 0;
    long rss = 0;
    for (int i = 0; i < count; ++i) {
        std::thread([&] {
            std::string all;
            auto d = sdr::makeIsmDecoder();
            d->set("analyze", "1");
            d->configure(center, fs);
            sdr::DecoderOutput out;
            for (size_t k = 0; k < iq.size(); k += 50000) {
                const size_t n = std::min<size_t>(50000, iq.size() - k);
                d->process(iq.data() + k, n, 1e9 + static_cast<double>(k + n) / fs, out);
            }
            for (const auto& m : out.messages) all += m + "\n";
            messages = out.messages.size();
            if (first.empty()) first = all;
            else different += all != first;
        }).join();
        if (i == 9) heap = mallinfo2().uordblks, rss = rssKb();
    }
    printf("%zu %d %zd %ld\n", messages, different, static_cast<ssize_t>(mallinfo2().uordblks - heap), rssKb() - rss);
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 2 && !strcmp(argv[1], "protocols")) {
        for (const auto& p : sdr::ismProtocols()) printf("%d %d %s\n", p.number, p.byDefault, p.name.c_str());
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "bits")) return bits();
    if (argc == 6 && !strcmp(argv[1], "cycles")) return cycles(argv[2], atof(argv[3]), atof(argv[4]), atoi(argv[5]));
    return decoderMain(sdr::makeIsmDecoder(), argc, argv);
}
