#include "foreign_replay.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <sstream>

#include "binary_io.h"
#include "lzma.h"
#include "md5.h"
#include "rating_tracker.h"

namespace {

constexpr std::int64_t kTicksAtUnixEpoch = 621355968000000000;
constexpr int kFirstLazerVersion = 30000000;
// 早於 30000017：lazer 匯入時會依 mod 重算總分，不必在這裡重現它的倍率表
constexpr int kOsrVersion = 30000016;
constexpr int kOldMapOffsetMs = 24;  // 見 map.cpp 的 osuTimeOffset

int toInt(const std::string& s) {
    try {
        return static_cast<int>(std::lround(std::stod(s)));
    } catch (...) {
        return 0;
    }
}

// ---- osu! ----

enum LegacyMod : int {
    kEasy = 1 << 1, kLegacyHidden = 1 << 3, kHardRock = 1 << 4, kDoubleTime = 1 << 6,
    kHalfTime = 1 << 8, kNightcore = 1 << 9, kFadeIn = 1 << 20, kLegacyRandom = 1 << 21,
    kKeyMods = 0x1F << 15 | 1 << 24 | 1 << 26 | 1 << 27 | 1 << 28, kLegacyMirror = 1 << 30
};

void applyLegacyMods(int bits, ForeignReplay& r) {
    if ((bits & (kDoubleTime | kNightcore)) != 0) r.mods.ratePercent = 150;
    if ((bits & kHalfTime) != 0) r.mods.ratePercent = 75;
    r.mods.mirror = (bits & kLegacyMirror) != 0;
    r.mods.hidden = (bits & (kLegacyHidden | kFadeIn)) != 0;
    if ((bits & kLegacyRandom) != 0) r.unsupported = "random lanes";
    if ((bits & kKeyMods) != 0) r.unsupported = "key count mods";
    if ((bits & (kEasy | kHardRock)) != 0) r.judgesAlike = false;
}

// lazer 附在檔尾的 JSON：只取 mods 的縮寫與速度
void applyLazerMods(const std::string& json, ForeignReplay& r) {
    const auto start = json.find("\"mods\":[");
    if (start == std::string::npos) return;
    int depth = 0;
    std::size_t end = start + 7;
    for (; end < json.size(); ++end) {
        if (json[end] == '[' || json[end] == '{') ++depth;
        if (json[end] == ']' || json[end] == '}') --depth;
        if (depth == 0) break;
    }
    const std::string mods = json.substr(start, end - start);
    const std::string key = "\"acronym\":\"";
    for (auto at = mods.find(key); at != std::string::npos;) {
        const auto next = mods.find(key, at + 1);
        const std::string item = mods.substr(at, next == std::string::npos ? next : next - at);
        const std::string name = item.substr(key.size(), item.find('"', key.size()) - key.size());
        if (name == "DT" || name == "NC") r.mods.ratePercent = 150;
        if (name == "HT" || name == "DC") r.mods.ratePercent = 75;
        if (const auto speed = item.find("\"speed_change\":"); speed != std::string::npos)
            r.mods.ratePercent = static_cast<int>(std::lround(std::atof(item.c_str() + speed + 15) * 100.0));
        if (name == "MR") r.mods.mirror = true;
        if (name == "HO") r.mods.noLongNotes = true;
        if (name == "HD" || name == "FI" || name == "CO") r.mods.hidden = true;
        if (name == "EZ" || name == "HR" || name == "CL" || name == "NR" || name == "SV2")
            r.judgesAlike = false;
        if (name == "RD") r.unsupported = "random lanes";
        if (name == "IN") r.unsupported = "inverted notes";
        if (name == "DA" || name == "DS" || name == "WU" || name == "WD" || name == "AS" ||
            (name.size() >= 2 && name.back() == 'K' && std::isdigit(static_cast<unsigned char>(name[0]))))
            r.unsupported = "mod " + name;
        at = next;
    }
}

// "間隔|按鍵|y|滑鼠,..."；整理方式同官方 LegacyScoreDecoder
std::vector<ForeignReplay::Frame> parseOsuFrames(const std::string& text) {
    struct Raw {
        long long time;
        double x, y;
    };
    std::vector<Raw> raw;
    long long time = 0;
    std::stringstream ss(text);
    for (std::string frame; std::getline(ss, frame, ',');) {
        std::stringstream fs(frame);
        std::string f[4];
        int n = 0;
        while (n < 4 && std::getline(fs, f[n], '|')) ++n;
        if (n < 4 || f[0] == "-12345") continue;
        time += toInt(f[0]);
        raw.push_back({time, std::atof(f[1].c_str()), std::atof(f[2].c_str())});
    }
    if (raw.size() >= 2 && raw[1].time < raw[0].time) {
        raw[1].time = raw[0].time;
        raw[0].time = 0;
    }
    if (raw.size() >= 3 && raw[0].time > raw[2].time) raw[0].time = raw[1].time = raw[2].time;
    // stable 在開頭放的兩個佔位幀
    for (const std::size_t i : {std::size_t{1}, std::size_t{0}})
        if (raw.size() > i && raw[i].x == 256.0 && raw[i].y == -500.0)
            raw.erase(raw.begin() + static_cast<std::ptrdiff_t>(i));
    std::vector<ForeignReplay::Frame> out;
    for (const Raw& r : raw) {
        if (!out.empty() && r.time < out.back().timeMs) continue;
        out.push_back({static_cast<int>(r.time), static_cast<std::uint32_t>(std::max(0.0, r.x))});
    }
    return out;
}

// ---- Quaver ----

// 倍率 → ModIdentifier 的位元；0.5x–2.0x，間隔 0.05x
const std::map<int, int>& quaverSpeedBits() {
    static const std::map<int, int> bits{
        {50, 1},   {60, 2},   {70, 3},   {80, 4},   {90, 5},   {110, 6},  {120, 7},  {130, 8},
        {140, 9},  {150, 10}, {160, 11}, {170, 12}, {180, 13}, {190, 14}, {200, 15}, {55, 24},
        {65, 25},  {75, 26},  {85, 27},  {95, 28},  {105, 33}, {115, 34}, {125, 35}, {135, 36},
        {145, 37}, {155, 38}, {165, 39}, {175, 40}, {185, 41}, {195, 42}};
    return bits;
}
constexpr std::int64_t kQNoLongNotes = 1ll << 22, kQRandomize = 1ll << 23, kQInverse = 1ll << 29,
                       kQFullLn = 1ll << 30, kQMirror = 1ll << 31, kQHealthAdjust = 1ll << 43;

int quaverMode(int keys) {  // GameMode 列舉：4K、7K 最早加入，其餘依序
    constexpr int kModes[] = {0, 3, 4, 5, 1, 6, 7, 2, 8, 9, 10};
    return keys >= 1 && keys <= 10 ? kModes[keys] : 0;
}

// 按鍵事件 → 每次變化一幀；同一毫秒的變化合併，但同一軌在同一毫秒內放開又按下要保留
std::vector<ForeignReplay::Frame> toFrames(const Replay& replay) {
    std::vector<ForeignReplay::Frame> out;
    std::uint32_t keys = 0, touched = 0;
    for (const ReplayEvent& e : replay.events) {
        int time = static_cast<int>(std::floor(e.timeMs));
        const std::uint32_t bit = 1u << e.lane;
        const std::uint32_t next = e.press ? keys | bit : keys & ~bit;
        if (next == keys) continue;
        keys = next;
        if (!out.empty()) time = std::max(time, out.back().timeMs);
        if (!out.empty() && out.back().timeMs == time && (touched & bit) == 0) {
            out.back().keys = keys;
            touched |= bit;
            continue;
        }
        if (!out.empty() && out.back().timeMs == time) ++time;  // 兩個遊戲都以毫秒為單位
        out.push_back({time, keys});
        touched = bit;
    }
    return out;
}

std::string upperTime(std::int64_t unixSec) {
    const std::time_t t = static_cast<std::time_t>(unixSec);
    std::tm tm{};
    gmtime_r(&t, &tm);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%m/%d/%Y %H:%M:%S", &tm);
    return buf;
}

// 依匯出後的毫秒時間重新判定，次數才與該遊戲重播時相同
template <class Judge>
void judgeFrames(Judge& judge, const std::vector<ForeignReplay::Frame>& frames, int keyCount) {
    std::uint32_t keys = 0;
    for (const auto& f : frames) {
        for (int lane = 0; lane < keyCount; ++lane) {
            const std::uint32_t bit = 1u << lane;
            if (((f.keys ^ keys) & bit) == 0) continue;
            if ((f.keys & bit) != 0) judge.press(lane, f.timeMs);
            else judge.release(lane, f.timeMs);
        }
        keys = f.keys;
        judge.advance(f.timeMs);
    }
    judge.advance(1.0e9);
}

int total(const HitCounts& c) {
    int sum = 0;
    for (const int n : c) sum += n;
    return sum;
}

// Quaver 客戶端在每次判定時都記一幀，包含沒有按鍵的逾時；重播時逾時只在有幀的時刻處理，
// 缺了這些幀結果就會不同
std::vector<ForeignReplay::Frame> withTimeoutFrames(const std::vector<ForeignReplay::Frame>& frames,
                                                    const Beatmap& map, double rate) {
    const float okay = QuaverJudge::kOkayWindowMs * static_cast<float>(rate);
    std::vector<int> timeouts;
    for (const ManiaNote& n : map.notes) {
        timeouts.push_back(static_cast<int>(std::floor(static_cast<float>(n.startTime) + okay)) + 1);
        if (n.endTime > 0)
            timeouts.push_back(
                static_cast<int>(std::floor(static_cast<float>(n.endTime) + okay * 1.5f)) + 1);
    }
    std::sort(timeouts.begin(), timeouts.end());

    std::vector<ForeignReplay::Frame> out;
    QuaverJudge judge{map.notes, rate};
    std::size_t next = 0;
    std::uint32_t keys = 0;
    auto fillUntil = [&](int timeMs) {
        for (; next < timeouts.size() && timeouts[next] < timeMs; ++next) {
            const int before = total(judge.counts());
            judge.advance(timeouts[next]);
            if (total(judge.counts()) != before) out.push_back({timeouts[next], keys});
        }
    };
    for (const auto& f : frames) {
        fillUntil(f.timeMs);
        for (int lane = 0; lane < map.keyCount; ++lane) {
            if (((f.keys ^ keys) >> lane & 1) == 0) continue;
            if ((f.keys >> lane & 1) != 0) judge.press(lane, f.timeMs);
            else judge.release(lane, f.timeMs);
        }
        keys = f.keys;
        judge.advance(f.timeMs);
        out.push_back(f);
    }
    fillUntil(std::numeric_limits<int>::max());
    return out;
}

// 同 C# 的 float.ToString()：能還原同一個值的最短寫法
std::string shortest(float v) {
    char buf[32];
    for (int digits = 1; digits <= 9; ++digits) {
        std::snprintf(buf, sizeof(buf), "%.*g", digits, static_cast<double>(v));
        if (std::strtof(buf, nullptr) == v) break;
    }
    return buf;
}

}  // namespace

