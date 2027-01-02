#include "play_screen.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <deque>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "fps_meter.h"
#include "frame_pacer.h"
#include "ghost.h"
#include "graphics.h"
#include "hit_sound_bank.h"
#include "note_renderer.h"
#include "play_hud.h"
#include "play_result.h"
#include "raii.h"
#include "rating_tracker.h"
#include "scroll.h"

using tui::kKeyDown;
using tui::kKeyF3;
using tui::kKeyF4;
using tui::kKeyLeft;
using tui::kKeyRight;
using tui::kKeyUp;
using tui::kKittyDeleteAll;

namespace {

constexpr double kSkipLeadMs = 2000.0;  // 跳過前奏後落在第一個音符前多少 ms
constexpr double kMinIntroMs = 3000.0;  // 前奏長於此才可跳過
constexpr double kLeadInMs = 2000.0;
constexpr double kLoopGapMs = 500.0;    // 練習段落結束到重新開始的間隔
constexpr double kAutoTapMs = 80.0;     // 自動遊玩時單點按住多久
constexpr double kFlashDur = 0.18;      // 命中閃光漸淡秒數

struct PreparedMap {
    Beatmap original;  // 原譜（計算難度用）
    Beatmap full;      // 套用 Mods 後的整張譜面
    Beatmap map;       // 實際要打的部分
    ScrollField scroll;
    unsigned seed = 0;
};

PreparedMap prepareMap(const Entry& entry, const Mods& mods, const Settings& settings,
                       const Replay* replay, const Practice* practice) {
    PreparedMap p;
    p.original = loadBeatmap(entry.path);
    if (p.original.notes.empty()) return p;
    p.seed = replay ? replay->seed : std::random_device{}();
    p.full = mods.apply(p.original, p.seed);
    // 變速以整張譜面為準，須在裁切練習段落之前算好
    if (settings.scrollVelocity) p.scroll = ScrollField{p.full};
    p.map = practice ? clipToRange(p.full, practice->range) : p.full;
    return p;
}

// auto-play 的按鍵：依時間排序，同時刻先放後按
std::vector<ReplayEvent> autoPlayScript(const Beatmap& map, double rate) {
    std::vector<ReplayEvent> script;
    std::vector<ManiaNote> notes = map.notes;
    std::stable_sort(notes.begin(), notes.end(), [](const ManiaNote& a, const ManiaNote& b) {
        return a.startTime < b.startTime;
    });
    std::array<double, kMaxKeys> nextStart;
    nextStart.fill(1.0e12);
    for (auto n = notes.rbegin(); n != notes.rend(); ++n) {  // 由後往前，才知道同軌的下一個音符
        double& next = nextStart[static_cast<std::size_t>(n->column)];
        script.push_back({static_cast<double>(n->startTime), n->column, true});
        // 單點也要放開（不影響判定），鍵位才不會一直亮著；趕在同軌下一個音符之前
        const double release = n->endTime > 0
                                   ? n->endTime
                                   : std::min(n->startTime + kAutoTapMs * rate,
                                              (n->startTime + next) / 2.0);
        script.push_back({release, n->column, false});
        next = n->startTime;
    }
    std::stable_sort(script.begin(), script.end(), [](const ReplayEvent& a, const ReplayEvent& b) {
        return a.timeMs != b.timeMs ? a.timeMs < b.timeMs : a.press < b.press;
    });
    return script;
}

class PlayScreen {
public:
    PlayScreen(Terminal& term, const Entry& entry, Settings& settings, Sound hit,
               ScoreBook& scores, const Mods& mods, PreparedMap prepared, const Replay* replay,
               Practice* practice);
    ~PlayScreen();
    PlayScreen(const PlayScreen&) = delete;
    PlayScreen& operator=(const PlayScreen&) = delete;

    void run();

private:
    bool handleKey(const KeyEvent& e);  // 回傳 false = 離開
    bool handlePauseKey(const KeyEvent& e);
    bool handleReplayKey(const KeyEvent& e);  // 重播的播放控制；回傳是否已處理
    void seekReplay(double targetMs);
    void setSpeed(double speed);
    bool handlePracticeKey(const KeyEvent& e);  // 練習中調整倍率與段落；回傳是否已處理
    void stepPracticeRate(int dir);
    void rebuildPractice();
    void buildPlayback();
    void pause();
    void handleLane(const KeyEvent& e, double songMs);
    void tickClock(double dtMs);
    void update();
    void feed(const ReplayEvent& e);
    void playAutoHits();
    void loadGhost();
    void finishPlay();
    void restart();
    void jumpTo(double targetMs);  // 跳到歌曲的指定時間（跳過前奏、練習段落起點）
    void resume();
    bool canSkipIntro() const;

