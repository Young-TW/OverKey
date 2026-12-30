#ifndef MD5_H
#define MD5_H

#include <filesystem>
#include <string>

// osu! 與 Quaver 以譜面檔的 MD5 辨識譜面；僅供與它們交換資料
std::string md5(const std::string& data);  // 32 位小寫十六進位
std::string md5File(const std::filesystem::path& file);  // 讀不到檔案回傳空字串

#endif