double ForeignReplay::accuracy() const {
    if (game == Game::Quaver) return quaverAccuracy(counts);
    constexpr int kWeights[] = {305, 300, 200, 100, 50, 0};
    double sum = 0.0, total = 0.0;
    for (std::size_t i = 0; i < counts.size(); ++i) {
        sum += counts[i] * kWeights[i];
        total += counts[i] * 305.0;
    }
    return total > 0.0 ? sum / total * 100.0 : 0.0;
}

Replay ForeignReplay::toReplay(const Beatmap& map, const std::string& mapHash) const {
    Replay out;
    out.mapHash = mapHash;
    out.mods = mods;
    const int offset = game == Game::Osu && map.earlyVersion ? kOldMapOffsetMs : 0;
    std::uint32_t keys = 0;
    for (const Frame& f : frames) {
        std::uint32_t now = f.keys;
        if (map.hasScratch) {  // 刮盤軌可用兩個鍵按，第二個鍵接在最後
            const std::uint32_t second = 1u << map.keyCount;
            if ((now & second) != 0) now = (now & ~second) | second >> 1;
        }
        for (int lane = 0; lane < map.keyCount; ++lane)
            if (((now ^ keys) >> lane & 1) != 0)
                out.events.push_back({static_cast<double>(f.timeMs + offset), lane,
                                      (now >> lane & 1) != 0});
        keys = now;
    }
    return out;
}

