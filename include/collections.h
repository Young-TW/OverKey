#ifndef COLLECTIONS_H
#define COLLECTIONS_H

#include <filesystem>
#include <functional>
#include <set>
#include <string>
#include <vector>

// 譜面分組。譜面以內容雜湊辨識；變更時立即寫檔
class Collections {
public:
    struct Group {
        std::string name;
        std::set<std::string> maps;  // 譜面內容雜湊
    };

    explicit Collections(std::filesystem::path file);

    const std::vector<Group>& groups() const { return groups_; }
    const Group* find(const std::string& name) const;

    bool create(const std::string& name);  // 名稱空白或重複時回傳 false
    void remove(const std::string& name);
    void toggle(const std::string& name, const std::string& mapHash);
    // 併入同名分組（沒有則新建）；回傳新加入的譜面數
    int merge(const std::vector<Group>& groups);

private:
    void save() const;
    Group* findMutable(const std::string& name);

    std::filesystem::path file_;
    std::vector<Group> groups_;  // 依名稱排序
};

// 讀取 osu! 的 collection.db；maps 內為譜面檔的 MD5。格式錯誤回傳空清單
std::vector<Collections::Group> readOsuCollections(const std::filesystem::path& file);

#endif
