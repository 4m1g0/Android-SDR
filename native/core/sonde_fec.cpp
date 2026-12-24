// Error correction and checks of the radiosonde formats: Reed-Solomon (255,231) with erasures, CRC-16, Hamming (8,4), Meteomodem check.
#include <algorithm>

#include "sonde.h"

namespace sdr::sonde {

constexpr int kN = 255, kR = 24;

struct Field256 {                                   // x^8 + x^4 + x^3 + x^2 + 1, generator 2
    int exp[512], log[256] = {};
    Field256() {
        int x = 1;
        for (int i = 0; i < 255; ++i) {
            exp[i] = exp[i + 255] = x;
            log[x] = i;
            x = x << 1 ^ (x & 0x80 ? 0x11D : 0);
        }
        exp[510] = exp[0];
        exp[511] = exp[1];
    }
    int mul(int a, int b) const { return a && b ? exp[log[a] + log[b]] : 0; }
};
static const Field256& gf() {
    static const Field256 f;
    return f;
}

static bool syndromes(const std::array<uint8_t, 255>& w, int* s) {
    const Field256& f = gf();
    bool any = false;
    for (int k = 0; k < kR; ++k) {
        int v = 0;
        for (int i = 0; i < kN; ++i)
            if (w[i]) v ^= f.exp[(f.log[w[i]] + i * k) % 255];
        s[k] = v;
        any |= v != 0;
    }
    return any;
}

static int eval(const std::vector<int>& p, int lx) {            // p (lowest power first) at alpha^lx
    const Field256& f = gf();
    int v = 0;
    for (size_t i = 0; i < p.size(); ++i)
        if (p[i]) v ^= f.exp[(f.log[p[i]] + lx * static_cast<int>(i)) % 255];
    return v;
}

// Corrects 2 * errors + erasures <= 24.  Erasure locator, Berlekamp-Massey from there, Forney.
std::optional<Corrected> rsDecode(const std::array<uint8_t, 255>& word, const std::vector<int>& erasures) {
    const Field256& f = gf();
    Corrected r{word, 0};
    int s[kR];
    if (!syndromes(word, s)) return r;
    const int ne = static_cast<int>(erasures.size());
    if (ne > kR) return {};
    std::vector<int> lam{1};
    for (int e : erasures) {
        lam.push_back(0);
        for (size_t i = lam.size() - 1; i > 0; --i) lam[i] ^= f.mul(lam[i - 1], f.exp[e % 255]);
    }
    std::vector<int> b = lam;
    int len = ne;
    for (int i = ne; i < kR; ++i) {
        int d = 0;
        for (int k = 0; k < static_cast<int>(lam.size()) && k <= i; ++k) d ^= f.mul(lam[k], s[i - k]);
        b.insert(b.begin(), 0);
        if (!d) continue;
        std::vector<int> t = lam;
        t.resize(std::max(lam.size(), b.size()), 0);
        for (size_t k = 0; k < b.size(); ++k) t[k] ^= f.mul(d, b[k]);
        if (2 * len <= i + ne) {
            b = lam;
            for (int& c : b) c = f.mul(c, f.exp[255 - f.log[d]]);
            len = i + 1 + ne - len;
        }
        lam = t;
    }
    while (lam.size() > 1 && !lam.back()) lam.pop_back();
    const int deg = static_cast<int>(lam.size()) - 1;
    if (deg != len || 2 * deg - ne > kR) return {};
    std::vector<int> pos, om(kR, 0), dl;
    for (int p = 0; p < kN; ++p)
        if (!eval(lam, (255 - p) % 255)) pos.push_back(p);
    if (static_cast<int>(pos.size()) != deg) return {};
    for (int i = 0; i < kR; ++i)
        for (int k = 0; k <= std::min(i, deg); ++k) om[i] ^= f.mul(lam[k], s[i - k]);
    for (int i = 1; i <= deg; ++i) dl.push_back(i & 1 ? lam[i] : 0);
    for (int p : pos) {
        const int li = (255 - p) % 255, den = eval(dl, li), v = eval(om, li);
        if (!den) return {};
        if (!v) continue;
        r.word[p] = static_cast<uint8_t>(r.word[p] ^ f.exp[(f.log[v] - f.log[den] + 255 + p) % 255]);
        ++r.changed;
    }
    if (syndromes(r.word, s)) return {};
    return r;
}

unsigned crc16(const uint8_t* d, size_t n, unsigned init) {
    unsigned c = init;
    for (size_t i = 0; i < n; ++i) {
        c ^= static_cast<unsigned>(d[i]) << 8;
        for (int k = 0; k < 8; ++k) c = (c & 0x8000 ? c << 1 ^ 0x1021 : c << 1) & 0xFFFF;
    }
    return c;
}

unsigned m10Check(const uint8_t* d, size_t n) {
    unsigned c = 0;
    for (size_t i = 0; i < n; ++i) {
        unsigned b = d[i];
        b = b >> 1 | (b & 1) << 7;
        b ^= b >> 2;
        const unsigned t = (c & 0x3F) | ((c ^ c >> 2 ^ c >> 4) & 1) << 6 | ((c >> 1 ^ c >> 3 ^ c >> 5) & 1) << 7;
        unsigned s = c >> 7 & 0xFF;
        s ^= s >> 2;
        c = (c & 0xFF) << 8 | (b ^ t ^ s);
    }
    return c;
}

// Most likely word of soft bits; bit i of word j is soft[i * words + j].
int hammingDecode(const float* soft, int words, uint8_t* nibbles) {
    int changed = 0;
    for (int j = 0; j < words; ++j) {
        float best = -1e30f;
        unsigned hard = 0, code = 0;
        for (int i = 0; i < 8; ++i) hard = hard << 1 | (soft[i * words + j] > 0);
        for (unsigned n = 0; n < 16; ++n) {
            const unsigned a = n >> 3 & 1, b = n >> 2 & 1, c = n >> 1 & 1, d = n & 1;
            const unsigned w = n << 4 | (b ^ c ^ d) << 3 | (a ^ c ^ d) << 2 | (a ^ b ^ d) << 1 | (a ^ b ^ c);
            float v = 0;
            for (int i = 0; i < 8; ++i) v += w >> (7 - i) & 1 ? soft[i * words + j] : -soft[i * words + j];
            if (v > best) {
                best = v;
                code = w;
                nibbles[j] = static_cast<uint8_t>(n);
            }
        }
        for (unsigned x = hard ^ code; x; x &= x - 1) ++changed;
    }
    return changed;
}

}  // namespace sdr::sonde
