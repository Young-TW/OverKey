#ifndef BINARY_IO_H
#define BINARY_IO_H

#include <bit>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>

// 讀取整個檔案；不存在或不是一般檔案時回傳空字串（Linux 開得了資料夾，但讀取會拋出例外）
inline std::string readWholeFile(const std::filesystem::path& file) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) return "";
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// osu! / Quaver 二進位檔案（.NET BinaryReader 格式，little-endian）的讀寫

class ByteReader {
public:
    explicit ByteReader(const std::string& data) : data_(data) {}

    bool ok() const { return ok_; }  // 曾讀超出範圍時為 false；之後讀到的都是 0
    std::size_t position() const { return pos_; }

    std::uint8_t u8() { return static_cast<std::uint8_t>(integer(1)); }
    std::uint16_t u16() { return static_cast<std::uint16_t>(integer(2)); }
    std::int32_t i32() { return static_cast<std::int32_t>(integer(4)); }
    std::int64_t i64() { return static_cast<std::int64_t>(integer(8)); }
    float f32() { return std::bit_cast<float>(static_cast<std::uint32_t>(integer(4))); }
    std::string bytes(std::size_t n) {
        if (n > data_.size() - pos_) {
            ok_ = false;
            pos_ = data_.size();
            return "";
        }
        pos_ += n;
        return data_.substr(pos_ - n, n);
    }
    std::string rest() { return bytes(data_.size() - pos_); }
    std::string netString() {  // ULEB128 長度 + UTF-8
        std::size_t n = 0;
        for (int shift = 0; shift < 35; shift += 7) {
            const std::uint8_t b = u8();
            n |= static_cast<std::size_t>(b & 0x7F) << shift;
            if ((b & 0x80) == 0) break;
        }
        return bytes(n);
    }
    std::string osuString() { return u8() == 0 ? "" : netString(); }  // 前置 1 byte 表示是否存在

private:
    std::uint64_t integer(std::size_t n) {
        const std::string s = bytes(n);
        std::uint64_t v = 0;
        for (std::size_t i = 0; i < s.size(); ++i)
            v |= static_cast<std::uint64_t>(static_cast<unsigned char>(s[i])) << (8 * i);
        return v;
    }
    const std::string& data_;
    std::size_t pos_ = 0;
    bool ok_ = true;
};

class ByteWriter {
public:
    std::string data;

    void u8(int v) { integer(static_cast<std::uint64_t>(v), 1); }
    void u16(int v) { integer(static_cast<std::uint64_t>(v), 2); }
    void i32(std::int64_t v) { integer(static_cast<std::uint64_t>(v), 4); }
    void i64(std::int64_t v) { integer(static_cast<std::uint64_t>(v), 8); }
    void f32(float v) { integer(std::bit_cast<std::uint32_t>(v), 4); }
    void netString(const std::string& s) {
        std::size_t n = s.size();
        for (; n >= 0x80; n >>= 7) u8(static_cast<int>((n & 0x7F) | 0x80));
        u8(static_cast<int>(n));
        data += s;
    }
    void osuString(const std::string& s) {
        u8(0x0b);
        netString(s);
    }

private:
    void integer(std::uint64_t v, int n) {
        for (int i = 0; i < n; ++i) data += static_cast<char>(v >> (8 * i));
    }
};

#endif
