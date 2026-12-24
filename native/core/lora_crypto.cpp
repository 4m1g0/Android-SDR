#include "lora.h"

namespace sdr::lora {

static uint8_t twice(uint8_t a) { return static_cast<uint8_t>((a << 1) ^ (a & 0x80 ? 0x1B : 0)); }

static std::array<uint8_t, 256> makeSbox() {
    std::array<uint8_t, 256> s{};
    uint8_t p = 1, q = 1;                                               // q = 1 / p in GF(2^8)
    do {
        p = static_cast<uint8_t>(p ^ twice(p));
        q = static_cast<uint8_t>(q ^ (q << 1));
        q = static_cast<uint8_t>(q ^ (q << 2));
        q = static_cast<uint8_t>(q ^ (q << 4));
        if (q & 0x80) q ^= 0x09;
        const auto rot = [q](int n) { return (q << n) | (q >> (8 - n)); };
        s[p] = static_cast<uint8_t>(q ^ rot(1) ^ rot(2) ^ rot(3) ^ rot(4) ^ 0x63);
    } while (p != 1);
    s[0] = 0x63;
    return s;
}
static const std::array<uint8_t, 256>& sbox() {
    static const std::array<uint8_t, 256> s = makeSbox();
    return s;
}

Aes::Aes(const Bytes& key) {
    const auto& s = sbox();
    const int nk = key.size() >= 32 ? 8 : key.size() >= 24 ? 6 : 4;
    rounds_ = nk + 6;
    for (int i = 0; i < 4 * nk && i < static_cast<int>(key.size()); ++i) rk_[i] = key[i];
    uint8_t rcon = 1;
    for (int i = nk; i < 4 * (rounds_ + 1); ++i) {
        std::array<uint8_t, 4> t{rk_[4 * i - 4], rk_[4 * i - 3], rk_[4 * i - 2], rk_[4 * i - 1]};
        if (i % nk == 0) {
            t = {static_cast<uint8_t>(s[t[1]] ^ rcon), s[t[2]], s[t[3]], s[t[0]]};
            rcon = twice(rcon);
        } else if (nk > 6 && i % nk == 4) {
            for (uint8_t& b : t) b = s[b];
        }
        for (int k = 0; k < 4; ++k) rk_[4 * i + k] = rk_[4 * (i - nk) + k] ^ t[k];
    }
}

Block Aes::encrypt(const Block& in) const {
    const auto& box = sbox();
    Block s, t;
    for (int i = 0; i < 16; ++i) s[i] = in[i] ^ rk_[i];
    for (int r = 1; r <= rounds_; ++r) {
        for (int c = 0; c < 4; ++c)
            for (int k = 0; k < 4; ++k) t[4 * c + k] = box[s[(4 * (c + k) + k) % 16]];
        for (int c = 0; c < 4 && r != rounds_; ++c) {
            uint8_t* a = &t[4 * c];
            const uint8_t all = a[0] ^ a[1] ^ a[2] ^ a[3], a0 = a[0];
            for (int k = 0; k < 4; ++k) a[k] ^= all ^ twice(a[k] ^ (k < 3 ? a[k + 1] : a0));
        }
        for (int i = 0; i < 16; ++i) s[i] = t[i] ^ rk_[16 * r + i];
    }
    return s;
}

Block aesCmac(const Bytes& key, const Bytes& msg) {
    const Aes aes(key);
    const auto shift = [](const Block& b) {
        Block o;
        for (int i = 0; i < 16; ++i) o[i] = static_cast<uint8_t>((b[i] << 1) | (i < 15 ? b[i + 1] >> 7 : 0));
        if (b[0] & 0x80) o[15] ^= 0x87;
        return o;
    };
    const size_t blocks = msg.empty() ? 1 : (msg.size() + 15) / 16;
    const bool whole = !msg.empty() && msg.size() % 16 == 0;
    Block sub = shift(aes.encrypt(Block{})), x{};
    if (!whole) sub = shift(sub);
    for (size_t b = 0; b < blocks; ++b) {
        for (size_t i = 0; i < 16; ++i) {
            const size_t at = 16 * b + i;
            x[i] ^= at < msg.size() ? msg[at] : at == msg.size() ? 0x80 : 0;
            if (b + 1 == blocks) x[i] ^= sub[i];
        }
        x = aes.encrypt(x);
    }
    return x;
}

Bytes aesCtr(const Bytes& key, Block counter, const Bytes& data) {
    const Aes aes(key);
    Bytes out(data);
    for (size_t i = 0; i < out.size(); i += 16) {
        const Block ks = aes.encrypt(counter);
        for (size_t k = 0; k < 16 && i + k < out.size(); ++k) out[i + k] ^= ks[k];
        for (int k = 15; k >= 0 && ++counter[k] == 0; --k) {}
    }
    return out;
}

Bytes aesEcb(const Bytes& key, const Bytes& data) {
    const Aes aes(key);
    Bytes out;
    for (size_t i = 0; i + 16 <= data.size(); i += 16) {
        Block b;
        std::copy_n(data.begin() + static_cast<std::ptrdiff_t>(i), 16, b.begin());
        b = aes.encrypt(b);
        out.insert(out.end(), b.begin(), b.end());
    }
    return out;
}

}  // namespace sdr::lora
