#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <vector>

#include "app/collections_screen.h"
#include "app/entry.h"
#include "app/foreign_screen.h"
#include "app/history_screen.h"
#include "app/intro_screen.h"
#include "app/menu.h"
#include "app/play_screen.h"
#include "app/practice_screen.h"
#include "app/result_screen.h"
#include "app/settings_screen.h"
#include "app/stats_screen.h"
#include "calibration.h"
#include "replay_store.h"
#include "rl_compat.h"

namespace {

constexpr const char* kConfigFile = "overkey.cfg";
constexpr const char* kScoresFile = "overkey-scores.txt";
constexpr const char* kFavoritesFile = "overkey-favorites.txt";
constexpr const char* kCollectionsFile = "overkey-collections.txt";
constexpr const char* kCacheFile = "overkey-cache.txt";

// 程式合成短促打擊聲（與 GUI 版相同手法）
Sound makeHitSound() {
    constexpr int sr = 44100;
    constexpr int n = static_cast<int>(sr * 0.05f);
    auto* data = static_cast<short*>(std::malloc(n * sizeof(short)));
    for (int i = 0; i < n; ++i) {
        const float t = static_cast<float>(i) / sr;
        const float env = std::exp(-t * 55.0f);
        const float tone = std::sin(2.0f * PI * 880.0f * t);
        const float noise = (static_cast<float>(std::rand()) / static_cast<float>(RAND_MAX)) * 2.0f - 1.0f;
        const float v = env * (0.6f * tone + 0.4f * noise * std::exp(-t * 180.0f));
        data[i] = static_cast<short>(std::clamp(v, -1.0f, 1.0f) * 28000.0f);
    }
    const Wave w{static_cast<unsigned>(n), static_cast<unsigned>(sr), 16, 1, data};
    const Sound s = LoadSoundFromWave(w);
    UnloadWave(w);
    return s;
}

}  // namespace

int main(int argc, char* argv[]) {
    if (!Terminal::isTTY()) {
        std::fprintf(stderr, "overkey-tui 需要在真正的終端機中執行。\n");
        return 1;
    }

    const fs::path mapsDir = (argc > 1) ? argv[1] : "maps";
    Settings settings = loadSettings(kConfigFile);
    applyTheme(settings);
    ScoreBook scores{kScoresFile};
    MenuCache cache{kCacheFile};  // 排序狀態 + 已算好的摘要/難度（mtime/size 驗證）

    SetTraceLogLevel(LOG_NONE);  // 避免 raylib 訊息汙染終端機畫面
    InitAudioDevice();
    Sound hit = makeHitSound();
    SetSoundVolume(hit, settings.effectVolume);

    {
        Terminal term;  // RAII：raw mode / alt screen / kitty
        // 掃譜與開場並行：大型譜庫不會讓動畫卡住，跳過後也只需等剩餘掃描。
        auto scanned = std::async(std::launch::async,
                                  [&] { return scanMaps(mapsDir, cache, scores); });
        if (settings.showIntro) runStartupIntro(term, settings.effectVolume);
        std::vector<Entry> entries = scanned.get();
        MapImporter importer{mapsDir};  // 背景解壓 .osz/.qp，選單執行期間增量餵進 entries
        importer.start();

        int selected = 0;  // 還原上次退出時選中的歌（path 找不到＝已被刪 → 第一首）
        for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
            if (entries[i].path.string() == cache.selectedPath()) {
                selected = i;
                break;
            }
        }
        Mods mods;
        mods.judge = static_cast<JudgeLevel>(settings.judgeLevel);
        mods.judgeReleases = settings.judgeReleases;
        // 排序／分組狀態：跨場次保留，並經由 overkey-cache.txt 跨啟動保留
        SongListView view{static_cast<SortKey>(cache.sortKey()), cache.sortAsc(), kKeyFilterAll,
                          false, ""};
        Collections collections{kCollectionsFile};
        Favorites favorites{kFavoritesFile};
        auto trimReplays = [&] { cleanReplays(kReplayDir, scores, settings.replayLimitMB); };
        trimReplays();
        while (true) {
            const int choice = runMenu(term, entries, selected, settings, mods, scores, importer,
                                       mapsDir, view, cache, favorites, collections);
            if (choice == kMenuQuit) break;
            if (choice == kMenuSettings) {
                runSettings(term, settings, suggestAudioOffset(scores.all()),
                            entries.empty() ? 4 : entries[selected].keyCount);
                trimReplays();
                saveSettings(settings, kConfigFile);
                SetSoundVolume(hit, settings.effectVolume);  // 套用新音效音量
                continue;
            }
            if (choice == kMenuMods) {
                runModMenu(term, mods);
                settings.judgeLevel = static_cast<int>(mods.judge);
                settings.judgeReleases = mods.judgeReleases;
                saveSettings(settings, kConfigFile);
                continue;
            }
            if (choice == kMenuResult) {  // 歷史最佳結算回放（選單 r 鍵）
                const ScoreRecord rec = scores.best(entries[selected].hash, mods.scoreGroup());
                if (rec.valid) viewResult(term, entries[selected], rec);
                continue;
            }
            if (choice == kMenuCollections) {
                runCollections(term, entries, selected, mapsDir, collections, view.collection);
                continue;
            }
            if (choice == kMenuForeign) {
                int row = 0;
                while (const auto choice = runForeignReplays(term, entries, kReplayDir, row))
                    playSong(term, choice->entry, settings, hit, scores, mods, &choice->replay);
                continue;
            }
            if (choice == kMenuStats) {
                runStats(term, entries, scores);
                continue;
            }
            if (choice == kMenuPractice) {
                const Entry entry = entries[selected];
                Mods practiceMods = mods;  // 練習時調整的倍率不影響正式遊玩
                Practice practice;
                while (runPracticeSetup(term, entry, practiceMods, practice)) {
                    practice.ratePercent = practiceMods.ratePercent;
                    playSong(term, entry, settings, hit, scores, practiceMods, nullptr, &practice);
                    practiceMods.ratePercent = practice.ratePercent;
                }
                continue;
            }
            if (choice == kMenuHistory) {
                const Entry entry = entries[selected];
                int play = -1;
                while (runHistory(term, entry, scores, settings.playerName, play)) {
                    const ScoreRecord rec = scores.history(entry.hash)[play];
                    if (const auto replay = Replay::load(fs::path(kReplayDir) / rec.replay))
                        playSong(term, entry, settings, hit, scores, mods, &*replay);
                }
                continue;
            }
            const float prevSpeed = settings.scrollSpeed;
            const int prevOffset = settings.audioOffsetMs;
            const std::size_t prevPlays = scores.all().size();
            playSong(term, entries[choice], settings, hit, scores, mods);
            trimReplays();
            if (settings.autoOffset && scores.all().size() > prevPlays)
                settings.audioOffsetMs =
                    suggestAudioOffset(scores.all()).value_or(settings.audioOffsetMs);
            // F3/F4 調過速度或自動校正過則存回
            if (settings.scrollSpeed != prevSpeed || settings.audioOffsetMs != prevOffset)
                saveSettings(settings, kConfigFile);
        }
    }  // 還原終端機

    UnloadSound(hit);
    CloseAudioDevice();
    return 0;
}