    void render(const PlayLayout& layout);
    void drawField(const PlayLayout& layout);
    void drawNotes(const PlayLayout& layout);
    void drawHud(const PlayLayout& layout);
    void drawResult();

    Terminal& term_;
    const Entry& entry_;
    Settings& settings_;
    ScoreBook& scores_;
    Mods mods_;
    const Replay* replay_;
    Practice* practice_;
    const bool scripted_;  // 按鍵來自腳本而非玩家
    double rate_;
    PreparedMap prepared_;
    const Beatmap& map_;
    const int keyCount_;
    const int* laneKeys_;
    // 設定以實際毫秒計，換算到歌曲時間要乘上播放速度
    double offset_;
    double visualOffset_;
    double speed_ = 1.0;       // 重播的播放速度（不影響判定）
    double clockRate_ = 1.0;   // 歌曲時間相對實際時間的速度 = 倍率 × 播放速度

    PlayRules rules_;
    PlaySession session_;
    RatingTracker rating_;  // 與 session_ 吃同一串按鍵，依 osu / Quaver 規則各自判定
    NotePositions positions_;
    ScoreRecord prevBest_;
    Ghost ghost_;  // 最佳成績的重播；沒有重播時為空
    bool recorded_ = false;  // 是否已提交本局成績

    Sound builtinHit_;
    MusicRes music_;
    std::optional<HitSoundBank> hitSounds_;

    SongClock clock_{kLeadInMs};
    bool musicStarted_ = false;
    double songTimeMs_ = -kLeadInMs;
    // 「觸發→發聲」延遲（歌曲域 ms）：音樂提前此量開始／尋址，讓「聽到的節拍」對齊判定線
    // （內建 universal offset；殘差由結算 mean 校準）
    double audioLatencyMs_ = 0.0;

    bool playing_ = true, paused_ = false, failed_ = false;
    bool menuOpen_ = false;  // 暫停選單；重播可以只暫停而不開選單
    int pauseSel_ = 0;  // 0 Resume / 1 Retry / 2 Quit

    std::vector<ReplayEvent> script_;  // 重播，或 auto-play 依譜面產生
    std::size_t nextScripted_ = 0;
    // auto-play 的打擊聲提前送出，使發聲時刻正好落在音符上（頭與長押尾各一聲）
    struct AutoHit {
        double timeMs;
        std::size_t note;
        bool tail;
    };
    std::vector<AutoHit> autoHits_;
    std::size_t nextAutoHit_ = 0;
    Replay recording_;  // 本局的按鍵紀錄
    double judgedUntilMs_ = -kLeadInMs;
    std::array<bool, kMaxKeys> held_{};  // 各軌目前是否按住

    double loopEndMs_ = 0.0;  // 練習：每輪結束的時間與各輪準度
    int loops_ = 0;
    double lastLoopAcc_ = 0.0, bestLoopAcc_ = 0.0;

