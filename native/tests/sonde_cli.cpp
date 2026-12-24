// Test program of the radiosonde decoder: see decoder_cli.h, or
//   sonde_cli frames <iq.c64> <fs> <center_hz> <block,block,...> [manual_hz]     one JSON per decoded frame, then "# <load> <channels>"
//   sonde_cli decode                lines "rs41|m10|imet <frame in hex>" on stdin (one calibration table for all) -> JSON or null
//   sonde_cli rs                    lines "<word of 255 bytes in hex> <erasure,erasure,...>" -> corrected word and bytes changed, or null
//   sonde_cli track <lat,lon,alt|-> lines "now type serial ecc t lat lon alt speed course climb" (- = not told) -> the final list
#include <iostream>
#include <sstream>

#include "decoder_cli.h"
#include "json.h"
#include "sonde.h"

using namespace sdr;
using namespace sdr::sonde;

static Bytes unhex(const std::string& h) {
    Bytes o;
    for (size_t i = 0; i + 1 < h.size(); i += 2) o.push_back(static_cast<uint8_t>(strtol(h.substr(i, 2).c_str(), nullptr, 16)));
    return o;
}

static std::string json(const Telemetry& m) {
    Json j;
    const auto num = [&](const char* key, const std::optional<double>& v) {
        if (v) j.add(key, *v, 7);
    };
    j.add("type", m.type).add("subtype", m.subtype).add("serial", m.serial).add("ecc", m.ecc);
    if (m.frame >= 0) j.add("frame", m.frame);
    if (m.sats >= 0) j.add("sats", m.sats);
    if (m.firmware >= 0) j.add("firmware", m.firmware);
    if (m.burstTimer != -2) m.burstTimer < 0 ? j.null("burst_timer") : j.add("burst_timer", m.burstTimer);
    num("t", m.t), num("lat", m.lat), num("lon", m.lon), num("alt", m.alt), num("speed", m.speed), num("course", m.course), num("climb", m.climb);
    num("temp", m.temp), num("humidity", m.humidity), num("pressure", m.pressure), num("battery", m.battery), num("tx_freq", m.txFreq);
    if (!m.xdata.empty()) j.add("xdata", m.xdata);
    if (!m.clock.empty()) j.add("clock", m.clock);
    if (m.encrypted) j.add("encrypted", true);
    if (m.freq > 0) j.add("freq", m.freq, 1).add("level_db", m.level, 2);
    num("snr_db", m.snr);
    return j.str();
}

static int frames(int argc, char** argv) {
    FILE* f = fopen(argv[2], "rb");
    if (!f) return 3;
    const double fs = atof(argv[3]);
    std::vector<size_t> sizes;
    for (char* p = strtok(argv[5], ","); p; p = strtok(nullptr, ",")) sizes.push_back(strtoul(p, nullptr, 10));
    Calibrations cal;
    const bool manual = argc > 6;
    Receiver rx(atof(argv[4]), fs, cal, !manual || atof(argv[6]) < 0, manual ? std::optional<double>(std::fabs(atof(argv[6]))) : std::nullopt);
    std::vector<cf> iq;
    double total = 0;
    const clock_t t0 = clock();
    for (size_t k = 0;; ++k) {
        iq.resize(sizes[k % sizes.size()]);
        const size_t n = fread(iq.data(), sizeof(cf), iq.size(), f);
        if (!n) break;
        total += static_cast<double>(n) / fs;
        rx.process(iq.data(), n, [](size_t, std::vector<Telemetry>& msgs) {
            for (const Telemetry& m : msgs) puts(json(m).c_str());
        });
    }
    fclose(f);
    const double load = static_cast<double>(clock() - t0) / CLOCKS_PER_SEC / total;
    std::string list;
    for (const ChannelInfo& c : rx.channels()) list += (list.empty() ? "" : ",") + Json().add("freq", c.freq, 0).add("type", c.type).add("serial", c.serial).str();
    printf("# {\"load\":%.4f,\"carriers\":%zu,\"channels\":[%s]}\n", load, rx.carriers(), list.c_str());
    return 0;
}

int main(int argc, char** argv) {
    const std::string what = argc > 1 ? argv[1] : "";
    if (what == "frames" && argc >= 6) return frames(argc, argv);
    if (what == "decode") {
        Calibrations cal;
        for (std::string line; std::getline(std::cin, line);) {
            const size_t i = line.find(' ');
            const Bytes b = unhex(line.substr(i + 1));
            const std::string kind = line.substr(0, i);
            const std::optional<Telemetry> m = kind == "rs41" ? decodeRs41(b, cal) : kind == "imet" ? decodeImet(b) : decodeM10(b);
            puts(m ? json(*m).c_str() : "null");
        }
        return 0;
    }
    if (what == "rs") {
        for (std::string line; std::getline(std::cin, line);) {
            std::array<uint8_t, 255> w{};
            const Bytes b = unhex(line.substr(0, 510));
            std::copy(b.begin(), b.end(), w.begin());
            std::vector<int> era;
            std::stringstream s(line.substr(510));
            for (std::string e; std::getline(s, e, ',');)
                if (e.size() && e != " ") era.push_back(atoi(e.c_str()));
            const auto r = rsDecode(w, era);
            if (r)
                for (uint8_t c : r->word) printf("%02x", c);
            r ? printf(" %d\n", r->changed) : puts("null");
        }
        return 0;
    }
    if (what == "track" && argc == 3) {
        Tracker t;
        Place home;
        if (sscanf(argv[2], "%lf,%lf,%lf", &home.lat, &home.lon, &home.alt) == 3) t.home = home;
        double now = 0;
        for (std::string line; std::getline(std::cin, line);) {
            std::istringstream s(line);
            std::string v[11];
            for (std::string& x : v) s >> x;
            const auto num = [&](int i) { return v[i] == "-" ? std::nullopt : std::optional<double>(atof(v[i].c_str())); };
            now = atof(v[0].c_str());
            Telemetry m;
            m.type = v[1], m.serial = v[2], m.ecc = atoi(v[3].c_str());
            m.t = num(4), m.lat = num(5), m.lon = num(6), m.alt = num(7), m.speed = num(8), m.course = num(9), m.climb = num(10);
            t.update(m, now);
        }
        t.expire(now);
        puts(t.list(now).c_str());
        return 0;
    }
    return decoderMain(makeSondeDecoder(), argc, argv);
}
