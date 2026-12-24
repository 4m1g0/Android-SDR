// Keeps the clear voice of the calls, one WAV file each, whatever slot is being heard.  Used by the DSP thread.
#pragma once
#include <cstdio>
#include <functional>
#include <map>

#include "decoder.h"
#include "json.h"
#include "scanner.h"

namespace sdr {

class CallRecorder {
public:
    explicit CallRecorder(std::function<void(std::string)> message) : message_(std::move(message)) {}
    ~CallRecorder() {                                       // the calls that were going on when the receiver stopped
        for (auto& f : open_) finish(f.second);
    }
    void setDir(const std::string& dir) { dir_ = dir; }

    void add(const Clip& c) {
        auto it = open_.find(c.slot);
        if (it != open_.end() && it->second.start != c.start) {             // its end was lost
            finish(it->second);
            open_.erase(it);
            it = open_.end();
        }
        if (it == open_.end()) {
            if (dir_.empty() || c.pcm.empty() || c.state == Clip::Drop) return;
            const std::string path = dir_ + "/" + std::to_string(static_cast<int64_t>(c.start * 1000)) + "_" + std::to_string(c.slot) + ".wav";
            it = open_.emplace(c.slot, File{c.start, path, "", std::make_unique<WavWriter>(path + ".part", kRate)}).first;
        }
        File& f = it->second;
        f.call = c.call;
        if (f.wav->seconds() < kMaxSeconds) {
            pcm_.resize(c.pcm.size());
            for (size_t i = 0; i < pcm_.size(); ++i) pcm_[i] = static_cast<int16_t>(std::clamp(c.pcm[i] * 32768.f, -32768.f, 32767.f));
            f.wav->write(pcm_);
        }
        if (c.state == Clip::More) return;
        if (c.state == Clip::Drop) {
            f.wav->close();
            std::remove((f.path + ".part").c_str());
        } else {
            finish(f);
        }
        open_.erase(it);
    }

private:
    static constexpr int kRate = 8000;
    static constexpr double kMaxSeconds = 1800;             // 29 MB: a transmitter that never stops must not fill the phone
    struct File {
        double start;
        std::string path, call;
        std::unique_ptr<WavWriter> wav;
    };

    void finish(File& f) {
        f.wav->close();
        const std::string part = f.path + ".part";
        if (f.wav->seconds() > 0 && !std::rename(part.c_str(), f.path.c_str()))
            message_(Json().add("type", "recording").raw("call", f.call).add("path", f.path).add("audio_s", f.wav->seconds(), 2).str());
        else std::remove(part.c_str());
    }

    std::function<void(std::string)> message_;
    std::string dir_;
    std::map<int, File> open_;                              // by slot
    std::vector<int16_t> pcm_;
};

}  // namespace sdr
