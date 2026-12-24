// Interface of the applications that decode a signal (ADS-B, AIS, DMR, TETRA).  Plain C++17, no Android and no third-party libraries.
#pragma once
#include <memory>
#include <string>
#include <vector>

#include "dsp.h"

namespace sdr {

// Clear voice of one call since the last block, to be recorded: of every slot, not only the one that is heard.
struct Clip {
    int slot = 0;
    double start = 0;                               // with the slot, says which recording it belongs to (Unix time)
    enum State { More, End, Drop } state = More;    // Drop: it was encrypted after all, nothing of it is kept
    std::string call;                               // JSON object: what is known of the call by now
    std::vector<float> pcm;                         // mono at 8 kHz

    // The one being filled for that recording, new if there is none.
    static Clip& of(std::vector<Clip>& all, int slot, double start) {
        for (Clip& c : all)
            if (c.slot == slot && c.start == start && c.state == More) return c;
        all.emplace_back();
        all.back().slot = slot, all.back().start = start;
        return all.back();
    }
};

struct DecoderOutput {
    std::vector<std::string> messages;              // JSON objects with a "type", like the ones web-sdr sends to its browser
    std::vector<float> audio;                       // mono at 8 kHz, in [-1, 1]; empty if there is none
    std::vector<Clip> clips;
    void clear() {
        messages.clear();
        audio.clear();
        clips.clear();
    }
};

// All the methods are called from one thread (the DSP thread).
class Decoder {
public:
    virtual ~Decoder() = default;
    // Before the first process() and after every retune: drops the state of the signal, keeps what was learnt (tracks, calls).
    virtual void configure(double centerHz, double sampleRate) = 0;
    // One block of any length, |x| <= ~1.  now: Unix time in seconds of the end of the block (never read the clock elsewhere).
    // Appends to out.
    virtual void process(const cf* iq, size_t n, double now, DecoderOutput& out) = 0;
    // Settings that can change while running, e.g. ("home", "40.4,-3.7").  False = unknown or invalid.
    virtual bool set(const std::string& key, const std::string& value) {
        (void)key, (void)value;
        return false;
    }
    // It may give audio: then the output is told about every block without it, to know that there is silence.
    virtual bool sounds() const { return false; }
};

std::unique_ptr<Decoder> makeAdsbDecoder();
std::unique_ptr<Decoder> makeAisDecoder();
std::unique_ptr<Decoder> makeDmrDecoder();
std::unique_ptr<Decoder> makeTetraDecoder();

}  // namespace sdr
