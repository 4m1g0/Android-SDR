// DMR voice: the 72-bit AMBE+2 frames of a burst (port of websdr/apps/dmr/voice.py) and the vocoder, mbelib 1.3.0.
#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace sdr::dmr {

constexpr int kVoiceRate = 8000, kVoiceFrame = 160;         // samples of 20 ms

using VoiceFrames = std::array<std::array<uint8_t, 96>, 3>; // three frames of 4 rows x 24 columns, as mbelib expects them
VoiceFrames voiceFrames(const uint8_t* bits264);
int frameErrors(const VoiceFrames& f);                      // bit errors in the Golay protected first words; out of kFrameBits
constexpr int kFrameBits = 3 * 23;

// Decoder memory of one call.  mbelib keeps scratch values in static variables and calls rand(): use it from one thread only.
class Vocoder {
public:
    Vocoder();
    ~Vocoder();
    Vocoder(Vocoder&&) noexcept;
    Vocoder& operator=(Vocoder&&) noexcept;
    // Appends 480 samples in [-1, 1].  heard: the unvoiced sounds draw from rand(), as they always did; the other calls have noise of
    // their own, so that recording them changes nothing in what is heard.
    void decode(const VoiceFrames& f, std::vector<float>& pcm, bool heard);

private:
    struct State;
    std::unique_ptr<State> s_;
};

}  // namespace sdr::dmr
