// The last minutes of the whole captured band, in a circular file: IQ (cu8), the spectrum lines, and when and where they were received.
// Counterpart of websdr/apps/fm/ring.py (web-sdr, GPL-3.0-or-later).
#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "engine.h"

namespace sdr {

// The file is a ring of slots, one for each block of the DSP thread, numbered from 0 without end.  A thread writes them and another one reads
// ahead what is being heard, so that the DSP thread only copies memory.  The file has no name once it is open: it goes with the process.
class Rewind : public Tape {
public:
    enum Error { None = 0, NoSpace = 1, Failed = 2 };
    struct Info {
        bool recording = false, past = false, playing = false, looping = false;
        Error error = None;
        int64_t oldest = 0, head = 0, pos = 0;      // slots: [oldest, head) can be read; pos: the one being heard
        double from = 0, to = 0, at = 0;            // Unix times of the same
        double loopFrom = 0, loopTo = 0;
        double center = 0, vfo = 0;                 // at pos: the band, and what was tuned then
        int mode = 0;
        double slotSeconds = 0;
        int64_t dropped = 0;                        // blocks lost because the storage was late
    };

    ~Rewind() override { end(); }
    // Any thread.  minutes = 0: off.  Changes while recording start again.
    void configure(const std::string& dir, double minutes);
    void hold(bool on);                             // stops writing, keeps what there is
    void seek(double time);                         // the first time it also plays; very near the end = live
    void seekSlot(int64_t slot);
    void play(bool on);
    void loop(double from, double to);              // from >= to: no loop
    void live();
    Info info() const;
    std::vector<double> marks() const;              // where the band changed or something is missing
    // Spectrum lines of the slots [first, first + n): kBins bytes each, see kRowFloor.  centers: 0 = that slot is not there.
    void rows(int64_t first, int n, uint8_t* out, double* centers) const;
    // Writes a stretch to a file: what would be heard with these settings (WAV) or the band around centerHz (cu8).  Blocks; one at a time.
    // Returns the seconds written, less than asked if a part is not there or is of another band; < 0 = it failed or was cancelled.
    double save(int fd, double from, double to, bool iq, double centerHz, const Settings& s);
    void cancelSave() { saveStop_ = true; }
    double saved() const { return saved_; }         // 0..1

    void begin(int rate, size_t block) override;
    void end() override;
    void write(const cf* iq, const float* db, double centerHz, double now, const Settings& s) override;
    Now read(cf* out, double* centerHz, bool* jumped) override;

    static constexpr float kRowFloor = -140, kRowStep = 0.6f;       // dB of a byte of rows()
    static int64_t fileBytes(double minutes, int rate, size_t block);

private:
    struct Slot {
        double time = 0, center = 0, vfo = 0;       // time of its first sample
        int mode = 0;
        bool cut = false;                           // does not follow the one before
    };
    struct Store {
        int fd = -1;
        int64_t slots = 0;
        ~Store();
    };
    struct Block {
        Slot slot;
        int64_t number = 0;
        std::vector<uint8_t> data;
    };
    using Lock = std::unique_lock<std::mutex>;

    static size_t slotBytes(size_t block);
    std::shared_ptr<Store> open(const std::string& dir, double minutes, Error& error) const;
    void writer();
    void reader();
    // With mutex_ held:
    int64_t oldest() const { return store_ ? std::max<int64_t>(0, reserved_ - store_->slots) : 0; }
    const Slot& slot(int64_t n) const { return slots_[static_cast<size_t>(n % store_->slots)]; }
    int64_t find(double time) const;
    void go(int64_t slot);
    void leave();
    std::vector<uint8_t> buffer();

    mutable std::mutex mutex_;                      // everything below; never held during input or output
    std::condition_variable writeWake_, readWake_;
    std::thread writer_, reader_;
    bool active_ = false, reopen_ = false, hold_ = false;
    std::string dir_;
    double minutes_ = 0;
    int rate_ = 0;
    size_t block_ = 0;                              // samples
    Error error_ = None;
    std::shared_ptr<Store> store_;
    std::vector<Slot> slots_;
    std::deque<int64_t> cuts_;
    int64_t head_ = 0, reserved_ = 0;               // reserved_: end of what is being written, announced before touching the file
    std::deque<Block> queue_;                       // to be written
    std::vector<std::vector<uint8_t>> free_;
    int64_t dropped_ = 0;
    bool past_ = false, playing_ = false;
    int64_t pos_ = 0, next_ = 0, loopA_ = 0, loopB_ = 0, generation_ = 0;
    bool jump_ = false;                             // the next one read does not follow the last one heard
    int starved_ = 0;
    std::chrono::steady_clock::time_point settled_; // nothing is read while the finger moves
    std::deque<Block> ready_;                       // read ahead

    bool first_ = true, broken_ = true;             // DSP thread only
    double time_ = 0, center_ = 0;
    std::atomic<bool> saveStop_{false};
    std::atomic<double> saved_{0};
};

}  // namespace sdr
