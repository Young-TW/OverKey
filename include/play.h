#ifndef PLAY_H
#define PLAY_H

#include <array>
#include <cstddef>
#include <vector>

#include "map.h"
#include "scores.h"

// 判定等級與音符狀態：前端無關的核心型別。
enum class Judgment { None, Perfect, Great, Good, Bad, Miss };
enum class NoteState { Idle, Holding, Done };  // Holding 僅用於長押

const char* judgeName(Judgment j);

// 平滑歌曲時鐘：每幀以 frame delta 前進，並以微幅變速持續貼齊音訊播放位置
// （起播誤差、音效卡與系統時鐘的漂移都會收斂到 0）。完全不碰渲染/音訊 API。
class SongClock {
public:
    explicit SongClock(double leadInMs) : timeMs_(-leadInMs) {}

    // frameDeltaMs：本幀經過的毫秒；audioPosMs：此刻聽到的音訊位置(ms，須為連續值)，<0 表示無音訊。
    void tick(double frameDeltaMs, double audioPosMs);

    // rate mod：開始後歌曲時間以 rate× 前進（音訊需另外 SetMusicPitch(rate) 對齊）。
    void setRate(double r) { rate_ = (r > 0.0) ? r : 1.0; }

    // 下一個有效的音訊位置直接對齊（起播／尋址／恢復播放後，那一刻的誤差不值得慢慢收）
    void reanchor() { anchorPending_ = true; }

    // 為消除 errMs 誤差，本幀（frameDeltaMs）應加上的修正量；變速幅度限制在察覺不到的範圍
    static double slew(double errMs, double frameDeltaMs);

    double timeMs() const { return timeMs_; }
    bool running() const { return started_; }          // 已過開場倒數
    bool startedThisTick() const { return startedThisTick_; }  // 本幀剛跨過 0

    // 直接跳到指定時間（跳過前奏用）；視為已開始
    void seek(double ms) {
        timeMs_ = ms;
        started_ = true;
        startedThisTick_ = false;
        anchorPending_ = true;
        lastAudioPosMs_ = -1.0;  // 往回跳時，先前的音訊位置不能再當作「仍在推進」的基準
    }

private:
    double timeMs_;
    double rate_ = 1.0;
    double lastAudioPosMs_ = -1.0;  // 上一幀的音訊位置（偵測凍結 / 繞回用），<0 = 尚未見過音訊
    bool started_ = false;
    bool startedThisTick_ = false;
    bool anchorPending_ = true;
};

// 一局的判定規則
struct PlayRules {
    double rate = 1.0;  // 播放倍率；判定窗隨之放大，使實際毫秒數不變
    double windowScale = 1.0;  // 判定難度：> 1 較寬鬆
    // 長押尾端依放開時機判定（窗寬 1.5 倍，一直不放算 Miss）；false = 按住到尾即 Perfect
    bool judgeReleases = false;
};

// 一局遊玩的純邏輯：音符狀態、判定、計分、統計。
// 只吃「時間」與「按鍵事件」，不碰渲染/輸入/音訊；命中以事件回報給前端做聲光。
class PlaySession {
public:
    static constexpr int kCols = kMaxKeys;
    static constexpr int kHistBins = 41;
    // Perfect / Great / Good / Bad 的判定窗（標準難度，實際毫秒）
    static constexpr std::array<double, 4> kWindowMs{35.0, 65.0, 95.0, 125.0};

    struct HitEvent {
        int lane;
        Judgment judgment;  // 僅命中（非 Miss）才回報
        double errMs;       // 有號誤差，實際毫秒（>0 = 偏晚按），供前端畫誤差條；長押自動完成為 0
        std::size_t note;   // notes() 的索引
        bool tail;          // 長押尾端
    };

    explicit PlaySession(std::vector<ManiaNote> notes, PlayRules rules = {});

    void press(int lane, double songTimeMs);
    void release(int lane, double songTimeMs);
    void advance(double songTimeMs);  // 處理被動 Miss 與長押自動完成

    std::vector<HitEvent> drainEvents();  // 取出並清空本批命中事件

    // ---- 查詢（供前端渲染 / 結算）----
    const std::vector<ManiaNote>& notes() const { return notes_; }
    // notes() 依 startTime 排序；此 index 之前的音符皆已 Done，逐幀掃描可由此開始
    std::size_t firstActive() const { return firstActive_; }
    NoteState stateOf(std::size_t i) const { return state_[i]; }
    int score() const { return score_; }
    int combo() const { return combo_; }
    double health() const { return health_; }     // 0..100
    bool depleted() const { return depleted_; }   // 血量曾歸零（是否算失敗由前端決定）
    int maxCombo() const { return maxCombo_; }
    int count(Judgment j) const { return counts_[static_cast<int>(j)]; }
    Judgment lastJudgment() const { return lastJudge_; }
    double accuracy() const;  // 0..100
    const char* grade() const;
    const std::array<int, kHistBins>& histogram() const { return hist_; }
    const std::array<LaneStats, kCols>& lanes() const { return lanes_; }
    int errSamples() const { return errSamples_; }
    double meanErrorMs() const { return errSamples_ ? signedErrSum_ / errSamples_ : 0.0; }
    double songEndMs() const { return songEndMs_; }
    bool finished(double songTimeMs) const { return songTimeMs >= songEndMs_; }
    int firstNoteMs() const { return firstNoteMs_; }  // 第一個音符時間，無音符為 -1

private:
    void addJudgment(int lane, Judgment j);
    void recordError(int lane, double signedErrMs);
    Judgment judgeByError(double absErrMs) const;

    PlayRules rules_;
    double hitWindowMs_;  // 最大判定視窗（歌曲時間）
    std::vector<ManiaNote> notes_;
    std::vector<NoteState> state_;
    std::size_t firstActive_ = 0;
    std::array<int, kCols> holding_;  // 各軌道正在按住的長押 index，-1 = 無
    std::vector<HitEvent> events_;

    int score_ = 0;
    int combo_ = 0;
    double health_ = 100.0;
    bool depleted_ = false;
    int maxCombo_ = 0;
    int totalUnits_ = 0;
    long long pointsAccum_ = 0;
    std::array<int, 6> counts_{};  // 對應 Judgment 列舉

    std::array<LaneStats, kCols> lanes_{};
    double signedErrSum_ = 0.0;
    int errSamples_ = 0;
    std::array<int, kHistBins> hist_{};

    double songEndMs_ = 0.0;
    int firstNoteMs_ = -1;
    Judgment lastJudge_ = Judgment::None;
};

#endif
