// 前端無關 core 的單元測試：map 解析、PlaySession 判定/計分、SongClock。
// 不依賴 raylib 視窗/音訊，可 headless 執行。極簡 assert 框架。
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>

#include "binary_io.h"
#include "calibration.h"
#include "collections.h"
#include "favorites.h"
#include "foreign_replay.h"
#include "frame_pacer.h"
#include "ghost.h"
#include "hitsounds.h"
#include "kitty_gfx.h"
#include "library.h"
#include "lzma.h"
#include "map.h"
#include "md5.h"
#include "metric_cache.h"
#include "mods.h"
#include "play.h"
#include "pp.h"
#include "practice.h"
#include "rating_tracker.h"
#include "replay.h"
#include "replay_store.h"
#include "scores.h"
#include "scroll.h"
#include "search.h"
#include "settings.h"
#include "stats.h"
#include "strutil.h"
#include "time_stretch.h"
#include "tui.h"

namespace fs = std::filesystem;

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond)                                                              \
    do {                                                                        \
        ++g_checks;                                                            \
        if (!(cond)) {                                                         \
            ++g_failures;                                                      \
            std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);      \
        }                                                                       \
    } while (0)

namespace {

// 在暫存目錄寫一張 .osu，回傳路徑
fs::path writeOsu(const std::string& name, int mode, int keys, int previewTime,
                  const std::string& hitObjects) {
    const fs::path dir = fs::temp_directory_path() / "overkey_test";
    fs::create_directories(dir);
    const fs::path p = dir / name;
    std::ofstream f(p, std::ios::trunc);
    f << "osu file format v14\n\n"
      << "[General]\nAudioFilename: audio.mp3\nMode: " << mode
      << "\nPreviewTime: " << previewTime << "\n\n"
      << "[Metadata]\nTitle:T\nArtist:A\nVersion:V\n\n"
      << "[Difficulty]\nCircleSize:" << keys << "\n\n"
      << "[HitObjects]\n"
      << hitObjects;
    return p;
}

ScoreRecord scoreOf(int score, double accuracy, const std::string& grade) {
    ScoreRecord r;
    r.score = score;
    r.accuracy = accuracy;
    r.grade = grade;
    r.maxCombo = 1;
    r.valid = true;
    return r;
}

// 7K 各軌道中心 x，使 (x*keys)/512 還原成 column
int colX(int col, int keys) { return (col * 512 + 256) / keys; }

void testMapParsing() {
    std::printf("map parsing\n");
    // 7K：四個普通音符 + 一個長押
    std::string ho;
    ho += std::to_string(colX(0, 7)) + ",192,1000,1,0,0:0:0:0:\n";
    ho += std::to_string(colX(6, 7)) + ",192,1200,1,0,0:0:0:0:\n";
    ho += std::to_string(colX(3, 7)) + ",192,1400,128,0,1800:0:0:0:0:\n";  // 長押 1400→1800
    const fs::path p = writeOsu("7k.osu", 3, 7, 1500, ho);

    const Beatmap bm = loadBeatmap(p);
    CHECK(bm.keyCount == 7);
    CHECK(bm.notes.size() == 3);
    CHECK(bm.notes[0].column == 0);
    CHECK(bm.notes[1].column == 6);              // 邊界不越界
    CHECK(bm.notes[2].column == 3);
    CHECK(bm.notes[0].endTime == -1);            // 普通音符
    CHECK(bm.notes[2].endTime == 1800);          // 長押結束時間正確（去掉 hitsample）

    const BeatmapInfo info = loadBeatmapInfo(p);
    CHECK(info.mode == 3);
    CHECK(info.keyCount == 7);
    CHECK(info.noteCount == 3);
    CHECK(info.lengthMs == 1400);                // 輕量解析只看起始時間（不含長押尾）
    CHECK(info.previewTimeMs == 1500);
    CHECK(info.audioFilename == "audio.mp3");

    const BeatmapHeader h = probeBeatmap(p);
    CHECK(h.mode == 3 && h.keyCount == 7);
    CHECK(h.isSupported());

    // 4K column 對應
    std::string ho4 = std::to_string(colX(0, 4)) + ",192,500,1,0,0:0:0:0:\n" +
                      std::to_string(colX(3, 4)) + ",192,600,1,0,0:0:0:0:\n";
    const Beatmap bm4 = loadBeatmap(writeOsu("4k.osu", 3, 4, -1, ho4));
    CHECK(bm4.keyCount == 4);
    CHECK(bm4.notes[0].column == 0);
    CHECK(bm4.notes[1].column == 3);

    // 篩選：1K–10K 支援；非 mania、支援範圍外鍵數不支援
    CHECK(probeBeatmap(writeOsu("4k2.osu", 3, 4, -1, ho4)).isSupported());
    CHECK(probeBeatmap(writeOsu("5k.osu", 3, 5, -1, ho4)).isSupported());     // 5K 支援
    CHECK(probeBeatmap(writeOsu("6k.osu", 3, 6, -1, ho4)).isSupported());     // 6K 支援
    CHECK(!probeBeatmap(writeOsu("std.osu", 0, 5, -1, ho4)).isSupported());   // 非 mania
    CHECK(probeBeatmap(writeOsu("1k.osu", 3, 1, -1, ho4)).isSupported());
    CHECK(probeBeatmap(writeOsu("10k.osu", 3, 10, -1, ho4)).isSupported());
    CHECK(!probeBeatmap(writeOsu("12k.osu", 3, 12, -1, ho4)).isSupported());

    // findHitSound：無取樣→空；有則找到並依優先序
    const fs::path dir = p.parent_path();
    CHECK(findHitSound(dir).empty());
    { std::ofstream(dir / "drum-hitnormal.ogg") << "x"; }
    CHECK(findHitSound(dir) == dir / "drum-hitnormal.ogg");
    { std::ofstream(dir / "normal-hitnormal.wav") << "x"; }
    CHECK(findHitSound(dir) == dir / "normal-hitnormal.wav");  // normal 優先於 drum
}

void testOldOsuOffset() {
    std::printf("old .osu offset\n");
    const fs::path f = fs::temp_directory_path() / "overkey_test" / "v4.osu";
    for (const int version : {4, 5}) {
        {
            std::ofstream out(f, std::ios::trunc);
            out << "\xEF\xBB\xBFosu file format v" << version
                << "\r\n\r\n[General]\r\nMode: 3\r\nPreviewTime: 500\r\n[Difficulty]\r\n"
                   "CircleSize:4\r\n[TimingPoints]\r\n100,500\r\n[HitObjects]\r\n"
                   "64,192,1000,1,0\r\n64,192,2000,128,0,3000:0:0:0:0:\r\n";
        }
        const int shift = version < 5 ? 24 : 0;
        const Beatmap m = loadBeatmap(f);
        CHECK(m.notes.size() == 2 && m.notes[0].startTime == 1000 + shift);
        CHECK(m.notes.size() == 2 && m.notes[1].endTime == 3000 + shift);
        CHECK(m.timingPoints.size() == 1 && m.timingPoints[0].time == 100 + shift);
        const BeatmapInfo info = loadBeatmapInfo(f);
        CHECK(info.lengthMs == 2000 + shift && info.previewTimeMs == 500 + shift);
    }
}

void testQuaParsing() {
    std::printf("quaver .qua parsing\n");
    const fs::path dir = fs::temp_directory_path() / "overkey_test";
    fs::create_directories(dir);
    const fs::path p = dir / "test.qua";
    {
        std::ofstream f(p, std::ios::trunc);
        f << "AudioFile: song.mp3\n"
          << "SongPreviewTime: 4200\n"
          << "Mode: Keys4\n"
          << "Title: MyTitle\n"
          << "Artist: MyArtist\n"
          << "DifficultyName: Insane\n"
          << "TimingPoints:\n- StartTime: 0\n  Bpm: 120\n"
          << "HitObjects:\n"
          << "- StartTime: 1000\n  Lane: 1\n"
          << "- StartTime: 1200\n  Lane: 4\n"
          << "- StartTime: 1400\n  Lane: 2\n  EndTime: 1800\n";  // 長押
    }
    const Beatmap bm = loadBeatmap(p);
    CHECK(bm.keyCount == 4);
    CHECK(bm.audioFilename == "song.mp3");
    CHECK(bm.notes.size() == 3);
    CHECK(bm.notes[0].column == 0);   // Lane 1 → column 0
    CHECK(bm.notes[1].column == 3);   // Lane 4 → column 3
    CHECK(bm.notes[2].column == 1 && bm.notes[2].endTime == 1800);

    const BeatmapInfo info = loadBeatmapInfo(p);
    CHECK(info.mode == 3 && info.keyCount == 4);
    CHECK(info.title == "MyTitle" && info.artist == "MyArtist" && info.version == "Insane");
    CHECK(info.noteCount == 3);
    CHECK(info.lengthMs == 1800);       // 長押尾
    CHECK(info.previewTimeMs == 4200);
    CHECK(info.audioFilename == "song.mp3");

    const BeatmapHeader h = probeBeatmap(p);
    CHECK(h.mode == 3 && h.keyCount == 4 && h.isSupported());
}

// 單一普通音符，測不同按壓時間的判定等級
Judgment judgeTapAt(int noteTime, double pressTime) {
    PlaySession s(std::vector<ManiaNote>{{0, noteTime, -1}});
    s.press(0, pressTime);
    auto ev = s.drainEvents();
    if (ev.empty()) return Judgment::Miss;  // 視窗外不產生命中事件
    return ev[0].judgment;
}

void testHitSounds() {
    std::printf("hit sounds\n");
    const fs::path dir = fs::temp_directory_path() / "overkey_test" / "hitsounds";
    fs::create_directories(dir / "keys");
    for (const char* f : {"soft-hitnormal.wav", "soft-hitnormal2.wav", "Drum-HitClap2.OGG",
                          "keys/Piano.wav", "guitar.ogg"})
        std::ofstream(dir / f) << "x";
    {
        std::ofstream f(dir / "a.osu");
        f << "osu file format v14\n[General]\nSampleSet: Soft\nMode: 3\n[Difficulty]\nCircleSize:4\n"
             "[TimingPoints]\n0,500,4,0,1,60,1,0\n1004,-100,4,2,2,40,0,0\n[HitObjects]\n"
             "64,192,100,1,0,0:0:0:0:\n"
             "64,192,1000,1,8,0:3:0:0:\n"                     // 時間點晚 4ms 仍套用
             "64,192,1200,1,2,0:0:0:80:keys\\piano.wav\n"
             "64,192,1400,128,0,1800:0:0:0:30:guitar.wav\n"  // 副檔名不符
             "64,192,2000,1,0,1:0:0:0:\n"                     // 譜包沒有的取樣
             "64,192,2200,1,0\n";                             // 沒有 hitSample 欄位
    }
    const Beatmap m = loadBeatmap(dir / "a.osu");
    CHECK(m.notes.size() == 6);
    if (m.notes.size() != 6) return;
    CHECK(m.notes[3].endTime == 1800);
    const SampleFolder folder{dir};
    auto name = [](const HitSample& s) { return s.path.filename().string(); };
    auto head = folder.head(m.notes[0].sound, m);
    CHECK(head.size() == 1 && name(head[0]) == "soft-hitnormal.wav" && head[0].volume == 60);
    head = folder.head(m.notes[1].sound, m);
    CHECK(head.size() == 2 && name(head[0]) == "soft-hitnormal2.wav" && head[0].volume == 40);
    CHECK(head.size() == 2 && name(head[1]) == "Drum-HitClap2.OGG");
    head = folder.head(m.notes[2].sound, m);
    CHECK(head.size() == 1 && name(head[0]) == "Piano.wav" && head[0].volume == 80);
    head = folder.head(m.notes[3].sound, m);
    CHECK(head.size() == 1 && name(head[0]) == "guitar.ogg" && head[0].volume == 30);
    CHECK(folder.tail(m.notes[3].sound).empty());
    head = folder.head(m.notes[4].sound, m);
    CHECK(head.size() == 1 && name(head[0]) == "soft-hitnormal.wav");
    CHECK(folder.head(m.notes[5].sound, m).size() == 1);

    {
        std::ofstream f(dir / "a.qua");
        f << "Mode: Keys4\nCustomAudioSamples:\n- Path: guitar.ogg\n  UnaffectedByRate: false\n"
             "- Path: keys/piano.wav\nHitObjects:\n"
             "- StartTime: 100\n  Lane: 1\n  HitSound: Normal, Clap\n  KeySounds: []\n"
             "- StartTime: 200\n  Lane: 2\n  KeySounds:\n  - Sample: 2\n    Volume: 70\n"
             "  - Sample: 1\n    Volume: 50\n"
             "- StartTime: 300\n  Lane: 3\n  EndTime: 400\n  KeySounds: []\n";
    }
    const Beatmap q = loadBeatmap(dir / "a.qua");
    CHECK(q.notes.size() == 3 && loadBeatmapInfo(dir / "a.qua").noteCount == 3);
    if (q.notes.size() != 3) return;
    CHECK(q.notes[0].sound.additions == NoteSound::kClap && q.notes[0].sound.keySounds < 0);
    head = folder.head(q.notes[1].sound, q);
    CHECK(head.size() == 2 && name(head[0]) == "Piano.wav" && head[0].volume == 70);
    CHECK(head.size() == 2 && name(head[1]) == "guitar.ogg" && head[1].volume == 50);
    CHECK(q.notes[2].column == 2 && q.notes[2].endTime == 400);
    CHECK(SampleFolder{dir / "keys"}.head(q.notes[0].sound, q)[0].path.empty());  // 內建打擊聲
}

void testJudgmentTiers() {
    std::printf("judgment tiers\n");
    CHECK(judgeTapAt(1000, 1000) == Judgment::Perfect);   // 0ms
    CHECK(judgeTapAt(1000, 1030) == Judgment::Perfect);   // 30ms ≤35
    CHECK(judgeTapAt(1000, 1060) == Judgment::Great);     // 60ms ≤65
    CHECK(judgeTapAt(1000, 1090) == Judgment::Good);      // 90ms ≤95
    CHECK(judgeTapAt(1000, 1120) == Judgment::Bad);       // 120ms ≤125
    CHECK(judgeTapAt(1000, 1300) == Judgment::Miss);      // 視窗外：不命中
    CHECK(judgeTapAt(1000, 970) == Judgment::Perfect);    // 早按 30ms
    CHECK(judgeTapAt(1000, 940) == Judgment::Great);      // 早按 60ms：對稱為 Great
}

// 命中事件攜帶的有號誤差（前端誤差條用）：>0 = 偏晚、<0 = 偏早
void testHitEventError() {
    std::printf("hit event signed error\n");
    {
        PlaySession s(std::vector<ManiaNote>{{0, 1000, -1}});
        s.press(0, 1030);
        const auto ev = s.drainEvents();
        CHECK(ev.size() == 1 && ev[0].errMs == 30.0);   // 晚按 30ms
    }
    {
        PlaySession s(std::vector<ManiaNote>{{0, 1000, -1}});
        s.press(0, 970);
        const auto ev = s.drainEvents();
        CHECK(ev.size() == 1 && ev[0].errMs == -30.0);  // 早按 30ms
    }
}

// 倍速：判定窗依倍率放大（實際毫秒不變），回報的誤差換算回實際毫秒
void testRateWindows() {
    std::printf("rate windows\n");
    PlaySession s({{0, 1000, -1}, {1, 1000, -1}}, PlayRules{2.0});
    s.press(0, 1060);
    s.press(1, 1240);
    const auto ev = s.drainEvents();
    CHECK(ev.size() == 2 && ev[0].judgment == Judgment::Perfect && ev[0].errMs == 30.0);
    CHECK(ev[1].judgment == Judgment::Bad && s.meanErrorMs() == 75.0);
    CHECK(s.histogram()[25] == 1);  // 直方圖同樣以實際毫秒計（30ms → 第 25 格）
}

void testHealth() {
    std::printf("health\n");
    std::vector<ManiaNote> notes;
    for (int i = 0; i < 20; ++i) notes.push_back({0, 1000 + i * 500, -1});
    PlaySession s(notes);
    s.press(0, 1000);
    CHECK(s.health() == 100.0);  // 不超過上限
    s.advance(5000);
    CHECK(s.health() < 100.0 && !s.depleted());
    s.advance(20000);
    CHECK(s.health() == 0.0 && s.depleted());
}

void testJudgeLevels() {
    std::printf("judge levels\n");
    auto judgeAt = [](JudgeLevel level, double t) {
        Mods m;
        m.judge = level;
        PlaySession s({{0, 1000, -1}}, m.playRules());
        s.press(0, t);
        const auto ev = s.drainEvents();
        return ev.empty() ? Judgment::None : ev[0].judgment;
    };
    CHECK(judgeAt(JudgeLevel::Easy, 1045) == Judgment::Perfect);
    CHECK(judgeAt(JudgeLevel::Normal, 1045) == Judgment::Great);
    CHECK(judgeAt(JudgeLevel::Hard, 1030) == Judgment::Great);
    CHECK(judgeAt(JudgeLevel::Easy, 1170) == Judgment::Bad);
    CHECK(judgeAt(JudgeLevel::Hard, 1100) == Judgment::None);
    Mods m;
    m.judge = JudgeLevel::Hard;
    CHECK(m.label() == "HARD");
}

void testScoringAndMiss() {
    std::printf("scoring / miss / combo\n");
    PlaySession s(std::vector<ManiaNote>{{0, 1000, -1}, {1, 1000, -1}, {2, 1000, -1}});
    s.press(0, 1000);  // Perfect
    s.press(1, 1000);  // Perfect
    CHECK(s.combo() == 2);
    CHECK(s.count(Judgment::Perfect) == 2);
    CHECK(s.score() == 600);

    // 第三個不按，過了視窗 → advance 判 Miss、斷連段
    s.advance(2000);
    CHECK(s.count(Judgment::Miss) == 1);
    CHECK(s.combo() == 0);
    CHECK(s.maxCombo() == 2);

    // accuracy：2×300 / (3×300) = 66.67%
    CHECK(s.accuracy() > 66.0 && s.accuracy() < 67.0);

    // 全 Perfect → SS
    PlaySession s2(std::vector<ManiaNote>{{0, 100, -1}});
    s2.press(0, 100);
    CHECK(std::string(s2.grade()) == "SS");
    CHECK(s2.finished(100 + 2000));  // songEnd = last + padding
}

void testLongNote() {
    std::printf("long note\n");
    // 長押 1000→1500，頭尾各一個判定單位（共 2 unit）
    PlaySession s(std::vector<ManiaNote>{{0, 1000, 1500}});
    s.press(0, 1000);                       // 頭 Perfect
    CHECK(s.count(Judgment::Perfect) == 1);
    s.advance(1500);                        // 按住到尾 → 尾 Perfect
    CHECK(s.count(Judgment::Perfect) == 2);

    // 提早放開 → 尾 Miss
    PlaySession s2(std::vector<ManiaNote>{{0, 1000, 1500}});
    s2.press(0, 1000);
    s2.release(0, 1200);                    // 早放（距尾 >125ms）
    CHECK(s2.count(Judgment::Miss) == 1);
    CHECK(s2.combo() == 0);
}

void testReleaseJudgment() {
    std::printf("release judgment\n");
    auto tail = [](double releaseAt) {
        PlayRules rules;
        rules.judgeReleases = true;
        PlaySession s({{0, 1000, 1500}}, rules);
        s.press(0, 1000);
        s.advance(1500);
        CHECK(s.count(Judgment::Perfect) == 1);  // 到尾端還不算完成
        if (releaseAt > 0) s.release(0, releaseAt);
        s.advance(3000);
        return s.lastJudgment();
    };
    CHECK(tail(1540) == Judgment::Perfect);  // 40/1.5 = 27ms
    CHECK(tail(1590) == Judgment::Great);
    CHECK(tail(1320) == Judgment::Bad);
    CHECK(tail(1300) == Judgment::Miss);
    CHECK(tail(0) == Judgment::Miss);        // 一直沒放
}

void testSongClock() {
    std::printf("song clock\n");
    SongClock c(2000.0);                    // 2s 倒數
    CHECK(c.timeMs() == -2000.0);
    CHECK(!c.running());
    // 推進到 0
    for (int i = 0; i < 200; ++i) c.tick(10.0, -1.0);  // 200×10ms = 2000ms
    CHECK(c.running());
    CHECK(c.timeMs() >= 0.0 && c.timeMs() < 20.0);

    // 等速前進：無音訊時純 frame-delta 累積
    const double before = c.timeMs();
    c.tick(16.0, -1.0);
    CHECK(c.timeMs() > before + 15.0 && c.timeMs() < before + 17.0);

    // 大幅偏離（>100ms）→ 硬對齊音訊位置
    c.tick(16.0, 50000.0);
    CHECK(c.timeMs() == 50000.0);

    // 小偏差（≤100ms）→ 維持等速、不被拉走（避免抖動）
    const double t1 = c.timeMs();
    c.tick(16.0, t1 + 50.0);                // 音訊只快 50ms
    CHECK(c.timeMs() < t1 + 20.0);          // 仍約 +16ms，沒跳到 +50
}

// 起播直接對齊；之後的小誤差與時脈漂移以微幅變速收斂，不跳階
void testSongClockSync() {
    std::printf("song clock sync\n");
    SongClock c(0.0);
    c.tick(0.0, -1.0);
    c.tick(2.0, 8.0);  // 首個音訊位置：直接對齊
    CHECK(c.timeMs() == 8.0);

    double audio = 48.0;  // 突然偏差 40ms
    double maxStep = 0.0;
    for (int i = 0; i < 5000; ++i) {
        audio += 2.0 * 1.0001;  // 音效卡時脈快 100ppm
        const double before = c.timeMs();
        c.tick(2.0, audio);
        maxStep = std::max(maxStep, std::abs(c.timeMs() - before - 2.0));
    }
    CHECK(maxStep <= 0.0201);                      // 變速不超過 1%
    CHECK(std::abs(c.timeMs() - audio) < 0.1);     // 收斂且不隨漂移累積

    c.reanchor();  // 恢復播放：再次直接對齊
    c.tick(2.0, audio + 30.0);
    CHECK(c.timeMs() == audio + 30.0);
}

// 播完音樂後音訊位置不可信（繞回 0 / 凍結檔尾），時鐘不能被釘住——
// 這是「譜面播完卡在遊戲畫面進不了結算」的回歸測試。
void testSongClockSeekBack() {
    std::printf("song clock seek back\n");
    SongClock clock{0.0};
    for (int i = 0; i <= 5000; i += 10) clock.tick(10.0, i);
    clock.seek(1000.0);
    for (int i = 0; i < 100; ++i) clock.tick(10.0, 1040.0 + i * 10.0);  // 音訊落點晚 30ms
    CHECK(std::abs(clock.timeMs() - 2030.0) < 1.0);
}

void testSongClockPastAudioEnd() {
    std::printf("song clock past audio end\n");

    // (a) 游標凍結在檔尾（TUI/miniaudio）：時鐘必須繼續前進越過結尾
    {
        SongClock c(0.0);
        c.seek(9800.0);
        double audio = 9800.0;
        for (int i = 0; i < 20; ++i) { audio += 10.0; c.tick(10.0, audio); }  // 音訊正常推進
        for (int i = 0; i < 50; ++i) c.tick(20.0, audio);                     // 之後凍結不動
        CHECK(c.timeMs() > audio + 500.0);  // 舊實作會被釘在 audio+~100ms
    }

    // (b) 音樂繞回開頭（GUI/raylib 預設循環播放）：大幅回跳必須忽略
    {
        SongClock c(0.0);
        c.seek(50000.0);
        double audio = 50000.0;
        for (int i = 0; i < 10; ++i) { audio += 10.0; c.tick(10.0, audio); }
        c.tick(10.0, 50.0);                       // 過檔尾 → 位置繞回 ~0
        CHECK(c.timeMs() > 50000.0);              // 不能被拉回開頭
        for (int i = 0; i < 100; ++i) { audio = 100.0 + i * 10.0; c.tick(10.0, audio); }
        CHECK(c.timeMs() > 50000.0 + 900.0);      // 音訊從 0 爬升也不得回拉
    }

    // (c) 播放中的小幅回拉仍然生效（防矯枉過正）
    {
        SongClock c(0.0);
        c.seek(20000.0);
        double audio = 20010.0;
        c.tick(10.0, audio);                      // 對齊 time≈audio
        for (int i = 0; i < 30; ++i) { audio += 1.0; c.tick(10.0, audio); }  // 時鐘快 9ms/tick
        CHECK(c.timeMs() < 20100.0);              // 漂移 >100ms 時被小幅拉回
        CHECK(c.timeMs() > 20010.0);              // 整體仍持續前進
    }
}

void testScores() {
    std::printf("scores\n");
    const fs::path f = fs::temp_directory_path() / "overkey_test" / "scores.txt";
    const fs::path bak = f.string() + ".bak";
    fs::create_directories(f.parent_path());
    fs::remove(f);
    fs::remove(bak);
    ScoreRecord rec;
    rec.mapHash = "00ff";
    rec.path = "maps/Song [HARD].osu";  // 含空白/括號
    rec.playedAt = 1700000000;
    rec.score = 1000;
    rec.accuracy = 90.0;
    rec.grade = "A";
    rec.maxCombo = 100;
    rec.counts = {120, 30, 5, 2, 1};
    rec.meanErrMs = -3.5;
    rec.errSamples = 158;
    rec.audioOffsetMs = 12;
    rec.hist[17] = 3;
    rec.hist[25] = 15;
    rec.osuCounts = {90, 50, 10, 5, 2, 1};
    rec.quaverCounts = {80, 60, 10, 5, 2, 1};
    rec.keyCount = 4;
    rec.lanes[2] = {40, 9000, 38, -76.5};
    {
        ScoreBook sb(f);
        CHECK(!sb.best("00ff").valid);
        CHECK(sb.add(rec));
        rec.score = 800;
        CHECK(!sb.add(rec));  // 較低：保留紀錄但不是最佳
        rec.score = 1500;
        CHECK(sb.add(rec));
        CHECK(sb.best("00ff").score == 1500);
        CHECK(sb.history("00ff").size() == 3);
        CHECK(sb.history("other").empty());
        // 不同倍率分開排名，但都留在同一份歷史
        Mods fast;
        for (int i = 0; i < 10; ++i) fast.stepRate(1);
        CHECK(fast.rate() == 1.5 && fast.label() == "1.50x" && Mods{}.label().empty());
        CHECK(!sb.best("00ff", fast.scoreGroup()).valid);
        ScoreRecord r = rec;
        r.group = fast.scoreGroup();
        r.score = 700;
        CHECK(sb.add(r));
        r.failed = true;
        r.score = 9999;
        CHECK(!sb.add(r));  // 失敗的場次不會成為最佳
        CHECK(sb.best("00ff", fast.scoreGroup()).score == 700 && sb.best("00ff").score == 1500);
    }
    {
        const ScoreBook sb(f);  // 重載
        const auto h = sb.history("00ff");
        CHECK(h.size() == 5 && h[4].failed && h[0].score == 1000 && h[1].score == 800);
        CHECK(h[3].group == (ScoreGroup{1.5, ""}));
        const ScoreRecord r = sb.best("00ff");
        CHECK(r.valid && r.score == 1500 && r.grade == "A" && r.playedAt == 1700000000);
        CHECK(r.path == "maps/Song [HARD].osu");
        CHECK(r.counts[0] == 120 && r.counts[4] == 1 && r.errSamples == 158);
        CHECK(r.audioOffsetMs == 12 && r.meanErrMs == -3.5);
        CHECK(r.hist[17] == 3 && r.hist[25] == 15);
        CHECK(r.hasRating() && r.osuCounts[1] == 50 && r.quaverCounts[0] == 80);
        CHECK(r.keyCount == 4 && r.lanes[2].points == 9000 && r.lanes[2].errSumMs == -76.5);
        CHECK(r.lanes[1].units == 0 && r.lanes[6].units == 0);
        CHECK(!fs::exists(bak));
    }
    {  // 舊格式 v1 / v2：以路徑對應到雜湊後改存新格式，並保留備份
        {
            std::ofstream out(f, std::ios::trunc);
            out << "1234\t88.5\tB\t77\tmaps/Legacy Song [4K].osu\n";
            out << "900\t91\tA\t70\tv2\t10,2,1,0,3\t-2.5\t13\t-20\t";
            for (int i = 0; i < ScoreRecord::kHistBins; ++i)
                out << (i ? "," : "") << (i == 20 ? 13 : 0);
            out << "\tmaps/V2 Song.osu\n";
        }
        ScoreBook sb(f);
        CHECK(!sb.best("aa").valid);
        sb.adopt("maps/Legacy Song [4K].osu", "aa");
        sb.adopt("maps/unknown.osu", "cc");
        sb.saveIfMigrated();
        CHECK(fs::exists(bak));
        ScoreBook sb2(f);
        const ScoreRecord v1 = sb2.best("aa");
        CHECK(v1.valid && v1.score == 1234 && v1.grade == "B" && v1.maxCombo == 77);
        CHECK(v1.accuracy > 88.4 && v1.accuracy < 88.6 && !v1.hasRating());
        sb2.adopt("maps/V2 Song.osu", "bb");  // 尚未對應的紀錄不會遺失
        const ScoreRecord v2 = sb2.best("bb");
        CHECK(v2.score == 900 && v2.counts[4] == 3 && v2.audioOffsetMs == -20 && v2.hist[20] == 13);
    }

    const fs::path a = f.parent_path() / "a.bin", b = f.parent_path() / "b.bin";
    { std::ofstream(a) << "abc"; std::ofstream(b) << "abc"; }
    CHECK(hashFile(a) == "e71fa2190541574b");  // FNV-1a 64 標準測試值
    CHECK(hashFile(a) == hashFile(b));
    CHECK(hashFile(f.parent_path() / "missing").empty());
}

void testMods() {
    std::printf("mods\n");
    Beatmap map;
    map.keyCount = 4;
    map.notes = {{0, 100, -1}, {1, 200, 400}, {3, 300, -1}};
    Mods m;
    CHECK(m.apply(map, 1).notes[1].endTime == 400 && m.label().empty());
    m.mirror = true;
    CHECK(m.apply(map, 1).notes[0].column == 3 && m.apply(map, 1).notes[2].column == 0);
    CHECK(m.scoreGroup() == ScoreGroup{} && m.label() == "MR");  // 鏡像不影響排名範圍
    m = Mods{};
    m.random = true;
    std::array<bool, 4> seen{};
    Beatmap all = map;
    all.notes = {{0, 0, -1}, {1, 0, -1}, {2, 0, -1}, {3, 0, -1}};
    for (const ManiaNote& n : m.apply(all, 7).notes) seen[static_cast<std::size_t>(n.column)] = true;
    CHECK(seen[0] && seen[1] && seen[2] && seen[3]);  // 是排列，不會疊軌
    CHECK(m.apply(map, 7).notes[0].column == m.apply(map, 7).notes[0].column);
    {  // 刮盤軌不隨 Mirror / Random 移動
        Beatmap scratch;
        scratch.keyCount = 8;
        scratch.hasScratch = true;
        scratch.notes = {{0, 100, -1}, {7, 200, -1}};
        Mods mirror;
        mirror.mirror = true;
        const Beatmap flipped = mirror.apply(scratch, 0);
        CHECK(flipped.notes[0].column == 6 && flipped.notes[1].column == 7);
    }
    m = Mods{};
    m.noLongNotes = true;
    m.stepRate(1);
    CHECK(m.apply(map, 1).notes[1].endTime == -1);
    CHECK(m.label() == "1.05x NLN" && !(m.scoreGroup() == ScoreGroup{1.05, ""}));
    CHECK(applyRules(map, m.scoreGroup()).notes[1].endTime == -1);
    CHECK(applyRules(map, {}).notes[1].endTime == 400);
}

void testFavoritesAndRecent() {
    std::printf("favorites / recent\n");
    const fs::path f = fs::temp_directory_path() / "overkey_test" / "fav.txt";
    fs::create_directories(f.parent_path());
    fs::remove(f);
    {
        Favorites fav(f);
        CHECK(fav.toggle("aa") && fav.toggle("bb"));
        CHECK(!fav.toggle("aa") && !fav.contains("aa"));
        CHECK(!fav.toggle(""));
    }
    CHECK(Favorites(f).contains("bb") && Favorites(f).size() == 1);

    const std::string a = "A", b = "B", c = "C";
    const MapMetrics none;
    const std::int64_t now = 1000 * 86400;
    const SortRow recent{&b, &none, nullptr, now - 3600}, old{&a, &none, nullptr, 5};
    const SortRow never{&c, &none, nullptr, 0};
    CHECK(sortRowLess(SortKey::Recent, true, recent, old));
    CHECK(sortRowLess(SortKey::Recent, false, old, recent));
    CHECK(sortRowLess(SortKey::Recent, false, old, never));  // 沒玩過的恆在最後
    CHECK(groupName(SortKey::Recent, recent, now) == "LAST 24 HOURS");
    CHECK(groupName(SortKey::Recent, old, now) == "OLDER");
    CHECK(groupName(SortKey::Recent, never, now) == "NEVER PLAYED");
}

void testCollections() {
    std::printf("collections\n");
    CHECK(md5("") == "d41d8cd98f00b204e9800998ecf8427e");
    CHECK(md5("The quick brown fox jumps over the lazy dog") == "9e107d9d372bb6826bd81d3542a419d6");
    CHECK(md5(std::string(1000, 'a')) == "cabe45dcc9ae5b66ba86600cca6b8ba8");

    const fs::path dir = fs::temp_directory_path() / "overkey_test";
    fs::create_directories(dir);
    const fs::path file = dir / "collections.txt";
    fs::remove(file);
    Collections c{file};
    CHECK(c.create("Streams") && c.create("\xE8\xB7\xB3 jumps") && !c.create("Streams"));
    CHECK(!c.create("  ") && !c.create("a\tb"));
    c.toggle("Streams", "aa");
    c.toggle("Streams", "bb");
    c.toggle("Streams", "aa");  // 再按一次移除
    CHECK(c.find("Streams")->maps == std::set<std::string>{"bb"});
    CHECK(c.merge({{"Streams", {"bb", "cc"}}, {"New", {"dd"}}}) == 2);

    Collections reloaded{file};
    CHECK(reloaded.groups().size() == 3 && reloaded.groups()[0].name == "New");
    CHECK(reloaded.find("Streams")->maps.size() == 2);
    CHECK(reloaded.find("\xE8\xB7\xB3 jumps")->maps.empty());  // 空分組也會保留
    reloaded.remove("Streams");
    CHECK(Collections{file}.find("Streams") == nullptr);

    ByteWriter w;
    w.i32(20240101);
    w.i32(2);
    w.osuString("Fav");
    w.i32(2);
    w.osuString(std::string(32, 'a'));
    w.osuString(std::string(32, 'b'));
    w.osuString(std::string(200, 'n'));  // 長度超過 127：兩位元組 ULEB128
    w.i32(0);
    const fs::path db = dir / "collection.db";
    std::ofstream(db, std::ios::binary) << w.data;
    const auto groups = readOsuCollections(db);
    CHECK(groups.size() == 2 && groups[0].maps.size() == 2 && groups[1].name.size() == 200);
    std::ofstream(db, std::ios::binary) << w.data.substr(0, 40);
    CHECK(readOsuCollections(db).empty() && readOsuCollections(dir / "none.db").empty());
}

void testSearch() {
    std::printf("search\n");
    const std::string label = "Camellia - GHOST [7K Another]";
    MapMetrics m;
    m.info = BeatmapInfo{};
    m.info->lengthMs = 185000;
    m.info->noteCount = 1500;
    m.osuStar = 4.53;
    m.quaverDiff = 21.0;
    const ScoreRecord best = scoreOf(1000, 93.5, "A");
    const std::int64_t now = 100 * 86400;
    const SortRow row{&label, &m, &best, now - 3 * 86400};
    auto hit = [&](const char* q) { return SearchQuery{q}.matches(row, 7, now); };
    CHECK(hit("") && hit("ghost") && hit("GHOST camellia") && !hit("ghost xyz"));
    CHECK(hit("star>4") && !hit("star>4.6") && hit("star=4") && hit("star=4.5") && !hit("star=5"));
    CHECK(hit("qd<=21") && !hit("qd<21"));
    CHECK(hit("keys=7") && hit("k:7") && !hit("keys<7"));
    CHECK(hit("length>3:00") && hit("length<186") && !hit("len<3:05"));
    CHECK(hit("notes>=1500 star<5 ghost") && !hit("notes>=1500 star<4"));
    CHECK(hit("acc<95 grade>=B") && hit("grade=a") && !hit("grade>A"));
    CHECK(hit("played<7") && !hit("played>7"));
    CHECK(!hit("star>") && !hit("foo=1"));  // 不成立的條件當一般文字
    CHECK(SearchQuery{"star>4"}.usesMetrics() && !SearchQuery{"keys=7 abc"}.usesMetrics());
    const MapMetrics none;
    CHECK(!SearchQuery{"star<9"}.matches(SortRow{&label, &none, nullptr, 0}, 7, now));
    CHECK(!SearchQuery{"acc<100"}.matches(SortRow{&label, &m, nullptr, 0}, 7, now));
}

void testStats() {
    std::printf("stats\n");
    const std::int64_t now = 100 * 86400;
    std::vector<ScoreRecord> records;
    auto play = [&](const char* map, double acc, const char* grade, int perfect, std::int64_t at) {
        ScoreRecord r = scoreOf(100, acc, grade);
        r.mapHash = map;
        r.playedAt = at;
        r.counts = {perfect, 0, 0, 0, 100 - perfect};
        r.osuCounts = {perfect, 0, 0, 0, 0, 100 - perfect};
        r.quaverCounts = r.osuCounts;
        r.keyCount = 4;
        r.lanes[1] = {10, 1500, 5, 50.0};
        records.push_back(r);
    };
    play("a", 95.0, "S", 95, now - 100);
    play("a", 100.0, "SS", 100, now - 2 * 86400);
    play("b", 90.0, "A", 98, now - 90 * 86400);
    play("gone", 99.0, "S", 100, now);
    play("a", 10.0, "F", 10, now);
    records.back().failed = true;
    const PlayerStats s = computeStats(
        records,
        [](const ScoreRecord& r) -> std::optional<RatedDifficulty> {
            if (r.mapHash == "gone") return std::nullopt;
            return RatedDifficulty{10.0, 4.0};
        },
        now);
    CHECK(s.plays == 5 && s.failed == 1 && s.maps == 3);
    CHECK(s.hits == 95 + 100 + 98 + 100 + 10);
    CHECK(s.averageAccuracy == 96.0);
    CHECK(s.grades[0] == 1 && s.grades[1] == 1 && s.grades[2] == 1);  // a=SS gone=S b=A
    CHECK(s.top.size() == 2 && s.top[0].record->accuracy == 100.0);
    CHECK(std::abs(s.osuTotal - (s.top[0].osuPP + 0.95 * s.top[1].osuPP)) < 1e-9);
    CHECK(s.progress.size() == 3 && s.progress.back().osuTotal == s.osuTotal);
    CHECK(s.progress.back().quaverTotal == s.quaverTotal);
    CHECK(s.progress[0].osuTotal < s.progress[1].osuTotal);  // 同一張譜面刷新最佳：取代而非累加
    CHECK(std::abs(s.progress[1].osuTotal - s.top[0].osuPP) < 1e-9);
    const auto rated = [](const ScoreRecord&) { return std::optional<RatedDifficulty>{{10.0, 4.0}}; };
    CHECK(computeStats(records, rated, now, 4).plays == 5);
    CHECK(computeStats(records, rated, now, 7).plays == 0);
    CHECK(computeStats(records, rated, now, 7, [](const ScoreRecord& r) { return r.mapHash == "b" ? 7 : 4; }).plays == 1);
    CHECK(s.playsPerDay[29] == 3 && s.playsPerDay[27] == 1);
    CHECK(s.lanes[4][1].accuracy == 50.0 && s.lanes[4][1].meanErrMs == 10.0);
    CHECK(s.lanes[4][0].notes == 0 && s.lanes[7][1].notes == 0);

    PlaySession session({{0, 1000, -1}, {2, 2000, -1}});
    session.press(0, 1010);
    session.advance(5000);
    CHECK(session.lanes()[0].points == 300 && session.lanes()[0].errSumMs == 10.0);
    CHECK(session.lanes()[2].units == 1 && session.lanes()[2].points == 0);
}

void testScroll() {
    std::printf("scroll\n");
    CHECK(ScrollMap{}.at(1234.5) == 1234.5 && ScrollMap{}.constant());

    // osu：500ms/拍為主，2000ms 起 SV 2x，4000ms 換成 250ms/拍（SV 重設，速度 2x）
    const fs::path dir = fs::temp_directory_path() / "overkey_test";
    fs::create_directories(dir);
    const fs::path osu = dir / "sv.osu";
    {
        std::ofstream f(osu, std::ios::trunc);
        f << "osu file format v14\n\n[General]\nMode: 3\n\n[Difficulty]\nCircleSize:4\n"
          << "OverallDifficulty:7.5\n\n[TimingPoints]\n0,500,4,1,0,100,1,0\n"
          << "2000,-50,4,1,0,100,0,0\n3000,-200,4,1,0,100,0,0\n4000,250,4,1,0,100,1,0\n\n"
          << "[HitObjects]\n64,192,1000,1,0,0:0:0:0:\n64,192,5000,1,0,0:0:0:0:\n";
    }
    const Beatmap bm = loadBeatmap(osu);
    CHECK(bm.overallDifficulty == 7.5);
    CHECK(bm.timingPoints.size() == 2 && bm.scrollPoints.size() == 2);
    const ScrollMap s{bm};
    CHECK(!s.constant() && s.monotonic());
    CHECK(s.at(-500) == -500 && s.at(1000) == 1000 && s.at(2000) == 2000);
    CHECK(s.at(2500) == 3000 && s.at(3000) == 4000);
    CHECK(s.at(4000) == 4500 && s.at(5000) == 6500);
    const NotePositions p{bm.notes, ScrollField{bm}};
    CHECK(p.head[1] == 6500 && p.tail[1] == 6500);

    // Quaver：不受 BPM 影響、可倒退；省略的 Multiplier 代表 0（停住）
    const fs::path qua = dir / "sv.qua";
    {
        std::ofstream f(qua, std::ios::trunc);
        f << "Mode: Keys4\nBPMDoesNotAffectScrollVelocity: true\nInitialScrollVelocity: 0.5\n"
          << "TimingPoints:\n- Bpm: 120\n- StartTime: 1000\n  Bpm: 240\n"
          << "SliderVelocities:\n- StartTime: 1000\n  Multiplier: -1\n- StartTime: 2000\n"
          << "HitObjects:\n- StartTime: 1000\n  Lane: 1\n- StartTime: 1500\n  Lane: 2\n"
          << "  Type: Mine\n- Lane: 3\n";
    }
    const Beatmap q = loadBeatmap(qua);
    CHECK(q.notes.size() == 2 && q.notes[1].column == 2 && q.notes[1].startTime == 0);
    CHECK(q.timingPoints.size() == 2 && q.timingPoints[0].beatLength == 500.0);
    const ScrollMap qs{q};
    CHECK(!qs.monotonic());
    CHECK(qs.at(1000) == 500 && qs.at(1500) == 0 && qs.at(2000) == -500 && qs.at(9000) == -500);

    // timing groups（格式同 Quaver.API 的輸出）：群組各自變速並併入 $Global
    const fs::path groups = dir / "groups.qua";
    {
        std::ofstream f(groups, std::ios::trunc);
        f << "Mode: Keys4\nBPMDoesNotAffectScrollVelocity: true\nInitialScrollVelocity: 1\n"
          << "TimingPoints:\n- Bpm: 120\nSliderVelocities:\n- StartTime: 1000\n  Multiplier: 2\n"
          << "ScrollSpeedFactors:\n- Multiplier: 1\n- StartTime: 1000\n  Multiplier: 3\n"
          << "HitObjects:\n- Lane: 1\n  KeySounds: []\n- StartTime: 700\n  Lane: 2\n"
          << "  KeySounds: []\n  TimingGroup: Fast one\n- StartTime: 900\n  Lane: 3\n"
          << "  EndTime: 2000\n  TimingGroup: b\nTimingGroups:\n  $Global: !ScrollGroup\n"
          << "    ScrollVelocities:\n    - StartTime: 1500\n      Multiplier: 4\n"
          << "    ScrollSpeedFactors: []\n  Fast one: !ScrollGroup\n    InitialScrollVelocity: 0.5\n"
          << "    ScrollVelocities:\n    - {}\n    - StartTime: 500\n      Multiplier: -1.5\n"
          << "    ScrollSpeedFactors:\n    - StartTime: 200\n      Multiplier: 0.5\n"
          << "    ColorRgb: 1,2,3\n  b: !ScrollGroup\n    InitialScrollVelocity: 1\n"
          << "    ScrollVelocities: []\n    ScrollSpeedFactors: []\n";
    }
    const Beatmap g = loadBeatmap(groups);
    CHECK(g.notes.size() == 3 && g.scrollGroups.size() == 2);
    if (g.notes.size() != 3 || g.scrollGroups.size() != 2) return;
    CHECK(g.notes[0].scrollGroup == 0 && g.notes[1].scrollGroup == 1 && g.notes[2].scrollGroup == 2);
    CHECK(g.notes[2].endTime == 2000);
    const ScrollField field{g};
    CHECK(!field.ordered() && ScrollField{}.ordered() && ScrollField{bm}.ordered());
    CHECK(field.group(0).at(1500) == 2000 && field.group(0).at(2000) == 4000);  // 1x、2x、全域 4x
    CHECK(field.group(1).at(-100) == -50 && field.group(1).at(500) == 0);
    CHECK(field.group(1).at(1500) == -1500 && field.group(1).at(1600) == -1100);
    CHECK(field.group(2).at(2000) == 1500 + 2000);
    std::vector<ScrollField::View> views;
    field.viewAt(500, views);
    CHECK(views.size() == 3 && views[0].factor == 2.0 && views[1].factor == 0.5 && views[2].factor == 1.0);
    const NotePositions gp{g.notes, field};
    CHECK(gp.head[1] == -300 && views[1].distance(gp.head[1]) == -150);
    CHECK(gp.head[2] == 900 && gp.tail[2] == 3500);
    CHECK(ScrollField{}.groupOf(g.notes[2]) == 0);  // 關閉變速：全部同一組

    // BPM 不變、沒有 SV：視為等速
    Beatmap flat;
    flat.notes = {{0, 1000, -1}};
    flat.timingPoints = {{0, 333.33}};
    CHECK(ScrollMap{flat}.constant());
}

void testPractice() {
    std::printf("practice\n");
    Beatmap map;
    for (int t = 0; t < 60000; t += 1000) map.notes.push_back({0, t, -1});
    for (int t = 30000; t < 40000; t += 100) map.notes.push_back({1, t, -1});
    map.notes.push_back({2, 58000, 65000});
    CHECK(mapEndMs(map) == 65000);
    PracticeRange r = densestRange(map, 10000);
    CHECK(r.fromMs >= 29000 && r.fromMs <= 30000 && r.toMs - r.fromMs == 10000);
    const Beatmap clip = clipToRange(map, PracticeRange{58000, 59000});
    CHECK(clip.notes.size() == 3 && clip.notes.back().endTime == 65000);
    r.moveFrom(1e9);
    CHECK(r.toMs - r.fromMs == PracticeRange::kMinLengthMs);
    r.moveFrom(-1e9);
    r.moveTo(1e9, 65000);
    CHECK(r.fromMs == 0 && r.toMs == 65000);
    CHECK(densestRange(Beatmap{}).toMs >= PracticeRange::kMinLengthMs);
}

// 固定亂數譜：含和弦、疊鍵與長押。期望值由官方 C# 程式（osu! 2026.1204.0、
// Quaver.API 0.0.5）對同一份音符算出。
std::vector<ManiaNote> generatedChart(int keys, unsigned seed) {
    unsigned x = seed;
    auto rnd = [&](int n) {
        x = (x * 1103515245u + 12345u) & 0x7fffffffu;
        return static_cast<int>((x >> 16) % static_cast<unsigned>(n));
    };
    std::vector<ManiaNote> notes;
    std::vector<int> busy(static_cast<std::size_t>(keys), 0);
    int t = 500;
    for (int i = 0; i < 400; ++i) {
        t += 40 + rnd(5) * 35;
        const int chord = 1 + rnd(3);
        for (int c = 0; c < chord; ++c) {
            const int col = rnd(keys);
            if (busy[static_cast<std::size_t>(col)] > t) continue;
            int end = -1;
            if (rnd(4) == 0) end = t + 80 + rnd(8) * 60;
            busy[static_cast<std::size_t>(col)] = (end > 0 ? end : t) + 1;
            notes.push_back({col, t, end});
        }
    }
    return notes;
}

void testOfficialDifficulty() {
    std::printf("official difficulty\n");
    struct Golden {
        int keys;
        double rate, osu, quaver;
    };
    const Golden goldens[] = {
        {4, 1.0, 4.4711815096987415, 27.70199203491211},
        {4, 1.5, 6.001586862414484, 35.484317779541016},
        {5, 1.0, 4.6251413078172865, 34.65935516357422},
        {5, 1.5, 6.096193644655972, 44.13148498535156},
        {6, 1.0, 4.977370156930271, 28.726909637451172},
        {6, 1.5, 6.43216243391642, 36.63124084472656},
        {7, 1.0, 4.838053947475691, 35.098289489746094},
        {7, 1.5, 6.425378612504677, 44.81977081298828},
    };
    for (const Golden& g : goldens) {
        const auto notes = generatedChart(g.keys, static_cast<unsigned>(g.keys - 3));
        CHECK(std::abs(osuStarRating(notes, g.keys, g.rate) - g.osu) < 1e-9);
        CHECK(std::abs(quaverDifficulty(notes, g.keys, g.rate) - g.quaver) < 1e-4);
        CHECK(OsuTimedStars(notes, g.keys, g.rate).full() == osuStarRating(notes, g.keys, g.rate));
    }
    // 其餘鍵數與刮盤軌（最後一軌，只有 Quaver 難度會排除）
    struct Extra {
        int keys;
        bool scratch;
        double osu, quaver;
    };
    const Extra extras[] = {
        {1, false, 3.187913128681, 12.259546}, {2, false, 3.967688718729, 7.926004},
        {3, false, 4.489530569504, 34.358967}, {8, false, 5.318475115889, 29.434063},
        {9, false, 5.041757022703, 33.841183}, {10, false, 5.164706649783, 27.820984},
        {5, true, 4.890086057486, 25.733274},  {8, true, 4.840863108072, 30.815365},
    };
    for (const Extra& e : extras) {
        Beatmap map;
        map.keyCount = e.keys;
        map.hasScratch = e.scratch;
        map.notes = generatedChart(e.keys, static_cast<unsigned>(e.keys + 20 + e.scratch));
        CHECK(std::abs(osuStarRating(map.notes, map.keyCount) - e.osu) < 1e-9);
        CHECK(std::abs(quaverDifficulty(map) - e.quaver) < 1e-4);
    }
    CHECK(osuStarRating({}, 4) == 0.0 && quaverDifficulty({}, 4) == 0.0);
    const std::vector<ManiaNote> one = {{0, 1000, -1}};
    CHECK(osuStarRating(one, 4) == 0.0 && quaverDifficulty(one, 4) == 0.0);

    // 全 320：5·acc−4 = 1
    CHECK(std::abs(osuManiaPP(5.0, {1500, 0, 0, 0, 0, 0}) - 8.0 * std::pow(4.85, 2.2) * 1.1) < 1e-9);
    CHECK(osuManiaPP(5.0, {}) == 0.0);
    CHECK(quaverAccuracy({10, 0, 0, 0, 0, 0}) == 100.0);
    CHECK(quaverAccuracy({0, 0, 0, 0, 0, 10}) == 0.0);
}

void testRatingTracker() {
    std::printf("rating tracker\n");
    {  // osu! OD8 判定窗（320 到 16.5ms、300 到 40.5ms、miss 窗到 164.5ms）
        const std::vector<ManiaNote> notes = {{0, 1000, -1}, {0, 2000, -1}, {0, 3000, -1}, {0, 4000, -1}};
        OsuManiaJudge j(notes, 8.0, 1.0);
        j.press(0, 1016);
        j.press(0, 2017);
        j.press(0, 2840);  // 早 160ms：miss
        j.advance(4200);   // 沒按：miss
        CHECK((j.counts() == HitCounts{1, 1, 0, 0, 0, 2}));
    }
    {  // osu! 長押：尾端放寬 1.5 倍；中途放開再按最高 50
        OsuManiaJudge good({{0, 1000, 2000}}, 8.0, 1.0);
        good.press(0, 1000);
        good.release(0, 2024);  // 24/1.5 = 16
        CHECK((good.counts() == HitCounts{2, 0, 0, 0, 0, 0}));
        OsuManiaJudge broken({{0, 1000, 2000}}, 8.0, 1.0);
        broken.press(0, 1000);
        broken.release(0, 1400);
        broken.press(0, 1500);
        broken.release(0, 2000);
        CHECK((broken.counts() == HitCounts{1, 0, 0, 0, 1, 0}));
        OsuManiaJudge never({{0, 1000, 2000}}, 8.0, 1.0);
        never.press(0, 1000);
        never.advance(2500);  // 一直沒放：miss
        CHECK((never.counts() == HitCounts{1, 0, 0, 0, 0, 1}));
    }
    {  // Quaver：太晚放只降為 Good；提早放是 miss；倍速時判定窗等比放大
        QuaverJudge late({{0, 1000, 2000}}, 1.0);
        late.press(0, 1018);
        late.advance(2500);
        CHECK((late.counts() == HitCounts{1, 0, 0, 1, 0, 0}));
        QuaverJudge early({{0, 1000, 2000}}, 1.0);
        early.press(0, 1019);
        early.release(0, 1500);
        CHECK((early.counts() == HitCounts{0, 1, 0, 0, 0, 1}));
        QuaverJudge fast({{0, 1000, -1}}, 1.5);
        fast.press(0, 1027);
        CHECK(fast.counts()[0] == 1);
    }

    // 完美自動遊玩：全 320 / 全 Marv，結束時的即時值等於結算值
    Beatmap map;
    map.keyCount = 7;
    map.notes = generatedChart(7, 4);
    RatingTracker t(map, 1.0);
    const RatingEstimate before = t.live(0.0);
    CHECK(before.osuPP == 0.0 && before.quaverRating == 0.0);
    struct Ev { int time; int lane; bool press; };
    std::vector<Ev> evs;
    for (const ManiaNote& n : map.notes) {
        evs.push_back({n.startTime, n.column, true});
        evs.push_back({n.endTime > 0 ? n.endTime : n.startTime, n.column, false});
    }
    std::stable_sort(evs.begin(), evs.end(), [](const Ev& a, const Ev& b) { return a.time < b.time; });
    for (const Ev& e : evs) e.press ? t.press(e.lane, e.time) : t.release(e.lane, e.time);
    t.advance(1.0e7);
    int units = 0;
    for (const ManiaNote& n : map.notes) units += n.endTime > 0 ? 2 : 1;
    CHECK(t.osuCounts()[0] == units && t.quaverCounts()[0] == units);
    CHECK(t.live(1.0e7).osuPP == t.final().osuPP);
    CHECK(t.final().quaverRating > t.final().quaverDiff);  // (100/98)^6 > 1
    t.reset();
    CHECK(t.osuCounts() == HitCounts{} && t.quaverCounts() == HitCounts{});
}

// 重播：存檔後重放得到相同判定，且與推進頻率無關
void testReplay() {
    std::printf("replay\n");
    Beatmap map;
    map.keyCount = 7;
    map.notes = generatedChart(7, 9);
    Replay r;
    r.mapHash = "abcd";
    r.seed = 4000000000u;
    r.mods.ratePercent = 125;
    r.mods.random = true;
    r.mods.judge = JudgeLevel::Hard;
    r.mods.judgeReleases = true;
    unsigned x = 5;
    for (const ManiaNote& n : r.mods.apply(map, r.seed).notes) {
        x = x * 1103515245u + 12345u;
        const double jitter = static_cast<double>((x >> 16) % 160) - 80.0 + 0.123456;
        r.events.push_back({Replay::quantize(n.startTime + jitter), n.column, true});
        r.events.push_back({Replay::quantize(std::max(n.startTime, n.endTime) + jitter + 30.0), n.column, false});
    }
    std::stable_sort(r.events.begin(), r.events.end(),
                     [](const ReplayEvent& a, const ReplayEvent& b) { return a.timeMs < b.timeMs; });

    const fs::path f = fs::temp_directory_path() / "overkey_test" / "replays" / "r.okr";
    CHECK(r.save(f));
    const auto loaded = Replay::load(f);
    CHECK(loaded.has_value());
    if (!loaded) return;
    CHECK(loaded->mapHash == "abcd" && loaded->seed == r.seed && loaded->mods.ratePercent == 125);
    CHECK(loaded->mods.random && !loaded->mods.mirror && loaded->mods.judge == JudgeLevel::Hard);
    CHECK(loaded->events.size() == r.events.size());
    CHECK(fs::file_size(f) < 200 + r.events.size() * 5);

    auto simulate = [&](const Replay& rep, double frameMs) {
        PlaySession s(rep.mods.apply(map, rep.seed).notes, rep.mods.playRules());
        std::size_t next = 0;
        for (double t = 0; t < 120000.0; t += frameMs) {
            for (; next < rep.events.size() && rep.events[next].timeMs <= t; ++next) {
                const ReplayEvent& e = rep.events[next];
                s.advance(e.timeMs);
                if (e.press) s.press(e.lane, e.timeMs);
                else s.release(e.lane, e.timeMs);
            }
            s.advance(t);
        }
        return s;
    };
    const PlaySession a = simulate(r, 2.0), b = simulate(*loaded, 7.0);
    CHECK(a.score() > 0 && a.count(Judgment::Miss) > 0);
    CHECK(a.score() == b.score() && a.accuracy() == b.accuracy());
    CHECK(a.histogram() == b.histogram() && a.meanErrorMs() == b.meanErrorMs());

    // 即時比分：每個時刻的分數與實際打到該時刻時相同，結尾等於總分
    const Ghost ghost{map, r};
    CHECK(!ghost.empty() && Ghost{}.empty() && Ghost{}.scoreAt(1e9) == 0);
    CHECK(ghost.scoreAt(-1000) == 0 && ghost.scoreAt(1e9) == a.score());
    PlaySession live(r.mods.apply(map, r.seed).notes, r.mods.playRules());
    std::size_t nextEvent = 0;
    bool same = true;
    for (double t = 0; t < 60000.0; t += 3.0) {
        for (; nextEvent < r.events.size() && r.events[nextEvent].timeMs <= t; ++nextEvent) {
            const ReplayEvent& e = r.events[nextEvent];
            live.advance(e.timeMs);
            if (e.press) live.press(e.lane, e.timeMs);
            else live.release(e.lane, e.timeMs);
        }
        live.advance(t);
        same = same && live.score() == ghost.scoreAt(t);
    }
    CHECK(same);

    { std::ofstream(f, std::ios::trunc) << "garbage"; }
    CHECK(!Replay::load(f).has_value());
    CHECK(!Replay::load(f.parent_path() / "none.okr").has_value());
}

void testTimeStretch() {
    std::printf("time stretch\n");
    constexpr int kRate = 44100;
    constexpr double kFreq = 440.0;
    std::vector<std::int16_t> pcm;  // 立體聲 4 秒正弦波，每半秒一聲鼓
    for (int i = 0; i < kRate * 4; ++i) {
        const double tone = 8000.0 * std::sin(2.0 * 3.14159265358979 * kFreq * i / kRate);
        const double since = static_cast<double>(i % (kRate / 2)) / kRate;  // 鼓聲：快速衰減的高頻
        const double drum = 20000.0 * std::exp(-since / 0.008) * std::sin(2.0 * 3.14159265358979 * 2500.0 * since);
        const auto v = static_cast<std::int16_t>(tone + drum);
        pcm.insert(pcm.end(), {v, v});
    }
    TimeStretch direct{pcm.data(), pcm.size() / 2, 2, kRate};
    std::vector<std::int16_t> out(pcm.size() + 2000);
    CHECK(direct.read(out.data(), out.size() / 2) == pcm.size() / 2);
    CHECK(std::equal(pcm.begin(), pcm.end(), out.begin()));  // 原速時逐位元相同

    for (const double speed : {0.5, 0.75, 1.25, 1.5, 2.0}) {
        TimeStretch s{pcm.data(), pcm.size() / 2, 2, kRate};
        s.setSpeed(speed);
        std::vector<std::int16_t> result;
        std::vector<std::int16_t> block(240 * 2);
        double worst = 0.0;
        for (std::size_t total = 0;;) {
            const std::size_t n = s.read(block.data(), 240);
            total += n;
            worst = std::max(worst, std::abs(s.position() - static_cast<double>(total) * speed));
            for (std::size_t i = 0; i < n; ++i) result.push_back(block[i * 2]);
            if (n < 240) break;
        }
        CHECK(worst < 1e-3);  // 位置與輸出格數嚴格成正比
        CHECK(std::abs(static_cast<double>(result.size()) - kRate * 4 / speed) < 2.0);
        // 音高不變：以過零次數估計頻率（避開鼓聲）
        int crossings = 0;
        const std::size_t from = static_cast<std::size_t>(kRate * 0.6 / speed),
                          to = static_cast<std::size_t>(kRate * 0.9 / speed);
        for (std::size_t i = from; i < to; ++i) crossings += result[i - 1] < 0 && result[i] >= 0;
        const double freq = crossings * static_cast<double>(kRate) / static_cast<double>(to - from);
        CHECK(std::abs(freq - kFreq) < 12.0);
        // 節拍不偏移：鼓聲仍在對應的時刻附近
        for (const double beat : {1.0, 1.5, 2.0, 2.5}) {
            const auto center = static_cast<std::ptrdiff_t>(beat * kRate / speed);
            const auto window = static_cast<std::ptrdiff_t>(kRate * 0.03);
            const auto peak = std::max_element(result.begin() + center - window,
                                               result.begin() + center + window);
            const double off = (static_cast<double>(peak - result.begin()) - static_cast<double>(center)) * 1000.0 / kRate;
            CHECK(*peak > 12000 && std::abs(off) < 16.0);
        }
        s.seek(kRate * 2.0);
        CHECK(s.position() == kRate * 2.0);
    }
}

void testPracticeTarget() {
    std::printf("practice target\n");
    Practice p;
    p.stepTarget(-1);
    CHECK(p.targetAccuracy == 0.0);
    p.stepTarget(1);
    CHECK(p.targetAccuracy == 85.0);
    for (int i = 0; i < 20; ++i) p.stepTarget(1);
    CHECK(p.targetAccuracy == 99.0);
}

void testCalibration() {
    std::printf("calibration\n");
    auto play = [](int offset, double mean, int samples) {
        ScoreRecord r = scoreOf(1, 90.0, "A");
        r.audioOffsetMs = offset;
        r.meanErrMs = mean;
        r.errSamples = samples;
        return r;
    };
    CHECK(!suggestAudioOffset({}));
    CHECK(!suggestAudioOffset({play(0, 20, 500), play(0, 20, 500)}));
    CHECK(!suggestAudioOffset({play(0, 20, 500), play(0, 20, 500), play(0, 20, 10)}));
    // 不同 offset 下打的場次推得同一個值（偏晚 20ms → −20）
    CHECK(suggestAudioOffset({play(0, 20, 500), play(-10, 10, 500), play(-20, 0, 500)}) == -20);
    // 打壞的一場不影響結果
    CHECK(suggestAudioOffset({play(0, 20, 500), play(0, -90, 500), play(0, 21, 500)}) == -20);
    // 只看最近 10 場
    std::vector<ScoreRecord> plays(20, play(0, 50, 500));
    plays.insert(plays.end(), 10, play(0, -30, 500));
    CHECK(suggestAudioOffset(plays) == 30);
}

void testForeignReplay() {
    std::printf("osu! / Quaver replays\n");
    // 由標準 LZMA 工具壓縮的資料（含重複片段與結束標記）
    const std::string hex =
        "5d00008000ffffffffffffffff00181f1f04583114154186868e82b25c495da31657f8d3f983f4839767fffe8f"
        "4800";
    std::string packed;
    for (std::size_t i = 0; i < hex.size(); i += 2)
        packed += static_cast<char>(std::stoi(hex.substr(i, 2), nullptr, 16));
    std::string expected;
    for (int i = 0; i < 3; ++i)
        expected += "0|0|0|0,16|1|0|0,17|1|0|0,16|0|0|0,16|1|0|0,17|1|0|0,16|0|0|0,abcabcabcabcabcabc";
    CHECK(lzmaDecompress(packed) == expected);
    CHECK(lzmaDecompress(lzmaCompress(expected)) == expected && lzmaDecompress(lzmaCompress("")) == "");
    std::string bytes;
    for (unsigned i = 0, x = 1; i < 70000; ++i) {
        x = x * 1103515245u + 12345u;
        bytes += static_cast<char>(x >> 16);
    }
    CHECK(lzmaDecompress(lzmaCompress(bytes)) == bytes);

    // 匯出後讀回：按鍵、mod 與判定次數一致；損壞的檔案不會當掉
    for (const bool quaver : {false, true})
        for (const int keys : {4, 7, 10}) {
            Beatmap map;
            map.keyCount = keys;
            map.notes = generatedChart(keys, 3);
            Replay play;
            play.mods.ratePercent = 125;
            play.mods.mirror = true;
            for (const ManiaNote& n : play.mods.apply(map, 0).notes) {
                play.events.push_back({n.startTime + 7.25, n.column, true});
                play.events.push_back({std::max(n.startTime, n.endTime) + 9.75, n.column, false});
            }
            std::stable_sort(play.events.begin(), play.events.end(),
                             [](const auto& a, const auto& b) { return a.timeMs < b.timeMs; });
            const ReplayExport data{play, map, std::string(32, 'a'), "\xE7\x8E\xA9\xE5\xAE\xB6", 1790000000};
            std::string error;
            const std::string file = quaver ? writeQr(data, error) : writeOsr(data, error);
            const auto back = quaver ? readQr(file) : readOsr(file);
            CHECK(back.has_value() && error.empty());
            if (!back) continue;
            CHECK(back->mapMd5 == data.mapMd5 && back->player == data.player);
            CHECK(back->playedAt == data.playedAt && back->unsupported.empty() && back->judgesAlike);
            CHECK(back->mods.ratePercent == 125 && back->mods.mirror && !back->mods.hidden);
            int notes = 0, judged = 0;
            for (const ManiaNote& n : map.notes) notes += n.endTime > 0 ? 2 : 1;
            for (const int c : back->counts) judged += c;
            CHECK(judged == notes && back->accuracy() > 95.0);
            const Replay replay = back->toReplay(map, "hash");
            CHECK(replay.mapHash == "hash" && replay.events.size() == play.events.size());
            for (std::size_t cut = 0; cut < file.size(); cut += 97) {
                const std::string broken = file.substr(0, cut);
                quaver ? (void)readQr(broken) : (void)readOsr(broken);
                std::string flipped = file;
                flipped[cut] = static_cast<char>(~flipped[cut]);
                quaver ? (void)readQr(flipped) : (void)readOsr(flipped);
            }
            play.mods.random = true;
            CHECK((quaver ? writeQr(data, error) : writeOsr(data, error)).empty() && !error.empty());
        }
    {  // 中途放開長押：斷連但不多算判定
        OsuManiaJudge j({{0, 1000, -1}, {1, 1100, 3000}, {0, 3500, -1}}, 8.0, 1.0);
        j.press(0, 1000);
        j.press(1, 1100);
        j.release(1, 2000);
        CHECK(j.maxCombo() == 2);
        j.press(1, 2100);
        j.release(1, 3000);
        j.press(0, 3500);
        CHECK(j.maxCombo() == 2 && j.counts()[4] == 1);
    }
}

void testReplayStore() {
    std::printf("replay store\n");
    {  // 資料夾不是檔案：Linux 能開啟但讀取會拋出例外
        const fs::path folder = fs::temp_directory_path() / "overkey_test" / "folder.osr";
        fs::create_directories(folder);
        CHECK(!readForeignReplay(folder) && md5File(folder).empty());
        CHECK(readOsuCollections(folder).empty());
    }
    const std::vector<ReplayFile> files{{"new", 30, 100}, {"old", 10, 100}, {"mid", 20, 100}};
    CHECK(replaysToRemove(files, {}, 300).empty());
    CHECK((replaysToRemove(files, {}, 250) == std::vector<std::string>{"old"}));
    CHECK((replaysToRemove(files, {"old"}, 250) == std::vector<std::string>{"mid"}));
    CHECK((replaysToRemove(files, {"old"}, 0) == std::vector<std::string>{"mid", "new"}));

    const fs::path dir = fs::temp_directory_path() / "overkey_test" / "store";
    fs::create_directories(dir);
    const fs::path file = dir / "scores.txt";
    fs::remove(file);
    ScoreBook book{file};
    auto add = [&](const std::string& name, int score, std::int64_t at, double rate) {
        std::ofstream(dir / name) << std::string(600000, 'x');
        ScoreRecord r = scoreOf(score, 90.0, "A");
        r.mapHash = "m";
        r.path = "p";
        r.playedAt = at;
        r.group.rate = rate;
        r.replay = name;
        book.add(r);
    };
    add("a", 900, 1, 1.0);  // 1.0x 的最佳，雖然最舊
    add("b", 100, 2, 1.0);
    add("c", 200, 3, 1.0);
    add("d", 50, 4, 1.5);   // 1.5x 的最佳
    std::ofstream(dir / "mine.okr") << std::string(3000000, 'x');  // 不在成績簿裡
    CHECK((book.bestReplays() == std::set<std::string>{"a", "d"}));
    CHECK(cleanReplays(dir, book, 0) == 0);
    CHECK(cleanReplays(dir, book, 2) == 1);
    CHECK(!fs::exists(dir / "b") && fs::exists(dir / "c") && fs::exists(dir / "mine.okr"));
    CHECK(!deleteReplay(dir, book, "a") && fs::exists(dir / "a"));
    CHECK(deleteReplay(dir, book, "c") && !fs::exists(dir / "c"));

    const ScoreBook reloaded{file};
    CHECK(reloaded.all().size() == 4);
    CHECK(reloaded.all()[0].replay == "a" && reloaded.all()[1].replay.empty());
    CHECK(reloaded.all()[2].replay.empty() && reloaded.all()[2].score == 200);
}

// 選單搜尋用的字串工具：不分大小寫子字串比對 + UTF-8 輸入編輯
void testStrutil() {
    std::printf("strutil\n");
    // 大小寫不敏感子字串（清單標籤格式 "Artist - Title [Diff]"）
    CHECK(strutil::icontains("xi - FREEDOM DiVE [4K]", "freedom"));
    CHECK(strutil::icontains("Camellia - Ghost [7K EX]", "ghost"));
    CHECK(strutil::icontains("Camellia - Ghost [7K EX]", "ex]"));
    CHECK(!strutil::icontains("abc", "abcd"));
    CHECK(strutil::icontains("any", ""));       // 空 query 不篩
    CHECK(!strutil::icontains("", "x"));
    // UTF-8 標籤：位元組子字串比對（東方 = \xE6\x9D\xB1\xE6\x96\xB9）
    CHECK(strutil::icontains("IOSYS - \xE6\x9D\xB1\xE6\x96\xB9 arrange", "\xE6\x9D\xB1\xE6\x96\xB9"));
    CHECK(!strutil::icontains("xi - Parousia", "\xE6\x9D\xB1\xE6\x96\xB9"));

    // appendUtf8 / popUtf8：ASCII、三位元組（中 U+4E2D）、四位元組（U+1F600）
    std::string s;
    strutil::appendUtf8(s, 'A');
    strutil::appendUtf8(s, 0x4E2D);
    strutil::appendUtf8(s, 0x1F600);
    CHECK(s == "A\xE4\xB8\xAD\xF0\x9F\x98\x80");
    strutil::popUtf8(s);
    CHECK(s == "A\xE4\xB8\xAD");
    strutil::popUtf8(s);
    CHECK(s == "A");
    strutil::popUtf8(s);
    CHECK(s.empty());
    strutil::popUtf8(s);  // 空字串安全
    CHECK(s.empty());

    // nextCodepoint：ASCII / 三位元組 / 四位元組 / 非法序列保底前進
    {
        const std::string t = "A\xE4\xB8\xAD\xF0\x9F\x98\x80";
        std::size_t i = 0;
        CHECK(strutil::nextCodepoint(t, i) == 'A' && i == 1);
        CHECK(strutil::nextCodepoint(t, i) == 0x4E2D && i == 4);
        CHECK(strutil::nextCodepoint(t, i) == 0x1F600 && i == 8);
    }
    {
        const std::string bad = "\xE4\xB8";  // 不完整序列
        std::size_t i = 0;
        strutil::nextCodepoint(bad, i);
        CHECK(i == 1);  // 只前進一格，不死迴圈
        const std::string cont = "\x80";        // 裸 continuation
        i = 0;
        strutil::nextCodepoint(cont, i);
        CHECK(i == 1);
    }

    // displayWidth：CJK 全形 2 格、ASCII 1 格
    CHECK(strutil::displayWidth(static_cast<uint32_t>('A')) == 1);
    CHECK(strutil::displayWidth(0x4E2D) == 2);    // 中
    CHECK(strutil::displayWidth(0x3042) == 2);    // あ
    CHECK(strutil::displayWidth(0xFF21) == 2);    // 全形Ａ
    CHECK(strutil::displayWidth(0x2500) == 1);    // ─（box drawing）
    CHECK(strutil::displayWidth(0x2026) == 1);    // …
    CHECK(strutil::displayWidth(std::string("AB\xE4\xB8\xAD" "CD")) == 6);

    // ellipsizeDisplay：以顯示格數截斷，不切在字元中間
    CHECK(strutil::ellipsizeDisplay("short", 10) == "short");
    CHECK(strutil::ellipsizeDisplay("longlonglong", 8) ==  // 7 格內容 + … 恰滿 8 格
          std::string("longlon\xE2\x80\xA6"));
    {  // 全 CJK（中文日本語測試，14 格）截到 8 格 → 3 字 6 格 + …
        const std::string cjk =
            "\xE4\xB8\xAD\xE6\x96\x87\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E\xE6\xB8\xAC\xE8\xA9\xA6";
        CHECK(strutil::ellipsizeDisplay(cjk, 8) ==
              "\xE4\xB8\xAD\xE6\x96\x87\xE6\x97\xA5\xE2\x80\xA6");
    }
    CHECK(strutil::ellipsizeDisplay("abc", 1) == "\xE2\x80\xA6");  // 只剩省略號空間
    CHECK(strutil::ellipsizeDisplay("abc", 0).empty());
}

// PixelCanvas：UTF-8 文字排版（寬字元推進）與格子背景色（fillRectBg）的 flush 輸出
void testPixelCanvas() {
    std::printf("PixelCanvas\n");
    using tui::PixelCanvas;
    using tui::Rgb;

    {  // 寬字元佔 2 格：A(1) + 東(2) + B(1) → 連續輸出 "A東 B"（東後半格補空白）
        PixelCanvas c(10, 2);
        c.putText(0, 0, "A\xE6\x9D\xB1" "B", Rgb{235, 235, 235});
        std::string out;
        c.flush(out);
        CHECK(out.find("A\xE6\x9D\xB1 B") != std::string::npos);
    }
    {  // 舊行為保留：純 ASCII 位元組序列原樣輸出
        PixelCanvas c(10, 2);
        c.putText(0, 0, "abc", Rgb{255, 203, 0});
        std::string out;
        c.flush(out);
        CHECK(out.find("abc") != std::string::npos);
    }
    {  // 寬字元超出右緣整個裁掉（不捲到下一列）
        PixelCanvas c(4, 2);
        c.putText(0, 0, "ABC\xE6\x9D\xB1", Rgb{235, 235, 235});  // 東 需 4..5 格 → 裁
        std::string out;
        c.flush(out);
        CHECK(out.find("\xE6\x9D\xB1") == std::string::npos);
    }
    {  // fillRectBg：空格與文字格都上背景色（SGR 含 bg 分量）
        PixelCanvas c(8, 2);
        c.fillRectBg(0, 0, 3, 0, Rgb{70, 55, 80});
        c.putText(0, 0, "A", Rgb{235, 235, 235});
        std::string out;
        c.flush(out);
        // 背景色出現在 flush 的 SGR 序列（48;2;r;g;b）中
        CHECK(out.find("48;2;70;55;80") != std::string::npos);
    }
    {  // clear() 之後背景也清掉：同一格不再是舊背景
        PixelCanvas c(8, 2);
        c.fillRectBg(0, 0, 3, 0, Rgb{70, 55, 80});
        std::string out;
        c.flush(out);
        c.clear();
        c.flush(out);  // 第二幀全預設：從「有背景」變「無背景」→ 需重畫含 bg 0 的 SGR
        CHECK(out.find("48;2;0;0;0") != std::string::npos);
        CHECK(out.find("48;2;70;55;80") == std::string::npos);
    }
    {  // 畫面沒變就不輸出；extra（kitty 操作）仍要送，且包在同步區塊內
        PixelCanvas c(8, 2);
        c.putText(0, 0, "A", Rgb{235, 235, 235});
        std::string out;
        c.flush(out);
        CHECK(!out.empty());
        c.flush(out);
        CHECK(out.empty());
        c.flush(out, "EXTRA");
        CHECK(out.find("EXTRA") != std::string::npos);
        CHECK(out.find("EXTRA") < out.find("\x1b[?2026l"));
    }
}

void testKittyGfx() {
    std::printf("kitty graphics\n");
    using namespace tui;
    // 直徑 40、格高 20、24 列：從上緣進場到離開下緣，座標恆有效且不超出畫面
    for (int y = -60; y <= 24 * 20 + 60; ++y) {
        const std::string s = placeCircle(1, 7, 3, y, 40, 20, 24);
        const bool visible = y + 20 > 0 && y - 20 < 24 * 20;
        CHECK(s.empty() == !visible);
        if (!visible) continue;
        int row = 0, col = 0, i = 0, p = 0, sx = 0, sy = 0, w = 0, h = 0, off = 0;
        CHECK(std::sscanf(s.c_str(), "\x1b[%d;%dH\x1b_Ga=p,i=%d,p=%d,x=%d,y=%d,w=%d,h=%d,Y=%d",
                          &row, &col, &i, &p, &sx, &sy, &w, &h, &off) == 9);
        CHECK(row >= 1 && row <= 24 && col == 4 && off >= 0 && off < 20);
        CHECK(h >= 1 && sy >= 0 && sy + h <= 40);
        const int top = (row - 1) * 20 + off;
        CHECK(top + h <= 24 * 20);
        CHECK(top - sy == y - 20);  // 裁切後圓心仍在原處
    }

    const auto px = circlePixels(16, Rgb{102, 191, 255});
    bool sameColor = true;
    for (std::size_t k = 0; k < px.size(); k += 4)
        sameColor = sameColor && px[k] == 102 && px[k + 1] == 191 && px[k + 2] == 255;
    CHECK(sameColor);                                    // 透明處也同色，不會混出黑邊
    CHECK(px[3] == 0 && px[(8 * 16 + 8) * 4 + 3] == 255);  // 角落透明、中心不透明

    PlacementDiff d;
    d.add(1, 1, "A");
    d.add(2, 5, "B");
    CHECK(d.finish() == "AB");
    d.add(2, 5, "B");
    d.add(1, 1, "A2");
    CHECK(d.finish() == "A2");  // 沒變的不送、移動的直接取代
    d.add(2, 5, "B");
    CHECK(d.finish() == "\x1b_Ga=d,d=i,i=1,p=1,q=2\x1b\\");  // 只刪消失的
    d.invalidate();
    d.add(2, 5, "B");
    CHECK(d.finish() == std::string(kKittyClearPlacements) + "B");
}

void testFramePacer() {
    std::printf("frame pacer\n");
    using namespace std::chrono_literals;
    const FramePacer::Clock::time_point t{1s};
    CHECK(FramePacer::nextDeadline(t, t, 2ms) == t + 2ms);
    CHECK(FramePacer::nextDeadline(t, t + 100us, 2ms) == t + 2ms);  // 輕微遲到：維持原節奏
    CHECK(FramePacer::nextDeadline(t, t + 1900us, 2ms) == t + 3900us);  // 明顯遲到：重新起算
    CHECK(FramePacer::nextDeadline(t, t + 50ms, 2ms) == t + 52ms);      // 不連發補幀
}

// 音符依時間排序，且 firstActive() 只越過已結束的音符（長押未完不得越過）
void testActiveWindow() {
    std::printf("active note window\n");
    PlaySession s(std::vector<ManiaNote>{{1, 3000, -1}, {0, 1000, 5000}, {2, 2000, -1}});
    CHECK(s.notes()[0].startTime == 1000 && s.notes()[2].startTime == 3000);
    s.press(0, 1000.0);
    s.press(2, 2000.0);
    s.advance(2000.0);
    CHECK(s.firstActive() == 0);  // 長押仍按住
    s.press(1, 3000.0);
    CHECK(s.combo() == 3);
    s.advance(5000.0);
    CHECK(s.firstActive() == 3);
    CHECK(s.combo() == 4);
}

void testLibrary() {
    std::printf("library sort/group\n");

    std::string l1 = "alpha song", l2 = "Beta song", l3 = "gamma song";
    MapMetrics m1, m2, m3;

    // Title：ASCII 不區分大小寫；desc 反轉
    SortRow t1{&l1, &m1, nullptr}, t2{&l2, &m2, nullptr}, t3{&l3, &m3, nullptr};
    CHECK(sortRowLess(SortKey::Title, true, t1, t2));
    CHECK(sortRowLess(SortKey::Title, true, t2, t3));  // B < g（折疊大小寫）
    CHECK(!sortRowLess(SortKey::Title, true, t3, t2));
    CHECK(sortRowLess(SortKey::Title, false, t3, t1));  // desc 反轉
    CHECK(groupName(SortKey::Title, t1) == "A");
    CHECK(groupName(SortKey::Title, t2) == "B");
    std::string lCjk = "中文字";
    SortRow tCjk{&lCjk, &m1, nullptr};
    CHECK(groupName(SortKey::Title, tCjk) == "#");

    // Grade：等第佳者前、同等第 acc 高者前、無紀錄墊底（desc 仍墊底）
    const ScoreRecord sSS = scoreOf(100, 99.5, "SS");
    const ScoreRecord sSa = scoreOf(90, 96.0, "S");
    const ScoreRecord sSb = scoreOf(80, 95.5, "S");
    const ScoreRecord sD = scoreOf(10, 60.0, "D");
    ScoreRecord sNone;
    CHECK(gradeRank(&sSS) == 6);
    CHECK(gradeRank(&sD) == 1);
    CHECK(gradeRank(&sNone) == 0);
    CHECK(gradeRank(nullptr) == 0);
    SortRow gSS{&l1, &m1, &sSS}, gSa{&l2, &m2, &sSa}, gSb{&l3, &m3, &sSb};
    SortRow gD{&l2, &m2, &sD}, gNo{&l3, &m3, &sNone};
    CHECK(sortRowLess(SortKey::Grade, true, gSS, gSa));
    CHECK(sortRowLess(SortKey::Grade, true, gSa, gSb));  // 同 S、acc 高者在前
    CHECK(sortRowLess(SortKey::Grade, true, gD, gNo));   // 有紀錄在無紀錄前
    CHECK(sortRowLess(SortKey::Grade, false, gD, gNo));  // desc 反轉但無紀錄仍墊底
    CHECK(groupName(SortKey::Grade, gSS) == "SS");
    CHECK(groupName(SortKey::Grade, gNo) == "UNPLAYED");

    // Difficulty：星級低者前（asc）；未評級墊底（desc 也一樣）
    MapMetrics d1, d2, d0;
    d1.osuStar = 2.5;
    d1.quaverDiff = 5.0;
    d2.osuStar = 6.0;
    d2.quaverDiff = 15.0;
    SortRow r1{&l1, &d1, nullptr}, r2{&l2, &d2, nullptr}, r0{&l3, &d0, nullptr};
    CHECK(sortRowLess(SortKey::Difficulty, true, r1, r2));
    CHECK(sortRowLess(SortKey::Difficulty, false, r2, r1));
    CHECK(sortRowLess(SortKey::Difficulty, false, r2, r0));
    CHECK(!sortRowLess(SortKey::Difficulty, false, r0, r2));
    CHECK(groupName(SortKey::Difficulty, r1) == "2 - 4 ★");
    CHECK(groupName(SortKey::Difficulty, r2) == "6 - 8 ★");
    CHECK(groupName(SortKey::Difficulty, r0) == "UNRATED");

    // Length / Notes：需 BeatmapInfo；缺資料墊底
    MapMetrics i1, i2;
    BeatmapInfo bi1, bi2;
    bi1.lengthMs = 45'000;
    bi1.noteCount = 300;
    bi2.lengthMs = 200'000;
    bi2.noteCount = 2500;
    i1.info = bi1;
    i2.info = bi2;
    SortRow len1{&l1, &i1, nullptr}, len2{&l2, &i2, nullptr}, len0{&l3, &m3, nullptr};
    CHECK(sortRowLess(SortKey::Length, true, len1, len2));
    CHECK(sortRowLess(SortKey::Length, true, len2, len0));  // 缺 info 墊底
    CHECK(groupName(SortKey::Length, len1) == "0:00 - 0:59");
    CHECK(groupName(SortKey::Length, len2) == "3:00 - 4:59");
    CHECK(sortRowLess(SortKey::Notes, true, len1, len2));
    CHECK(groupName(SortKey::Notes, len1) == "0 - 499");
    CHECK(groupName(SortKey::Notes, len2) == "2000 - 3999");
    CHECK(groupName(SortKey::Notes, len0) == "UNKNOWN");

    // loadMetrics 實際載入：info-only 不算難度；withDiff 補上（且資訊不會重載遺失）
    std::string ho;
    ho += std::to_string(colX(0, 7)) + ",192,1000,1,0,0:0:0:0:\n";
    ho += std::to_string(colX(3, 7)) + ",192,1400,128,0,1800:0:0:0:0:\n";
    const fs::path p = writeOsu("lib.osu", 3, 7, -1, ho);
    MapMetrics m;
    loadMetrics(p, m, /*withDiff=*/false);
    CHECK(m.info.has_value());
    CHECK(!m.quaverDiff.has_value());
    CHECK(m.info->noteCount == 2);
    loadMetrics(p, m, /*withDiff=*/true);
    CHECK(m.info.has_value());
    CHECK(m.quaverDiff.has_value());
    CHECK(m.osuStar.has_value());
    CHECK(sortNeedsInfo(SortKey::Length));
    CHECK(sortNeedsInfo(SortKey::Notes));
    CHECK(!sortNeedsInfo(SortKey::Grade));
    CHECK(sortNeedsDiff(SortKey::Difficulty));
    CHECK(!sortNeedsDiff(SortKey::Title));

    // 介面完整性
    CHECK(std::string(sortKeyName(SortKey::Title)) == "TITLE");
    SortKey k = SortKey::Title;
    for (int i = 0; i <= static_cast<int>(kLastSortKey); ++i) k = nextSortKey(k);
    CHECK(k == SortKey::Title);
}

// 鍵數篩選器（4K–7K bitmask）：範圍檢查、切換、最後一種不可關
void testKeyFilter() {
    std::printf("key filter\n");
    CHECK(keyFilterAllows(kKeyFilterAll, 1) && keyFilterAllows(kKeyFilterAll, 10));
    CHECK(!keyFilterAllows(kKeyFilterAll, 0) && !keyFilterAllows(kKeyFilterAll, 11));

    int m = toggleKeyFilter(kKeyFilterAll, 5);   // 關 5K
    CHECK(!keyFilterAllows(m, 5) && keyFilterAllows(m, 4) && keyFilterAllows(m, 6));
    CHECK(toggleKeyFilter(m, 5) == kKeyFilterAll);
    CHECK(toggleKeyFilter(kKeyFilterAll, 11) == kKeyFilterAll);  // 範圍外忽略

    // 譜庫只有 4K 與 7K：其他鍵數不能切換，最後一種不能關（避免篩空）
    const int present = 1 << 4 | 1 << 7;
    CHECK(toggleKeyFilter(kKeyFilterAll, 5, present) == kKeyFilterAll);
    m = toggleKeyFilter(kKeyFilterAll, 4, present);
    CHECK(!keyFilterAllows(m, 4) && keyFilterAllows(m, 7));
    CHECK(toggleKeyFilter(m, 7, present) == m);

    // 各鍵數預設鍵位表長度正確、不重複（支援範圍外回空）；存檔後讀回相同
    Settings s;
    for (int k = kMinKeys; k <= kMaxKeys; ++k) {
        const auto keys = s.laneKeys(k);
        CHECK(static_cast<int>(keys.size()) == k);
        CHECK(static_cast<int>(std::set<int>(keys.begin(), keys.end()).size()) == k);
    }
    CHECK(s.laneKeys(0).empty() && s.laneKeys(11).empty());
    s.keys[7][0] = 'Q';
    s.keys[10][9] = 'P';
    s.showIntro = false;
    const fs::path f = fs::temp_directory_path() / "overkey_test" / "keys.cfg";
    saveSettings(s, f);
    const Settings loaded = loadSettings(f);
    CHECK(loaded.keys == s.keys);
    CHECK(!loaded.showIntro);
}

// 選單快取 round-trip：sel/sort 行寫出後重載要讀得回；path 含 tab 也要存活
void testMenuCache() {
    std::printf("menu cache\n");
    const fs::path f = fs::temp_directory_path() / "overkey_test" / "cache.txt";
    fs::create_directories(f.parent_path());

    {  // 空快取存檔：dirty=false → 不寫檔
        MenuCache c{f};
        CHECK(!c.dirty());
        c.save();
        CHECK(!fs::exists(f));
    }

    {
        MenuCache c{f};
        c.setSort(2, false);
        c.setSelected("maps/Artist - Song/diff\twith tab.osu");
        CHECK(c.dirty());
        c.save();
        CHECK(!c.dirty());
        CHECK(fs::exists(f));

        MenuCache r{f};
        CHECK(r.sortKey() == 2 && !r.sortAsc());
        CHECK(r.selectedPath() == "maps/Artist - Song/diff\twith tab.osu");
        CHECK(!r.dirty());  // 剛載入不算變更
        // 同值重設不翻 dirty；改值才翻
        r.setSelected(r.selectedPath());
        CHECK(!r.dirty());
        r.setSelected("maps/other.osu");
        CHECK(r.dirty());
    }

    {  // 舊版格式（沒有 sel 行）：selectedPath 為空、其餘仍讀得到
        {
            std::ofstream out(f, std::ios::trunc);
            out << "sort\t1\t1\n";
        }  // 關檔 flush 後才讀
        MenuCache r{f};
        CHECK(r.sortKey() == 1 && r.sortAsc());
        CHECK(r.selectedPath().empty());
    }

    fs::remove(f);
}

}  // namespace

int main() {
    std::error_code ec;
    fs::remove_all(fs::temp_directory_path() / "overkey_test", ec);  // 前次中斷的殘留

    testMapParsing();
    testOldOsuOffset();
    testQuaParsing();
    testHitSounds();
    testJudgmentTiers();
    testHitEventError();
    testRateWindows();
    testHealth();
    testJudgeLevels();
    testScoringAndMiss();
    testLongNote();
    testReleaseJudgment();
    testSongClock();
    testSongClockSync();
    testSongClockSeekBack();
    testSongClockPastAudioEnd();
    testMods();
    testPractice();
    testScroll();
    testStats();
    testSearch();
    testCollections();
    testFavoritesAndRecent();
    testOfficialDifficulty();
    testRatingTracker();
    testReplay();
    testForeignReplay();
    testReplayStore();
    testCalibration();
    testPracticeTarget();
    testTimeStretch();
    testScores();
    testStrutil();
    testPixelCanvas();
    testKittyGfx();
    testFramePacer();
    testActiveWindow();
    testLibrary();
    testKeyFilter();
    testMenuCache();

    fs::remove_all(fs::temp_directory_path() / "overkey_test", ec);

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
