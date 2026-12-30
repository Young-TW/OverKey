#include "hitsounds.h"

#include <algorithm>
#include <cctype>
#include <iterator>
#include <system_error>
#include <utility>

namespace fs = std::filesystem;

namespace {

constexpr const char* kExtensions[] = {".wav", ".ogg", ".mp3", ".flac"};

std::string normalize(std::string s) {
    for (char& c : s)
        c = c == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

}  // namespace

SampleFolder::SampleFolder(fs::path dir) : dir_(std::move(dir)), fallback_(findHitSound(dir_)) {
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(
             dir_, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const std::string ext = normalize(it->path().extension().string());
        if (std::find(std::begin(kExtensions), std::end(kExtensions), ext) == std::end(kExtensions))
            continue;
        files_[normalize(it->path().lexically_relative(dir_).generic_string())] = it->path();
    }
}

fs::path SampleFolder::find(const std::string& file) const {
    const std::string name = normalize(file);
    if (const auto it = files_.find(name); it != files_.end()) return it->second;
    const auto slash = name.rfind('/');
    const auto dot = name.rfind('.');
    const bool hasExt = dot != std::string::npos && (slash == std::string::npos || dot > slash);
    const std::string stem = hasExt ? name.substr(0, dot) : name;
    for (const char* ext : kExtensions)
        if (const auto it = files_.find(stem + ext); it != files_.end()) return it->second;
    return {};
}

fs::path SampleFolder::sampleFile(int set, const char* name, int index) const {
    if (index < 1) return {};  // 0 = 玩家面板的音效，不使用譜包的檔案
    constexpr const char* kSets[] = {"normal", "normal", "soft", "drum"};
    return find(std::string(kSets[std::clamp(set, 0, 3)]) + "-hit" + name +
                (index > 1 ? std::to_string(index) : ""));
}

std::vector<HitSample> SampleFolder::head(const NoteSound& sound, const Beatmap& map) const {
    std::vector<HitSample> out;
    if (sound.keySounds >= 0) {
        for (const KeySound& k : map.keySounds[static_cast<std::size_t>(sound.keySounds)])
            if (fs::path p = find(k.file); !p.empty()) out.push_back({std::move(p), k.volume});
        if (!out.empty()) return out;
    }
    fs::path normal = sampleFile(sound.normalSet, "normal", sound.index);
    out.push_back({normal.empty() ? fallback_ : std::move(normal), sound.volume});
    constexpr std::pair<int, const char*> kAdditions[] = {
        {NoteSound::kWhistle, "whistle"}, {NoteSound::kFinish, "finish"}, {NoteSound::kClap, "clap"}};
    for (const auto& [bit, name] : kAdditions)
        if ((sound.additions & bit) != 0)
            if (fs::path p = sampleFile(sound.additionSet, name, sound.index); !p.empty())
                out.push_back({std::move(p), sound.volume});
    return out;
}

std::vector<HitSample> SampleFolder::tail(const NoteSound& sound) const {
    if (sound.keySounds >= 0) return {};
    fs::path normal = sampleFile(sound.normalSet, "normal", sound.index);
    return {{normal.empty() ? fallback_ : std::move(normal), sound.volume}};
}
