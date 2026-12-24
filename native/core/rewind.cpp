#include "rewind.h"

#include <fcntl.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

namespace sdr {
namespace {

constexpr size_t kPage = 4096;
constexpr size_t kQueue = 96;                       // 2.6 s and 13 MB at 2.4 MS/s: what the storage may be late
constexpr size_t kAhead = 8;
constexpr int64_t kMargin = 12;                     // slots kept away from the end that is being overwritten
constexpr int64_t kSpare = 1000 << 20;              // bytes that stay free for the phone
constexpr double kGap = 0.5;                        // seconds

bool writeAll(int fd, const uint8_t* p, size_t n, int64_t at) {      // at < 0: where the file is
    while (n) {
        const ssize_t k = at < 0 ? ::write(fd, p, n) : pwrite(fd, p, n, static_cast<off_t>(at));
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return false;
        p += k;
        n -= static_cast<size_t>(k);
        if (at >= 0) at += k;
    }
    return true;
}

bool readAll(int fd, uint8_t* p, size_t n, int64_t at) {
    while (n) {
        const ssize_t k = pread(fd, p, n, static_cast<off_t>(at));
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return false;
        p += k;
        n -= static_cast<size_t>(k);
        at += k;
    }
    return true;
}

uint8_t quantize(float v) { return static_cast<uint8_t>(std::min(255.f, std::max(0.f, v + 0.5f))); }

void toComplex(const uint8_t* in, size_t n, cf* out) {
    for (size_t i = 0; i < n; ++i) out[i] = cf((static_cast<float>(in[2 * i]) - 127.5f) / 127.5f, (static_cast<float>(in[2 * i + 1]) - 127.5f) / 127.5f);
}

void wavHeader(uint8_t* h, uint32_t bytes) {        // 16 bit, stereo
    const uint32_t v[11] = {0x46464952, 36 + bytes, 0x45564157, 0x20746d66, 16, 2u << 16 | 1, kAudioRate, kAudioRate * 4, 16u << 16 | 4, 0x61746164, bytes};
    memcpy(h, v, 44);
}

}  // namespace

Rewind::Store::~Store() {
    if (fd >= 0) close(fd);
}

size_t Rewind::slotBytes(size_t block) { return (2 * block + kBins + kPage - 1) / kPage * kPage; }      // whole pages: nothing is read to write

int64_t Rewind::fileBytes(double minutes, int rate, size_t block) {
    return static_cast<int64_t>(std::ceil(minutes * 60 * rate / static_cast<double>(block))) * static_cast<int64_t>(slotBytes(block));
}

std::shared_ptr<Rewind::Store> Rewind::open(const std::string& dir, double minutes, Error& error) const {
    error = None;
    const int64_t bytes = fileBytes(minutes, rate_, block_);
    if (bytes <= 0) return nullptr;
    const std::string path = dir + "/rewind.iq";
    auto s = std::make_shared<Store>();
    s->slots = bytes / static_cast<int64_t>(slotBytes(block_));
    s->fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (s->fd < 0) {
        error = Failed;
        return nullptr;
    }
    unlink(path.c_str());
    struct statvfs v {};
    if (fstatvfs(s->fd, &v) == 0 && static_cast<int64_t>(v.f_bavail) * static_cast<int64_t>(v.f_frsize) < bytes + kSpare) {
        error = NoSpace;
        return nullptr;
    }
    return s;
}

// ------------------------------------------------------------- control

void Rewind::configure(const std::string& dir, double minutes) {
    Lock l(mutex_);
    if (dir == dir_ && minutes == minutes_) return;
    dir_ = dir;
    minutes_ = minutes;
    reopen_ = true;
    writeWake_.notify_all();
}

void Rewind::hold(bool on) {
    Lock l(mutex_);
    hold_ = on;
}

int64_t Rewind::find(double time) const {           // the slot that has it, or the one before the gap
    int64_t a = oldest(), b = head_;
    while (b - a > 1) {
        const int64_t m = (a + b) / 2;
        (slot(m).time <= time ? a : b) = m;
    }
    return a;
}

void Rewind::leave() {
    if (past_) ++generation_;
    past_ = playing_ = false;
    loopA_ = loopB_ = 0;
    ready_.clear();
}

void Rewind::go(int64_t to) {
    if (!store_ || head_ <= oldest()) return;
    if (to >= head_ - static_cast<int64_t>(kAhead)) return leave();
    to = std::max(to, oldest());
    if (!past_) playing_ = true;
    past_ = true;
    if (to < loopA_ || to >= loopB_) loopA_ = loopB_ = 0;
    pos_ = next_ = to;
    ++generation_;
    ready_.clear();
    jump_ = true;
    starved_ = 0;
    settled_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
    readWake_.notify_all();
}

void Rewind::seek(double time) {
    Lock l(mutex_);
    if (store_ && head_ > oldest()) go(find(time));
}

void Rewind::seekSlot(int64_t slot) {
    Lock l(mutex_);
    go(slot);
}

void Rewind::play(bool on) {
    Lock l(mutex_);
    playing_ = on && past_;
    starved_ = 0;
    readWake_.notify_all();
}

void Rewind::loop(double from, double to) {
    Lock l(mutex_);
    if (!store_ || head_ <= oldest()) return;
    const int64_t a = find(from), b = std::min(find(to) + 1, head_);
    const bool on = from < to && (b - a) * static_cast<int64_t>(block_) >= rate_ / 5;
    loopA_ = on ? a : 0;
    loopB_ = on ? b : 0;
    if (on) go(past_ && pos_ >= a && pos_ < b ? pos_ : a);
    else if (past_) go(pos_);                       // what was read ahead may come from the loop
}

void Rewind::live() {
    Lock l(mutex_);
    leave();
}

Rewind::Info Rewind::info() const {
    Lock l(mutex_);
    Info i;
    i.error = error_;
    i.dropped = dropped_;
    if (!store_ || head_ <= oldest()) return i;
    i.recording = !hold_;
    i.past = past_;
    i.playing = playing_;
    i.oldest = oldest();
    i.head = head_;
    i.pos = past_ ? std::max(pos_, i.oldest) : head_ - 1;
    i.slotSeconds = static_cast<double>(block_) / rate_;
    i.from = slot(i.oldest).time;
    i.to = slot(head_ - 1).time + i.slotSeconds;
    const Slot& s = slot(i.pos);
    i.at = s.time;
    i.center = s.center;
    i.vfo = s.vfo;
    i.mode = s.mode;
    if (loopB_ > loopA_ && loopB_ > i.oldest) {
        i.looping = true;
        i.loopFrom = slot(std::max(loopA_, i.oldest)).time;
        i.loopTo = slot(loopB_ - 1).time + i.slotSeconds;
    }
    return i;
}

std::vector<double> Rewind::marks() const {
    Lock l(mutex_);
    std::vector<double> r;
    for (int64_t c : cuts_)
        if (c > oldest() && c < head_) r.push_back(slot(c).time);
    return r;
}

void Rewind::rows(int64_t first, int n, uint8_t* out, double* centers) const {
    std::shared_ptr<Store> s;
    int64_t bytes, samples;
    {
        Lock l(mutex_);
        s = store_;
        samples = 2 * static_cast<int64_t>(block_);
        bytes = static_cast<int64_t>(slotBytes(block_));
        for (int i = 0; i < n; ++i) centers[i] = s && first + i >= oldest() && first + i < head_ ? slot(first + i).center : 0;
    }
    for (int i = 0; i < n; ++i)
        if (centers[i] != 0 && !readAll(s->fd, out + static_cast<size_t>(i) * kBins, kBins, (first + i) % s->slots * bytes + samples)) centers[i] = 0;
    Lock l(mutex_);
    for (int i = 0; i < n; ++i)
        if (s != store_ || first + i < oldest()) centers[i] = 0;        // overwritten meanwhile
}

double Rewind::save(int fd, double from, double to, bool iq, double centerHz, const Settings& set) {
    saveStop_ = false;
    saved_ = 0;
    std::shared_ptr<Store> s;
    std::vector<Slot> what;
    int64_t a;
    size_t block;
    int rate;
    {
        Lock l(mutex_);
        if (!store_ || head_ <= oldest()) return -1;
        block = block_;
        rate = rate_;
        s = store_;
        a = find(from);
        const int64_t b = find(to) + 1;
        for (int64_t k = a; k < b; ++k) what.push_back(slot(k));
    }
    const auto bytes = static_cast<int64_t>(slotBytes(block));
    std::vector<uint8_t> data(2 * block), pcm;
    std::vector<cf> x(iq ? 0 : block);
    std::vector<float> audio;
    Demodulator demod(rate, set.mode, 0, set.bandwidthHz);
    demod.setSquelch(set.squelchOn, set.squelchDb);
    uint8_t header[44];
    wavHeader(header, 0);
    if (!iq && !writeAll(fd, header, 44, -1)) return -1;
    int64_t done = 0;
    uint32_t audioBytes = 0;
    bool cut = false;
    for (size_t i = 0; i < what.size(); ++i) {
        if (saveStop_) return -1;
        saved_ = static_cast<double>(i) / static_cast<double>(what.size());
        const Slot& w = what[i];
        const double offset = set.vfoHz - w.center;
        bool ok = (iq ? w.center == centerHz : std::fabs(offset) < rate / 2.0) && readAll(s->fd, data.data(), data.size(), (a + static_cast<int64_t>(i)) % s->slots * bytes);
        if (ok) {
            Lock l(mutex_);
            ok = s != store_ || a + static_cast<int64_t>(i) >= oldest();
        }
        cut |= w.cut || !ok;
        if (!ok) continue;
        ++done;
        if (iq) {
            if (!writeAll(fd, data.data(), data.size(), -1)) return -1;
            continue;
        }
        if (cut) demod.configure(set.mode, set.bandwidthHz);
        cut = false;
        demod.setOffset(offset);
        toComplex(data.data(), block, x.data());
        demod.process(x.data(), block, audio);
        pcm.resize(2 * audio.size());
        for (size_t k = 0; k < audio.size(); ++k) {
            const auto v = static_cast<int16_t>(std::lrintf(std::min(1.f, std::max(-1.f, audio[k])) * 32767));
            memcpy(&pcm[2 * k], &v, 2);
        }
        if (!writeAll(fd, pcm.data(), pcm.size(), -1)) return -1;
        audioBytes += static_cast<uint32_t>(pcm.size());
    }
    wavHeader(header, audioBytes);
    if (!iq && !writeAll(fd, header, 44, 0)) return -1;
    saved_ = 1;
    return static_cast<double>(done) * static_cast<double>(block) / rate;
}

// ------------------------------------------------------------- DSP thread

void Rewind::begin(int rate, size_t block) {
    end();
    Lock l(mutex_);
    rate_ = rate;
    block_ = block;
    dropped_ = 0;
    first_ = broken_ = true;
    active_ = reopen_ = true;
    writer_ = std::thread([this] { writer(); });
    reader_ = std::thread([this] { reader(); });
}

void Rewind::end() {
    {
        Lock l(mutex_);
        active_ = false;
        writeWake_.notify_all();
        readWake_.notify_all();
    }
    if (writer_.joinable()) writer_.join();
    if (reader_.joinable()) reader_.join();
    Lock l(mutex_);
    leave();
    store_.reset();
    queue_.clear();
    std::vector<std::vector<uint8_t>>().swap(free_);
    std::vector<Slot>().swap(slots_);
    cuts_.clear();
    head_ = reserved_ = 0;
    error_ = None;
}

std::vector<uint8_t> Rewind::buffer() {
    if (free_.empty()) return std::vector<uint8_t>(slotBytes(block_));
    std::vector<uint8_t> b = std::move(free_.back());
    free_.pop_back();
    return b;
}

void Rewind::write(const cf* iq, const float* db, double centerHz, double now, const Settings& s) {
    const double length = static_cast<double>(block_) / rate_, wall = now - length, expected = time_ + length, behind = wall - expected;
    // The samples are the clock; the one of the phone is followed slowly, and at once after a gap.
    if (first_ || behind > kGap) time_ = wall, broken_ = true;
    else time_ = expected + std::min(length / 2, std::max(-length / 2, behind * 0.01));
    first_ = false;
    if (centerHz != center_) broken_ = true;
    center_ = centerHz;
    Block b;
    {
        Lock l(mutex_);
        const bool late = queue_.size() >= kQueue;
        if (!store_ || hold_ || late) {
            if (late) ++dropped_;
            broken_ = true;
            return;
        }
        b.data = buffer();
    }
    const auto* x = reinterpret_cast<const float*>(iq);
    for (size_t i = 0; i < 2 * block_; ++i) b.data[i] = quantize(x[i] * 127.5f + 127.5f);
    for (size_t i = 0; i < kBins; ++i) b.data[2 * block_ + i] = quantize((db[i] - kRowFloor) / kRowStep);
    b.slot.time = time_;
    b.slot.center = centerHz;
    b.slot.vfo = s.vfoHz;
    b.slot.mode = static_cast<int>(s.mode);
    b.slot.cut = broken_;
    broken_ = false;
    Lock l(mutex_);
    queue_.push_back(std::move(b));
    writeWake_.notify_one();
}

Tape::Now Rewind::read(cf* out, double* centerHz, bool* jumped) {
    Block b;
    {
        Lock l(mutex_);
        if (!past_) return Now::Live;
        if (!playing_) return Now::Wait;
        if (ready_.empty()) {
            if (next_ >= head_ && ++starved_ > 40) {        // it caught up with the present, or nothing is recorded any more
                leave();
                return Now::Live;
            }
            return Now::Wait;
        }
        starved_ = 0;
        b = std::move(ready_.front());
        ready_.pop_front();
        pos_ = b.number;
        readWake_.notify_one();
    }
    toComplex(b.data.data(), block_, out);
    *centerHz = b.slot.center;
    *jumped = b.slot.cut;
    Lock l(mutex_);
    free_.push_back(std::move(b.data));
    return Now::Block;
}

// ------------------------------------------------------------- storage threads

void Rewind::writer() {
    Lock l(mutex_);
    while (true) {
        writeWake_.wait(l, [this] { return !active_ || reopen_ || !queue_.empty(); });
        if (!active_) return;
        if (reopen_) {
            reopen_ = false;
            leave();
            std::shared_ptr<Store> old = std::move(store_), fresh;
            store_.reset();
            queue_.clear();
            cuts_.clear();
            head_ = reserved_ = 0;
            const std::string dir = dir_;
            const double minutes = minutes_;
            Error e;
            l.unlock();
            old.reset();
            fresh = open(dir, minutes, e);
            std::vector<Slot> slots(fresh ? static_cast<size_t>(fresh->slots) : 0);
            l.lock();
            error_ = e;
            slots_ = std::move(slots);
            store_ = std::move(fresh);
            continue;
        }
        Block b = std::move(queue_.front());
        queue_.pop_front();
        const std::shared_ptr<Store> s = store_;
        if (!s) continue;
        reserved_ = head_ + 1;
        const int64_t at = head_ % s->slots * static_cast<int64_t>(b.data.size());
        l.unlock();
        const bool ok = writeAll(s->fd, b.data.data(), b.data.size(), at), full = !ok && errno == ENOSPC;
        l.lock();
        if (ok) {
            slots_[static_cast<size_t>(head_ % s->slots)] = b.slot;
            if (b.slot.cut) cuts_.push_back(head_);
            while (!cuts_.empty() && cuts_.front() < oldest()) cuts_.pop_front();
            ++head_;
            if (past_) readWake_.notify_one();
        } else {
            error_ = full ? NoSpace : Failed;
            leave();
            store_.reset();
            head_ = reserved_ = 0;
        }
        free_.push_back(std::move(b.data));
    }
}

void Rewind::reader() {
    Lock l(mutex_);
    while (active_) {
        if (!store_ || !past_ || !playing_ || ready_.size() >= kAhead) {
            readWake_.wait(l);
            continue;
        }
        if (std::chrono::steady_clock::now() < settled_) {
            readWake_.wait_until(l, settled_);
            continue;
        }
        if (loopB_ <= oldest() + kMargin) loopA_ = loopB_ = 0;          // it is gone
        if (loopB_ > loopA_ && next_ >= loopB_) next_ = loopA_, jump_ = true;
        if (next_ < oldest()) next_ = std::min(oldest() + kMargin, head_), jump_ = true;
        if (next_ >= head_) {
            readWake_.wait(l);
            continue;
        }
        Block b;
        b.number = next_;
        b.slot = slot(next_);
        b.data = buffer();
        const std::shared_ptr<Store> s = store_;
        const int64_t generation = generation_;
        l.unlock();
        const bool ok = readAll(s->fd, b.data.data(), 2 * block_, b.number % s->slots * static_cast<int64_t>(b.data.size()));
        l.lock();
        if (generation != generation_ || !ok || b.number < oldest()) {
            if (!ok && generation == generation_) ++next_, jump_ = true;
            free_.push_back(std::move(b.data));
            continue;
        }
        b.slot.cut |= jump_;
        jump_ = false;
        next_ = b.number + 1;
        ready_.push_back(std::move(b));
    }
}

}  // namespace sdr
