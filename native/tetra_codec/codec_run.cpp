#include "codec_run.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include "libtcc.h"
#include "tetra_codec.h"

// tetra_codec.c and tetra_codec.h, as text
__asm__(".section .rodata\ntetra_wrapper:\n.incbin \"" TETRA_CODEC_DIR "/tetra_codec.c\"\n.byte 0\n"
        "tetra_header:\n.incbin \"" TETRA_CODEC_DIR "/tetra_codec.h\"\n.byte 0\n.previous\n");
extern "C" const char tetra_wrapper[] __attribute__((visibility("hidden")));
extern "C" const char tetra_header[] __attribute__((visibility("hidden")));

namespace {
struct Code {
    decltype(&tetra_codec_new) make;
    decltype(&tetra_codec_free) free;
    decltype(&tetra_codec_reset) reset;
    decltype(&tetra_codec_decode) decode;
} code;
std::atomic<bool> ready{false};

// What the code uses of the C library, without its headers.  It reads files only in functions that are not called.
const char* const kPrelude = R"(
typedef signed char int8_t; typedef unsigned char uint8_t; typedef short int16_t; typedef int int32_t; typedef unsigned long size_t;
typedef void FILE;
#define NULL ((void *)0)
#define fread(...) 0
void *memcpy(void *, const void *, size_t); void *memset(void *, int, size_t); void *malloc(size_t); void free(void *);
)";

// Adds a file with its includes in their place.  The ones of the system are left out: see kPrelude.
void add(std::string& out, const std::string& text, const std::map<std::string, std::string>& files, std::string& missing, int depth = 0) {
    for (size_t a = 0; a < text.size();) {
        size_t b = text.find('\n', a);
        if (b == std::string::npos) b = text.size();
        std::string line = text.substr(a, b - a);
        a = b + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == '\x1a')) line.pop_back();        // files of MS-DOS
        const size_t first = line.find_first_not_of(" \t");
        if (first != std::string::npos && line[first] == '#' && line.find("include", first) == line.find_first_not_of(" \t", first + 1)) {
            const size_t q = line.find('"'), r = q == std::string::npos ? q : line.find('"', q + 1);
            if (r == std::string::npos) continue;
            std::string name = line.substr(q + 1, r - q - 1);
            name = name.substr(name.rfind('/') + 1);
            const auto f = files.find(name);
            if (f == files.end() || depth > 8) missing = name;
            else add(out, f->second, files, missing, depth + 1);
            continue;
        }
        const size_t word = line.find("Word32;");
        if (word != std::string::npos && line.compare(first, 7, "typedef") == 0) line = "typedef int32_t Word32;";      // it was long, now of 64 bits
        out += line;
        out += '\n';
    }
}

void failed(void* to, const char* message) {
    std::string& s = *static_cast<std::string*>(to);
    if (s.empty()) s = message;
}
}  // namespace

std::string prepareTetraCodec(const std::map<std::string, std::string>& files) {
    static std::mutex one;
    std::lock_guard<std::mutex> lock(one);
    if (ready) return {};
    std::map<std::string, std::string> all = files;
    all["tetra_codec.h"] = tetra_header;
    std::string source = kPrelude, missing, error;
    add(source, tetra_wrapper, all, missing);
    if (!missing.empty()) return "missing " + missing;
    TCCState* tcc = tcc_new();
    if (!tcc) return "no memory";
    tcc_set_error_func(tcc, &error, failed);
    tcc_set_options(tcc, "-nostdlib -nostdinc -w");
    tcc_set_output_type(tcc, TCC_OUTPUT_MEMORY);
    tcc_add_symbol(tcc, "memcpy", reinterpret_cast<void*>(memcpy));
    tcc_add_symbol(tcc, "memmove", reinterpret_cast<void*>(memmove));
    tcc_add_symbol(tcc, "memset", reinterpret_cast<void*>(memset));
    tcc_add_symbol(tcc, "malloc", reinterpret_cast<void*>(malloc));
    tcc_add_symbol(tcc, "free", reinterpret_cast<void*>(free));
    if (tcc_compile_string(tcc, source.c_str()) == 0 && tcc_relocate(tcc) == 0) {
        code.make = reinterpret_cast<decltype(code.make)>(tcc_get_symbol(tcc, "tetra_codec_new"));
        code.free = reinterpret_cast<decltype(code.free)>(tcc_get_symbol(tcc, "tetra_codec_free"));
        code.reset = reinterpret_cast<decltype(code.reset)>(tcc_get_symbol(tcc, "tetra_codec_reset"));
        code.decode = reinterpret_cast<decltype(code.decode)>(tcc_get_symbol(tcc, "tetra_codec_decode"));
        if (code.make && code.free && code.reset && code.decode) {
            ready = true;                       // tcc owns the code: it is never deleted
            return {};
        }
    }
    tcc_delete(tcc);
    return error.empty() ? "it does not compile" : error;
}

int tetra_codec_ready(void) { return ready; }
tetra_codec* tetra_codec_new(void) { return ready ? code.make() : nullptr; }
void tetra_codec_free(tetra_codec* c) { if (c) code.free(c); }
void tetra_codec_reset(tetra_codec* c) { code.reset(c); }
int tetra_codec_decode(tetra_codec* c, const uint8_t bits[TETRA_CODEC_BITS], int16_t pcm[TETRA_CODEC_SAMPLES]) { return code.decode(c, bits, pcm); }
