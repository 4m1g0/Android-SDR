#include "hackrf_source.h"

#include <chrono>
#include <condition_variable>
#include <cstring>

#include "hackrf.h"
#include "offset_decimator.h"

namespace {

constexpr size_t kRing = 1 << 23;                           // bytes, 0.44 s at 9.6 MS/s
constexpr double kMinRate = 8e6;                            // the lowest its makers recommend
constexpr int kAutoGain = 400;                              // it has no automatic gain

class HackrfSource : public sdr::Source {
public:
    HackrfSource(int fd, int gain, int ppm, bool bias) : fd_(fd), gain_(gain), ppm_(ppm), bias_(bias), ring_(kRing) {}

    ~HackrfSource() override {
        HackrfSource::stop();
        if (!dev_) return;
        hackrf_stop_rx(dev_);
        if (bias_) hackrf_set_antenna_enable(dev_, 0);
        hackrf_close(dev_);
        hackrf_exit();
    }

    bool start(double centerHz, int sampleRate, std::string& error) override {
        const int r = hackrf_open_fd(fd_, &dev_);
        if (r != HACKRF_SUCCESS) {
            dev_ = nullptr;
            hackrf_exit();
            error = std::string("The HackRF could not be opened: ") + hackrf_error_name(static_cast<hackrf_error>(r));
            return false;
        }
        uint8_t board = BOARD_ID_UNDETECTED;
        char version[64] = "";
        if (hackrf_board_id_read(dev_, &board) != HACKRF_SUCCESS) {
            error = "The HackRF does not answer: unplug it and try again";
            return false;
        }
        hackrf_version_string_read(dev_, version, sizeof version - 1);
        name_ = std::string(hackrf_board_id_name(static_cast<hackrf_board_id>(board))) + " (" + version + ")";
        hackrf_set_amp_enable(dev_, 0);                     // +11 dB in front of everything: easy to overload, and to break
        applyGain(gain_);
        hackrf_set_antenna_enable(dev_, bias_);
        if (!setRate(sampleRate) || !tune(centerHz)) {
            error = "The HackRF rejected the sample rate or the frequency";
            return false;
        }
        if (hackrf_start_rx(dev_, [](hackrf_transfer* t) { return static_cast<HackrfSource*>(t->rx_ctx)->push(t->buffer, t->valid_length); }, this) != HACKRF_SUCCESS) {
            error = "The HackRF does not start to receive";
            return false;
        }
        return true;
    }

    void stop() override {
        {
            std::lock_guard<std::mutex> l(mutex_);
            ended_ = true;
        }
        ready_.notify_all();
    }

    bool read(sdr::cf* out, size_t n, double* centerHz) override {
        std::lock_guard<std::mutex> d(dsp_);
        const size_t bytes = 2 * n * static_cast<size_t>(dsp.factor);
        bool above;
        {
            std::unique_lock<std::mutex> l(mutex_);
            // If it stops sending it has been unplugged, or the phone does not give it enough current.
            if (!ready_.wait_for(l, std::chrono::seconds(3), [&] { return ended_ || fill_ >= bytes; }) || ended_) return false;
            raw_.resize(bytes);
            const size_t first = std::min(bytes, kRing - tail_);
            std::memcpy(raw_.data(), &ring_[tail_], first);
            std::memcpy(raw_.data() + first, ring_.data(), bytes - first);
            tail_ = (tail_ + bytes) & (kRing - 1);
            fill_ -= bytes;
            *centerHz = center_;
            above = above_;
        }
        dsp.process(raw_.data(), n, above, out);
        return true;
    }

    bool tune(double hz) override {
        std::lock_guard<std::mutex> c(control_);
        // Below the wanted band, except where it cannot go any lower.
        const bool above = hz - dsp.offset < 1e6;
        const double lo = (above ? hz + dsp.offset : hz - dsp.offset) / (1 + ppm_ * 1e-6);
        if (lo < 0 || lo > 7.25e9 || hackrf_set_freq(dev_, static_cast<uint64_t>(std::llround(lo))) != HACKRF_SUCCESS) return false;
        std::lock_guard<std::mutex> l(mutex_);
        tail_ = head_;                                      // samples of the previous frequency
        fill_ = 0;
        center_ = hz;
        above_ = above;
        return true;
    }

