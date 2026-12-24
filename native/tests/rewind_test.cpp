// The past of the radio: the ring on its own with numbered blocks, and then through the radio with the demo source.  rewind_test FOLDER
#include "rewind.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>

using namespace sdr;
using namespace std::chrono_literals;
using Now = Tape::Now;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

constexpr int kRate = 2400000;
constexpr size_t kBlock = 65536;
constexpr double kLen = static_cast<double>(kBlock) / kRate, kT0 = 1.7e9;

double seconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

void until(const std::function<bool()>& f, int line) {
    for (int i = 0; i < 5000; ++i) {
        if (f()) return;
        std::this_thread::sleep_for(1ms);
    }
    printf("FAIL line %d: it never happened\n", line);
    exit(1);
}
#define UNTIL(c) until([&] { return (c); }, __LINE__)

// Every sample of block n says n, and so does its spectrum line.
struct Feeder {
    Rewind& r;
    std::vector<cf> iq = std::vector<cf>(kBlock);
    std::vector<float> db = std::vector<float>(kBins);
    int64_t n = 0;
    double late = 0, center = 100e6, worst = 0, total = 0;
    void put(int count, bool wait = true) {
        for (int i = 0; i < count; ++i, ++n) {
            const auto b = [&](int shift) { return (static_cast<float>(n >> shift & 255) - 127.5f) / 127.5f; };
            std::fill(iq.begin(), iq.end(), cf(b(0), b(8)));
            std::fill(db.begin(), db.end(), Rewind::kRowFloor + Rewind::kRowStep * static_cast<float>(n % 200));
            const double t = seconds();
            r.write(iq.data(), db.data(), center, kT0 + static_cast<double>(n + 1) * kLen + late, Settings{});
            const double d = seconds() - t;
            worst = std::max(worst, d);
            total += d;
            if (wait && n % 16 == 15) std::this_thread::sleep_for(3ms);
        }
    }
};

int64_t number(const cf& v) { return std::lrint(v.real() * 127.5 + 127.5) + 256 * std::lrint(v.imag() * 127.5 + 127.5); }

struct Reader {
    Rewind& r;
    std::vector<cf> x = std::vector<cf>(kBlock);
    double center = 0;
    bool jumped = false;
    int64_t next() {                                // the number of the next block of the past
        for (int i = 0; i < 3000; ++i) {
            const Now now = r.read(x.data(), &center, &jumped);
            if (now == Now::Live) return -1;
            if (now == Now::Block) {
                for (const cf& v : x)
                    if (v != x[0]) return -2;       // two blocks mixed
                return number(x[0]);
            }
            std::this_thread::sleep_for(1ms);
        }
        return -3;
    }
};

