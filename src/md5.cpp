#include "md5.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iterator>

std::string md5(const std::string& data) {
    static const std::array<std::uint32_t, 64> kTable = [] {
        std::array<std::uint32_t, 64> t{};
        for (std::size_t i = 0; i < t.size(); ++i)
            t[i] = static_cast<std::uint32_t>(
                std::floor(std::abs(std::sin(static_cast<double>(i + 1))) * 4294967296.0));
        return t;
    }();
    constexpr int kShift[4][4] = {{7, 12, 17, 22}, {5, 9, 14, 20}, {4, 11, 16, 23}, {6, 10, 15, 21}};

    std::string msg = data;
    msg += static_cast<char>(0x80);
    while (msg.size() % 64 != 56) msg += '\0';
    const std::uint64_t bits = static_cast<std::uint64_t>(data.size()) * 8;
    for (int i = 0; i < 8; ++i) msg += static_cast<char>(bits >> (8 * i));

    std::array<std::uint32_t, 4> h{0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u};
    for (std::size_t at = 0; at < msg.size(); at += 64) {
        std::array<std::uint32_t, 16> w{};
        for (std::size_t i = 0; i < 64; ++i)
            w[i / 4] |= static_cast<std::uint32_t>(static_cast<unsigned char>(msg[at + i]))
                        << (8 * (i % 4));
        auto [a, b, c, d] = h;
        for (std::uint32_t i = 0; i < 64; ++i) {
            std::uint32_t f = 0, g = 0;
            if (i < 16) { f = (b & c) | (~b & d); g = i; }
            else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) % 16; }
            else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) % 16; }
            else { f = c ^ (b | ~d); g = (7 * i) % 16; }
            const std::uint32_t next = b + std::rotl(a + f + kTable[i] + w[g], kShift[i / 16][i % 4]);
            a = d;
            d = c;
            c = b;
            b = next;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
    }
    std::string out;
    for (const std::uint32_t v : h)
        for (int i = 0; i < 4; ++i) {
            const unsigned byte = (v >> (8 * i)) & 0xFF;
            out += "0123456789abcdef"[byte >> 4];
            out += "0123456789abcdef"[byte & 15];
        }
    return out;
}

std::string md5File(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in.is_open()) return "";
    return md5(std::string{std::istreambuf_iterator<char>(in), {}});
}
