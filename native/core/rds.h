// RDS (EN 62106) from the FM multiplex: port of websdr/apps/fm/rds.py (web-sdr, GPL-3.0-or-later).
#pragma once
#include <deque>
#include <memory>
#include <optional>
#include <string>

#include "dsp.h"

namespace sdr {

class Rds {
public:
    explicit Rds(double mpxRate);                              // at least 125 kHz
    ~Rds();
    void process(const float* mpx, size_t n);                  // 1.0 = 75 kHz of deviation
    bool changed();                                            // since the last call: something of json() worth showing again
    std::string json() const;                                  // {"type":"rds","locked","pi","ps","pty","tp","ta","ms","rt","clock","af","ber"}

private:
    struct State;
    std::unique_ptr<State> s_;
};

}  // namespace sdr
