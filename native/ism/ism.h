// ISM sensors (weather stations, tyre sensors, remotes, meters...): rtl_433 behind the Decoder interface.
#pragma once
#include <memory>
#include <string>
#include <vector>

#include "decoder.h"

namespace sdr {

// Messages:
//   device   {t, model, id, channel, protocol, name, mod, freq_hz, rssi_db, snr_db, key, summary, fields:[[name, value], ...]}
//            id and channel: number, string or null.  t: start of the burst.  Repeats are not sent.
//   unknown  only with analyze=1: {t, mod, freq_hz, rssi_db, snr_db, pulses, duration_ms, guess, short_us, long_us, gap_us, reset_us, sync_us, rows}
//   state    each second of signal: {t, noise_db, level_db, pulses, packages, decoded, repeats, unknown, dropped, protocols, rate, analyze}
// set(): "protocols" = "" (the ones rtl_433 enables by default) or numbers "19,40"; "analyze" = 0 / 1.
// Only one instance may exist at a time: two decoders of rtl_433 have static variables.
std::unique_ptr<Decoder> makeIsmDecoder();

struct IsmProtocol {
    int number;                 // the one of rtl_433 -R
    std::string name;
    bool byDefault;
};
std::vector<IsmProtocol> ismProtocols();

}  // namespace sdr
