// Test program of the APRS decoder: see decoder_cli.h, or
//   aprs_cli parse                  lines "<destination> <information field in hex>" on stdin -> the parsed fields as JSON
//   aprs_cli frames                 lines of an AX.25 frame in hex -> its monitor text and path as JSON, or null
//   aprs_cli net <oldest>           lines of APRS-IS in hex, one per second from 1000 s -> the list of stations heard since <oldest>
//   aprs_cli afsk <audio.f32>       audio at 48 kS/s -> one line per frame: variant and frame in hex
#include <iostream>

#include "aprs.h"
#include "decoder_cli.h"
#include "json.h"

using namespace sdr;

static std::string unhex(const std::string& h) {
    std::string o;
    for (size_t i = 0; i + 1 < h.size(); i += 2) o += static_cast<char>(strtol(h.substr(i, 2).c_str(), nullptr, 16));
    return o;
}

int main(int argc, char** argv) {
    const std::string what = argc > 1 ? argv[1] : "";
    if (what == "parse" || what == "frames") {
        for (std::string line; std::getline(std::cin, line);) {
            if (what == "parse") {
                const size_t i = line.find(' ');
                puts(aprs::parse(line.substr(0, i), unhex(line.substr(i + 1))).json().c_str());
            } else if (const auto f = aprs::parseFrame(unhex(line))) {
                puts(Json().add("text", aprs::monitorText(*f)).add("src", f->src).add("dst", f->dst).add("path", aprs::pathText(f->path)).str().c_str());
            } else {
                puts("null");
            }
        }
        return 0;
    }
    if (what == "net" && argc == 3) {
        aprs::Stations s;
        s.setHome(LatLon{40.4168, -3.7038});
        double t = 1000;
        for (std::string line; std::getline(std::cin, line);) s.line(unhex(line), t++);
        s.prune(atof(argv[2]));
        puts(s.list(t).c_str());
        return 0;
    }
    if (what == "afsk" && argc == 3) {
        FILE* f = fopen(argv[2], "rb");
        if (!f) return 3;
        aprs::Afsk d;
        std::vector<aprs::Frame> out;
        std::vector<float> a(2400);
        while (size_t n = fread(a.data(), sizeof(float), 2400, f)) {
            a.resize(n);
            d.process(a, out);
            a.resize(2400);
        }
        fclose(f);
        for (const auto& r : out) {
            printf("%c ", r.variant);
            for (unsigned char c : r.data) printf("%02x", c);
            puts("");
        }
        return 0;
    }
    return decoderMain(makeAprsDecoder(), argc, argv);
}
