#ifndef FOREIGN_REPLAY_H
#define FOREIGN_REPLAY_H

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "map.h"
#include "pp.h"
#include "replay.h"

// 其他遊戲的重播：osu!（.osr，僅 mania）與 Quaver（.qr）
struct ForeignReplay {
    enum class Game { Osu, Quaver };
    struct Frame {
        int timeMs;
        std::uint32_t keys;  // bit n = 第 n 軌按住
    };

    Game game = Game::Osu;
    std::string mapMd5;
    std::string player;
    std::int64_t playedAt = 0;  // unix 秒
    Mods mods;                  // 能對應到本遊戲的部分（倍率、Mirror、No LN、Hidden）
    std::string unsupported;    // 無法重現的 mod（例如隨機軌道）；空 = 可以播放
    bool judgesAlike = true;    // 判定規則與 RatingTracker 相同（沒有 Easy、舊版判定等）
    HitCounts counts{};         // 原遊戲記錄的判定次數
    int score = 0;
    int maxCombo = 0;
    std::vector<Frame> frames;

    double accuracy() const;    // 依原遊戲的算法，0..100
    // 換成本遊戲的重播格式；map 為對應的譜面檔
    Replay toReplay(const Beatmap& map, const std::string& mapHash) const;
};

std::optional<ForeignReplay> readOsr(const std::string& data);
std::optional<ForeignReplay> readQr(const std::string& data);
std::optional<ForeignReplay> readForeignReplay(const std::filesystem::path& file);  // 依副檔名

// 匯出的一場。mapMd5 為譜面檔的 MD5；格式由譜面決定（.osu → .osr，.qua → .qr）
struct ReplayExport {
    const Replay& replay;
    const Beatmap& map;
    std::string mapMd5;
    std::string player;
    std::int64_t playedAt;
};
// 回傳檔案內容；無法在該遊戲重現（隨機軌道、該遊戲沒有的倍率）時為空，原因寫入 error
std::string writeOsr(const ReplayExport& e, std::string& error);
std::string writeQr(const ReplayExport& e, std::string& error);

#endif
