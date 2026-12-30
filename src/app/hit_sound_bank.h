#ifndef APP_HIT_SOUND_BANK_H
#define APP_HIT_SOUND_BANK_H

#include <vector>

#include "map.h"
#include "raii.h"
#include "settings.h"
#include "ui_common.h"

// 一張譜面的打擊聲：開場時載入所有用到的取樣，遊玩中只負責觸發
class HitSoundBank {
public:
    // notes 的順序即 play() 的索引；builtin 為內建打擊聲（不持有）
    HitSoundBank(const fs::path& dir, const Beatmap& map, const std::vector<ManiaNote>& notes,
                 Sound builtin, const Settings& settings);

    void play(std::size_t note, bool tail) const;

private:
    struct Voice {
        Sound sound;
        float volume;
    };
    std::vector<SoundRes> loaded_;
    std::vector<std::vector<Voice>> sets_;        // 不重複的取樣組合
    std::vector<std::size_t> headSet_, tailSet_;  // 各音符使用的組合
};

#endif
