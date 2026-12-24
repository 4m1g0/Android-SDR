#include <cstring>

#include "sat_lrpt.h"

namespace sdr::sat {

// ------------------------------------------------------------------ convolutional code

static int parity(int x) {
    int p = 0;
    for (; x; x >>= 1) p ^= x & 1;
    return p;
}

void convolve(const std::vector<uint8_t>& bits, std::vector<uint8_t>& coded) {
    coded.resize(2 * bits.size());
    int sh = 0;
    for (size_t i = 0; i < bits.size(); ++i) {
        sh = (sh << 1 | bits[i]) & 0x7F;
        coded[2 * i] = static_cast<uint8_t>(parity(sh & 0x4F));
        coded[2 * i + 1] = static_cast<uint8_t>(parity(sh & 0x6D));
    }
}

std::array<float, 52> syncPattern(bool nrzm) {
    std::vector<uint8_t> bits(32), coded;
    int last = 0;
    for (int i = 0; i < 32; ++i) {
        const int b = 0x1ACFFC1Du >> (31 - i) & 1;
        bits[i] = static_cast<uint8_t>(last = nrzm ? b ^ last : b);
    }
    convolve(bits, coded);
    std::array<float, 52> p;
    for (int i = 0; i < 52; ++i) p[i] = 1.f - 2.f * coded[kPatternAt + i];
    return p;
}

void viterbi(const float* soft, std::vector<uint8_t>& bits) {
    constexpr int kStates = 64, kSteps = kFrameBits + 2 * kOverlap;
    struct Signs {
        float v[4][kStates];                        // two outputs of the branches from s/2 and from s/2 + 32 to the state s
    };
    static const Signs kSigns = [] {
        Signs t;
        for (int s = 0; s < kStates; ++s)
            for (int x = 0; x < 2; ++x) {
                const int sh = (s >> 1 | x << 5) << 1 | (s & 1);
                t.v[2 * x][s] = 1.f - 2.f * static_cast<float>(parity(sh & 0x4F));
                t.v[2 * x + 1][s] = 1.f - 2.f * static_cast<float>(parity(sh & 0x6D));
            }
        return t;
    }();
    std::vector<uint8_t> dec(static_cast<size_t>(kSteps) * kStates);
    float pm[kStates] = {}, a[kStates], b[kStates];
    for (int t = 0; t < kSteps; ++t) {
        const float s1 = soft[2 * t], s2 = soft[2 * t + 1];
        for (int q = 0; q < 32; ++q) {
            a[2 * q] = a[2 * q + 1] = pm[q];
            b[2 * q] = b[2 * q + 1] = pm[q + 32];
        }
        uint8_t* d = &dec[static_cast<size_t>(t) * kStates];
        for (int s = 0; s < kStates; ++s) {
            const float x = a[s] + kSigns.v[0][s] * s1 + kSigns.v[1][s] * s2, y = b[s] + kSigns.v[2][s] * s1 + kSigns.v[3][s] * s2;
            d[s] = y > x;
            pm[s] = std::max(x, y);
        }
        if ((t & 63) == 63) {
            const float top = *std::max_element(pm, pm + kStates);
            for (float& v : pm) v -= top;
        }
    }
    bits.resize(kFrameBits);
    int s = static_cast<int>(std::max_element(pm, pm + kStates) - pm);
    for (int t = kSteps - 1; t >= kOverlap; --t) {
        if (t < kOverlap + kFrameBits) bits[t - kOverlap] = s & 1;
        s = s >> 1 | dec[static_cast<size_t>(t) * kStates + s] << 5;
    }
}

// ------------------------------------------------------------------ Reed-Solomon (255,223): field 0x187, roots beta^(112..143), beta = alpha^11

namespace {

constexpr int kN = 255, kRoots = 32, kFcr = 112, kBeta = 11;

struct Field {
    uint8_t exp[512], log[256] = {}, noise[255];    // noise: sequence of the randomiser
    uint8_t syn[kRoots];                            // roots, as powers of alpha
    Field() {
        int x = 1;
        for (int i = 0; i < 255; ++i) {
            exp[i] = exp[i + 255] = static_cast<uint8_t>(x);
            log[x] = static_cast<uint8_t>(i);
            x <<= 1;
            if (x & 0x100) x ^= 0x187;
        }
        exp[510] = exp[0], exp[511] = exp[1];
        for (int i = 0; i < kRoots; ++i) syn[i] = static_cast<uint8_t>(kBeta * (kFcr + i) % 255);
        int r = 0xFF;                               // x^8 + x^7 + x^5 + x^3 + 1: the output is bit 7 and the new bit enters in bit 0
        for (uint8_t& n : noise) {
            n = 0;
            for (int k = 0; k < 8; ++k) {
                n = static_cast<uint8_t>(n << 1 | r >> 7);
                r = (r << 1 | ((r >> 7 ^ r >> 4 ^ r >> 2 ^ r) & 1)) & 0xFF;
            }
        }
    }
    int mul(int a, int b) const { return a && b ? exp[log[a] + log[b]] : 0; }
    int div(int a, int b) const { return a ? exp[(log[a] + 255 - log[b]) % 255] : 0; }
    int power(int e) const { return exp[((e % 255) + 255) % 255]; }
    int eval(const int* p, int n, int x) const {
        int r = 0;
        while (n--) r = mul(r, x) ^ p[n];
        return r;
    }
};

const Field& field() {
    static const Field f;
    return f;
}

bool syndromes(const uint8_t* cw, int* s) {         // true: some is not zero
    const Field& f = field();
    int any = 0;
    for (int i = 0; i < kRoots; ++i) {
        int r = 0;
        for (int j = 0; j < kN; ++j) r = (r ? f.exp[f.log[r] + f.syn[i]] : 0) ^ cw[j];
        any |= s[i] = r;
    }
    return any;
}

int correct(uint8_t* cw) {                          // errors corrected, -1: too many
    const Field& f = field();
    int s[kRoots];
    if (!syndromes(cw, s)) return 0;
    int lam[kRoots + 1] = {1}, b[kRoots + 1] = {1}, len = 0, m = 1, bb = 1;         // Berlekamp-Massey
    for (int n = 0; n < kRoots; ++n) {
        int d = s[n];
        for (int i = 1; i <= len; ++i) d ^= f.mul(lam[i], s[n - i]);
        if (!d) {
            ++m;
            continue;
        }
        int t[kRoots + 1];
        std::copy(lam, lam + kRoots + 1, t);
        const int c = f.div(d, bb);
        for (int i = 0; i + m <= kRoots; ++i) lam[i + m] ^= f.mul(c, b[i]);
        if (2 * len <= n) {
            len = n + 1 - len;
            std::copy(t, t + kRoots + 1, b);
            bb = d;
            m = 1;
        } else {
            ++m;
        }
    }
    int deg = kRoots;
    while (!lam[deg]) --deg;
    if (deg != len || len > kRoots / 2) return -1;
    int at[kRoots / 2], count = 0;
    for (int j = 0; j < kN; ++j)
        if (!f.eval(lam, len + 1, f.power(-kBeta * (254 - j)))) {
            if (count == len) return -1;
            at[count++] = j;
        }
    if (count != len) return -1;
    int omega[kRoots];
    for (int i = 0; i < kRoots; ++i) {
        omega[i] = 0;
        for (int j = 0; j <= std::min(i, len); ++j) omega[i] ^= f.mul(lam[j], s[i - j]);
    }
    for (int k = 0; k < count; ++k) {               // Forney
        const int loc = 254 - at[k], inv = f.power(-kBeta * loc);
        int dl = 0;
        for (int i = 1; i <= len; i += 2) dl ^= f.mul(lam[i], f.power(f.log[inv] * (i - 1)));
        if (!dl) return -1;
        cw[at[k]] ^= static_cast<uint8_t>(f.mul(f.power(kBeta * loc * (1 - kFcr)), f.div(f.eval(omega, kRoots, inv), dl)));
    }
    return syndromes(cw, s) ? -1 : len;
}

}  // namespace

RsResult decodeFrame(std::vector<uint8_t>& frame) {
    uint8_t* d = &frame[4];
    for (int i = 0; i < 4 * kN; ++i) d[i] ^= field().noise[i % 255];
    RsResult r;
    for (int c = 0; c < 4; ++c) {
        uint8_t cw[kN];
        for (int j = 0; j < kN; ++j) cw[j] = d[4 * j + c];
        const int n = correct(cw);
        if (n < 0) {
            ++r.failed;
            r.ok = false;
            continue;
        }
        r.corrected += n;
        if (n) for (int j = 0; j < kN; ++j) d[4 * j + c] = cw[j];
    }
    return r;
}

// ------------------------------------------------------------------ packets

void PacketAssembler::feed(const uint8_t* v, std::vector<Packet>& out) {
    constexpr int kZone = kVcduBytes - 10, kNone = 2047;
    const int version = v[0] >> 6, vcid = v[1] & 63, ptr = (v[8] << 8 | v[9]) & 0x7FF;
    if (!version || !vcid || vcid == 63) return;
    const uint32_t counter = static_cast<uint32_t>(v[2] << 16 | v[3] << 8 | v[4]);
    const uint8_t* zone = v + 10;
    const auto emit = [&out](const uint8_t* p, size_t n) {
        const int apid = (p[0] << 8 | p[1]) & 0x7FF;
        if (n < 14 || apid == 2047) return;
        out.push_back({apid, (p[2] << 8 | p[3]) & 0x3FFF, std::vector<uint8_t>(p + 14, p + n)});
    };
    const auto size = [](const uint8_t* p) { return static_cast<size_t>(p[4] << 8 | p[5]) + 7; };
    const auto known = channels_.find(vcid);
    Channel& c = channels_[vcid];
    if (known != channels_.end() && counter != ((c.counter + 1) & 0xFFFFFF)) {
        ++gaps;
        c.partial = false;
    }
    c.counter = counter;
    if (c.partial) {
        c.data.insert(c.data.end(), zone, zone + (ptr == kNone ? kZone : std::min(ptr, kZone)));
        if (c.data.size() >= 6 && c.data.size() >= size(c.data.data())) {
            emit(c.data.data(), size(c.data.data()));
            c.partial = false;
        }
    }
    if (ptr == kNone) return;
    c.partial = false;
    for (int off = ptr; off < kZone;) {
        const size_t rest = static_cast<size_t>(kZone - off);
        if (rest < 6 || size(zone + off) > rest) {
            c.data.assign(zone + off, zone + kZone);
            c.partial = true;
            break;
        }
        const size_t n = size(zone + off);
        emit(zone + off, n);
        off += static_cast<int>(n);
    }
}

// ------------------------------------------------------------------ blocks of 8x8: JPEG with the standard luminance tables

namespace {

constexpr int kQuant[64] = {16, 11, 10, 16, 24, 40, 51, 61, 12, 12, 14, 19, 26, 58, 60, 55, 14, 13, 16, 24, 40, 57, 69, 56, 14, 17, 22, 29, 51, 87, 80, 62,
                            18, 22, 37, 56, 68, 109, 103, 77, 24, 35, 55, 64, 81, 104, 113, 92, 49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99};
constexpr uint8_t kZigzag[64] = {0, 1, 5, 6, 14, 15, 27, 28, 2, 4, 7, 13, 16, 26, 29, 42, 3, 8, 12, 17, 25, 30, 41, 43, 9, 11, 18, 24, 31, 40, 44, 53,
                                 10, 19, 23, 32, 39, 45, 52, 54, 20, 22, 33, 38, 46, 51, 55, 60, 21, 34, 37, 47, 50, 56, 59, 61, 35, 36, 48, 49, 57, 58, 62, 63};
constexpr uint8_t kDcBits[16] = {0, 1, 5, 1, 1, 1, 1, 1, 1}, kDcVals[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
constexpr uint8_t kAcBits[16] = {0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 125};
constexpr uint8_t kAcVals[162] = {
    1, 2, 3, 0, 4, 17, 5, 18, 33, 49, 65, 6, 19, 81, 97, 7, 34, 113, 20, 50, 129, 145, 161, 8, 35, 66, 177, 193, 21, 82, 209, 240, 36, 51, 98, 114, 130, 9, 10, 22,
    23, 24, 25, 26, 37, 38, 39, 40, 41, 42, 52, 53, 54, 55, 56, 57, 58, 67, 68, 69, 70, 71, 72, 73, 74, 83, 84, 85, 86, 87, 88, 89, 90, 99, 100, 101, 102, 103, 104,
    105, 106, 115, 116, 117, 118, 119, 120, 121, 122, 131, 132, 133, 134, 135, 136, 137, 138, 146, 147, 148, 149, 150, 151, 152, 153, 154, 162, 163, 164, 165, 166,
    167, 168, 169, 170, 178, 179, 180, 181, 182, 183, 184, 185, 186, 194, 195, 196, 197, 198, 199, 200, 201, 202, 210, 211, 212, 213, 214, 215, 216, 217, 218, 225,
    226, 227, 228, 229, 230, 231, 232, 233, 234, 241, 242, 243, 244, 245, 246, 247, 248, 249, 250};

struct Huffman {
    std::vector<uint16_t> t = std::vector<uint16_t>(65536, 0);      // next 16 bits -> length << 8 | symbol; 0: not a code
    Huffman(const uint8_t* bits, const uint8_t* vals) {
        int code = 0;
        for (int len = 1; len <= 16; ++len, code <<= 1)
            for (int i = 0; i < bits[len - 1]; ++i, ++code)
                std::fill_n(t.begin() + (code << (16 - len)), 1 << (16 - len), static_cast<uint16_t>(len << 8 | *vals++));
    }
};

struct BitReader {
    const uint8_t* p;
    size_t bytes, pos = 0;
    int peek(int n) const {                         // up to 16 bits; zeros after the end
        uint32_t v = 0;
        for (size_t i = pos / 8; i < pos / 8 + 3; ++i) v = v << 8 | (i < bytes ? p[i] : 0);
        return static_cast<int>(v >> (24 - pos % 8 - static_cast<size_t>(n)) & ((1u << n) - 1));
    }
    int magnitude(int size) {
        if (!size) return 0;
        const int v = peek(size);
        pos += static_cast<size_t>(size);
        return v >> (size - 1) ? v : v - ((1 << size) - 1);
    }
};

}  // namespace

int decodeSegment(const uint8_t* data, size_t n, int q, uint8_t (*px)[64], bool& bad) {
    static const Huffman kDc(kDcBits, kDcVals), kAc(kAcBits, kAcVals);
    struct Cosines {
        double v[8][8];
        Cosines() {
            for (int x = 0; x < 8; ++x)
                for (int u = 0; u < 8; ++u) v[x][u] = std::cos((2 * x + 1) * u * kPi / 16) * (u ? 0.5 : std::sqrt(0.125));
        }
    };
    static const Cosines kCos;
    const float f = q > 20 && q < 50 ? 5000.f / static_cast<float>(q) : 200.f - 2.f * static_cast<float>(q);
    double quant[64];
    for (int i = 0; i < 64; ++i) quant[i] = std::max(1.0, std::nearbyint(static_cast<double>(f / 100.f * static_cast<float>(kQuant[i]))));
    BitReader r{data, n};
    int dc = 0;
    bad = true;
    for (int b = 0; b < kMcus; ++b) {
        if (r.pos >= n * 8) return b;
        int code = kDc.t[r.peek(16)];
        if (!code) return b;
        r.pos += code >> 8;
        int z[64] = {};
        z[0] = dc += r.magnitude(code & 255);
        for (int k = 1; k < 64;) {
            if (!(code = kAc.t[r.peek(16)])) return b;
            r.pos += code >> 8;
            const int run = code >> 4 & 15, size = code & 15;
            if (!run && !size) break;
            k += run;
            if (size && k > 63) return b;
            if (size) z[k] = r.magnitude(size);
            ++k;
        }
        double c[64], t[64];
        for (int i = 0; i < 64; ++i) c[i] = z[kZigzag[i]] * quant[i];
        for (int y = 0; y < 8; ++y)                 // rows, then columns
            for (int x = 0; x < 8; ++x) {
                double s = 0;
                for (int u = 0; u < 8; ++u) s += c[8 * y + u] * kCos.v[x][u];
                t[8 * y + x] = s;
            }
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 8; ++x) {
                double s = 128;
                for (int u = 0; u < 8; ++u) s += t[8 * u + x] * kCos.v[y][u];
                px[b][8 * y + x] = static_cast<uint8_t>(std::clamp(std::nearbyint(s), 0.0, 255.0));
            }
    }
    bad = false;
    return kMcus;
}

// ------------------------------------------------------------------ images

int64_t LrptImages::unwrap(int seq) {               // the counter has 14 bits
    if (last_ >= 0) {
        if (seq - last_ < -8192) {
            ++wraps_;
        } else if (seq - last_ > 8192) {            // a late packet, from before the counter went back to 0
            last_ = seq;
            return seq + (wraps_ - 1) * 16384;
        }
    }
    last_ = seq;
    return seq + wraps_ * 16384;
}

void LrptImages::add(const Packet& p) {
    if (p.apid < 64 || p.apid > 69) return;
    if (p.data.size() < 7 || p.data[0] % kMcus || p.data[0] >= kWidth / 8) {
        ++badPackets;
        return;
    }
    const int64_t u = unwrap(p.seq);
    if (stride_) return place(p, u);
    const int key = p.apid << 8 | p.data[0];
    if (firstKey_ < 0) {
        firstKey_ = key;
        firstU_ = u;
    } else if (key == firstKey_ && u > firstU_) {
        stride_ = u - firstU_ >= 15 && u - firstU_ <= 85 ? static_cast<int>(u - firstU_) : 43;
    }
    waiting_.push_back({p, u});
    if (!stride_ && waiting_.size() > 252) stride_ = 43;            // nothing repeated: the usual three channels
    if (!stride_) return;
    for (const Waiting& w : waiting_) place(w.p, w.u);
    waiting_.clear();
}

// The row comes from the counter: a lost packet leaves a hole and does not move the image.
void LrptImages::place(const Packet& p, int64_t u) {
    constexpr int kSlot[6] = {0, 1, 2, 3, 2, 4};    // order of the channels in the stripe; 68 takes the place of 66 in the old configuration
    const int mcu = p.data[0];
    const int64_t start = u - mcu / kMcus - kMcus * kSlot[p.apid - 64];
    if (!based_) base_ = start, based_ = true;
    const double at = std::nearbyint(static_cast<double>(start - base_) / stride_);
    if (at < 0 || at > 4096) return;
    uint8_t px[kMcus][64];
    bool bad;
    const int n = decodeSegment(&p.data[6], p.data.size() - 6, p.data[5], px, bad);
    badPackets += bad;
    if (!n) return;
    const size_t stripe = static_cast<size_t>(at);
    Channel& c = ch_[p.apid];
    if (c.size() <= stripe) c.resize(stripe + 1);
    if (!c[stripe]) {
        c[stripe] = std::make_unique<Stripe>();
        ++stripes_;
    }
    for (int b = 0; b < n; ++b)
        for (int y = 0; y < 8; ++y) std::memcpy(&(*c[stripe])[static_cast<size_t>(y * kWidth + (mcu + b) * 8)], &px[b][8 * y], 8);
    rows_ = std::max(rows_, static_cast<int>(stripe) * 8 + 8);
}

}  // namespace sdr::sat