std::optional<ForeignReplay> readOsr(const std::string& data) {
    ByteReader in{data};
    ForeignReplay r;
    r.game = ForeignReplay::Game::Osu;
    if (in.u8() != 3) return std::nullopt;  // 只支援 mania
    const int version = in.i32();
    r.mapMd5 = in.osuString();
    r.player = in.osuString();
    in.osuString();  // 重播本身的 MD5
    const int n300 = in.u16(), n100 = in.u16(), n50 = in.u16(), geki = in.u16(), katu = in.u16(),
              miss = in.u16();
    r.counts = {geki, n300, katu, n100, n50, miss};
    r.score = in.i32();
    r.maxCombo = in.u16();
    in.u8();  // 是否全連
    applyLegacyMods(in.i32(), r);
    in.osuString();  // 血量曲線
    r.playedAt = (in.i64() - kTicksAtUnixEpoch) / 10000000;
    const auto frames = lzmaDecompress(in.bytes(static_cast<std::size_t>(std::max(0, in.i32()))));
    if (!in.ok() || !frames) return std::nullopt;
    r.frames = parseOsuFrames(*frames);
    if (version >= 20140721) in.i64();
    else if (version >= 20121008) in.i32();
    if (version < kFirstLazerVersion) {
        r.judgesAlike = false;  // stable 的判定規則與 lazer 不同
    } else if (version > kFirstLazerVersion) {
        const int size = in.i32();
        if (const auto json = lzmaDecompress(in.bytes(static_cast<std::size_t>(std::max(0, size)))))
            applyLazerMods(*json, r);
    }
    if (r.mods.ratePercent < 50 || r.mods.ratePercent > 200) r.unsupported = "playback speed";
    return r;
}

