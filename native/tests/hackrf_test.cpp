// The HackRF source against a simulated radio: a carrier in the air, with the spike of the real one where it is tuned.
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <thread>

#include "hackrf.h"
#include "hackrf_source.h"
#include "offset_decimator.h"

struct hackrf_device {
    std::thread thread;
    std::atomic<bool> run{false};
    std::atomic<double> rate{0}, lo{0};
    std::atomic<int> lna{-1}, vga{-1}, bias{0}, amp{-1};
    std::atomic<uint32_t> filter{0};
};
static hackrf_device* fake;
static double carrier = 100.3e6;
static bool plugged = true;
static int closed = 0;

extern "C" {
int hackrf_open_fd(intptr_t, hackrf_device** d) { return *d = fake = new hackrf_device, HACKRF_SUCCESS; }
int hackrf_exit() { return HACKRF_SUCCESS; }
const char* hackrf_error_name(hackrf_error) { return "?"; }
int hackrf_board_id_read(hackrf_device*, uint8_t* v) { return *v = BOARD_ID_PRALINE, HACKRF_SUCCESS; }
const char* hackrf_board_id_name(hackrf_board_id) { return "HackRF Pro"; }
int hackrf_version_string_read(hackrf_device*, char* v, uint8_t) { return std::strcpy(v, "test"), HACKRF_SUCCESS; }
int hackrf_set_amp_enable(hackrf_device* d, uint8_t v) { return d->amp = v, HACKRF_SUCCESS; }
int hackrf_set_antenna_enable(hackrf_device* d, uint8_t v) { return d->bias = v, HACKRF_SUCCESS; }
int hackrf_set_lna_gain(hackrf_device* d, uint32_t v) { return d->lna = static_cast<int>(v), v % 8 || v > 40 ? HACKRF_ERROR_INVALID_PARAM : HACKRF_SUCCESS; }
int hackrf_set_vga_gain(hackrf_device* d, uint32_t v) { return d->vga = static_cast<int>(v), v % 2 || v > 62 ? HACKRF_ERROR_INVALID_PARAM : HACKRF_SUCCESS; }
int hackrf_set_freq(hackrf_device* d, uint64_t hz) { return d->lo = static_cast<double>(hz), HACKRF_SUCCESS; }
int hackrf_set_sample_rate(hackrf_device* d, double r) { return d->rate = r, HACKRF_SUCCESS; }
int hackrf_set_baseband_filter_bandwidth(hackrf_device* d, uint32_t v) { return d->filter = v, HACKRF_SUCCESS; }
uint32_t hackrf_compute_baseband_filter_bw(uint32_t bw) {           // the nearest one that is not wider, as the real one
    uint32_t best = 1750000;
    for (uint32_t f : {2500000, 3500000, 5000000, 5500000, 6000000, 7000000, 8000000, 9000000, 10000000, 12000000}) if (f <= bw) best = f;
    return best;
}
int hackrf_start_rx(hackrf_device* d, hackrf_sample_block_cb_fn cb, void* ctx) {
    d->run = true;
    d->thread = std::thread([=] {
        std::vector<uint8_t> b(32768);
        double phase = 0;
        uint32_t seed = 1;
        auto noise = [&] { return static_cast<double>((seed = seed * 1664525 + 1013904223) >> 8) / (1 << 24) - 0.5; };
        auto next = std::chrono::steady_clock::now();
        while (d->run) {
            const double rate = d->rate, step = 2 * sdr::kPi * (carrier - d->lo) / rate;
            for (size_t i = 0; i < b.size(); i += 2) {
                b[i] = static_cast<uint8_t>(static_cast<int8_t>(std::lround(40 * std::cos(phase) + 25 + noise())));       // 25: the spike
                b[i + 1] = static_cast<uint8_t>(static_cast<int8_t>(std::lround(40 * std::sin(phase) - 10 + noise())));
                phase = std::remainder(phase + step, 2 * sdr::kPi);
            }
            hackrf_transfer t{};
            t.buffer = b.data();
            t.buffer_length = t.valid_length = static_cast<int>(b.size());
            t.rx_ctx = ctx;
            if (plugged) cb(&t);
            next += std::chrono::nanoseconds(static_cast<int64_t>(16384 / rate * 1e9));
            std::this_thread::sleep_until(next);
        }
    });
    return HACKRF_SUCCESS;
}
int hackrf_stop_rx(hackrf_device* d) {
    d->run = false;
    if (d->thread.joinable()) d->thread.join();
    return HACKRF_SUCCESS;
}
int hackrf_close(hackrf_device* d) { return ++closed, delete d, HACKRF_SUCCESS; }
}

