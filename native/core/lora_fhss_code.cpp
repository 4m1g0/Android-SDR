// LR-FHSS frames: coding, decoding and hop sequences (port of websdr/apps/lora/lrfhss.py).  The format is the one of Semtech's radio-independent encoder
// (lr_fhss_mac.c, Clear BSD licence: native/third_party/README.md).
#include <algorithm>
#include <cmath>

#include "lora_fhss.h"

namespace sdr::lora::fhss {

static constexpr int kChannels[kWidths] = {80, 176, 280, 376, 688, 792, 1480, 1584, 3120, 3224};
static constexpr uint32_t kSyncWord = 0x2C0F7995;
static constexpr double kGrids[2] = {25390.625, 3906.25};

double widthHz(int bw) { return kChannels[bw] * kBitRate; }
double gridHz(int grid) { return kGrids[grid]; }
const char* crName(int cr) {
    static const char* names[] = {"5/6", "2/3", "1/2", "1/3"};
    return names[cr];
}
const char* dataRate(const Params& p) {
    if (p.cr != 3 && p.cr != 1) return nullptr;
    const bool slow = p.cr == 3;
    if (p.grid) return p.bw == 2 ? (slow ? "EU868 DR8" : "EU868 DR9") : p.bw == 4 ? (slow ? "EU868 DR10" : "EU868 DR11") : nullptr;
    return p.bw == 8 ? (slow ? "US915 DR5" : "US915 DR6") : nullptr;
}

bool Params::valid() const {
    if (cr < 0 || cr > 3 || bw < 0 || bw >= kWidths || grid < 0 || grid > 1 || headers < 1 || headers > 4 || (!grid && bw < 6)) return false;
    return hopId >= 0 && hopId < (!grid || bw < 4 ? 384 : 512);
}

// ------------------------------------------------------------------ bits, CRC, whitening

static Bits toBits(const Bytes& b) {
    Bits o;
    for (uint8_t v : b)
        for (int i = 7; i >= 0; --i) o.push_back(v >> i & 1);
    return o;
}

static Bytes toBytes(const Bits& b) {
    Bytes o((b.size() + 7) / 8);
    for (size_t i = 0; i < b.size(); ++i) o[i / 8] = static_cast<uint8_t>(o[i / 8] | b[i] << (7 - i % 8));
    return o;
}

static int crc8(const uint8_t* p, size_t n) {
    int c = 0xFF;
    for (size_t i = 0; i < n; ++i) {
        c ^= p[i];
        for (int k = 0; k < 8; ++k) c = (c & 0x80 ? c << 1 ^ 0x2F : c << 1) & 0xFF;
    }
    return c;
}

static int crc16(const uint8_t* p, size_t n) {
    int c = 0xFFFF;
    for (size_t i = 0; i < n; ++i) {
        c ^= p[i] << 8;
        for (int k = 0; k < 8; ++k) c = (c & 0x8000 ? c << 1 ^ 0x755B : c << 1) & 0xFFFF;
    }
    return c;
}

static uint8_t whitening(size_t i) {
    static const Bytes table = [] {
        Bytes t;
        int r = 0xFF;
        for (int k = 0; k < 256; ++k) {
            t.push_back(static_cast<uint8_t>(r));
            r = (r << 1 | ((r >> 7 ^ r >> 5 ^ r >> 4 ^ r >> 3) & 1)) & 0xFF;
        }
        return t;
    }();
    return table[i & 255];
}
static uint8_t swapped(int b) { return static_cast<uint8_t>(b << 4 | b >> 4); }

// ------------------------------------------------------------------ convolutional codes

// Rate 1/n code of k bits of memory: next state = 2 state + bit.  The first bit sent is the most significant of the output word.
class Code {
public:
    Code(int k, std::vector<int> gens) : n_(static_cast<int>(gens.size())), states_(1 << (k - 1)), k_(k) {
        for (int reg = 0; reg < 2 * states_; ++reg) {
            int w = 0;
            for (int g : gens) w = w << 1 | parity(reg & g);
            word_.push_back(static_cast<uint8_t>(w));
        }
    }

    Bits encode(const Bits& bits, bool tailBiting) const {
        int s = 0;
        if (tailBiting)
            for (size_t i = bits.size() - static_cast<size_t>(k_ - 1); i < bits.size(); ++i) s = (s << 1 | bits[i]) & (states_ - 1);
        Bits o;
        for (uint8_t b : bits) {
            const int reg = s << 1 | b;
            for (int j = n_ - 1; j >= 0; --j) o.push_back(word_[static_cast<size_t>(reg)] >> j & 1);
            s = reg & (states_ - 1);
        }
        return o;
    }

