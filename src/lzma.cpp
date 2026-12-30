#include "lzma.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

namespace {

using Prob = std::uint16_t;
constexpr Prob kProbInit = 1024;
constexpr int kProbBits = 11, kMoveBits = 5;
constexpr std::uint32_t kTopValue = 1u << 24;
constexpr std::size_t kMaxOutput = 256u << 20;  // 防止損壞的檔案宣告過大的長度

template <std::size_t N>
constexpr std::array<Prob, N> probs() {
    std::array<Prob, N> a{};
    for (Prob& p : a) p = kProbInit;
    return a;
}

class RangeDecoder {
public:
    RangeDecoder(const std::string& data, std::size_t pos) : data_(data), pos_(pos) {
        next();  // 第一個 byte 恆為 0
        for (int i = 0; i < 4; ++i) code_ = (code_ << 8) | next();
    }
    bool overrun() const { return pos_ > data_.size() + 8; }

    int bit(Prob& p) {
        const std::uint32_t bound = (range_ >> kProbBits) * p;
        int b = 0;
        if (code_ < bound) {
            range_ = bound;
            p = static_cast<Prob>(p + (((1u << kProbBits) - p) >> kMoveBits));
        } else {
            range_ -= bound;
            code_ -= bound;
            p = static_cast<Prob>(p - (p >> kMoveBits));
            b = 1;
        }
        normalize();
        return b;
    }
    std::uint32_t direct(int bits) {
        std::uint32_t v = 0;
        for (; bits > 0; --bits) {
            range_ >>= 1;
            const bool one = code_ >= range_;
            if (one) code_ -= range_;
            v = (v << 1) | (one ? 1u : 0u);
            normalize();
        }
        return v;
    }
    template <std::size_t N>
    std::uint32_t tree(std::array<Prob, N>& p, int bits) {
        std::uint32_t m = 1;
        for (int i = 0; i < bits; ++i) m = (m << 1) | static_cast<std::uint32_t>(bit(p[m]));
        return m - (1u << bits);
    }
    std::uint32_t reverseTree(Prob* p, int bits) {
        std::uint32_t m = 1, v = 0;
        for (int i = 0; i < bits; ++i) {
            const auto b = static_cast<std::uint32_t>(bit(p[m]));
            m = (m << 1) | b;
            v |= b << i;
        }
        return v;
    }

private:
    std::uint32_t next() {
        const std::uint32_t b =
            pos_ < data_.size() ? static_cast<unsigned char>(data_[pos_]) : 0;
        ++pos_;
        return b;
    }
    void normalize() {
        if (range_ < kTopValue) {
            range_ <<= 8;
            code_ = (code_ << 8) | next();
        }
    }
    const std::string& data_;
    std::size_t pos_;
    std::uint32_t range_ = 0xFFFFFFFFu, code_ = 0;
};

struct LengthDecoder {
    std::array<Prob, 2> choice = probs<2>();
    std::array<std::array<Prob, 8>, 16> low, mid;
    std::array<Prob, 256> high = probs<256>();
    LengthDecoder() {
        low.fill(probs<8>());
        mid.fill(probs<8>());
    }
    std::uint32_t decode(RangeDecoder& rc, std::uint32_t posState) {
        if (rc.bit(choice[0]) == 0) return rc.tree(low[posState], 3);
        if (rc.bit(choice[1]) == 0) return 8 + rc.tree(mid[posState], 3);
        return 16 + rc.tree(high, 8);
    }
};

}  // namespace

