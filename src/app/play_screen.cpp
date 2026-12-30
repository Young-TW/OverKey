#include "play_screen.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <deque>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "fps_meter.h"
#include "frame_pacer.h"
#include "graphics.h"
#include "note_renderer.h"
#include "raii.h"
#include "rating_tracker.h"
#include "result_screen.h"
#include "scroll.h"

using tui::kKeyDown;
using tui::kKeyF3;
using tui::kKeyF4;
using tui::kKeyUp;
using tui::kKittyDeleteAll;

namespace {

constexpr double kSkipLeadMs = 2000.0;  // 跳過前奏後落在第一個音符前多少 ms
constexpr double kMinIntroMs = 3000.0;  // 前奏長於此才可跳過
constexpr double kLeadInMs = 2000.0;
constexpr double kLoopGapMs = 500.0;    // 練習段落結束到重新開始的間隔

// osu 風垂直命中誤差條（譜面右側，上 = 早 / 下 = 晚）：中線 0ms，
// 判定視窗分段著色，每次命中留下漸淡刻度，左側白短槓為近期平均誤差。
constexpr double kErrMarkFade = 2.0;      // 刻度停留漸淡秒數
constexpr std::size_t kMaxErrMarks = 24;  // 同時保留的命中刻度上限

struct ErrMark {
    double errMs;  // >0 = 偏晚按
    Judgment j;
    Clock::time_point t;
};

void drawErrorMeter(PixelCanvas& canvas, const std::deque<ErrMark>& marks,
                    Clock::time_point frameNow, int originCol, int playCells,
                    double windowScale) {
    const double windowMs = PlaySession::kWindowMs.back() * windowScale;
    const int cols = canvas.cols();
    const int pxH = canvas.pxH();
    const int margin = cols - (originCol + playCells);  // 右側留白格數
    if (margin < 1) return;
    const int barCx = originCol + playCells + margin / 2;
    const bool wide = margin >= 4;  // 夠寬才有伸出刻度、平均槓與早/晚標籤
    const int cy = pxH / 2;
    const int halfH = pxH / 2 - 8;
    if (halfH <= 8) return;  // 終端機太矮就不畫
    const double pxPerMs = halfH / windowMs;

    // 判定視窗分段：由中心向外 Perfect→Bad，上下鏡像
    double prevEdge = 0.0;
    for (std::size_t i = 0; i < PlaySession::kWindowMs.size(); ++i) {
        const double edgeMs = PlaySession::kWindowMs[i] * windowScale;
        const Judgment tier = static_cast<Judgment>(static_cast<int>(Judgment::Perfect) + i);
        const int yEdge = (int)std::lround(edgeMs * pxPerMs);
        const int yPrev = (int)std::lround(prevEdge * pxPerMs);
        const Rgb c = fadeToBg(judgeRgb(tier), 0.45f);  // 分段帶：淡色
        canvas.fillRect(barCx, cy - yEdge, barCx, cy - yPrev - 1, c);   // 上（early）
        canvas.fillRect(barCx, cy + yPrev + 1, barCx, cy + yEdge, c);   // 下（late）
        // 分段邊界刻度
        canvas.fillRect(barCx - (wide ? 1 : 0), cy - yEdge, barCx + (wide ? 1 : 0),
                        cy - yEdge, kGray);
        canvas.fillRect(barCx - (wide ? 1 : 0), cy + yEdge, barCx + (wide ? 1 : 0),
                        cy + yEdge, kGray);
        prevEdge = edgeMs;
    }
    // 0ms 中線
    canvas.fillRect(barCx - (wide ? 1 : 0), cy, barCx + (wide ? 1 : 0), cy, kWhite);

    // 命中刻度：依有號誤差定位，依判定著色，隨時間漸淡
    double visSum = 0.0;
    int visN = 0;
    for (const ErrMark& m : marks) {
        const double dt = std::chrono::duration<double>(frameNow - m.t).count();
        if (dt < 0.0 || dt >= kErrMarkFade) continue;
        const float a = static_cast<float>(1.0 - dt / kErrMarkFade);
        const double e = std::clamp(m.errMs, -windowMs, windowMs);
        const int y = cy + (int)std::lround(e * pxPerMs);
        canvas.fillRect(barCx - (wide ? 1 : 0), y - 1, barCx + (wide ? 1 : 0), y,
                        fadeToBg(judgeRgb(m.j), a));
        visSum += m.errMs;
        ++visN;
    }
    // 近期平均誤差（左側白短槓；不伸進軌道）
    if (wide && visN > 0) {
        const double mean = std::clamp(visSum / visN, -windowMs, windowMs);
        const int y = cy + (int)std::lround(mean * pxPerMs);
        const int dashCol = std::max(barCx - 3, originCol + playCells);
        canvas.fillRect(dashCol, y, dashCol, y, kWhite);
    }
    // 早/晚標籤（5 格寬，barCx-2 起算）
    if (wide) {
        canvas.putText(barCx - 2, (cy - halfH) / 8 - 1, "early", kGray);
        canvas.putText(barCx - 2, (cy + halfH) / 8 + 1, "late", kGray);
    }
}

}  // namespace

