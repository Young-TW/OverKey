#include "favorites.h"

#include <fstream>
#include <utility>

Favorites::Favorites(std::filesystem::path file) : file_(std::move(file)) {
    std::ifstream in(file_);
    for (std::string line; std::getline(in, line);)
        if (!line.empty()) hashes_.insert(line);
}

bool Favorites::toggle(const std::string& mapHash) {
    if (mapHash.empty()) return false;
    const bool added = hashes_.insert(mapHash).second;
    if (!added) hashes_.erase(mapHash);
    std::ofstream out(file_, std::ios::trunc);
    for (const std::string& h : hashes_) out << h << '\n';
    return added;
}
