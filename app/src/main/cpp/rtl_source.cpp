#include "rtl_source.h"

#include <chrono>
#include <condition_variable>
#include <cstring>

#include "rtl-sdr.h"

namespace {

constexpr uint32_t kTransfer = 16384, kTransfers = 32;      // 3.4 ms each at 2.4 MS/s
constexpr size_t kRing = 1 << 21;                           // bytes, 0.44 s at 2.4 MS/s

class RtlSource : public sdr::Source {
public:
    RtlSource(int fd, int gain, int ppm, bool bias) : fd_(fd), gain_(gain), ppm_(ppm), bias_(bias), ring_(kRing) {
        for (int i = 0; i < 256; ++i) lut_[i] = (static_cast<float>(i) - 127.5f) / 127.5f;
    }

    ~RtlSource() override {
        RtlSource::stop();
        if (thread_.joinable()) {
            while (!finished_) {                            // a cancel sent before the stream has started is ignored
                rtlsdr_cancel_async(dev_);
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            thread_.join();
        }
        if (dev_) {
            if (bias_) rtlsdr_set_bias_tee(dev_, 0);
            rtlsdr_close(dev_);
        }
    }

    bool start(double centerHz, int sampleRate, std::string& error) override {
        const int r = rtlsdr_open_fd(&dev_, fd_);
        if (r < 0 || !dev_) {
            dev_ = nullptr;
            error = "The RTL-SDR could not be opened (error " + std::to_string(r) + ")";
            return false;
        }
        if (rtlsdr_get_tuner_type(dev_) == RTLSDR_TUNER_UNKNOWN) {
            error = "The tuner of the RTL-SDR does not answer: unplug it and try again";
            return false;
        }
        if (rtlsdr_set_sample_rate(dev_, static_cast<uint32_t>(sampleRate)) < 0) {
            error = "The RTL-SDR rejected the sample rate";
            return false;
        }
        if (ppm_) rtlsdr_set_freq_correction(dev_, ppm_);
        applyGain(gain_);
        if (bias_) rtlsdr_set_bias_tee(dev_, 1);
        if (rtlsdr_set_center_freq(dev_, static_cast<uint32_t>(centerHz)) < 0) {
            error = "The RTL-SDR cannot tune to that frequency";
            return false;
        }
        if (rtlsdr_reset_buffer(dev_) < 0) {
            error = "The RTL-SDR does not answer";
            return false;
        }
        center_ = centerHz;
        char maker[256] = "", product[256] = "";
        rtlsdr_get_usb_strings(dev_, maker, product, nullptr);
        static const char* const tuners[] = {"?", "E4000", "FC0012", "FC0013", "FC2580", "R820T", "R828D"};
        const int t = rtlsdr_get_tuner_type(dev_);
        name_ = std::string(maker) + " " + product + " (" + (t >= 0 && t < 7 ? tuners[t] : "?") + ")";
        thread_ = std::thread([this] {
            rtlsdr_read_async(dev_, [](unsigned char* b, uint32_t n, void* self) { static_cast<RtlSource*>(self)->push(b, n); }, this, kTransfers, kTransfer);
            {
                std::lock_guard<std::mutex> l(mutex_);
                ended_ = true;                              // cancelled or unplugged
            }
            ready_.notify_all();
            finished_ = true;
        });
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
        std::unique_lock<std::mutex> l(mutex_);
        // A dongle that is still plugged in but stops sending counts as lost.
        if (!ready_.wait_for(l, std::chrono::seconds(3), [&] { return ended_ || fill_ >= 2 * n; }) || ended_) return false;
        for (size_t i = 0; i < n; ++i) {
            out[i] = sdr::cf(lut_[ring_[tail_]], lut_[ring_[tail_ + 1]]);
            tail_ = (tail_ + 2) & (kRing - 1);
        }
        fill_ -= 2 * n;
        *centerHz = center_;
        return true;
    }

    bool tune(double hz) override {
        std::lock_guard<std::mutex> c(control_);
        if (hz < 0 || hz > 4e9 || rtlsdr_set_center_freq(dev_, static_cast<uint32_t>(hz)) < 0) return false;
        std::lock_guard<std::mutex> l(mutex_);
        tail_ = head_;                                      // samples of the previous frequency
        fill_ = 0;
        center_ = hz;
        return true;
    }

    bool setRate(int rate) override {
        std::lock_guard<std::mutex> c(control_);
        if (rtlsdr_set_sample_rate(dev_, static_cast<uint32_t>(rate)) < 0) return false;
        std::lock_guard<std::mutex> l(mutex_);
        tail_ = head_;
        fill_ = 0;
        return true;
    }

    size_t staleSamples() const override { return kTransfer; }             // two transfers: one being filled, one being delivered

    void setGain(int tenths) override {
        std::lock_guard<std::mutex> c(control_);
        applyGain(tenths);
    }
    void setPpm(int ppm) override {
        std::lock_guard<std::mutex> c(control_);
        rtlsdr_set_freq_correction(dev_, ppm);
    }
    void setBias(bool on) override {
        std::lock_guard<std::mutex> c(control_);
        bias_ = on;
        rtlsdr_set_bias_tee(dev_, on);
    }
    std::string name() const override { return name_; }
    int64_t dropped() const override { return dropped_; }
    std::vector<int> gains() const override {
        const int n = rtlsdr_get_tuner_gains(dev_, nullptr);
        std::vector<int> g(static_cast<size_t>(std::max(n, 0)));
        if (n > 0) rtlsdr_get_tuner_gains(dev_, g.data());
        return g;
    }

private:
    void applyGain(int tenths) {
        rtlsdr_set_tuner_gain_mode(dev_, tenths >= 0);
        if (tenths < 0) return;
        int best = tenths;
        const std::vector<int> all = gains();
        if (!all.empty()) best = *std::min_element(all.begin(), all.end(), [&](int a, int b) { return std::abs(a - tenths) < std::abs(b - tenths); });
        rtlsdr_set_tuner_gain(dev_, best);
    }

    void push(const unsigned char* b, uint32_t n) {
        n &= ~1u;
        {
            std::lock_guard<std::mutex> l(mutex_);
            if (fill_ + n > kRing) {
                dropped_ += n / 2;
                return;
            }
            const size_t first = std::min<size_t>(n, kRing - head_);
            std::memcpy(&ring_[head_], b, first);
            std::memcpy(ring_.data(), b + first, n - first);
            head_ = (head_ + n) & (kRing - 1);
            fill_ += n;
        }
        ready_.notify_one();
    }

    int fd_, gain_, ppm_;
    bool bias_;
    rtlsdr_dev_t* dev_ = nullptr;
    std::string name_;
    std::thread thread_;
    std::atomic<bool> finished_{false};
    std::atomic<int64_t> dropped_{0};
    float lut_[256];
    std::mutex control_;                                    // commands to the dongle: the applications tune from the DSP thread
    std::mutex mutex_;                                      // the ring
    std::condition_variable ready_;
    std::vector<unsigned char> ring_;
    size_t head_ = 0, tail_ = 0, fill_ = 0;
    double center_ = 0;                                     // of the samples in the ring
    bool ended_ = false;
};

}  // namespace

std::unique_ptr<sdr::Source> makeRtlSource(int fd, int gain, int ppm, bool bias) { return std::make_unique<RtlSource>(fd, gain, ppm, bias); }
