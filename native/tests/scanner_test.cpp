// The whole scanner on scripted transmissions, faster than real time.   scanner_test <empty directory>
#include <cstdlib>
#include <cstring>

#include "scanner.h"
#include "engine.h"

using namespace sdr;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

struct Tx { double hz, from, to, audioHz, subHz; float amp; };

struct Script : Context {
    std::vector<Tx> txs;
    std::vector<std::pair<std::string, std::string>> cmds;      // sent at the start
    std::vector<std::string> log;
    double end = 20, center_ = 446e6, pos = 0;
    size_t audioFrames = 0;
    uint32_t rng = 1;
    std::vector<double> phase = std::vector<double>(16, 0.0);
    bool read(cf* out, size_t n, double* c) override {
        if (pos / 2.4e6 >= end) return false;
        for (size_t i = 0; i < n; ++i) {
            rng = rng * 1664525 + 1013904223;
            out[i] = cf((static_cast<float>(rng >> 16) / 65536.f - 0.5f) * 0.01f, (static_cast<float>(rng & 0xffff) / 65536.f - 0.5f) * 0.01f);
        }
        for (size_t k = 0; k < txs.size(); ++k) {
            const Tx& x = txs[k];
            if (std::fabs(x.hz - center_) > 1.15e6) continue;
            for (size_t i = 0; i < n; ++i) {
                const double t = (pos + static_cast<double>(i)) / 2.4e6;
                if (t < x.from || t >= x.to) continue;
                const double m = 2000 * std::sin(2 * kPi * x.audioHz * t) * (x.audioHz > 0) + 400 * std::sin(2 * kPi * x.subHz * t) * (x.subHz > 0);
                phase[k] = std::fmod(phase[k] + 2 * kPi * (x.hz - center_ + m) / 2.4e6, 2 * kPi);
                out[i] += std::polar(x.amp, static_cast<float>(phase[k]));
            }
        }
        pos += static_cast<double>(n);
        if (c) *c = center_;
        return true;
    }
    bool tune(double hz) override { return center_ = hz, true; }
    size_t staleSamples() const override { return 16384; }
    int rate() const override { return 2400000; }
    double center() const override { return center_; }
    double now() const override { return 1e9 + pos / 2.4e6; }
    Settings settings() const override { return {}; }
    bool command(std::string& k, std::string& v) override {
        if (cmds.empty()) return false;
        k = cmds.front().first, v = cmds.front().second;
        cmds.erase(cmds.begin());
        return true;
    }
    void audio(const float*, size_t n) override { audioFrames += n; }
    void line(double, double, const float*, size_t, bool) override {}
    void message(std::string s) override {
        if (s.find("\"scan\"") == std::string::npos && s.find("\"tx\"") == std::string::npos) log.push_back(s), puts(s.c_str());
    }
    void signal(double, bool, bool) override {}
};

static double toneOf(const std::string& path, double& seconds) {            // strongest audio frequency of a recording
    FILE* f = fopen(path.c_str(), "rb");
    CHECK(f);
    std::vector<int16_t> x(2000000);
    fseek(f, 44, SEEK_SET);
    x.resize(fread(x.data(), 2, x.size(), f));
    fclose(f);
    seconds = static_cast<double>(x.size()) / 16000;
    CHECK(x.size() > 16384);
    std::vector<cf> y(8192);
    for (size_t i = 0; i < y.size(); ++i) y[i] = cf(static_cast<float>(x[4000 + i]), 0);
    Fft(8192).forward(y.data());
    size_t best = 1;
    for (size_t i = 1; i < 4096; ++i)
        if (std::norm(y[i]) > std::norm(y[best])) best = i;
    return static_cast<double>(best) * 16000 / 8192;
}

static std::string field(const std::string& s, const char* key) {
    const size_t a = s.find("\"" + std::string(key) + "\":");
    if (a == std::string::npos) return "";
    const size_t b = a + strlen(key) + 3;
    return s[b] == '"' ? s.substr(b + 1, s.find('"', b + 1) - b - 1) : s.substr(b, s.find_first_of(",}", b) - b);
}

int main(int argc, char** argv) {
    CHECK(argc == 2);
    std::string ch;
    for (int i = 0; i < 16; ++i) ch += std::to_string(446006250 + 12500 * i) + "|1|12500|0\n";
    ch += "145500000|1|12500|1\n";
    Script s;
    s.cmds = {{"channels", ch}, {"dir", argv[1]}, {"lock", "446193750"}};
    s.txs = {{446.03125e6, 1, 5, 1000, 88.5, 0.05f},            // channel 3, with a sub-tone
             {446.10625e6, 9, 9.3, 700, 0, 0.05f},              // too short
             {446.19375e6, 0, 20, 500, 0, 0.1f},                // locked out
             {446.05625e6, 11, 14, 1500, 0, 0.05f},             // channel 5 ...
             {145.5e6, 14.2, 19, 600, 0, 0.05f}};               // ... and the priority channel during its hang time
    makeScanRunner()->run(s);
    std::vector<std::string> done;
    int shorts = 0;
    for (const std::string& m : s.log) {
        if (field(m, "type") == "tx_end") done.push_back(m);
        shorts += field(m, "reason") == "short";
    }
    CHECK(done.size() == 3 && shorts == 1);
    const char* freq[] = {"446031250", "446056250", "145500000"};
    const double tone[] = {1000, 1500, 600}, length[] = {4, 2.7, 3};
    for (int i = 0; i < 3; ++i) {
        double seconds = 0;
        const double hz = toneOf(field(done[i], "path"), seconds);
        printf("%s: %.0f Hz, %.2f s\n", freq[i], hz, seconds);
        CHECK(field(done[i], "freq_hz") == freq[i] && std::fabs(hz - tone[i]) < 4 && std::fabs(seconds - length[i]) < 0.45);
    }
    CHECK(field(done[0], "ctcss_hz") == "88.5" && field(done[1], "ctcss_hz").empty());
    CHECK(s.audioFrames > 48000 * 8);

    Script skip;                                                // a dead carrier is left alone after five seconds
    skip.end = 12;
    skip.cmds = {{"channels", ch}, {"dir", argv[1]}};
    skip.txs = {{446.03125e6, 0, 12, 0, 0, 0.4f}};
    makeScanRunner()->run(skip);
    CHECK(skip.log.size() == 1 && field(skip.log[0], "reason") == "carrier");
    puts("ok");
}
