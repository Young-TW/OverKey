#ifndef SETTINGS_H
#define SETTINGS_H

#include <array>
#include <filesystem>
#include <span>

class Viewport;

struct Settings {
    static constexpr int kLaneWidthMin = 2, kLaneWidthMax = 24;
    static constexpr int kJudgeRowMin = 3, kJudgeRowMax = 15;

    int audioOffsetMs = 0;       // 加到歌曲時鐘的偏移（正值＝視判定整體延後）
    bool autoOffset = false;     // 每場結束後依最近的打擊誤差調整 audioOffsetMs
    int visualOffsetMs = 0;      // 只移動畫面的偏移（正值＝音符提早抵達判定線，補償螢幕延遲）
    float scrollSpeed = 1.0f;    // 下落速度倍率（越大越快）
    float musicVolume = 0.7f;    // 背景音樂音量 0..1
    float effectVolume = 0.7f;   // 擊打音效音量 0..1
    float noteScale = 1.0f;      // 音符厚度倍率
    int judgeLevel = 1;          // 判定難度：0=Easy 1=Normal 2=Hard
    bool judgeReleases = false;  // 長押尾端依放開時機判定
    bool mapHitSounds = true;    // 依音符播放譜面自帶的音效；false = 全部用同一個打擊聲
    bool scrollVelocity = true;  // 套用譜面的 SV / BPM 變速；false = 等速捲動

    int replayLimitMB = 200;     // replays/ 的容量上限；0 = 不限

    // 外觀
    int theme = 0;               // 軌道配色（見 ui_common 的 themes()）；最後一項為自訂
    std::array<int, 3> customColors{0x66BFFF, 0xEBEBEB, 0xFFCB00};  // 奇數軌、偶數軌、中央軌
    int laneWidth = 12;          // 軌道寬度上限（格）
    int judgeLineRow = 3;        // 判定線距底部的列數
    int noteShape = 0;           // 0=Bar 1=Round 2=Round(kitty 圖片, 實驗性)
    // 7K 鍵位（raylib keycode）；預設 S D F SPACE J K L
    std::array<int, 7> keys{83, 68, 70, 32, 74, 75, 76};
    // 6K 鍵位；預設 S D F J K L
    std::array<int, 6> keys6{83, 68, 70, 74, 75, 76};
    // 5K 鍵位；預設 D F SPACE J K
    std::array<int, 5> keys5{68, 70, 32, 74, 75};
    // 4K 鍵位；預設 D F J K
    std::array<int, 4> keys4{68, 70, 74, 75};

    // 依鍵數取對應鍵位表（支援 4K–7K）；支援範圍外回傳空 span
    std::span<const int> laneKeys(int keyCount) const {
        switch (keyCount) {
            case 4: return keys4;
            case 5: return keys5;
            case 6: return keys6;
            case 7: return keys;
            default: return {};
        }
    }
};

Settings loadSettings(const std::filesystem::path& file);
void saveSettings(const Settings& s, const std::filesystem::path& file);

// 設定畫面：就地調整，離開時由呼叫端存檔。假設視窗已由外層開啟。
class SettingsScreen {
public:
    explicit SettingsScreen(Settings& settings) : s_(settings) {}
    void run(Viewport& vp);  // Esc 返回

private:
    void draw() const;

    Settings& s_;
    int selected_ = 0;
    int rebinding_ = -1;  // 正在等待輸入新鍵的軌道索引，-1 = 無
};

#endif
