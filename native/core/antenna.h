// Antennas application: designer with simulation, station calculator and level meter of the field test.
// Port of websdr/apps/antennas (web-sdr, GPL-3.0-or-later); its docs/antennas.md explains the models and their limits.
#pragma once
#include <memory>
#include <string>

#include "decoder.h"

namespace sdr::antenna {

// The three can be called from any thread, also at the same time; they do not throw.  Parameters are "name=value\n" lines; a missing or
// empty one takes its default, unknown names are ignored.  What is not valid gives {"error": text}.
std::string infoJson();                             // types with their parameters, band presets, cables, connectors, noise, station fields
// params also accepts "preset=<id>" (suitability for that band).  tune: adjusts the length (and the tap) for resonance.
std::string designJson(const std::string& type, double freqHz, const std::string& params, bool tune);
std::string stationJson(const std::string& params);

}  // namespace sdr::antenna

namespace sdr {

// Level of a channel: message "level" 5 times a second, and "measured" when a measurement ends.  set() keys:
//   channel_hz     absolute frequency; keep it away from the centre (web-sdr tunes 200 kHz above) because of the DC spike
//   bandwidth_hz   5000 to 250000, default 30000
//   kind           steady | bursts, for the next measurement
//   measure        steady: seconds to average, 0.4 to 30; bursts: longest wait for 3 bursts, 1 to 300; 0 cancels
std::unique_ptr<Decoder> makeLevelDecoder();

}  // namespace sdr
