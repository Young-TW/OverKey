#include "hit_sound_bank.h"

#include <map>
#include <tuple>

#include "hitsounds.h"

HitSoundBank::HitSoundBank(const fs::path& dir, const Beatmap& map,
                           const std::vector<ManiaNote>& notes, Sound builtin,
                           const Settings& settings) {
    const SampleFolder folder{dir};
    std::map<fs::path, Sound> byPath{{fs::path{}, builtin}};
    auto soundOf = [&](const fs::path& path) {
        const auto [it, added] = byPath.try_emplace(path, builtin);
        if (added) {
            SoundRes res{path.string().c_str()};
            if (res.valid()) {  // 讀不了的檔案以內建打擊聲代替
                it->second = res.get();
                loaded_.push_back(std::move(res));
            }
        }
        return it->second;
    };
    using Key = std::tuple<bool, int, int, int, int, int, int>;
    std::map<Key, std::size_t> known;
    auto setOf = [&](const NoteSound& s, bool tail) {
        const Key key{tail, s.additions, s.normalSet, s.additionSet, s.index, s.volume, s.keySounds};
        const auto [it, added] = known.try_emplace(key, sets_.size());
        if (added) {
            std::vector<Voice> voices;
            for (const HitSample& h : tail ? folder.tail(s) : folder.head(s, map))
                voices.push_back({soundOf(h.path), settings.effectVolume * h.volume / 100.0f});
            sets_.push_back(std::move(voices));
        }
        return it->second;
    };
    for (const ManiaNote& n : notes) {
        const NoteSound sound = settings.mapHitSounds ? n.sound : NoteSound{};
        headSet_.push_back(setOf(sound, false));
        tailSet_.push_back(setOf(sound, true));
    }
}

void HitSoundBank::play(std::size_t note, bool tail) const {
    for (const Voice& v : sets_[(tail ? tailSet_ : headSet_)[note]]) {
        SetSoundVolume(v.sound, v.volume);
        PlaySound(v.sound);
    }
}