void playSong(Terminal& term, const Entry& entry, Settings& settings, Sound hit,
              ScoreBook& scores, const Mods& requested, const Replay* replay,
              const PracticeRange* practice) {
    const Mods mods = replay ? replay->mods : requested;
    const bool scripted = mods.autoPlay || replay;  // 按鍵來自腳本而非玩家
    const double rate = mods.rate();
    const ScoreGroup group = mods.scoreGroup();
    const Beatmap original = loadBeatmap(entry.path);
    if (original.notes.empty()) return;
    const unsigned seed = replay ? replay->seed : std::random_device{}();
    Beatmap map = mods.apply(original, seed);
    // 變速以整張譜面為準，須在裁切練習段落之前算好
    const ScrollMap scroll = settings.scrollVelocity ? ScrollMap{map} : ScrollMap{};
    if (practice) map = clipToRange(map, *practice);
    if (map.notes.empty()) return;

    ScoreRecord prevBest = scores.best(entry.hash, group);
    bool recorded = false;  // 是否已提交本局成績

    const PlayRules rules = mods.playRules();
    PlaySession session(map.notes, rules);
    // 與 session 吃同一串按鍵，依 osu / Quaver 規則各自判定
    RatingTracker rating{map, rate, practice ? map : applyRules(original, group)};
    const int keyCount = std::clamp(map.keyCount, 4, 7);
    const NotePositions positions{session.notes(), scroll};
    const int* laneKeys = settings.laneKeys(keyCount).data();
    // 設定以實際毫秒計，換算到歌曲時間要乘上播放速度
    const double offset = settings.audioOffsetMs * rate;
    const double visualOffset = settings.visualOffsetMs * rate;
    // 「觸發→發聲」延遲（歌曲域 ms）：音樂提前此量開始／尋址，讓「聽到的節拍」對齊判定線
    // （內建 universal offset；殘差由結算 mean 校準）
    double audioLatencyMs = 0.0;
    double approach = kBaseApproachMs / settings.scrollSpeed;

    const fs::path audioPath = entry.path.parent_path() / map.audioFilename;
    MusicRes music{audioPath.string().c_str()};
    const bool haveMusic = music.valid();
    if (haveMusic) {
        SetMusicVolume(music.get(), settings.musicVolume);
        SetMusicPitch(music.get(), static_cast<float>(rate));  // rate mod：改播放速度（音高一起變）
    }

    // 譜包自帶打擊取樣優先，否則用傳入的合成音
    std::optional<SoundRes> packHit;
    const fs::path hitPath = findHitSound(entry.path.parent_path());
    if (!hitPath.empty()) {
        packHit.emplace(hitPath.string().c_str());
        if (!packHit->valid()) packHit.reset();
    }
    Sound& hitSound = packHit ? packHit->get() : hit;
    SetSoundVolume(hitSound, settings.effectVolume);

    SongClock clock{kLeadInMs};
    clock.setRate(rate);
    bool musicStarted = false;
    double songTimeMs = -kLeadInMs;

    PixelCanvas canvas(term.cols(), term.rows());
    std::string out;
    bool playing = true;
    bool paused = false;
    bool failed = false;
    int pauseSel = 0;  // 0 Resume / 1 Retry / 2 Quit

    std::array<Clock::time_point, 7> flashAt{};  // 各軌道最近命中時間
    std::array<Judgment, 7> flashJ{};
    constexpr double kFlashDur = 0.18;
    std::deque<ErrMark> errMarks;  // 右側垂直命中誤差條的最近命中刻度

    FpsMeter fps;

    // 譜面背景圖（kitty graphics）：開場傳輸一次，每幀放置到軌道兩側
    std::string bgXmit;
    int bgImgW = 0, bgImgH = 0;
    {
        const BeatmapInfo info = loadBeatmapInfo(entry.path);
        if (!info.backgroundFilename.empty())
            bgXmit = transmitBackground(entry.path.parent_path() / info.backgroundFilename,
                                        bgImgW, bgImgH);
    }
    const bool haveBgImg = !bgXmit.empty();
    if (haveBgImg) term.write(bgXmit);
    const bool kittyGfx = (settings.noteShape == 2) || haveBgImg;
    auto cleanupImgs = [&] {
        if (kittyGfx) term.write(kKittyDeleteAll);
    };

    // 腳本按鍵：重播，或 auto-play 依譜面產生（依時間排序，同時刻先放後按）
    std::vector<ReplayEvent> script;
    std::size_t nextScripted = 0;
    // auto-play 的打擊聲提前送出，使發聲時刻正好落在音符上（頭與長押尾各一聲）
    std::vector<double> autoHits;
    std::size_t nextAutoHit = 0;
    if (replay) {
        script = replay->events;
    } else if (mods.autoPlay) {
        for (const ManiaNote& n : map.notes) {
            script.push_back({static_cast<double>(n.startTime), n.column, true});
            autoHits.push_back(n.startTime);
            if (n.endTime > 0) {
                script.push_back({static_cast<double>(n.endTime), n.column, false});
                autoHits.push_back(n.endTime);
            }
        }
        std::stable_sort(script.begin(), script.end(),
                         [](const ReplayEvent& a, const ReplayEvent& b) {
                             return a.timeMs != b.timeMs ? a.timeMs < b.timeMs
                                                         : a.press < b.press;
                         });
        std::sort(autoHits.begin(), autoHits.end());
    }

    Replay recording;  // 本局的按鍵紀錄
    recording.mapHash = entry.hash;
    recording.mods = mods;
    recording.seed = seed;
    double judgedUntilMs = -kLeadInMs;
    // 判定一次按鍵。先推進到該時刻再處理，結果才與畫面更新頻率無關、可重現
    auto feed = [&](const ReplayEvent& e) {
        session.advance(e.timeMs);
        rating.advance(e.timeMs);
        judgedUntilMs = std::max(judgedUntilMs, e.timeMs);
        if (e.press) {
            session.press(e.lane, e.timeMs);
            rating.press(e.lane, e.timeMs);
        } else {
            session.release(e.lane, e.timeMs);
            rating.release(e.lane, e.timeMs);
        }
    };

    // 練習：每輪結束的時間與各輪準度
    const double loopEndMs =
        practice ? std::max(practice->toMs, mapEndMs(map)) + kLoopGapMs * rate : 0.0;
    int loops = 0;
    double lastLoopAcc = 0.0, bestLoopAcc = 0.0;

    // 跳到歌曲的指定時間（跳過前奏、練習段落起點）
    auto jumpTo = [&](double targetMs) {
        clock.seek(targetMs);
        if (haveMusic) {
            if (!musicStarted) {
                PlayMusicStream(music.get());
                musicStarted = true;
            }
            // 提前管線延遲的量，讓落地點的節拍準時發聲
            audioLatencyMs = GetAudioOutputLatencyMs() * rate;
            SeekMusicStream(music.get(), (float)((targetMs + audioLatencyMs) / 1000.0));
        }
        songTimeMs = targetMs + offset;
    };

    auto restartAttempt = [&] {
        nextScripted = nextAutoHit = 0;
        recording.events.clear();
        judgedUntilMs = -kLeadInMs;
        if (musicStarted) {
            ResumeMusicStream(music.get());  // 若暫停中，先恢復才能正確倒回 0
            StopMusicStream(music.get());
        }
        session = PlaySession(map.notes, rules);
        errMarks.clear();                  // 清空命中誤差條刻度
        rating.reset();
        if (recorded) {  // 剛打完這局已入帳，重試是新的一場
            recorded = false;
            prevBest = scores.best(entry.hash, group);
        }
        clock = SongClock{kLeadInMs};
        clock.setRate(rate);
        musicStarted = false;
        songTimeMs = -kLeadInMs;
        playing = true;
        paused = false;
        failed = false;
        if (practice && practice->fromMs > kSkipLeadMs * rate)
            jumpTo(practice->fromMs - kSkipLeadMs * rate);
    };
    if (practice) restartAttempt();

    PlacementDiff placements;
    RoundSprites sprites;  // 圓形音符 kitty 版（shape==2）

    const RealtimeScope realtime{kFramePeriod};
    FramePacer pacer{kFramePeriod};
    auto prev = Clock::now();  // 載入都完成後才起算，載入時間不得灌進歌曲時鐘
    while (true) {
        const auto frameStart = Clock::now();
        const double dt =
            std::chrono::duration<double, std::milli>(frameStart - prev).count();
        prev = frameStart;

        term.refreshSize();
        if (canvas.cols() != term.cols() || canvas.rows() != term.rows()) {
            canvas.resize(term.cols(), term.rows());
            placements.invalidate();
        }

        // 版面（每幀依終端尺寸計算）。水平單位＝格，垂直單位＝像素(rows*8)
        const int laneCells = laneCellsFor(term.cols(), keyCount, settings);
        const int playCells = laneCells * keyCount;
        const int originCol = (term.cols() - playCells) / 2;
        const int judgeRow = judgeRowFor(term.rows(), settings);
        const int judgePxY = judgeRow * 8;
        const double pxPerMs = judgePxY / approach;

        if (settings.noteShape == 2 && sprites.prepare(term, keyCount, laneCells))
            placements.invalidate();

        // ---- 歌曲時鐘 ----（先於輸入：本幀按鍵要用最新的時間軸判定）
        if (playing && !paused) {
            audioLatencyMs = GetAudioOutputLatencyMs() * rate;  // 每幀重取（裝置可能切換）
            const double audioPos =
                musicStarted ? GetMusicAudibleMs(music.get(), frameStart).value_or(-1.0) : -1.0;
            clock.tick(dt, audioPos);
            // 提前一個管線延遲起跑音樂：clock 過 0 時歌聲正好從喇叭出來
            if (!musicStarted && haveMusic && clock.timeMs() >= -audioLatencyMs) {
                PlayMusicStream(music.get());
                musicStarted = true;
            }
            songTimeMs = clock.timeMs() + offset;
        }
        auto resume = [&] {
            paused = false;
            if (musicStarted) ResumeMusicStream(music.get());
            clock.reanchor();
        };

        // ---- 輸入 ----
        for (const KeyEvent& e : term.poll()) {
            // 按下那一刻的歌曲時間，而非處理它的這一幀
            const double eventMs =
                songTimeMs +
                std::chrono::duration<double, std::milli>(e.at - frameStart).count() * rate;
            const bool press = (e.type == KeyEvent::Press);
            if (press && e.code == 3) {  // Ctrl-C 強制回選單
                if (musicStarted) StopMusicStream(music.get());
                cleanupImgs();
                return;
            }
            if (press && (e.code == '`' || e.code == '~')) {  // 快速重試（任何狀態）
                restartAttempt();
                continue;
            }
            if (press && (e.code == '3' || e.code == '4' || e.code == kKeyF3 ||
                          e.code == kKeyF4)) {  // 速度 3 慢 / 4 快
                const bool faster = (e.code == '4' || e.code == kKeyF4);
                settings.scrollSpeed =
                    std::clamp(settings.scrollSpeed + (faster ? 0.1f : -0.1f), 0.5f, 4.0f);
                approach = kBaseApproachMs / settings.scrollSpeed;
                continue;
            }

            if (paused) {
                if (!press) continue;
                if (e.code == kKeyUp || e.code == 'k') pauseSel = (pauseSel + 2) % 3;
                if (e.code == kKeyDown || e.code == 'j') pauseSel = (pauseSel + 1) % 3;
                if (e.code == 27) {  // Esc 續玩
                    resume();
                } else if (e.code == 13 || e.code == 32) {
                    if (pauseSel == 0) {  // Resume
                        resume();
                    } else if (pauseSel == 1) {  // Retry
                        restartAttempt();
                    } else {  // Quit
                        if (musicStarted) StopMusicStream(music.get());
                        cleanupImgs();
                        return;
                    }
                }
            } else if (playing) {
                if (press && e.code == 27) {  // 開啟暫停選單
                    paused = true;
                    pauseSel = 0;
                    if (musicStarted) PauseMusicStream(music.get());
                    continue;
                }
                // 空白鍵跳過前奏
                const int fn = session.firstNoteMs();
                if (press && e.code == 32 && fn > kMinIntroMs &&
                    songTimeMs < fn - kSkipLeadMs) {
                    jumpTo(fn - kSkipLeadMs);
                    continue;
                }
                if (scripted) continue;  // 不讀軌道輸入
                const int lane = laneOf(e.code, laneKeys, keyCount);
                if (lane < 0) continue;
                if (e.type == KeyEvent::Repeat) continue;
                // 按鍵可能略早於上一幀已判定到的時刻，不得倒退
                const ReplayEvent event{Replay::quantize(std::max(eventMs, judgedUntilMs)), lane,
                                        press};
                recording.events.push_back(event);
                feed(event);
            } else if (press && (e.code == 13 || e.code == 32 || e.code == 27)) {
                cleanupImgs();
                return;  // 結算畫面 → 回選單
            }
        }

        // ---- 更新 ----
        if (playing && !paused) {
            if (musicStarted) UpdateMusicStream(music.get());
            for (; nextScripted < script.size() && script[nextScripted].timeMs <= songTimeMs;
                 ++nextScripted)
                feed(script[nextScripted]);
            session.advance(songTimeMs);
            rating.advance(songTimeMs);
            judgedUntilMs = std::max(judgedUntilMs, songTimeMs);
            bool anyHit = false;
            for (const auto& ev : session.drainEvents()) {
                flashAt[ev.lane] = frameStart;  // 命中閃光
                flashJ[ev.lane] = ev.judgment;
                errMarks.push_back({ev.errMs, ev.judgment, frameStart});
                if (errMarks.size() > kMaxErrMarks) errMarks.pop_front();
                anyHit = true;
            }
            if (mods.autoPlay) {
                anyHit = false;
                const double now = clock.timeMs();
                for (; nextAutoHit < autoHits.size() &&
                       autoHits[nextAutoHit] <= now + audioLatencyMs;
                     ++nextAutoHit)
                    if (autoHits[nextAutoHit] >= now) anyHit = true;  // 跳過前奏時不補發
            }
            if (anyHit) PlaySound(hitSound);
            if (practice && songTimeMs >= loopEndMs) {
                ++loops;
                lastLoopAcc = session.accuracy();
                bestLoopAcc = std::max(bestLoopAcc, lastLoopAcc);
                restartAttempt();
                prev = Clock::now();  // 尋址耗時不得灌進歌曲時鐘
                continue;
            }
            failed = !practice && mods.failing && session.depleted();
            if (failed || session.finished(songTimeMs)) {
                playing = false;
                if (failed && musicStarted) StopMusicStream(music.get());
                if (!recorded && !scripted && session.score() > 0) {
                    ScoreRecord rec;
                    rec.mapHash = entry.hash;
                    rec.path = entry.path.string();
                    rec.playedAt = std::time(nullptr);
                    rec.group = group;
                    rec.keyCount = map.keyCount;
                    rec.lanes = session.lanes();
                    rec.mods = mods.displayTags();
                    rec.score = session.score();
                    rec.accuracy = session.accuracy();
                    rec.grade = failed ? "F" : session.grade();
                    rec.failed = failed;
                    rec.maxCombo = session.maxCombo();
                    rec.counts = {session.count(Judgment::Perfect),
                                  session.count(Judgment::Great),
                                  session.count(Judgment::Good),
                                  session.count(Judgment::Bad),
                                  session.count(Judgment::Miss)};
                    rec.meanErrMs = session.meanErrorMs();
                    rec.errSamples = session.errSamples();
                    rec.audioOffsetMs = settings.audioOffsetMs;
                    rec.hist = session.histogram();
                    rec.osuCounts = rating.osuCounts();
                    rec.quaverCounts = rating.quaverCounts();
                    const std::string name =
                        entry.hash + "-" + std::to_string(rec.playedAt) + ".okr";
                    if (recording.save(fs::path(kReplayDir) / name)) rec.replay = name;
                    scores.add(std::move(rec));
                    recorded = true;
                }
            }
        }

        // ---- 渲染 ----
        // 終端機還沒消化完上一幀就略過繪製（輸入、判定、音訊已照常更新），
        // 下次直接畫最新狀態，延遲不會累積
        if (!term.ready()) {
            pacer.wait();
            continue;
        }
        fps.frame(frameStart);
        canvas.clear();
        placeBackground(placements, term.cols(), term.rows(), originCol, playCells, bgImgW,
                        bgImgH);
        if (playing) {
            // 命中閃光：判定線上方依判定著色、淡出的亮塊（每軌獨立）
            for (int c = 0; c < keyCount; ++c) {
                const double dt2 =
                    std::chrono::duration<double>(frameStart - flashAt[c]).count();
                if (dt2 < 0.0 || dt2 >= kFlashDur) continue;
                const float a = static_cast<float>(1.0 - dt2 / kFlashDur);
                const Rgb col = fadeToBg(judgeRgb(flashJ[c]), a);
                const int cx0 = originCol + c * laneCells;
                canvas.fillRect(cx0, judgePxY - 10, cx0 + laneCells - 1, judgePxY - 2, col);
            }
            // 判定線（3 像素粗）
            canvas.fillRect(originCol, judgePxY - 1, originCol + playCells - 1, judgePxY + 1,
                            kWhite);
            // Combo 大字：軌道中央、音符下層（暗灰避免干擾讀譜）
            if (session.combo() > 0)
                drawBigDigits(canvas, session.combo(), originCol + playCells / 2,
                              judgePxY / 2, kComboDim);
            // 音符
            const auto& notes = session.notes();
            const double drawTimeMs = songTimeMs + visualOffset;
            const NoteRenderer renderer{
                canvas,   sprites,  placements,         originCol,          laneCells,
                keyCount, judgePxY, settings.noteShape, settings.noteScale,
                mods.hidden ? hiddenClipPx(judgePxY) : canvas.pxH()};
            const double now = scroll.at(drawTimeMs);
            const double farthest = now + (judgePxY + 64) / pxPerMs;  // 畫面上緣外的位置
            for (std::size_t i = session.firstActive(); i < notes.size(); ++i) {
                const ManiaNote& n = notes[i];
                if (positions.head[i] > farthest) {
                    if (scroll.monotonic()) break;  // 依時間排序，之後都還在畫面上方
                    if (positions.tail[i] > farthest) continue;
                }
                if (session.stateOf(i) == NoteState::Done) continue;
                const bool holding = session.stateOf(i) == NoteState::Holding;
                renderer.draw(n.column, n.endTime > 0,
                              holding ? judgePxY : judgePxY - (positions.head[i] - now) * pxPerMs,
                              judgePxY - (positions.tail[i] - now) * pxPerMs,
                              static_cast<int>(i) + 1);
            }

            // 倒數
            if (songTimeMs < 0.0) {
                const int sec = (int)std::ceil(-songTimeMs / 1000.0);
                canvas.putText(originCol + playCells / 2 - 1, term.rows() / 2,
                               std::to_string(sec), kWhite);
            }
            // 跳過前奏提示
            const int fn = session.firstNoteMs();
            if (fn > kMinIntroMs && songTimeMs < fn - kSkipLeadMs) {
                const char* h = "SPACE: skip intro";
                canvas.putText(originCol + playCells / 2 - 8, judgeRow - 3, h, kGray);
            }

            // HUD
            char buf[64];
            std::snprintf(buf, sizeof(buf), "SCORE %08d", session.score());
            canvas.putText(1, 0, buf, kWhite);
            std::snprintf(buf, sizeof(buf), "COMBO %d", session.combo());
            canvas.putText(1, 1, buf, session.combo() > 0 ? kGold : kGray);
            std::snprintf(buf, sizeof(buf), "ACC %.2f%%", session.accuracy());
            canvas.putText(1, 2, buf, kWhite);
            const RatingEstimate liveShown = rating.live(songTimeMs);
            std::snprintf(buf, sizeof(buf), "QR %.2f", liveShown.quaverRating);
            canvas.putText(1, 3, buf, kPurple);
            std::snprintf(buf, sizeof(buf), "PP %.2f", liveShown.osuPP);
            canvas.putText(1, 4, buf, kGold);
            std::snprintf(buf, sizeof(buf), "SPEED %.1fx %.0fms", settings.scrollSpeed,
                          (term.rows() * 8) / pxPerMs);
            canvas.putText(1, 5, buf, kGray);
            canvas.putText(1, 7, mods.label(), kGold);
            if (practice) {
                std::snprintf(buf, sizeof(buf), "PRACTICE  loop %d", loops + 1);
                canvas.putText(1, 9, buf, kGold);
                if (loops > 0) {
                    std::snprintf(buf, sizeof(buf), "last %.2f%%  best %.2f%%", lastLoopAcc,
                                  bestLoopAcc);
                    canvas.putText(1, 10, buf, kWhite);
                }
            }
            if (scripted) canvas.putText(1, 8, replay ? "REPLAY" : "AUTO", kGold);
            std::snprintf(buf, sizeof(buf), "FPS %.0f  1%%%.0f  .1%%%.0f", fps.avg, fps.low1,
                          fps.low01);
            canvas.putText(1, 6, buf, kGray);
            if (session.lastJudgment() != Judgment::None) {
                const char* jt = judgeName(session.lastJudgment());
                canvas.putText(originCol + playCells / 2 - (int)std::string(jt).size() / 2,
                               judgeRow - 2, jt, judgeRgb(session.lastJudgment()));
            }
            // 鍵位提示
            for (int c = 0; c < keyCount; ++c) {
                std::string k = (laneKeys[c] == 32)
                                    ? "SP"
                                    : std::string(1, (char)normKey(laneKeys[c]));
                canvas.putText(originCol + c * laneCells + laneCells / 2, judgeRow + 1, k,
                               kGray);
            }
            // 右側垂直命中誤差條
            drawErrorMeter(canvas, errMarks, frameStart, originCol, playCells, rules.windowScale);
            if (mods.failing) {  // 血量條：軌道左側，由下往上
                const double h = session.health() / 100.0;
                const Rgb c = h > 0.5 ? judgeRgb(Judgment::Great)
                                      : (h > 0.25 ? kGold : judgeRgb(Judgment::Miss));
                const int x = originCol - 2;
                canvas.fillRect(x, 0, x, judgePxY, kScrollTrack);
                if (h > 0.0)
                    canvas.fillRect(x, judgePxY - (int)std::lround(h * judgePxY), x, judgePxY, c);
            }
            // 暫停選單（疊在凍結畫面上）
            if (paused) {
                const int cx = term.cols() / 2;
                const int my = term.rows() / 2 - 2;
                canvas.putText(cx - 3, my - 2, "PAUSED", kWhite);
                const char* items[] = {"Resume", "Retry", "Quit"};
                for (int i = 0; i < 3; ++i) {
                    const bool sel = (i == pauseSel);
                    const std::string line =
                        (sel ? "> " : "  ") + std::string(items[i]);
                    canvas.putText(cx - 4, my + i, line, sel ? kGold : kGray);
                }
            }
        } else {
            // 結算（與選單歷史回放共用 drawResultScreen）
            ResultScreenData rd;
            rd.title = map.title.empty() ? entry.label : map.title;
            rd.grade = failed ? "F" : session.grade();
            rd.accuracy = session.accuracy();
            rd.score = session.score();
            rd.maxCombo = session.maxCombo();
            rd.rating = failed ? rating.live(songTimeMs) : rating.final();
            rd.mods = mods.label();
            rd.counts = {session.count(Judgment::Perfect), session.count(Judgment::Great),
                         session.count(Judgment::Good), session.count(Judgment::Bad),
                         session.count(Judgment::Miss)};
            rd.hist = session.histogram();
            rd.errSamples = session.errSamples();
            rd.meanErrMs = session.meanErrorMs();
            rd.suggestedOffsetMs = settings.audioOffsetMs - (int)std::lround(rd.meanErrMs);
            char fbuf[48];
            if (scripted) {
                rd.footer = replay ? "REPLAY" : "AUTO  -  not recorded";
                rd.footerColor = kGold;
            } else if (failed) {
                rd.footer = "FAILED";
                rd.footerColor = judgeRgb(Judgment::Miss);
            } else if (prevBest.valid && session.score() > prevBest.score) {
                rd.footer = "NEW RECORD!";  // 破紀錄：金字 + 暗金底條
                rd.footerColor = kGold;
                rd.footerHighlight = true;
            } else if (prevBest.valid) {
                std::snprintf(fbuf, sizeof(fbuf), "BEST  %d  %.2f%%  %s", prevBest.score,
                              prevBest.accuracy, prevBest.grade.c_str());
                rd.footer = fbuf;
                rd.footerColor = kGray;
            }
            drawResultScreen(canvas, term.cols(), term.rows(), rd);
        }

        canvas.flush(out, placements.finish());
        term.write(out);
        pacer.wait();
    }
}