void ring(const std::string& dir) {
    Rewind r;
    const double minutes = 200 * kLen / 60;         // 200 slots
    r.configure(dir, minutes);
    r.begin(kRate, kBlock);
    std::this_thread::sleep_for(50ms);
    CHECK(access((dir + "/rewind.iq").c_str(), F_OK) != 0);         // it has no name
    Feeder f{r};
    Reader rd{r};
    CHECK(r.read(rd.x.data(), &rd.center, &rd.jumped) == Now::Live);
    f.put(150);
    UNTIL(r.info().head == 150);
    CHECK(r.info().oldest == 0 && std::fabs(r.info().from - kT0) < 1e-3 && std::fabs(r.info().to - kT0 - 150 * kLen) < 1e-3);

    r.seek(kT0 + 40.5 * kLen);                      // where it is asked
    CHECK(r.info().past && r.info().playing && r.info().pos == 40);
    CHECK(rd.next() == 40 && rd.jumped);
    for (int i = 41; i < 60; ++i) CHECK(rd.next() == i && !rd.jumped);
    r.play(false);
    CHECK(r.read(rd.x.data(), &rd.center, &rd.jumped) == Now::Wait);
    r.play(true);
    CHECK(rd.next() == 60 && !rd.jumped);           // a pause loses nothing
    r.loop(kT0 + 100.5 * kLen, kT0 + 109.5 * kLen);
    for (int k = 0; k < 3; ++k)
        for (int i = 100; i < 110; ++i) CHECK(rd.next() == i && rd.jumped == (i == 100));
    CHECK(r.info().looping && std::fabs(r.info().loopTo - r.info().loopFrom - 10 * kLen) < 1e-3);
    r.loop(0, 0);
    const int64_t after = rd.next();
    CHECK(after >= 100 && after < 110);
    for (int i = 1; i < 20; ++i) CHECK(rd.next() == after + i);     // out of the loop
    r.live();
    CHECK(rd.next() == -1);

    f.put(400);                                     // around the end, twice
    UNTIL(r.info().head == 550);
    CHECK(r.info().oldest == 350);
    r.seek(0);
    CHECK(r.info().pos == 350);
    for (int i = 350; i < 548; ++i) {
        const int64_t k = rd.next();
        if (k != i) printf("%lld instead of %d\n", static_cast<long long>(k), i);
        CHECK(k == i);
    }
    UNTIL(r.read(rd.x.data(), &rd.center, &rd.jumped) == Now::Live);        // the end: back to the present
    r.seek(kT0 + 549 * kLen);
    CHECK(!r.info().past);

    // Paused until it is overwritten: goes on with the oldest there is.
    r.seekSlot(400);
    CHECK(rd.next() == 400);
    r.play(false);
    f.put(200);
    UNTIL(r.info().head == 750);
    CHECK(r.info().pos == 550 && r.info().oldest == 550);
    r.play(true);
    int64_t k;
    do k = rd.next(); while (k >= 0 && k < 550);                            // what was read ahead
    CHECK(k >= 550 && k < 570 && rd.jumped);
    r.live();

    // Retune, gap, hold.
    f.center = 105e6;
    f.put(50);
    f.late = 7;
    f.put(50);
    UNTIL(r.info().head == 850);
    std::vector<double> m = r.marks();
    CHECK(m.size() == 2 && std::fabs(m[0] - kT0 - 750 * kLen) < 1e-3 && std::fabs(m[1] - kT0 - 800 * kLen - 7) < 1e-3);
    r.seekSlot(748);
    for (int i = 748; i < 805; ++i) CHECK(rd.next() == i && rd.center == (i < 750 ? 100e6 : 105e6) && rd.jumped == (i == 748 || i == 750 || i == 800));
    r.seek(kT0 + 800 * kLen + 3);                   // inside the gap: the last thing before
    CHECK(r.info().pos == 799 && r.info().center == 105e6);
    r.live();
    r.hold(true);
    f.put(60);
    r.hold(false);
    f.put(20);
    UNTIL(r.info().head == 870);
    CHECK(r.marks().size() == 3);
    r.seekSlot(849);
    CHECK(rd.next() == 849 && rd.next() == 910 && rd.jumped);
    r.live();

    // Spectrum lines.
    std::vector<uint8_t> rows(32 * kBins);
    double centers[32];
    r.rows(845, 32, rows.data(), centers);
    for (int i = 0; i < 32; ++i) CHECK(i < 25 ? centers[i] == 105e6 && rows[static_cast<size_t>(i) * kBins + 77] == (i < 5 ? 845 + i : 905 + i) % 200 : centers[i] == 0);

    // The band to a file, across a change of band: only what is of the band asked for.
    const std::string path = dir + "/save.cu8";
    int fd = open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600);
    const double s = r.save(fd, kT0 + 740.5 * kLen, kT0 + 759.5 * kLen, true, 100e6, Settings{});
    CHECK(std::fabs(s - 10 * kLen) < 1e-6 && lseek(fd, 0, SEEK_END) == static_cast<off_t>(20 * kBlock));
    uint8_t two[2];
    CHECK(pread(fd, two, 2, 2 * kBlock * 3 + 1000) == 2 && two[0] + 256 * two[1] == 743);
    close(fd);
    unlink(path.c_str());

    // Reading and saving while it is written about six times as fast as real time.
    std::atomic<bool> stop{false};
    std::thread w([&] {
        while (!stop) {
            f.put(1, false);
            std::this_thread::sleep_for(4ms);
        }
    });
    std::thread look([&] {
        std::vector<uint8_t> q(32 * kBins);
        double c[32];
        while (!stop) {
            const Rewind::Info i = r.info();
            r.rows(i.oldest, 32, q.data(), c);
            for (int a = 0; a < 32; ++a)
                for (int b = 0; b < kBins && c[a] != 0; ++b) CHECK(q[static_cast<size_t>(a * kBins + b)] == q[static_cast<size_t>(a) * kBins]);
        }
    });
    r.seekSlot(r.info().oldest);
    int64_t last = -1;
    int read = 0, jumps = 0;
    const double t = seconds();
    while (seconds() - t < 4) {
        k = rd.next();
        CHECK(k > last);
        jumps += last >= 0 && k != last + 1;
        CHECK(k == last + 1 || rd.jumped);
        last = k;
        ++read;
        std::this_thread::sleep_for(8ms);           // slower than the writer: it is caught up again and again
    }
    stop = true;
    w.join();
    look.join();
    printf("while writing: %d blocks read in order, overtaken %d times, %lld lost\n", read, jumps, static_cast<long long>(r.info().dropped));
    CHECK(read > 200 && r.info().dropped == 0);
    printf("write() in the DSP thread: %.3f ms on average, %.2f ms at most, of %.1f ms\n", f.total / static_cast<double>(f.n) * 1e3, f.worst * 1e3, kLen * 1e3);

    // Off, and no room.
    r.configure(dir, 0);
    UNTIL(r.info().head == 0);
    f.put(5);
    std::this_thread::sleep_for(20ms);
    CHECK(r.info().head == 0 && !r.info().recording && r.info().error == Rewind::None);
    r.configure(dir, 1e6);
    UNTIL(r.info().error == Rewind::NoSpace);
    r.configure(dir + "/nowhere", 1);
    UNTIL(r.info().error == Rewind::Failed);
    r.end();
}