std::optional<ForeignReplay> readQr(const std::string& data) {
    ByteReader in{data};
    ForeignReplay r;
    r.game = ForeignReplay::Game::Quaver;
    const std::string version = in.netString();
    int patch = -1;  // 0.0.N；最早的格式寫的是 "None"
    if (version != "None" && std::sscanf(version.c_str(), "0.0.%d", &patch) != 1)
        return std::nullopt;
    if (patch > 3) return std::nullopt;
    r.mapMd5 = in.netString();
    in.netString();  // 重播本身的 MD5
    r.player = in.netString();
    in.netString();  // 日期文字；舊版寫錯過，以下一欄為準
    r.playedAt = in.i64() / 1000;
    in.i32();  // GameMode
    std::int64_t mods = 0;
    if (patch < 2) {
        mods = in.i32();
        if (mods < 0 && mods != -1) mods &= 0xFFFFFFFFll;  // Mirror 是第 32 個位元
    } else {
        mods = in.i64();
    }
    if (mods == -1) mods = 0;  // 沒有 mod
    r.score = in.i32();
    in.f32();  // 準度
    r.maxCombo = in.i32();
    for (int& c : r.counts) c = in.i32();
    if (patch >= 3) in.i32();  // 踩到的地雷
    in.i32();                  // 暫停次數
    if (patch >= 1) in.i32();  // 隨機軌道的種子
    if (!in.ok()) return std::nullopt;
    for (const auto& [percent, bit] : quaverSpeedBits())
        if ((mods >> bit & 1) != 0) r.mods.ratePercent = percent;
    r.mods.mirror = (mods & kQMirror) != 0;
    r.mods.noLongNotes = (mods & kQNoLongNotes) != 0;
    if ((mods & kQRandomize) != 0) r.unsupported = "random lanes";
    if ((mods & (kQInverse | kQFullLn)) != 0) r.unsupported = "changed long notes";
    if ((mods & kQHealthAdjust) != 0) r.judgesAlike = false;

    const auto text = lzmaDecompress(in.rest());
    if (!text) return std::nullopt;
    std::stringstream ss(*text);
    for (std::string frame; std::getline(ss, frame, ',');) {
        const auto bar = frame.find('|');
        if (bar == std::string::npos) continue;
        r.frames.push_back({toInt(frame.substr(0, bar)),
                            static_cast<std::uint32_t>(std::atoi(frame.c_str() + bar + 1))});
    }
    return r;
}

