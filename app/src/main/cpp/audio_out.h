#pragma once
#include <aaudio/AAudio.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <vector>

// 48 kHz stereo output.  The dongle and the phone have different clocks, so playback speed follows the buffer level (+-0.3 %).
class AudioOut {
public:
    AudioOut();
    ~AudioOut();
    // From the DSP thread; opens the output when there is sound, and again if it is lost, and closes it after a while of silence: call it with
    // no frames too.
    void push(const float* stereo, size_t frames);
    void close();
    void reset();                                           // close and forget what is buffered; not while push() may run
    void setVolume(float v) { volume_ = v; }
    void setContinuous(bool on) { continuous_ = on; }      // false: silence between calls is not an underrun
    int underruns() const { return underruns_; }

private:
    bool open();
    static aaudio_data_callback_result_t onData(AAudioStream*, void* self, void* data, int32_t frames);
    static void onError(AAudioStream*, void* self, aaudio_result_t);
    void render(float* out, int32_t frames);

    static constexpr uint32_t kFrames = 1 << 15;            // 0.68 s
    std::vector<float> ring_;
    std::atomic<uint32_t> head_{0}, tail_{0};               // frame counters: the producer owns head_, the callback tail_
    std::atomic<float> volume_{1};
    std::atomic<bool> lost_{false}, continuous_{true};
    std::atomic<int> underruns_{0};
    double frac_ = 0;
    float gain_ = 0;
    bool primed_ = false;
    int retry_ = 0;
    std::chrono::steady_clock::time_point heard_{};         // the last sound; at first never
    AAudioStream* stream_ = nullptr;
};
