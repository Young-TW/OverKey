#ifndef LZMA_H
#define LZMA_H

#include <optional>
#include <string>

// .lzma（LZMA alone）格式：osu! 與 Quaver 的重播以此壓縮
std::optional<std::string> lzmaDecompress(const std::string& data);
// 只使用字面編碼（不找重複片段）：壓縮率普通，但任何解碼器都能讀
std::string lzmaCompress(const std::string& data);

#endif
