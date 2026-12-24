// Test program of the LoRa decoder: see decoder_cli.h, or one of these, that read lines on stdin and print one line each:
//   lora_cli aes                 "cmac|ctr|ecb <key> <counter or -> <data or ->"         -> hexadecimal
//   lora_cli symbols             "<sf> <ldro> <length,cr,crc or -> <symbol,symbol,...>"  -> decoded block, or null
//   lora_cli lorawan <keys>      "<frequency> <sf> <bw> <frame>"                         -> parsed frame, or null
//   lora_cli mesh <keys>         "<frame>"                                               -> the same
//   lora_cli query <iq> <fs> ... as in decoder_cli.h; when it has ended, "<what> <args>" of sdr::lora::query ("|" = new line) -> its answer, and a line
//                                with the bytes of the picture in hexadecimal
//   lora_cli plans                                                                       (no input) the channel plans
#include <algorithm>
#include <iostream>
#include <sstream>

#include "decoder_cli.h"
#include "json.h"
#include "lora.h"
#include "lora_debug.h"

using namespace sdr::lora;

static std::string symbols(std::istringstream& in) {
    int sf = 0, ldro = 0;
    std::string imp, list;
    in >> sf >> ldro >> imp >> list;
    std::vector<int> s;
    std::istringstream items(list);
    for (std::string v; std::getline(items, v, ',');) s.push_back(std::stoi(v));
    std::optional<Implicit> i;
    if (imp != "-") {
        int crc = 0;
        i.emplace();
        sscanf(imp.c_str(), "%d,%d,%d", &i->length, &i->cr, &crc);
        i->crc = crc;
    }
    const auto c = decodeSymbols(s, sf, ldro, i);
    if (!c) return "null";
    sdr::Json j;
    j.add("header_ok", c->headerOk).add("length", c->length).add("cr", c->cr).add("crc_present", c->crcPresent).add("truncated", c->truncated);
    c->crcOk ? j.add("crc_ok", *c->crcOk) : j.null("crc_ok");
    return j.add("corrected", c->corrected).add("uncorrectable", c->uncorrectable).add("n_symbols", c->symbols).add("payload_hex", toHex(c->payload)).str();
}

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "", keys = argc > 2 ? argv[2] : "";
    if (mode == "plans") {
        for (const Plan& p : plans()) {
            printf("%s|%s|", p.id.c_str(), p.name.c_str());
            for (double f : p.channels) printf("%.0f ", f);
            puts("");
        }
        return 0;
    }
    if (mode == "query") {
        if (const int r = argc > 2 && std::string(argv[2]) == "-" ? 0 : decoderMain(sdr::makeLoraDecoder(), argc - 1, argv + 1)) return r;
        for (std::string line; std::getline(std::cin, line);) {
            const size_t cut = std::min(line.find(' '), line.size());
            std::string args = line.substr(std::min(cut + 1, line.size()));
            std::replace(args.begin(), args.end(), '|', '\n');
            const std::string out = query(line.substr(0, cut), args);
            const size_t end = std::min(out.find('\n'), out.size());
            puts(out.substr(0, end).c_str());
            puts(toHex(reinterpret_cast<const uint8_t*>(out.data()) + std::min(end + 1, out.size()), out.size() - std::min(end + 1, out.size())).c_str());
        }
        return 0;
    }
    if (mode != "aes" && mode != "symbols" && mode != "lorawan" && mode != "mesh") return decoderMain(sdr::makeLoraDecoder(), argc, argv);
    LoraWan wan;
    Meshtastic mesh;
    if ((mode == "lorawan" && !wan.setKeys(keys)) || (mode == "mesh" && !mesh.setKeys(keys))) return 4;
    for (std::string line; std::getline(std::cin, line);) {
        std::istringstream in(line);
        std::string a, b, c, d, out = "null";
        if (mode == "symbols") {
            out = symbols(in);
        } else if (mode == "aes") {
            in >> a >> b >> c >> d;
            const Bytes key = *fromHex(b), data = d == "-" ? Bytes{} : *fromHex(d);
            Block iv{};
            if (c != "-") std::copy_n(fromHex(c)->begin(), 16, iv.begin());
            const Block m = a == "cmac" ? aesCmac(key, data) : Block{};
            out = a == "cmac" ? toHex(m.data(), 16) : toHex(a == "ctr" ? aesCtr(key, iv, data) : aesEcb(key, data));
        } else if (mode == "lorawan") {
            double f = 0;
            int sf = 0, bw = 0;
            in >> f >> sf >> bw >> a;
            if (const auto n = wan.parse(*fromHex(a), f, sf, bw)) out = n->json();
        } else {
            in >> a;
            if (const auto n = mesh.parse(*fromHex(a))) out = n->json();
        }
        puts(out.c_str());
    }
    return 0;
}
