#include <chrono>
#include <cstdio>
#include <thread>

#include "engine.h"

namespace sdr {
namespace {

class FileSource : public Source {
public:
    FileSource(std::string path, double center, bool realtime) : path_(std::move(path)), center_(center), realtime_(realtime) {}
    ~FileSource() override {
        if (f_) fclose(f_);
    }
    bool start(double, int sampleRate, std::string& error) override {
        f_ = fopen(path_.c_str(), "rb");
        if (!f_) error = "Cannot open " + path_;
        return f_ && setRate(sampleRate);
    }
    void stop() override { stopped_ = true; }
    bool read(cf* out, size_t n, double* centerHz) override {
        *centerHz = center_;
        buf_.resize(2 * n);
        for (size_t got = 0, idle = 0; got < 2 * n;) {
            const size_t k = fread(&buf_[got], 1, 2 * n - got, f_);
            got += k;
            if (got < 2 * n) rewind(f_);
            if (!k && ++idle > 1) return false;                             // empty file
        }
        for (size_t i = 0; i < n; ++i) out[i] = cf((static_cast<float>(buf_[2 * i]) - 127.5f) / 127.5f, (static_cast<float>(buf_[2 * i + 1]) - 127.5f) / 127.5f);
        due_ += std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(static_cast<double>(n) / rate_));
        if (realtime_) std::this_thread::sleep_until(due_);
        return !stopped_;
    }
    bool tune(double) override { return true; }
    bool setRate(int r) override {
        rate_ = r;
        due_ = std::chrono::steady_clock::now();
        return true;
    }
    void setGain(int) override {}
    std::string name() const override { return "Recording"; }

private:
    std::string path_;
    double center_;
    bool realtime_;
    FILE* f_ = nullptr;
    int rate_ = 1;
    std::atomic<bool> stopped_{false};
    std::chrono::steady_clock::time_point due_;
    std::vector<unsigned char> buf_;
};

}  // namespace

std::unique_ptr<Source> makeFileSource(const std::string& path, double centerHz, bool realtime) {
    return std::make_unique<FileSource>(path, centerHz, realtime);
}

}  // namespace sdr