    PixelCanvas canvas_;
    std::string out_;
    std::vector<ScrollField::View> views_;  // 本幀各捲動群組的狀態
    PlacementDiff placements_;
    RoundSprites sprites_;  // 圓形音符 kitty 版（shape==2）
    int bgW_ = 0, bgH_ = 0;
    bool hasImages_ = false;
    std::array<Clock::time_point, kMaxKeys> flashAt_{};  // 各軌道最近命中時間
    std::array<Judgment, kMaxKeys> flashJ_{};
    std::deque<ErrMark> errMarks_;
    FpsMeter fps_;
    Clock::time_point frameStart_{};
    Clock::time_point prev_{};
};

PlayScreen::PlayScreen(Terminal& term, const Entry& entry, Settings& settings, Sound hit,
                       ScoreBook& scores, const Mods& mods, PreparedMap prepared,
                       const Replay* replay, Practice* practice)
    : term_(term),
      entry_(entry),
      settings_(settings),
      scores_(scores),
      mods_(mods),
      replay_(replay),
      practice_(practice),
      scripted_(mods.autoPlay || replay != nullptr),
      rate_(mods.rate()),
      prepared_(std::move(prepared)),
      map_(prepared_.map),
      keyCount_(std::clamp(map_.keyCount, kMinKeys, kMaxKeys)),
      laneKeys_(settings.laneKeys(keyCount_).data()),
      offset_(settings.audioOffsetMs * rate_),
      visualOffset_(settings.visualOffsetMs * rate_),
      rules_(mods.playRules()),
      session_(map_.notes, rules_),
      rating_(map_, rate_, practice ? map_ : applyRules(prepared_.original, mods.scoreGroup())),
      positions_(session_.notes(), prepared_.scroll),
      prevBest_(scores.best(entry.hash, mods.scoreGroup())),
      builtinHit_(hit),
      music_((entry.path.parent_path() / map_.audioFilename).string().c_str()),
      canvas_(term.cols(), term.rows()) {
    if (music_.valid()) {
        SetMusicVolume(music_.get(), settings.musicVolume);
        SetMusicRate(music_.get(), static_cast<float>(rate_), settings.keepPitch);
    }
    clockRate_ = rate_;
    clock_.setRate(clockRate_);

    // 譜面背景圖（kitty graphics）：開場傳輸一次，遊玩時放在軌道兩側，結算時顯示完整圖片
    const BeatmapInfo info = loadBeatmapInfo(entry.path);
    if (!info.backgroundFilename.empty()) {
        const std::string seq = transmitBackground(
            entry.path.parent_path() / info.backgroundFilename, bgW_, bgH_);
        hasImages_ = !seq.empty();
        term.write(seq);
    }
    hasImages_ = hasImages_ || settings.noteShape == 2;

    buildPlayback();
    recording_.mapHash = entry.hash;
    recording_.mods = mods;
    recording_.seed = prepared_.seed;

    if (practice) restart();
    else loadGhost();
}

void PlayScreen::loadGhost() {
    ghost_ = {};
    if (scripted_ || !settings_.showGhost || prevBest_.replay.empty()) return;
    const auto best = Replay::load(fs::path(kReplayDir) / prevBest_.replay);
    if (best && best->mapHash == entry_.hash) ghost_ = Ghost{prepared_.original, *best};
}

// 依 map_ 準備打擊聲與腳本；譜面內容改變（練習段落）後須重做
void PlayScreen::buildPlayback() {
    hitSounds_.emplace(entry_.path.parent_path(), map_, session_.notes(), builtinHit_, settings_);
    script_.clear();
    autoHits_.clear();
    if (replay_) {
        script_ = replay_->events;
    } else if (mods_.autoPlay) {
        script_ = autoPlayScript(map_, rate_);
        const auto& notes = session_.notes();
        for (std::size_t i = 0; i < notes.size(); ++i) {
            autoHits_.push_back({static_cast<double>(notes[i].startTime), i, false});
            if (notes[i].endTime > 0)
                autoHits_.push_back({static_cast<double>(notes[i].endTime), i, true});
        }
        std::sort(autoHits_.begin(), autoHits_.end(),
                  [](const AutoHit& a, const AutoHit& b) { return a.timeMs < b.timeMs; });
    }
    if (practice_)
        loopEndMs_ = std::max(practice_->range.toMs, mapEndMs(map_)) + kLoopGapMs * rate_;
}

// 練習中改變倍率或段落：重建整局並回到段落起點
void PlayScreen::rebuildPractice() {
    mods_.ratePercent = practice_->ratePercent;
    rate_ = mods_.rate();
    rules_ = mods_.playRules();
    prepared_.map = clipToRange(prepared_.full, practice_->range);
    session_ = PlaySession(map_.notes, rules_);
    rating_ = RatingTracker{map_, rate_};
    positions_ = NotePositions{session_.notes(), prepared_.scroll};
    buildPlayback();
    setSpeed(1.0);
    restart();
    prev_ = Clock::now();  // 重建耗時不得灌進歌曲時鐘
}

void PlayScreen::stepPracticeRate(int dir) {
    const int before = mods_.ratePercent;
    mods_.stepRate(dir);
    practice_->ratePercent = mods_.ratePercent;
    if (mods_.ratePercent == before) return;
    loops_ = 0;  // 不同倍率的準度不互相比較
    bestLoopAcc_ = 0.0;
    rebuildPractice();
}

bool PlayScreen::handlePracticeKey(const KeyEvent& e) {
    if (e.type != KeyEvent::Press || menuOpen_) return false;
    PracticeRange range = practice_->range;
    switch (e.code) {
        case kKeyUp: stepPracticeRate(1); return true;
        case kKeyDown: stepPracticeRate(-1); return true;
        case kKeyLeft: range.moveFrom(songTimeMs_ - range.fromMs); break;
        case kKeyRight: range.moveTo(songTimeMs_ - range.toMs, mapEndMs(prepared_.full)); break;
        default: return false;
    }
    if (clipToRange(prepared_.full, range).notes.empty()) return true;  // 段落內沒有音符
    practice_->range = range;
    rebuildPractice();
    return true;
}

PlayScreen::~PlayScreen() {
    if (hasImages_) term_.write(kKittyDeleteAll);
}

// 判定一次按鍵。先推進到該時刻再處理，結果才與畫面更新頻率無關、可重現
void PlayScreen::feed(const ReplayEvent& e) {
    session_.advance(e.timeMs);
    rating_.advance(e.timeMs);
    judgedUntilMs_ = std::max(judgedUntilMs_, e.timeMs);
    held_[static_cast<std::size_t>(e.lane)] = e.press;
    if (e.press) {
        session_.press(e.lane, e.timeMs);
        rating_.press(e.lane, e.timeMs);
    } else {
        session_.release(e.lane, e.timeMs);
        rating_.release(e.lane, e.timeMs);
    }
}

void PlayScreen::jumpTo(double targetMs) {
    clock_.seek(targetMs);
    if (music_.valid()) {
        if (!musicStarted_) {
            PlayMusicStream(music_.get());
            musicStarted_ = true;
        }
        // 提前管線延遲的量，讓落地點的節拍準時發聲
        audioLatencyMs_ = GetAudioOutputLatencyMs() * clockRate_;
        SeekMusicStream(music_.get(), (float)((targetMs + audioLatencyMs_) / 1000.0));
    }
    songTimeMs_ = targetMs + offset_;
}

void PlayScreen::restart() {
    nextScripted_ = nextAutoHit_ = 0;
    recording_.events.clear();
    judgedUntilMs_ = -kLeadInMs;
    if (musicStarted_) {
        ResumeMusicStream(music_.get());  // 若暫停中，先恢復才能正確倒回 0
        StopMusicStream(music_.get());
    }
    session_ = PlaySession(map_.notes, rules_);
    errMarks_.clear();
    held_.fill(false);
    rating_.reset();
    if (recorded_) {  // 剛打完這局已入帳，重試是新的一場
        recorded_ = false;
        prevBest_ = scores_.best(entry_.hash, mods_.scoreGroup());
        loadGhost();
        prev_ = Clock::now();  // 讀檔耗時不得灌進歌曲時鐘
    }
    clock_ = SongClock{kLeadInMs};
    clock_.setRate(clockRate_);
    musicStarted_ = false;
    songTimeMs_ = -kLeadInMs;
    playing_ = true;
    paused_ = false;
    menuOpen_ = false;
    failed_ = false;
    if (practice_ && practice_->range.fromMs > kSkipLeadMs * rate_)
        jumpTo(practice_->range.fromMs - kSkipLeadMs * rate_);
}

// 跳到重播的任一時刻：由頭重新判定到該處，結果與一路播放完全相同
void PlayScreen::seekReplay(double targetMs) {
    targetMs = std::clamp(targetMs, 0.0, session_.songEndMs());
    session_ = PlaySession(map_.notes, rules_);
    rating_.reset();
    held_.fill(false);
    errMarks_.clear();
    nextScripted_ = 0;
    jumpTo(targetMs - offset_);
    for (; nextScripted_ < script_.size() && script_[nextScripted_].timeMs <= songTimeMs_;
         ++nextScripted_)
        feed(script_[nextScripted_]);
    session_.advance(songTimeMs_);
    rating_.advance(songTimeMs_);
    session_.drainEvents();  // 略過的部分不補發聲光
    if (!musicStarted_) return;
    if (paused_) PauseMusicStream(music_.get());
    else ResumeMusicStream(music_.get());  // 音樂可能已播完
}

void PlayScreen::setSpeed(double speed) {
    speed_ = speed;
    clockRate_ = rate_ * speed_;
    clock_.setRate(clockRate_);
    clock_.reanchor();
    offset_ = settings_.audioOffsetMs * clockRate_;
    visualOffset_ = settings_.visualOffsetMs * clockRate_;
    if (music_.valid()) 
        SetMusicRate(music_.get(), static_cast<float>(clockRate_), settings_.keepPitch);
}

void PlayScreen::pause() {
    paused_ = true;
    if (musicStarted_) PauseMusicStream(music_.get());
}

bool PlayScreen::handleReplayKey(const KeyEvent& e) {
    if (e.type == KeyEvent::Release || menuOpen_ || !playing_) return false;
    switch (e.code) {
        case 32:
            if (e.type != KeyEvent::Press) break;
            if (paused_) resume();
            else pause();
            break;
        case kKeyLeft: seekReplay(songTimeMs_ - 5000.0); break;
        case kKeyRight: seekReplay(songTimeMs_ + 5000.0); break;
        case 'h': seekReplay(songTimeMs_ - 30000.0); break;
        case 'l': seekReplay(songTimeMs_ + 30000.0); break;
        case kKeyUp: setSpeed(std::min(4.0, speed_ * 2.0)); break;
        case kKeyDown: setSpeed(std::max(0.25, speed_ / 2.0)); break;
        default: return false;
    }
    return true;
}

void PlayScreen::resume() {
    paused_ = false;
    menuOpen_ = false;
    if (musicStarted_) ResumeMusicStream(music_.get());
    clock_.reanchor();
}

bool PlayScreen::canSkipIntro() const {
    const int first = session_.firstNoteMs();
    return first > kMinIntroMs && songTimeMs_ < first - kSkipLeadMs;
}

bool PlayScreen::handlePauseKey(const KeyEvent& e) {
    if (e.code == kKeyUp || e.code == 'k') pauseSel_ = (pauseSel_ + 2) % 3;
    if (e.code == kKeyDown || e.code == 'j') pauseSel_ = (pauseSel_ + 1) % 3;
    if (e.code == 27) {  // Esc 續玩
        resume();
    } else if (e.code == 13 || e.code == 32) {
        if (pauseSel_ == 0) resume();
        else if (pauseSel_ == 1) restart();
        else return false;
    }
    return true;
}

void PlayScreen::handleLane(const KeyEvent& e, double songMs) {
    if (scripted_ || e.type == KeyEvent::Repeat) return;
    const int lane = laneOf(e.code, laneKeys_, keyCount_);
    if (lane < 0) return;
    // 按鍵可能略早於上一幀已判定到的時刻，不得倒退
    const ReplayEvent event{Replay::quantize(std::max(songMs, judgedUntilMs_)), lane,
                            e.type == KeyEvent::Press};
    recording_.events.push_back(event);
    feed(event);
}

bool PlayScreen::handleKey(const KeyEvent& e) {
    // 按下那一刻的歌曲時間，而非處理它的這一幀
    const double eventMs =
        songTimeMs_ +
        std::chrono::duration<double, std::milli>(e.at - frameStart_).count() * clockRate_;
    const bool press = (e.type == KeyEvent::Press);
    if (press && e.code == 3) return false;  // Ctrl-C 強制回選單
    if (press && (e.code == '`' || e.code == '~')) {  // 快速重試（任何狀態）
        restart();
        return true;
    }
    if (press && (e.code == '3' || e.code == '4' || e.code == kKeyF3 || e.code == kKeyF4)) {
        const bool faster = (e.code == '4' || e.code == kKeyF4);  // 速度 3 慢 / 4 快
        settings_.scrollSpeed =
            std::clamp(settings_.scrollSpeed + (faster ? 0.1f : -0.1f), 0.5f, 4.0f);
        return true;
    }
    if (replay_ && handleReplayKey(e)) return true;
    if (practice_ && handlePracticeKey(e)) return true;
    if (menuOpen_) return !press || handlePauseKey(e);
    if (!playing_)  // 結算畫面 → 回選單
        return !(press && (e.code == 13 || e.code == 32 || e.code == 27));
    if (press && e.code == 27) {  // 開啟暫停選單
        menuOpen_ = true;
        pauseSel_ = 0;
        pause();
        return true;
    }
    if (press && e.code == 32 && canSkipIntro()) {
        jumpTo(session_.firstNoteMs() - kSkipLeadMs);
        return true;
    }
    handleLane(e, eventMs);
    return true;
}

void PlayScreen::tickClock(double dtMs) {
    audioLatencyMs_ = GetAudioOutputLatencyMs() * clockRate_;  // 每幀重取（裝置可能切換）
    const double audioPos =
        musicStarted_ ? GetMusicAudibleMs(music_.get(), frameStart_).value_or(-1.0) : -1.0;
    clock_.tick(dtMs, audioPos);
    // 提前一個管線延遲起跑音樂：clock 過 0 時歌聲正好從喇叭出來
    if (!musicStarted_ && music_.valid() && clock_.timeMs() >= -audioLatencyMs_) {
        PlayMusicStream(music_.get());
        musicStarted_ = true;
    }
    songTimeMs_ = clock_.timeMs() + offset_;
}

void PlayScreen::playAutoHits() {
    const double now = clock_.timeMs();
    for (; nextAutoHit_ < autoHits_.size(); ++nextAutoHit_) {
        const AutoHit& hit = autoHits_[nextAutoHit_];
        if (hit.timeMs > now + audioLatencyMs_) break;
        if (hit.timeMs >= now) hitSounds_->play(hit.note, hit.tail);  // 跳過前奏時不補發
    }
}

void PlayScreen::update() {
    if (musicStarted_) UpdateMusicStream(music_.get());
    for (; nextScripted_ < script_.size() && script_[nextScripted_].timeMs <= songTimeMs_;
         ++nextScripted_)
        feed(script_[nextScripted_]);
    session_.advance(songTimeMs_);
    rating_.advance(songTimeMs_);
    judgedUntilMs_ = std::max(judgedUntilMs_, songTimeMs_);
    for (const auto& ev : session_.drainEvents()) {
        flashAt_[ev.lane] = frameStart_;  // 命中閃光
        flashJ_[ev.lane] = ev.judgment;
        errMarks_.push_back({ev.errMs, ev.judgment, frameStart_});
        if (errMarks_.size() > kMaxErrMarks) errMarks_.pop_front();
        if (!mods_.autoPlay) hitSounds_->play(ev.note, ev.tail);
    }
    if (mods_.autoPlay) playAutoHits();
    if (practice_ && songTimeMs_ >= loopEndMs_) {
        ++loops_;
        lastLoopAcc_ = session_.accuracy();
        bestLoopAcc_ = std::max(bestLoopAcc_, lastLoopAcc_);
        const bool reached =
            practice_->targetAccuracy > 0.0 && lastLoopAcc_ >= practice_->targetAccuracy;
        if (reached) stepPracticeRate(1);
        if (loops_ > 0) restart();  // 已加速則段落已重新開始
        prev_ = Clock::now();  // 尋址耗時不得灌進歌曲時鐘
        return;
    }
    failed_ = !practice_ && mods_.failing && session_.depleted();
    if (failed_ || session_.finished(songTimeMs_)) finishPlay();
}

void PlayScreen::finishPlay() {
    playing_ = false;
    if (failed_ && musicStarted_) StopMusicStream(music_.get());
    if (recorded_ || scripted_ || session_.score() <= 0) return;
    ScoreRecord rec = makeScoreRecord(entry_, session_, rating_, mods_, map_.keyCount,
                                      settings_.audioOffsetMs, failed_);
    const std::string name = entry_.hash + "-" + std::to_string(rec.playedAt) + ".okr";
    if (recording_.save(fs::path(kReplayDir) / name)) rec.replay = name;
    scores_.add(std::move(rec));
    recorded_ = true;
}

void PlayScreen::run() {
    const RealtimeScope realtime{kFramePeriod};
    FramePacer pacer{kFramePeriod};
    prev_ = Clock::now();  // 載入都完成後才起算，載入時間不得灌進歌曲時鐘
    while (true) {
        frameStart_ = Clock::now();
        const double dt = std::chrono::duration<double, std::milli>(frameStart_ - prev_).count();
        prev_ = frameStart_;

        term_.refreshSize();
        if (canvas_.cols() != term_.cols() || canvas_.rows() != term_.rows()) {
            canvas_.resize(term_.cols(), term_.rows());
            placements_.invalidate();
        }
        const PlayLayout layout{term_.cols(), term_.rows(), keyCount_, settings_};
        if (settings_.noteShape == 2 && sprites_.prepare(term_, keyCount_, layout.laneCells))
            placements_.invalidate();

        // 時鐘先於輸入：本幀按鍵要用最新的時間軸判定
        if (playing_ && !paused_) tickClock(dt);
        for (const KeyEvent& e : term_.poll())
            if (!handleKey(e)) return;
        if (playing_ && !paused_) update();

        // 終端機還沒消化完上一幀就略過繪製（輸入、判定、音訊已照常更新），
        // 下次直接畫最新狀態，延遲不會累積
        if (term_.ready()) {
            fps_.frame(frameStart_);
            render(layout);
        }
        pacer.wait();
    }
}

void PlayScreen::render(const PlayLayout& layout) {
    canvas_.clear();
    placeBackground(placements_, term_.cols(), term_.rows(), layout.originCol, layout.playCells,
                    bgW_, bgH_, !playing_);
    if (playing_) {
        sprites_.setBelowText(menuOpen_);  // 暫停選單須在音符之上
        drawField(layout);
        drawHud(layout);
        if (menuOpen_) drawPauseMenu(canvas_, pauseSel_);
    } else {
        drawResult();
    }
    canvas_.flush(out_, placements_.finish());
    term_.write(out_);
}

void PlayScreen::drawField(const PlayLayout& l) {
    // 命中閃光：判定線上方依判定著色、淡出的亮塊（每軌獨立）
    for (int c = 0; c < keyCount_; ++c) {
        const double dt = std::chrono::duration<double>(frameStart_ - flashAt_[c]).count();
        if (dt < 0.0 || dt >= kFlashDur) continue;
        const Rgb col = fadeToBg(judgeRgb(flashJ_[c]), static_cast<float>(1.0 - dt / kFlashDur));
        const int x = l.originCol + c * l.laneCells;
        canvas_.fillRect(x, l.judgePxY - 10, x + l.laneCells - 1, l.judgePxY - 2, col);
    }
    // 判定線（3 像素粗）
    canvas_.fillRect(l.originCol, l.judgePxY - 1, l.originCol + l.playCells - 1, l.judgePxY + 1,
                     kWhite);
    // Combo 大字：軌道中央、音符下層（暗灰避免干擾讀譜）
    if (session_.combo() > 0)
        drawBigDigits(canvas_, session_.combo(), l.originCol + l.playCells / 2, l.judgePxY / 2,
                      kComboDim);
    drawNotes(l);
}

void PlayScreen::drawNotes(const PlayLayout& l) {
    const double pxPerMs = l.judgePxY / (kBaseApproachMs / settings_.scrollSpeed);
    const auto& notes = session_.notes();
    const NoteRenderer renderer{canvas_,
                                sprites_,
                                placements_,
                                l.originCol,
                                l.laneCells,
                                keyCount_,
                                l.judgePxY,
                                settings_.noteShape,
                                settings_.noteScale,
                                mods_.hidden ? hiddenClipPx(l.judgePxY) : canvas_.pxH()};
    const ScrollField& scroll = prepared_.scroll;
    scroll.viewAt(songTimeMs_ + visualOffset_, views_);
    const double farthest = (l.judgePxY + 64) / pxPerMs;  // 畫面上緣外的距離
    for (std::size_t i = session_.firstActive(); i < notes.size(); ++i) {
        const ManiaNote& n = notes[i];
        const ScrollField::View& view = views_[static_cast<std::size_t>(scroll.groupOf(n))];
        const double head = view.distance(positions_.head[i]);
        const double tail = view.distance(positions_.tail[i]);
        if (head > farthest) {
            if (scroll.ordered()) break;  // 依時間排序，之後都還在畫面上方
            if (tail > farthest) continue;
        }
        if (session_.stateOf(i) == NoteState::Done) continue;
        const bool holding = session_.stateOf(i) == NoteState::Holding;
        renderer.draw(n.column, n.endTime > 0,
                      holding ? l.judgePxY : l.judgePxY - head * pxPerMs,
                      l.judgePxY - tail * pxPerMs, static_cast<int>(i) + 1);
    }
}

void PlayScreen::drawHud(const PlayLayout& l) {
    const int center = l.originCol + l.playCells / 2;
    // 暫停選單佔用軌道中央，暫停時不畫中央的提示文字
    if (!menuOpen_ && songTimeMs_ < 0.0)  // 倒數
        canvas_.putText(center - 1, term_.rows() / 2,
                        std::to_string((int)std::ceil(-songTimeMs_ / 1000.0)), kWhite);
    if (!menuOpen_ && !replay_ && canSkipIntro())
        canvas_.putText(center - 8, l.judgeRow - 3, "SPACE: skip intro", kGray);

    char buf[64];
    std::snprintf(buf, sizeof(buf), "SCORE %08d", session_.score());
    canvas_.putText(1, 0, buf, kWhite);
    std::snprintf(buf, sizeof(buf), "COMBO %d", session_.combo());
    canvas_.putText(1, 1, buf, session_.combo() > 0 ? kGold : kGray);
    std::snprintf(buf, sizeof(buf), "ACC %.2f%%", session_.accuracy());
    canvas_.putText(1, 2, buf, kWhite);
    const RatingEstimate live = rating_.live(songTimeMs_);
    std::snprintf(buf, sizeof(buf), "QR %.2f", live.quaverRating);
    canvas_.putText(1, 3, buf, kPurple);
    std::snprintf(buf, sizeof(buf), "PP %.2f", live.osuPP);
    canvas_.putText(1, 4, buf, kGold);
    std::snprintf(buf, sizeof(buf), "SPEED %.1fx %.0fms", settings_.scrollSpeed,
                  term_.rows() * 8 * (kBaseApproachMs / settings_.scrollSpeed) / l.judgePxY);
    canvas_.putText(1, 5, buf, kGray);
    std::snprintf(buf, sizeof(buf), "FPS %.0f  1%%%.0f  .1%%%.0f", fps_.avg, fps_.low1,
                  fps_.low01);
    canvas_.putText(1, 6, buf, kGray);
    canvas_.putText(1, 7, mods_.label(), kGold);
    if (scripted_) canvas_.putText(1, 8, replay_ ? "REPLAY" : "AUTO", kGold);
    if (!ghost_.empty()) {
        const int lead = session_.score() - ghost_.scoreAt(songTimeMs_);
        std::snprintf(buf, sizeof(buf), "VS BEST %+d", lead);
        canvas_.putText(1, 8, buf, lead >= 0 ? judgeRgb(Judgment::Great) : judgeRgb(Judgment::Miss));
    }
    if (practice_) {
        std::snprintf(buf, sizeof(buf), "PRACTICE  loop %d", loops_ + 1);
        canvas_.putText(1, 9, buf, kGold);
        if (loops_ > 0) {
            std::snprintf(buf, sizeof(buf), "last %.2f%%  best %.2f%%", lastLoopAcc_,
                          bestLoopAcc_);
            canvas_.putText(1, 10, buf, kWhite);
        }
        if (practice_->targetAccuracy > 0.0) {
            std::snprintf(buf, sizeof(buf), "target %.0f%%", practice_->targetAccuracy);
            canvas_.putText(1, 11, buf, kSky);
        }
        canvas_.putText(1, 12, "\u2191 \u2193 rate", kGray);
        canvas_.putText(1, 13, "\u2190 start here", kGray);
        canvas_.putText(1, 14, "\u2192 end here", kGray);
    }
    if (!menuOpen_ && session_.lastJudgment() != Judgment::None) {
        const std::string text = judgeName(session_.lastJudgment());
        canvas_.putText(center - (int)text.size() / 2, l.judgeRow - 2, text,
                        judgeRgb(session_.lastJudgment()));
    }
    if (replay_)
        drawReplayStatus(canvas_, 1, 10, songTimeMs_, session_.songEndMs(), speed_,
                         paused_ && !menuOpen_);
    drawLaneKeys(canvas_, l, laneKeys_, scripted_ ? held_ : std::array<bool, kMaxKeys>{});
    drawErrorMeter(canvas_, errMarks_, frameStart_, l, rules_.windowScale);
    if (mods_.failing) drawHealthBar(canvas_, l, session_.health());
}

// 結算（與選單歷史回放共用 drawResultScreen）
void PlayScreen::drawResult() {
    ResultScreenData rd =
        makeResultData(map_.title.empty() ? entry_.label : map_.title, session_,
                       failed_ ? rating_.live(songTimeMs_) : rating_.final(), mods_,
                       settings_.audioOffsetMs, failed_);
    if (scripted_) {
        rd.footer = replay_ ? "REPLAY" : "AUTO  -  not recorded";
        rd.footerColor = kGold;
    } else if (failed_) {
        rd.footer = "FAILED";
        rd.footerColor = judgeRgb(Judgment::Miss);
    } else if (prevBest_.valid && session_.score() > prevBest_.score) {
        rd.footer = "NEW RECORD!";  // 破紀錄：金字 + 暗金底條
        rd.footerColor = kGold;
        rd.footerHighlight = true;
    } else if (prevBest_.valid) {
        char buf[48];
        std::snprintf(buf, sizeof(buf), "BEST  %d  %.2f%%  %s", prevBest_.score,
                      prevBest_.accuracy, prevBest_.grade.c_str());
        rd.footer = buf;
    }
    drawResultScreen(canvas_, term_.cols(), term_.rows(), rd);
}

}  // namespace

void playSong(Terminal& term, const Entry& entry, Settings& settings, Sound hit,
              ScoreBook& scores, const Mods& requested, const Replay* replay,
              Practice* practice) {
    const Mods mods = replay ? replay->mods : requested;
    PreparedMap prepared = prepareMap(entry, mods, settings, replay, practice);
    if (prepared.map.notes.empty()) return;
    PlayScreen{term, entry, settings, hit, scores, mods, std::move(prepared), replay, practice}
        .run();
}