// The demo source as fast as the ring takes it, with a script for each block.
class Bench : public Context {
public:
    std::function<bool(int64_t)> step;              // before block n; false = finish
    std::vector<float> heard;
    std::vector<size_t> starts;                     // of the audio of each block
    std::vector<std::string> messages;
    Settings set;
    double band = 99.5e6;

    Bench() {
        std::string e;
        source_->start(band, kRate, e);
    }
    bool read(cf* out, size_t n, double* c) override {
        if (!step(count_++)) return false;
        starts.push_back(heard.size());
        std::this_thread::sleep_for(500us);
        if (!source_->read(out, n, c)) return false;
        const auto eight = [](float v) { return (std::min(255.f, std::max(0.f, std::floor(v * 127.5f + 128))) - 127.5f) / 127.5f; };
        for (size_t i = 0; i < n; ++i) out[i] = cf(eight(out[i].real()), eight(out[i].imag()));        // as a dongle does
        return true;
    }
    bool tune(double hz) override { return source_->tune(hz); }
    size_t staleSamples() const override { return 0; }
    int rate() const override { return kRate; }
    double center() const override { return band; }
    double now() const override { return kT0 + static_cast<double>(count_) * kLen; }
    Settings settings() const override { return set; }
    bool command(std::string&, std::string&) override { return false; }
    void audio(const float* a, size_t frames) override { heard.insert(heard.end(), a, a + 2 * frames); }
    void line(double, double, const float*, size_t, bool) override {}
    void message(std::string m) override { messages.push_back(std::move(m)); }
    void signal(double, bool, bool) override {}

private:
    std::unique_ptr<Source> source_ = makeDemoSource(false);
    int64_t count_ = 0;
};

double snr(const float* a, const float* b, size_t n) {
    double s = 0, d = 0;
    for (size_t i = 0; i < n; ++i) s += a[i] * a[i], d += (a[i] - b[i]) * (a[i] - b[i]);
    return 10 * std::log10(s / (d + 1e-20));
}

