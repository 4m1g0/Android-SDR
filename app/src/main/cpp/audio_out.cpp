#include "audio_out.h"

#include <android/log.h>

#include <algorithm>
#include <cmath>

constexpr double kTarget = 48000 * 0.2;                     // buffered audio aimed at
constexpr uint32_t kPrime = 48000 * 3 / 10;                 // before starting: Android fills its own buffer at once

AudioOut::AudioOut() : ring_(2 * kFrames) {}
AudioOut::~AudioOut() { close(); }

// Some phones (HyperOS) cut the output of an application out of sight after a minute without sound, until it is on the screen again: between
// calls there must be none.
constexpr auto kIdle = std::chrono::seconds(10);

bool AudioOut::open() {
    AAudioStreamBuilder* b = nullptr;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return false;
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setChannelCount(b, 2);
    AAudioStreamBuilder_setSampleRate(b, 48000);
    AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_MEDIA);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_POWER_SAVING);
    AAudioStreamBuilder_setDataCallback(b, onData, this);
    AAudioStreamBuilder_setErrorCallback(b, onError, this);
    primed_ = false;
    lost_ = false;
    aaudio_result_t r = AAudioStreamBuilder_openStream(b, &stream_);
    AAudioStreamBuilder_delete(b);
    if (r == AAUDIO_OK) r = AAudioStream_requestStart(stream_);
    if (r == AAUDIO_OK) return true;
    __android_log_print(ANDROID_LOG_WARN, "sdr", "audio output: %s", AAudio_convertResultToText(r));
    close();
    return false;
}

void AudioOut::reset() {
    close();
    head_ = tail_ = 0;
    underruns_ = 0;
    retry_ = 0;
    heard_ = {};
}

void AudioOut::close() {
    if (stream_) {
        AAudioStream_requestStop(stream_);
        AAudioStream_close(stream_);
    }
    stream_ = nullptr;
}

void AudioOut::push(const float* a, size_t frames) {
    if (lost_) close();                                     // e.g. a Bluetooth headset appeared: open the new device
    const auto now = std::chrono::steady_clock::now();
    if (std::any_of(a, a + 2 * frames, [](float v) { return std::fabs(v) > 1e-6f; })) heard_ = now;
    if (now - heard_ > kIdle) {
        close();
        head_ = tail_ = 0;
        return;
    }
    if (!frames) return;
    if (!stream_ && (retry_-- > 0 || !open())) {
        if (retry_ < 0) retry_ = 30;                        // about one second
        return;
    }
    const uint32_t h = head_.load(std::memory_order_relaxed), used = h - tail_.load(std::memory_order_acquire);
    const uint32_t n = std::min<uint32_t>(static_cast<uint32_t>(frames), kFrames - used);
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t p = (h + i) & (kFrames - 1);
        ring_[2 * p] = a[2 * i];
        ring_[2 * p + 1] = a[2 * i + 1];
    }
    head_.store(h + n, std::memory_order_release);
}

aaudio_data_callback_result_t AudioOut::onData(AAudioStream*, void* self, void* data, int32_t frames) {
    static_cast<AudioOut*>(self)->render(static_cast<float*>(data), frames);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void AudioOut::onError(AAudioStream*, void* self, aaudio_result_t) { static_cast<AudioOut*>(self)->lost_ = true; }

void AudioOut::render(float* out, int32_t frames) {
    uint32_t t = tail_.load(std::memory_order_relaxed);
    const uint32_t avail = head_.load(std::memory_order_acquire) - t;
    if (!primed_ && avail >= kPrime) primed_ = true;
    const double ratio = 1 + std::clamp((avail - kTarget) / kTarget, -1.0, 1.0) * 0.003;
    const float target = volume_;
    uint32_t used = 0;
    for (int32_t i = 0; i < frames; ++i) {
        if (!primed_ || used + 4 > avail) {
            if (primed_) {
                if (continuous_) ++underruns_;
                primed_ = false;                            // silence until there is enough again
            }
            gain_ = 0;
            out[2 * i] = out[2 * i + 1] = 0;
            continue;
        }
        gain_ += (target - gain_) * 0.002f;                 // no clicks
        const float u = static_cast<float>(frac_);
        for (int c = 0; c < 2; ++c) {                       // Catmull-Rom between frames 1 and 2
            const float a = ring_[2 * ((t + used) & (kFrames - 1)) + c], b = ring_[2 * ((t + used + 1) & (kFrames - 1)) + c];
            const float d = ring_[2 * ((t + used + 2) & (kFrames - 1)) + c], e = ring_[2 * ((t + used + 3) & (kFrames - 1)) + c];
            const float y = b + 0.5f * u * (d - a + u * (2 * a - 5 * b + 4 * d - e + u * (3 * (b - d) + e - a)));
            out[2 * i + c] = std::clamp(y * gain_, -1.f, 1.f);
        }
        frac_ += ratio;
        while (frac_ >= 1) {
            frac_ -= 1;
            ++used;
        }
    }
    tail_.store(t + used, std::memory_order_release);
}
