#pragma once
#include "engine.h"

// HackRF One, Pro and compatible, opened by Android: `fd` comes from UsbDeviceConnection, which must stay open until the source is destroyed.
std::unique_ptr<sdr::Source> makeHackrfSource(int fd, int gainTenthsDb, int ppm, bool bias);
