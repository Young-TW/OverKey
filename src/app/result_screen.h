#ifndef APP_RESULT_SCREEN_H
#define APP_RESULT_SCREEN_H

#include <array>
#include <string>

#include "entry.h"
#include "pp.h"
#include "scores.h"
#include "ui_common.h"

static_assert(ScoreRecord::kHistBins == PlaySession::kHistBins,
              "ScoreRecord::hist 需與 PlaySession 直方圖同尺寸");

// 結算畫面共用資料：遊玩結束由 PlaySession 填入，選單歷史回放任由 ScoreRecord 填入
struct ResultScreenData {
    std::string title;
    std::string grade;
    std::string mods;                  // 倍率等修改標籤；空 = 無
    double accuracy = 0.0;
    int score = 0;
    int maxCombo = 0;
    RatingEstimate rating{};
    bool hasRating = true;             // 舊紀錄沒有原遊戲判定次數，rating / pp 顯示為 -
    std::array<int, 5> counts{};       // Perfect/Great/Good/Bad/Miss
    std::array<int, PlaySession::kHistBins> hist{};
    int errSamples = 0;
    double meanErrMs = 0.0;
    int suggestedOffsetMs = 0;         // 由呼叫端算好（成績建立時的 offset - mean）
    std::string footer;                // NEW RECORD / BEST / RATE 等；空字串不顯示
    Rgb footerColor = kGray;
    bool footerHighlight = false;      // NEW RECORD 的暗金底條
};

// 遊玩後結算與選單歷史回放共用的繪製（純繪圖，按鍵由呼叫端處理）
void drawResultScreen(PixelCanvas& canvas, int cols, int rows, const ResultScreenData& d);

// 歷史成績：以存檔的紀錄重建結算畫面；難度由譜面即時重算（與遊玩後結算同源），
// QR/pp 由存檔的原遊戲判定次數計算。enter/esc/q 返回選單。
void viewResult(Terminal& term, const Entry& entry, const ScoreRecord& rec);

#endif
