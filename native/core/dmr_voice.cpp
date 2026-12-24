#include "dmr_voice.h"

#include <cstdlib>
#include <cstring>

#include "dmr_coding.h"

extern "C" {
#include "mbelib.h"
}

namespace sdr::dmr {

VoiceFrames voiceFrames(const uint8_t* b) {
    // Usual DMR AMBE interleaving (dsd, ISC licence): column of the first and of the second bit of each dibit.
    static const uint8_t x[36] = {23, 10, 22, 9, 21, 8, 20, 7, 19, 6, 18, 5, 17, 4, 16, 3, 15, 2, 14, 1, 13, 0, 12, 10, 11, 9, 10, 8, 9, 7, 8, 6, 7, 5, 6, 4};
    static const uint8_t z[36] = {5, 3, 4, 2, 3, 1, 2, 0, 1, 13, 0, 12, 22, 11, 21, 10, 20, 9, 19, 8, 18, 7, 17, 6, 16, 5, 15, 4, 14, 3, 13, 2, 12, 1, 11, 0};
    VoiceFrames out{};
    for (size_t i = 0; i < 108; ++i) {
        const size_t k = i % 36, odd = k & 1, at = 2 * i < 108 ? 2 * i : 2 * i + 48;
        const size_t w = odd ? (k < 22 ? 1 : 2) : 0, y = odd ? (k < 8 ? 2 : 3) : (k < 12 ? 0 : 1);
        out[i / 36][24 * w + x[k]] = b[at];
        out[i / 36][24 * y + z[k]] = b[at + 1];
    }
    return out;
}

int frameErrors(const VoiceFrames& f) {
    int n = 0;
    for (const auto& a : f) {
        uint32_t w = 0;
        for (size_t c = 23; c > 0; --c) w = w << 1 | a[c];
        const int e = golay23().decode(w);
        n += e < 0 ? 4 : e;
    }
    return n;
}

static uint32_t* g_noise = nullptr;                         // of the call being decoded, null = rand()

struct Vocoder::State {
    mbe_parms cur{}, prev{}, enhanced{};
    uint32_t noise = 1;
};

Vocoder::Vocoder() : s_(std::make_unique<State>()) { mbe_initMbeParms(&s_->cur, &s_->prev, &s_->enhanced); }
Vocoder::~Vocoder() = default;
Vocoder::Vocoder(Vocoder&&) noexcept = default;
Vocoder& Vocoder::operator=(Vocoder&&) noexcept = default;

void Vocoder::decode(const VoiceFrames& f, std::vector<float>& pcm, bool heard) {
    g_noise = heard ? nullptr : &s_->noise;
    for (const auto& a : f) {
        char fr[4][24], d[49], text[128];                   // text: one character per corrected bit, at most 6, and two marks
        std::memcpy(fr, a.data(), sizeof fr);
        float out[kVoiceFrame];
        int errs = 0, errs2 = 0;
        mbe_processAmbe3600x2450Framef(out, &errs, &errs2, text, fr, d, &s_->cur, &s_->prev, &s_->enhanced, 3);
        bool finite = true;                                 // absurd spectra overflow; looked at as bits because of -ffast-math
        for (float v : out) {
            uint32_t u;
            std::memcpy(&u, &v, sizeof u);
            finite &= (u >> 23 & 0xFF) != 0xFF;
        }
        if (!finite) {
            std::memset(out, 0, sizeof out);
            mbe_initMbeParms(&s_->cur, &s_->prev, &s_->enhanced);
        }
        for (float v : out) {                               // gain and limits of mbe_floattoshort
            const float s = v * 7;
            pcm.push_back((s > 32760 ? 32760.f : s < -32760 ? -32760.f : s) / 32768);
        }
    }
}

}  // namespace sdr::dmr

// mbelib is built with -Drand=mbe_noise.
extern "C" int mbe_noise(void) {
    uint32_t* n = sdr::dmr::g_noise;
    if (!n) return std::rand();
    *n = *n * 1664525 + 1013904223;
    return static_cast<int>((*n >> 1) % (static_cast<uint32_t>(RAND_MAX) + 1));
}