void radio(const std::string& dir) {
    Rewind r;
    r.configure(dir, 0.25);
    Bench b;
    int64_t from = -1, first = -1;
    const auto runner = makeRadioRunner(&r);
    // The grids of the resamplers coincide every 225 blocks, so there the audio must be the same, not only sound the same.
    b.step = [&](int64_t n) {
        if (n == 0) std::this_thread::sleep_for(50ms);              // the file is open: slot 0 is block 0
        if (n == 400) {
            UNTIL(r.info().head == 400);
            r.seekSlot(225);
            from = 225;
            std::this_thread::sleep_for(150ms);                     // settled and read ahead
            first = n;
        }
        if (n == 470) r.play(false);
        if (n == 480) r.play(true);
        if (n == 500) r.live();
        return n < 560;
    };
    runner->run(b);
    const size_t skip = b.starts[226 + 10] - b.starts[225], len = b.starts[285] - b.starts[225];
    const float *was = &b.heard[b.starts[static_cast<size_t>(from)]], *is = &b.heard[b.starts[static_cast<size_t>(first)]];
    const double q = snr(was + skip, is + skip, len - skip);
    printf("replayed audio against the live one: %.1f dB, %zu frames after %.2f s\n", q, (len - skip) / 2, static_cast<double>(skip) / 96000);
    CHECK(q > 50);
    float peak = 0;
    for (size_t i = b.starts[471]; i < b.starts[479]; ++i) peak = std::max(peak, std::fabs(b.heard[i]));
    CHECK(peak == 0 && b.starts[479] - b.starts[471] >= 2 * 8 * 1310);       // silence, but as long as it lasted

    // Another station of the same band, saved to a file, against a demodulator fed directly.
    Rewind r2;
    r2.configure(dir, 0.25);
    Bench b2;
    const std::string path = dir + "/save.wav";
    const int fd = open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600);
    b2.step = [&](int64_t n) {
        if (n == 0) std::this_thread::sleep_for(50ms);
        if (n < 230) return true;
        UNTIL(r2.info().head == 230);
        Settings s;
        s.vfoHz = 98.9e6;
        const double t = seconds(), len2 = r2.save(fd, kT0 + 0.5 * kLen, kT0 + 219.5 * kLen, false, 0, s);
        printf("saved %.2f s in %.2f s\n", len2, seconds() - t);
        CHECK(std::fabs(len2 - 220 * kLen) < 1e-6);
        s.vfoHz = 105e6;                                            // it was not in the band
        const int none = open("/dev/null", O_RDWR);
        CHECK(r2.save(none, kT0, kT0 + 1, false, 0, s) == 0);
        close(none);
        return false;
    };
    makeRadioRunner(&r2)->run(b2);
    struct stat st {};
    fstat(fd, &st);
    CHECK(std::abs(st.st_size - 44 - static_cast<off_t>(220 * kLen * 48000 * 4)) < 400);
    std::vector<int16_t> pcm(static_cast<size_t>(st.st_size - 44) / 2);
    CHECK(pread(fd, pcm.data(), 2 * pcm.size(), 44) == static_cast<ssize_t>(2 * pcm.size()));
    unlink(path.c_str());
    Demodulator d(kRate, Mode::WFM, 98.9e6 - 99.5e6);
    auto src = makeDemoSource(false);
    std::string e;
    double c;
    src->start(99.5e6, kRate, e);
    std::vector<cf> iq(kBlock);
    std::vector<float> a, want, got;
    for (int i = 0; i < 220; ++i) {
        src->read(iq.data(), kBlock, &c);
        d.process(iq.data(), kBlock, a);
        want.insert(want.end(), a.begin(), a.end());
    }
    for (int16_t v : pcm) got.push_back(static_cast<float>(v) / 32767.f);
    CHECK(got.size() == want.size());
    const double q2 = snr(want.data() + 30000, got.data() + 30000, want.size() - 30000);
    printf("another station from the recorded band: %.1f dB\n", q2);
    CHECK(q2 > 25);
    uint32_t h[11];
    CHECK(pread(fd, h, 44, 0) == 44 && h[0] == 0x46464952 && h[1] == st.st_size - 8 && h[6] == 48000 && h[10] == st.st_size - 44);
    close(fd);
}

int main(int, char** v) {
    ring(v[1]);
    radio(v[1]);
    puts("ok");
}
