// The codec compiled by TinyCC in memory against the one compiled by clang (its functions are called ref_*): the audio must be the same.
// codec_run_test FOLDER_OF_C-CODE [frames, 432 bytes each]
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

#include "codec_run.h"
#include "tetra_codec.h"

extern "C" {
tetra_codec* ref_new(void);
void ref_reset(tetra_codec*);
int ref_decode(tetra_codec*, const uint8_t*, int16_t*);
}

static std::string read(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}
static double now() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    std::map<std::string, std::string> files;
    for (const auto& e : std::filesystem::directory_iterator(argv[1])) {
        std::string name = e.path().filename();
        for (char& c : name) c = static_cast<char>(tolower(c));
        files[name] = read(e.path());
    }
    if (tetra_codec_ready() || tetra_codec_new()) return puts("ready before time"), 1;
    if (prepareTetraCodec({}).empty()) return puts("compiled without files"), 1;
    double t = now();
    const std::string error = prepareTetraCodec(files);
    if (!error.empty()) return printf("FAILED: %s\n", error.c_str()), 1;
    printf("compiled in %.1f ms\n", now() - t);

    std::string bits = argc > 2 ? read(argv[2]) : "";
    const size_t real = bits.size() / TETRA_CODEC_BITS, n = real + 1000;
    srand(1);
    while (bits.size() < n * TETRA_CODEC_BITS) bits += static_cast<char>(rand() & 1);
    tetra_codec *a = ref_new(), *b = tetra_codec_new();
    int differ = 0, good = 0;
    double ta = 0, tb = 0;
    for (size_t i = 0; i < n; ++i) {
        const auto* in = reinterpret_cast<const uint8_t*>(bits.data()) + i * TETRA_CODEC_BITS;
        int16_t x[TETRA_CODEC_SAMPLES], y[TETRA_CODEC_SAMPLES];
        const double t0 = now();
        const int r = ref_decode(a, in, x);
        const double t1 = now();
        const int s = tetra_codec_decode(b, in, y);
        ta += t1 - t0;
        tb += now() - t1;
        differ += r != s || memcmp(x, y, sizeof x);
        good += r == 0;
        if (i % 97 == 96) ref_reset(a), tetra_codec_reset(b);
    }
    printf("%zu frames (%zu given, %d with a good CRC), %d differ; %.3f ms each with clang, %.3f with TinyCC (they last 60)\n", n, real, good, differ, ta / n, tb / n);
    return differ || (real && !good);
}
