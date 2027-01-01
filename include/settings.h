#ifndef SETTINGS_H
#define SETTINGS_H

#include <array>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include "map.h"

struct Settings {
    static constexpr int kLaneWidthMin = 2, kLaneWidthMax = 24;
    static constexpr int kJudgeRowMin = 3, kJudgeRowMax = 15;

    std::string playerName = "OverKey";  // 寫入匯出的重播；只能在設定檔修改
    int audioOffsetMs = 0;       // 加到歌曲時鐘的偏移（正值＝視判定整體延後）
    bool autoOffset = false;     // 每場結束後依最近的打擊誤差調整 audioOffsetMs
    int visualOffsetMs = 0;      // 只移動畫面的偏移（正值＝音符提早抵達判定線，補償螢幕延遲）
    float scrollSpeed = 1.0f;    // 下落速度倍率（越大越快）
    float musicVolume = 0.7f;    // 背景音樂音量 0..1
    float effectVolume = 0.7f;   // 擊打音效音量 0..1
    float noteScale = 1.0f;      // 音符厚度倍率
    int judgeLevel = 1;          // 判定難度：0=Easy 1=Normal 2=Hard
    bool judgeReleases = false;  // 長押尾端依放開時機判定
    bool showGhost = true;       // 遊玩中顯示與最佳成績重播的分數差
    bool keepPitch = false;      // 改變倍率時維持原本的音高
    bool mapHitSounds = true;    // 依音符播放譜面自帶的音效；false = 全部用同一個打擊聲
    bool scrollVelocity = true;  // 套用譜面的 SV / BPM 變速；false = 等速捲動
    bool showIntro = true;       // 啟動時播放 Kitty 圖像動畫與合成音效；任意按鍵可跳過

    int replayLimitMB = 200;     // replays/ 的容量上限；0 = 不限

    // 外觀
    int theme = 0;               // 軌道配色（見 ui_common 的 themes()）；最後一項為自訂
    std::array<int, 3> customColors{0x66BFFF, 0xEBEBEB, 0xFFCB00};  // 奇數軌、偶數軌、中央軌
    int laneWidth = 12;          // 軌道寬度上限（格）
    int judgeLineRow = 3;        // 判定線距底部的列數
    int noteShape = 0;           // 0=Bar 1=Round 2=Round(kitty 圖片, 實驗性)
    // 各鍵數的鍵位，索引為鍵數（0 不使用）；字母存大寫，其餘為字元碼
    std::array<std::vector<int>, kMaxKeys + 1> keys{{
        {},
        {' '},
        {'F', 'J'},
        {'F', ' ', 'J'},
        {'D', 'F', 'J', 'K'},
        {'D', 'F', ' ', 'J', 'K'},
        {'S', 'D', 'F', 'J', 'K', 'L'},
        {'S', 'D', 'F', ' ', 'J', 'K', 'L'},
        {'A', 'S', 'D', 'F', 'J', 'K', 'L', ';'},
        {'A', 'S', 'D', 'F', ' ', 'J', 'K', 'L', ';'},
        {'A', 'S', 'D', 'F', 'V', 'N', 'J', 'K', 'L', ';'},
    }};

    // 該鍵數的鍵位表；支援範圍外回傳空 span
    std::span<const int> laneKeys(int keyCount) const {
        if (keyCount < kMinKeys || keyCount > kMaxKeys) return {};
        return keys[static_cast<std::size_t>(keyCount)];
    }
};

Settings loadSettings(const std::filesystem::path& file);
void saveSettings(const Settings& s, const std::filesystem::path& file);

#endif