std::optional<ForeignReplay> readForeignReplay(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    const std::string data{std::istreambuf_iterator<char>(in), {}};
    if (file.extension() == ".osr") return readOsr(data);
    if (file.extension() == ".qr") return readQr(data);
    return std::nullopt;
}

std::string writeOsr(const ReplayExport& e, std::string& error) {
    const Mods& mods = e.replay.mods;
    if (mods.random) {
        error = "random lanes cannot be replayed in osu!";
        return "";
    }
    const std::vector<ForeignReplay::Frame> frames = toFrames(e.replay);
    const Beatmap played = mods.apply(e.map, e.replay.seed);
    OsuManiaJudge judge{played.notes, played.overallDifficulty, mods.rate()};
    judgeFrames(judge, frames, played.keyCount);
    const HitCounts& c = judge.counts();

    const int offset = e.map.earlyVersion ? -kOldMapOffsetMs : 0;
    std::string text;
    int last = 0;
    for (const auto& f : frames) {
        text += std::to_string(f.timeMs + offset - last) + '|' + std::to_string(f.keys) + "|0|0,";
        last = f.timeMs + offset;
    }
    text += "-12345|0|0|0";

    std::string modJson;
    int legacy = 0;
    auto addMod = [&](const std::string& json) { modJson += (modJson.empty() ? "" : ",") + json; };
    if (mods.rateChanged()) {
        const bool faster = mods.rate() > 1.0;
        char buf[96];
        std::snprintf(buf, sizeof(buf), "{\"acronym\":\"%s\",\"settings\":{\"speed_change\":%.2f}}",
                      faster ? "DT" : "HT", mods.rate());
        addMod(buf);
        legacy |= faster ? kDoubleTime : kHalfTime;
    }
    if (mods.mirror) {
        addMod("{\"acronym\":\"MR\"}");
        legacy |= kLegacyMirror;
    }
    if (mods.hidden) {
        addMod("{\"acronym\":\"HD\"}");
        legacy |= kLegacyHidden;
    }
    if (mods.noLongNotes) addMod("{\"acronym\":\"HO\"}");
    const int notes = total(c);
    constexpr const char* kNames[] = {"perfect", "great", "good", "ok", "meh", "miss"};
    std::string stats;
    for (std::size_t i = 0; i < c.size(); ++i)
        if (c[i] > 0)
            stats += (stats.empty() ? "\"" : ",\"") + std::string(kNames[i]) + "\":" + std::to_string(c[i]);
    const std::string score = std::to_string(judge.totalScore());
    const std::string json = "{\"online_id\":-1,\"mods\":[" + modJson + "],\"statistics\":{" + stats +
                             "},\"maximum_statistics\":{\"perfect\":" + std::to_string(notes) +
                             "},\"client_version\":\"OverKey\",\"user_id\":-1,"
                             "\"total_score_without_mods\":" + score + "}";

    ByteWriter out;
    out.u8(3);
    out.i32(kOsrVersion);
    out.osuString(e.mapMd5);
    out.osuString(e.player);
    out.osuString(md5("overkey-" + e.mapMd5 + std::to_string(e.playedAt)));
    for (const std::size_t i : {1, 3, 4, 0, 2, 5}) out.u16(std::min(c[i], 65535));
    out.i32(judge.totalScore());
    out.u16(std::min(judge.maxCombo(), 65535));
    out.u8(judge.maxCombo() == notes ? 1 : 0);
    out.i32(legacy);
    out.osuString("");
    out.i64(e.playedAt * 10000000 + kTicksAtUnixEpoch);
    const std::string packed = lzmaCompress(text), info = lzmaCompress(json);
    out.i32(static_cast<int>(packed.size()));
    out.data += packed;
    out.i64(-1);
    out.i32(static_cast<int>(info.size()));
    out.data += info;
    return out.data;
}

