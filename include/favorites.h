#ifndef FAVORITES_H
#define FAVORITES_H

#include <filesystem>
#include <string>
#include <unordered_set>

// 收藏的譜面，以內容雜湊辨識；一行一個，變更時立即寫檔
class Favorites {
public:
    explicit Favorites(std::filesystem::path file);

    bool contains(const std::string& mapHash) const { return hashes_.count(mapHash) != 0; }
    bool toggle(const std::string& mapHash);  // 回傳切換後是否為收藏
    std::size_t size() const { return hashes_.size(); }

private:
    std::filesystem::path file_;
    std::unordered_set<std::string> hashes_;
};

#endif