    // The engine always tunes after this: the offset has changed.
    bool setRate(int rate) override {
        std::lock_guard<std::mutex> d(dsp_);
        std::lock_guard<std::mutex> c(control_);
        const sdr::OffsetDecimator next(rate, kMinRate);
        // The filter after the rate, which chooses one by itself.
        uint32_t filter = hackrf_compute_baseband_filter_bw(static_cast<uint32_t>(next.bandwidth));
        if (filter < next.bandwidth) filter = hackrf_compute_baseband_filter_bw(filter + 1000001);
        if (hackrf_set_sample_rate(dev_, next.hardwareRate) != HACKRF_SUCCESS || hackrf_set_baseband_filter_bandwidth(dev_, filter) != HACKRF_SUCCESS) return false;
        dsp = next;
        std::lock_guard<std::mutex> l(mutex_);
        tail_ = head_;
        fill_ = 0;
        return true;
    }

    // One buffer in the radio, one being sent and one being delivered.
    size_t staleSamples() const override { return 3 * 16384 / static_cast<size_t>(dsp.factor); }

    void setGain(int tenths) override {
        std::lock_guard<std::mutex> c(control_);
        applyGain(tenths);
    }
    void setPpm(int ppm) override {
        {
            std::lock_guard<std::mutex> c(control_);
            ppm_ = ppm;
        }
        double at;
        {
            std::lock_guard<std::mutex> l(mutex_);
            at = center_;
        }
        tune(at);
    }
    void setBias(bool on) override {
        std::lock_guard<std::mutex> c(control_);
        bias_ = on;
        hackrf_set_antenna_enable(dev_, on);
    }
    std::string name() const override { return name_; }
    int64_t dropped() const override { return dropped_; }
    std::vector<int> gains() const override {
        std::vector<int> g;
        for (int i = 0; i <= 1020; i += 20) g.push_back(i);
        return g;
    }

private:
    // One figure for its two amplifiers: LNA 0-40 dB in steps of 8 and VGA 0-62 dB in steps of 2.
    void applyGain(int tenths) {
        const int db = std::clamp((tenths < 0 ? kAutoGain : tenths) / 10, 0, 102);
        int lna = std::min(40, 8 * static_cast<int>(std::lround(db * 0.6 / 8)));
        if (db - lna > 62) lna = 40;
        hackrf_set_lna_gain(dev_, static_cast<uint32_t>(lna));
        hackrf_set_vga_gain(dev_, static_cast<uint32_t>(std::clamp((db - lna) / 2 * 2, 0, 62)));
    }

    int push(const uint8_t* b, int length) {
        const size_t n = static_cast<size_t>(length) & ~static_cast<size_t>(7);
        {
            std::lock_guard<std::mutex> l(mutex_);
            if (ended_) return 0;
            if (fill_ + n > kRing) {
                dropped_ += static_cast<int64_t>(n) / 2 / dsp.factor;
                return 0;
            }
            const size_t first = std::min(n, kRing - head_);
            std::memcpy(&ring_[head_], b, first);
            std::memcpy(ring_.data(), b + first, n - first);
            head_ = (head_ + n) & (kRing - 1);
            fill_ += n;
        }
        ready_.notify_one();
        return 0;
    }

    int fd_, gain_, ppm_;
    bool bias_;
    hackrf_device* dev_ = nullptr;
    std::string name_;
    std::atomic<int64_t> dropped_{0};
    std::mutex dsp_;                                        // taken before the others
    sdr::OffsetDecimator dsp;
    std::vector<int8_t> raw_;
    std::mutex control_;                                    // commands to the radio
    std::mutex mutex_;                                      // the ring
    std::condition_variable ready_;
    std::vector<int8_t> ring_;
    size_t head_ = 0, tail_ = 0, fill_ = 0;
    double center_ = 0;                                     // of the samples in the ring
    bool above_ = false, ended_ = false;
};

}  // namespace

std::unique_ptr<sdr::Source> makeHackrfSource(int fd, int gain, int ppm, bool bias) { return std::make_unique<HackrfSource>(fd, gain, ppm, bias); }