std::string writeQr(const ReplayExport& e, std::string& error) {
    const Mods& mods = e.replay.mods;
    if (mods.random) {
        error = "random lanes cannot be replayed in Quaver";
        return "";
    }
    std::int64_t bits = 0;
    if (mods.rateChanged()) {
        const auto it = quaverSpeedBits().find(mods.ratePercent);
        if (it == quaverSpeedBits().end()) {
            error = "Quaver has no such speed";
            return "";
        }
        bits |= 1ll << it->second;
    }
    if (mods.mirror) bits |= kQMirror;
    if (mods.noLongNotes) bits |= kQNoLongNotes;

    const Beatmap played = mods.apply(e.map, e.replay.seed);
    const std::vector<ForeignReplay::Frame> frames =
        withTimeoutFrames(toFrames(e.replay), played, mods.rate());
    QuaverJudge judge{played.notes, mods.rate()};
    judgeFrames(judge, frames, played.keyCount);
    const HitCounts& c = judge.counts();
    const auto accuracy = static_cast<float>(quaverAccuracy(c));

    // 開頭放一幀沒有按鍵的狀態，結尾留到所有音符都判定完
    std::string text = "-10000|0,";
    int last = 0;
    for (const auto& f : frames) {
        text += std::to_string(f.timeMs) + '|' + std::to_string(f.keys) + ',';
        last = f.timeMs;
    }
    for (const ManiaNote& n : e.map.notes) last = std::max({last, n.startTime, n.endTime});
    text += std::to_string(last + 10000) + "|0,";

    const int mode = quaverMode(e.map.keyCount - (e.map.hasScratch ? 1 : 0));
    const std::int64_t playedMs = e.playedAt * 1000;
    const std::string version = "0.0.3";
    std::string signature = version + '-' + std::to_string(playedMs) + '-' + e.mapMd5 + '-' +
                            e.player + '-' + std::to_string(mode) + '-' +
                            std::to_string(static_cast<std::int32_t>(bits)) + '-' +
                            std::to_string(judge.totalScore()) + '-' + shortest(accuracy) + '-' +
                            std::to_string(judge.maxCombo());
    for (const int n : c) signature += '-' + std::to_string(n);
    signature += "-0-0--1-" + text;

    ByteWriter out;
    out.netString(version);
    out.netString(e.mapMd5);
    out.netString(md5(signature));
    out.netString(e.player);
    out.netString(upperTime(e.playedAt));
    out.i64(playedMs);
    out.i32(mode);
    out.i64(bits);
    out.i32(judge.totalScore());
    out.f32(accuracy);
    out.i32(judge.maxCombo());
    for (const int n : c) out.i32(n);
    out.i32(0);   // 地雷
    out.i32(0);   // 暫停次數
    out.i32(-1);  // 隨機種子
    out.data += lzmaCompress(text);
    return out.data;
}