std::optional<std::string> lzmaDecompress(const std::string& data) {
    if (data.size() < 18) return std::nullopt;
    int props = static_cast<unsigned char>(data[0]);
    if (props >= 9 * 5 * 5) return std::nullopt;
    const int lc = props % 9;
    props /= 9;
    const std::uint32_t lpMask = (1u << (props % 5)) - 1, pbMask = (1u << (props / 5)) - 1;
    std::uint64_t size = 0;
    for (int i = 0; i < 8; ++i)
        size |= static_cast<std::uint64_t>(static_cast<unsigned char>(data[5 + i])) << (8 * i);
    const bool sized = size != ~0ull;  // 否則以結束標記收尾
    if (sized && size > kMaxOutput) return std::nullopt;

    std::vector<Prob> literal(static_cast<std::size_t>(0x300) * (lpMask + 1) << lc, kProbInit);
    auto isMatch = probs<12 * 16>(), isRep0Long = probs<12 * 16>();
    auto isRep = probs<12>(), isRepG0 = probs<12>(), isRepG1 = probs<12>(), isRepG2 = probs<12>();
    std::array<std::array<Prob, 64>, 4> slots;
    slots.fill(probs<64>());
    auto special = probs<1 + 128 - 14>();
    auto align = probs<16>();
    LengthDecoder matchLen, repLen;

    RangeDecoder rc{data, 13};
    std::string out;
    std::uint32_t state = 0, rep0 = 0, rep1 = 0, rep2 = 0, rep3 = 0;
    while (!sized || out.size() < size) {
        if (rc.overrun() || out.size() > kMaxOutput) return std::nullopt;
        const std::uint32_t posState = static_cast<std::uint32_t>(out.size()) & pbMask;
        if (rc.bit(isMatch[state * 16 + posState]) == 0) {
            const std::uint32_t prev = out.empty() ? 0 : static_cast<unsigned char>(out.back());
            const std::size_t ctx =
                ((out.size() & lpMask) << lc) + (prev >> (8 - lc));
            Prob* p = &literal[0x300 * ctx];
            std::uint32_t symbol = 1;
            if (state >= 7) {
                if (rep0 >= out.size()) return std::nullopt;
                std::uint32_t match = static_cast<unsigned char>(out[out.size() - rep0 - 1]);
                do {
                    const std::uint32_t mb = (match >> 7) & 1;
                    match <<= 1;
                    const auto b = static_cast<std::uint32_t>(rc.bit(p[((1 + mb) << 8) + symbol]));
                    symbol = (symbol << 1) | b;
                    if (mb != b) break;
                } while (symbol < 0x100);
            }
            while (symbol < 0x100)
                symbol = (symbol << 1) | static_cast<std::uint32_t>(rc.bit(p[symbol]));
            out += static_cast<char>(symbol & 0xFF);
            state = state < 4 ? 0 : (state < 10 ? state - 3 : state - 6);
            continue;
        }
        std::uint32_t length = 0;
        if (rc.bit(isRep[state]) != 0) {
            if (out.empty()) return std::nullopt;
            if (rc.bit(isRepG0[state]) == 0) {
                if (rc.bit(isRep0Long[state * 16 + posState]) == 0) {
                    state = state < 7 ? 9 : 11;
                    if (rep0 >= out.size()) return std::nullopt;
                    out += out[out.size() - rep0 - 1];
                    continue;
                }
            } else {
                std::uint32_t distance = rep1;
                if (rc.bit(isRepG1[state]) != 0) {
                    distance = rep2;
                    if (rc.bit(isRepG2[state]) != 0) {
                        distance = rep3;
                        rep3 = rep2;
                    }
                    rep2 = rep1;
                }
                rep1 = rep0;
                rep0 = distance;
            }
            length = repLen.decode(rc, posState);
            state = state < 7 ? 8 : 11;
        } else {
            rep3 = rep2;
            rep2 = rep1;
            rep1 = rep0;
            length = matchLen.decode(rc, posState);
            state = state < 7 ? 7 : 10;
            const std::uint32_t slot = rc.tree(slots[std::min<std::uint32_t>(length, 3)], 6);
            rep0 = slot;
            if (slot >= 4) {
                const int direct = static_cast<int>(slot >> 1) - 1;
                rep0 = (2 | (slot & 1)) << direct;
                if (slot < 14) rep0 += rc.reverseTree(special.data() + rep0 - slot, direct);
                else {
                    rep0 += rc.direct(direct - 4) << 4;
                    rep0 += rc.reverseTree(align.data(), 4);
                }
            }
            if (rep0 == 0xFFFFFFFFu) break;  // 結束標記
        }
        if (rep0 >= out.size()) return std::nullopt;
        for (std::uint32_t i = 0; i < length + 2 && (!sized || out.size() < size); ++i)
            out += out[out.size() - rep0 - 1];
    }
    return out;
}

std::string lzmaCompress(const std::string& data) {
    constexpr int kLc = 3;
    std::string out{'\x5D', 0, 0, '\x20', 0};  // lc=3 lp=0 pb=2，字典 2 MB
    for (int i = 0; i < 8; ++i)
        out += static_cast<char>(static_cast<std::uint64_t>(data.size()) >> (8 * i));

    std::uint64_t low = 0;
    std::uint32_t range = 0xFFFFFFFFu;
    std::uint8_t cache = 0;
    std::uint64_t pending = 1;
    auto shiftLow = [&] {
        if (low < 0xFF000000u || low > 0xFFFFFFFFu) {
            const auto carry = static_cast<std::uint8_t>(low >> 32);
            for (std::uint8_t b = cache; pending != 0; --pending, b = 0xFF)
                out += static_cast<char>(b + carry);
            cache = static_cast<std::uint8_t>(low >> 24);
        }
        ++pending;
        low = (low & 0x00FFFFFFu) << 8;
    };
    auto encode = [&](Prob& p, std::uint32_t bit) {
        const std::uint32_t bound = (range >> kProbBits) * p;
        if (bit == 0) {
            range = bound;
            p = static_cast<Prob>(p + (((1u << kProbBits) - p) >> kMoveBits));
        } else {
            low += bound;
            range -= bound;
            p = static_cast<Prob>(p - (p >> kMoveBits));
        }
        while (range < kTopValue) {
            range <<= 8;
            shiftLow();
        }
    };

    std::vector<Prob> literal(static_cast<std::size_t>(0x300) << kLc, kProbInit);
    auto isMatch = probs<4>();
    std::uint32_t prev = 0;
    for (std::size_t i = 0; i < data.size(); ++i) {
        encode(isMatch[i & 3], 0);
        Prob* p = &literal[0x300 * (prev >> (8 - kLc))];
        const std::uint32_t c = static_cast<unsigned char>(data[i]);
        std::uint32_t m = 1;
        for (int b = 7; b >= 0; --b) {
            const std::uint32_t bit = (c >> b) & 1;
            encode(p[m], bit);
            m = (m << 1) | bit;
        }
        prev = c;
    }
    for (int i = 0; i < 5; ++i) shiftLow();
    return out;
}