    // It ends in state 0, or where it began if tailBiting (every one is tried).
    Bits decode(const std::vector<float>& soft, bool tailBiting) const {
        const size_t bits = soft.size() / static_cast<size_t>(n_);
        const int S = states_, H = S / 2;
        std::vector<uint64_t> back(bits);
        Bits out(bits);
        float best = 0;
        for (int start = 0; start < (tailBiting ? S : 1); ++start) {
            float a[64], b[64], *m = a, *t = b;
            std::fill_n(m, S, -1e30f);
            m[start] = 0;
            for (size_t i = 0; i < bits; ++i) {
                float metric[16];
                for (int w = 0; w < 1 << n_; ++w) {
                    metric[w] = 0;
                    for (int j = 0; j < n_; ++j) {
                        const float v = soft[i * static_cast<size_t>(n_) + static_cast<size_t>(j)];
                        metric[w] += w >> (n_ - 1 - j) & 1 ? -v : v;
                    }
                }
                uint64_t bk = 0;
                for (int s = 0; s < S; ++s) {
                    const float x = m[s >> 1] + metric[word_[static_cast<size_t>(s)]], y = m[(s >> 1) + H] + metric[word_[static_cast<size_t>(s + S)]];
                    t[s] = y > x ? y : x;
                    bk |= static_cast<uint64_t>(y > x) << s;
                }
                back[i] = bk;
                std::swap(m, t);
            }
            const int end = tailBiting ? start : 0;
            if (start && m[end] <= best) continue;
            best = m[end];
            int s = end;
            for (size_t i = bits; i-- > 0;) {
                out[i] = s & 1;
                s = (s >> 1) + (back[i] >> s & 1 ? H : 0);
            }
        }
        return out;
    }

private:
    static int parity(int v) {
        int p = 0;
        for (; v; v >>= 1) p ^= v & 1;
        return p;
    }
    int n_, states_, k_;
    std::vector<uint8_t> word_;                     // by register: 2 state + bit
};

static const Code& headerCode() {
    static const Code c(5, {0b11101, 0b10011});
    return c;
}
static const Code& dataCode() {
    static const Code c(7, {0b1101101, 0b1001111, 0b1010111});
    return c;
}

// ------------------------------------------------------------------ header

static const std::vector<size_t>& headerOrder() {   // in which the 80 coded bits are sent
    static const std::vector<size_t> order = [] {
        std::vector<size_t> o;
        for (size_t q = 0; q < 4; ++q)
            for (size_t first = q; first < 18; first += 4)
                for (size_t i = first; i < 80; i += 18) o.push_back(i);
        return o;
    }();
    return order;
}

Bits headerBits(const Params& p, int length, int index) {
    Bytes raw{static_cast<uint8_t>(length), static_cast<uint8_t>(p.cr << 3 | p.grid << 2 | (p.hopping ? 2 : 0) | p.bw >> 3),
              static_cast<uint8_t>((p.bw & 7) << 5 | p.hopId >> 4), static_cast<uint8_t>((p.hopId & 15) << 4 | index << 2)};
    raw.push_back(static_cast<uint8_t>(crc8(raw.data(), 4)));
    const Bits coded = headerCode().encode(toBits(raw), true);
    Bits o{0, 0};
    for (size_t i = 0; i < 40; ++i) o.push_back(coded[headerOrder()[i]]);
    for (int i = 31; i >= 0; --i) o.push_back(kSyncWord >> i & 1);
    for (size_t i = 40; i < 80; ++i) o.push_back(coded[headerOrder()[i]]);
    return o;
}

std::optional<Header> decodeHeader(const std::vector<float>& soft) {
    if (soft.size() != kHeaderBits) return {};
    std::vector<float> coded(80);
    for (size_t i = 0; i < 80; ++i) coded[headerOrder()[i]] = soft[i < 40 ? i + 2 : i + 34];
    const Bytes raw = toBytes(headerCode().decode(coded, true));
    if (crc8(raw.data(), 4) != raw[4] || raw[1] >> 5 || raw[3] & 3) return {};
    Header h;
    h.length = raw[0];
    h.index = raw[3] >> 2 & 3;
    h.raw = raw;
    h.p.cr = raw[1] >> 3 & 3, h.p.grid = raw[1] >> 2 & 1, h.p.hopping = raw[1] & 2, h.p.bw = (raw[1] & 1) << 3 | raw[2] >> 5;
    h.p.hopId = (raw[2] & 31) << 4 | raw[3] >> 4, h.p.headers = h.index + 1;
    if (!h.p.valid()) return {};
    return h;
}

// ------------------------------------------------------------------ data

static std::vector<size_t> interleaver(size_t n) {  // position in the coded bits of each bit sent
    size_t root = 0;
    while (root * root < n) ++root;
    const size_t step = 2 * root, down = root >> 1;
    std::vector<size_t> o(n);
    size_t pos = 0, st = 0, first = 0;
    for (size_t i = 0; i < n; ++i) {
        o[i] = pos;
        pos += step;
        if (pos < n) continue;
        st += down;
        if (st >= step) st = ++first;
        pos = st;
    }
    return o;
}

static size_t infoBits(int length) { return static_cast<size_t>((length + 2) * 8 + 6); }

static std::vector<size_t> kept(size_t info, int cr) {      // of the 3 bits per bit of information
    static const char* const masks[] = {"110010100010100", "110010", "110", "1"};
    const std::string m = masks[cr];
    std::vector<size_t> o;
    for (size_t i = 0; i < 3 * info; ++i)
        if (m[i % m.size()] == '1') o.push_back(i);
    return o;
}

std::vector<int> fragments(int length, int cr) {
    const int n = static_cast<int>(kept(infoBits(length), cr).size());
    std::vector<int> o(static_cast<size_t>(n / kFragmentBits), kFragmentBits);
    if (n % kFragmentBits) o.push_back(n % kFragmentBits);
    return o;
}

Bits encodeData(const Bytes& payload, int cr) {
    Bytes w;
    for (size_t i = 0; i < payload.size(); ++i) w.push_back(swapped(payload[i] ^ whitening(i)));
    const int crc = crc16(w.data(), w.size());
    w.push_back(static_cast<uint8_t>(crc >> 8));
    w.push_back(static_cast<uint8_t>(crc));
    Bits bits = toBits(w);
    bits.resize(bits.size() + 6);
    const Bits coded = dataCode().encode(bits, false);
    const std::vector<size_t> k = kept(bits.size(), cr), at = interleaver(k.size());
    Bits o;
    for (size_t p : at) o.push_back(coded[k[p]]);
    return o;
}

Data decodeData(const std::vector<float>& soft, int length, int cr) {
    const size_t info = infoBits(length);
    const std::vector<size_t> k = kept(info, cr), at = interleaver(k.size());
    std::vector<float> full(3 * info);
    for (size_t i = 0; i < std::min(k.size(), soft.size()); ++i) full[k[at[i]]] = soft[i];
    Bits bits = dataCode().decode(full, false);
    bits.resize(info - 6);
    Bytes raw = toBytes(bits);
    Data d;
    const size_t n = raw.size() - 2;
    d.calc = crc16(raw.data(), n);
    d.rx = raw[n] << 8 | raw[n + 1];
    d.ok = d.calc == d.rx;
    for (size_t i = 0; i < n; ++i) d.payload.push_back(static_cast<uint8_t>(swapped(raw[i]) ^ whitening(i)));
    return d;
}

double airtimeMs(int length, int cr, int headers) {
    int bits = headers * kHeaderBits;
    for (int n : fragments(length, cr)) bits += n + kGuardBits;
    return bits / kBitRate * 1000;
}

// ------------------------------------------------------------------ hops

std::vector<double> hopOffsets(const Params& p, int n) {
    const int N = kChannels[p.bw] / (p.grid ? 8 : 52);
    std::vector<double> hz;
    int state = 6, poly = 264, seed = p.hopId;
    if (N <= 62) {
        static constexpr int polys[] = {33, 45, 48, 51, 54, 57};
        state = N >= 60 ? 56 : 6;
        poly = polys[std::min(p.hopId >> 6, 5)];
        seed = p.hopId & 63;
    } else if (N <= 99) {
        static constexpr int polys[] = {65, 68, 71, 72};
        poly = polys[p.hopId >> 7 & 3];
        seed = p.hopId & 127;
    } else if (N <= 198) {
        poly = p.hopId >> 8 ? 149 : 142;
        seed = p.hopId & 255;
    }
    for (int i = 0; i < 4 + n; ++i) {
        int t = p.hopId % N;
        if (p.hopping) {
            int hop;
            do {
                state = state >> 1 ^ (state & 1 ? poly : 0);
                hop = seed == state ? seed : seed ^ state;
            } while (hop > N);
            t = hop - 1;
        }
        if (t >= N >> 1) t -= N;
        double f = -t * kGrids[p.grid] - (1 + N % 2) * (p.grid ? 4 : 26) * kBitRate;
        if (p.hopping && (i == 0 || i == 2)) f += kBitRate / 2;     // headers with an even number of headers left, themselves included
        hz.push_back(f);
    }
    return hz;
}

}  // namespace sdr::lora::fhss