static int failures = 0;
static void check(bool ok, const char* what, double got = 0) {
    std::printf("%s %s (%g)\n", ok ? "ok  " : "FAIL", what, got);
    failures += !ok;
}

// Level of the carrier where it must be, and of the strongest thing elsewhere.
static void look(sdr::Source& s, int rate, const char* name) {
    double center = 0;
    std::vector<sdr::cf> x(65536);
    s.read(x.data(), s.staleSamples(), &center);
    s.read(x.data(), x.size(), &center);
    sdr::Spectrum spectrum(4096);
    const std::vector<float>& db = spectrum.process(x.data(), x.size());
    const int want = static_cast<int>(std::lround(2048 + (carrier - center) / rate * 4096));
    float other = -200;
    for (int i = 0; i < 4096; ++i) if (std::abs(i - want) > 12) other = std::max(other, db[i]);
    std::printf("%s: carrier %.1f dB, the rest %.1f dB\n", name, db[want], other);
    check(db[want] > -13 && db[want] < -8, "carrier in its place", db[want]);
    check(other < -60, "nothing else in the band", other);
}

int main() {
    std::string error;
    {
        auto s = makeHackrfSource(3, 400, 0, false);
        check(s->start(100e6, 2400000, error), "starts");
        check(fake->rate == 9.6e6 && fake->filter == 8000000, "rate and filter", fake->filter);
        check(fake->lna == 24 && fake->vga == 16 && fake->amp == 0, "gain", fake->lna);
        look(*s, 2400000, "2.4 MS/s");
        carrier = 100.0e6;
        s->tune(100e6);
        look(*s, 2400000, "carrier in the centre of the band");
        carrier = 446.1e6;
        s->tune(446.3e6);
        look(*s, 2400000, "after tuning");
        s->setRate(1024000);
        s->tune(446.3e6);
        check(fake->rate == 8.192e6 && fake->filter == 6000000, "rate and filter", fake->filter);
        look(*s, 1024000, "1.024 MS/s");
        s->setRate(2000000);
        carrier = 1.2e6;
        s->tune(1.5e6);
        check(fake->lo > 1.5e6, "low bands from above", fake->lo);
        look(*s, 2000000, "2 MS/s, 1.5 MHz");
        bool all = true;
        for (int g : s->gains()) {
            s->setGain(g);
            all = all && fake->lna + fake->vga == g / 10 && fake->lna % 8 == 0 && fake->lna <= 40 && fake->vga % 2 == 0 && fake->vga <= 62;
        }
        check(all, "every gain is the sum of the two amplifiers");
        carrier = 1000e6;
        s->tune(1000e6);
        s->setPpm(20);
        check(std::fabs(fake->lo - 998e6 / 1.00002) < 1, "ppm", fake->lo);
        check(s->dropped() == 0, "nothing lost", static_cast<double>(s->dropped()));
        std::thread t([&] { std::this_thread::sleep_for(std::chrono::milliseconds(100)); s->stop(); });
        std::vector<sdr::cf> x(900000);
        double c;
        check(!s->read(x.data(), x.size(), &c), "stop() unblocks read()");
        t.join();
    }
    check(closed == 1, "closed", closed);
    {
        auto s = makeHackrfSource(3, 400, 0, false);
        s->start(100e6, 2400000, error);
        plugged = false;
        std::vector<sdr::cf> x(65536);
        double c;
        int n = 0;
        while (n < 100 && s->read(x.data(), x.size(), &c)) ++n;
        check(n < 100, "unplugged: read() ends", n);
    }
    sdr::OffsetDecimator d(2400000, 8e6);
    std::vector<int8_t> raw(2 * 4 * 24000, 5);
    std::vector<sdr::cf> out(24000);
    const clock_t t0 = clock();
    for (int i = 0; i < 200; ++i) d.process(raw.data(), out.size(), false, out.data());
    std::printf("load at 2.4 MS/s: %.3f of a core\n", static_cast<double>(clock() - t0) / CLOCKS_PER_SEC / 2);
    std::puts(failures ? "HACKRF: FAILURES" : "HACKRF: ALL OK");
    return failures != 0;
}
