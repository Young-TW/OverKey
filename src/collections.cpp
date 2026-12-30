#include "collections.h"

#include <algorithm>
#include <fstream>
#include <iterator>

#include "binary_io.h"

// 檔案格式：每行一筆，"雜湊 \t 分組名稱"；雜湊為 "-" 的行只宣告分組（保留空分組）

Collections::Collections(std::filesystem::path file) : file_(std::move(file)) {
    std::ifstream in(file_);
    for (std::string line; std::getline(in, line);) {
        const auto tab = line.find('\t');
        if (tab == std::string::npos || tab + 1 >= line.size()) continue;
        const std::string name = line.substr(tab + 1);
        Group* group = findMutable(name);
        if (group == nullptr) {
            groups_.push_back({name, {}});
            group = &groups_.back();
        }
        if (tab > 1) group->maps.insert(line.substr(0, tab));
    }
    std::sort(groups_.begin(), groups_.end(),
              [](const Group& a, const Group& b) { return a.name < b.name; });
}

const Collections::Group* Collections::find(const std::string& name) const {
    const auto it = std::find_if(groups_.begin(), groups_.end(),
                                 [&](const Group& g) { return g.name == name; });
    return it == groups_.end() ? nullptr : &*it;
}

Collections::Group* Collections::findMutable(const std::string& name) {
    return const_cast<Group*>(find(name));
}

bool Collections::create(const std::string& name) {
    if (name.find_first_not_of(' ') == std::string::npos ||
        name.find_first_of("\t\r\n") != std::string::npos || find(name) != nullptr)
        return false;
    const auto at = std::find_if(groups_.begin(), groups_.end(),
                                 [&](const Group& g) { return name < g.name; });
    groups_.insert(at, {name, {}});
    save();
    return true;
}

void Collections::remove(const std::string& name) {
    groups_.erase(std::remove_if(groups_.begin(), groups_.end(),
                                 [&](const Group& g) { return g.name == name; }),
                  groups_.end());
    save();
}

void Collections::toggle(const std::string& name, const std::string& mapHash) {
    Group* group = findMutable(name);
    if (group == nullptr || mapHash.empty()) return;
    if (!group->maps.insert(mapHash).second) group->maps.erase(mapHash);
    save();
}

int Collections::merge(const std::vector<Group>& groups) {
    int added = 0;
    for (const Group& from : groups) {
        std::string name = from.name;
        for (char& c : name)
            if (c == '\t' || c == '\r' || c == '\n') c = ' ';
        create(name);
        if (Group* to = findMutable(name))
            for (const std::string& hash : from.maps) added += to->maps.insert(hash).second;
    }
    save();
    return added;
}

void Collections::save() const {
    // 先寫暫存檔再換上，中途中斷不會弄丟分組
    std::filesystem::path tmp = file_;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        for (const Group& g : groups_) {
            out << "-\t" << g.name << '\n';
            for (const std::string& hash : g.maps) out << hash << '\t' << g.name << '\n';
        }
        if (!out.flush()) return;
    }
    std::error_code ec;
    std::filesystem::rename(tmp, file_, ec);
}

std::vector<Collections::Group> readOsuCollections(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    const std::string data{std::istreambuf_iterator<char>(in), {}};
    ByteReader r{data};
    r.i32();  // 資料庫版本
    const int count = r.i32();
    std::vector<Collections::Group> out;
    for (int i = 0; i < count && r.ok(); ++i) {
        Collections::Group g;
        g.name = r.osuString();
        const int maps = r.i32();
        for (int j = 0; j < maps && r.ok(); ++j) g.maps.insert(r.osuString());
        g.maps.erase("");
        out.push_back(std::move(g));
    }
    if (!r.ok()) out.clear();
    return out;
}
