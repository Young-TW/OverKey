#ifndef APP_MAP_PREVIEW_H
#define APP_MAP_PREVIEW_H

#include <array>
#include <future>
#include <string>
#include <vector>

#include "graphics.h"
#include "loader.h"
#include "menu_info.h"
#include "rl_compat.h"
#include "settings.h"

// 譜面預覽（F1，Quaver 式自動播放）：全畫面迷你軌道，跟隨 hover 副歌試聽同步滾動；
// 無音檔時自走整圖循環。底部為全圖音符密度圖兼播放位置條。
class MapPreview {
public:
    // 目前選取的譜面；info 為 nullptr 表示還在解析，music 為 nullptr 表示沒有試聽
    struct Target {
        int entry;
        const fs::path& path;
        const std::string& label;
        const MenuInfo* info;
        Music* music;
    };

    bool active() const { return active_; }
    void open(Terminal& term);   // 會刪除終端機上的所有圖片
    void close(Terminal& term);
    void invalidate() { placements_.invalidate(); }  // 視窗尺寸改變後呼叫
    void seek(double deltaMs, Music* music);
    // 推進一幀並輸出；終端機還沒消化完上一幀時只推進不繪製
    void frame(Terminal& term, PixelCanvas& canvas, Loader& loader, const Target& target,
               const Settings& settings, const Mods& mods, Clock::time_point now,
               double frameDtMs);

private:
    // 背景圖的建構結果（同遊玩：調暗、image id 200、只傳不顯示）
    struct BgLoad {
        std::string seq;
        int w = 0, h = 0;
        int entry = -1;
    };

    void buildDensity(const MenuInfo& info, int cols);
    void advance(double audioPosMs, double frameDtMs, double rate);
    void updateBackground(Terminal& term, Loader& loader, const Target& target);
    void draw(PixelCanvas& canvas, const Target& target, const Settings& settings,
              const Mods& mods, Clock::time_point now);
    void drawTimeline(PixelCanvas& canvas) const;

    bool active_ = false;
    double time_ = -1.0;       // 平滑播放頭（ms）；<0 ＝ 進場首幀再初始化
    double prevTime_ = 0.0;    // 上一幀播放頭（自動命中偵測用）
    double lastAudio_ = -1.0;  // 上一幀音訊位置（試聽繞回偵測用）
    std::array<Clock::time_point, kMaxKeys> flash_{};  // 各軌自動命中閃光時間
    std::vector<int> density_;  // 全圖音符密度（底部 seek 條）
    double endMs_ = 0.0;        // 最後音符時間（密度圖/時間軸右端）
    int builtFor_ = -1;         // 密度圖已為哪個 entry 建構
    RoundSprites sprites_;      // kitty 圓形音符（shape 2）
    int bgFor_ = -1;            // 背景圖已傳輸的 entry（-1＝無）
    int bgW_ = 0, bgH_ = 0;     // 已傳輸背景的像素尺寸（放置 source crop 用）
    int bgLoadingFor_ = -1;     // 背景建構中的 entry
    std::future<BgLoad> bgLoad_;
    std::vector<ScrollField::View> views_;  // 本幀各捲動群組的狀態
    PlacementDiff placements_;
    std::string out_;
};

#endif
