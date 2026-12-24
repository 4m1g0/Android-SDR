#pragma once
#include "engine.h"

// RTL-SDR opened by Android: `fd` comes from UsbDeviceConnection, which must stay open until the source is destroyed.
std::unique_ptr<sdr::Source> makeRtlSource(int fd, int gainTenthsDb, int ppm, bool bias);
