// Satellites: images of NOAA (APT), of the ISS (SSTV) and of Meteor-M (LRPT), and the orbits in sat_orbit.h.
// Port of websdr/apps/sat (web-sdr, GPL-3.0-or-later).
//
// Settings: mode = apt | sstv | lrpt; channel_hz = nominal frequency; doppler_hz = shift now (followed within one second without a jump);
// sstv_mode = auto | Robot36 | ...; lrpt_modulation = auto | qpsk | oqpsk; lrpt_diff = auto | none | nrzm | symbol; lrpt_symbol_rate = 72000;
// lrpt_apids = 1 | 0 (one more image per channel at the end); finish = 1: closes the image being received.
// The images that finish leaves come out little by little in the next calls of process(), that can be empty (nullptr, 0), until "finished".
#pragma once
#include "decoder.h"
#include "sat_orbit.h"

namespace sdr {

std::unique_ptr<Decoder> makeSatDecoder();

}  // namespace sdr
