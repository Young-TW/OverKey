#ifndef MAP_H
#define MAP_H

#include <string>
#include <filesystem>
#include <vector>

// 支援的鍵數範圍（含 Quaver 7K+1 的刮盤軌，算作第 8 軌）
inline constexpr int kMinKeys = 1;
inline constexpr int kMaxKeys = 10;

// 音符的打擊聲資訊；對應到檔案見 hitsounds.h
struct NoteSound {
    static constexpr int kWhistle = 2, kFinish = 4, kClap = 8;
    int additions = 0;     // 主打擊聲之外附加的音效（位元組合）
    int normalSet = 1;     // 1=normal 2=soft 3=drum
    int additionSet = 1;
    int index = 0;         // 譜包內的取樣編號；0 = 不使用譜包的取樣
    int volume = 100;      // 百分比
    int keySounds = -1;    // Beatmap::keySounds 的索引；-1 = 無
};

// 音符專屬的取樣檔（相對於譜面資料夾）
struct KeySound {
    std::string file;
    int volume = 100;
};

struct ManiaNote {
    int column;  // 音軌（0 起算）
    int startTime;
    int endTime; // 若為長押則有值，否則為 -1
    NoteSound sound{};
    int scrollGroup = 0;  // 0 = 預設；n = Beatmap::scrollGroups[n - 1]
};

struct TimingPoint {
    double time;
    double beatLength;  // 一拍的毫秒數（恆為正）
};
struct ScrollPoint {
    double time;
    double multiplier;  // 捲動倍率（SV）；Quaver 可為 0 或負值
};

// Quaver timing group：一群音符共用的捲動方式
struct ScrollGroup {
    double initialSpeed = 0.0;              // 第一個變速點之前的倍率
    std::vector<ScrollPoint> velocities;    // 捲動速度（不受 BPM 影響）
    std::vector<ScrollPoint> factors;       // 畫面距離的縮放，時間點之間線性內插
};

struct Beatmap {
    std::string title;          // [Metadata] Title
    std::string audioFilename;  // [General] AudioFilename（相對於 .osu 所在目錄）
    int keyCount = 7;           // 音軌數（[Difficulty] CircleSize）
    bool hasScratch = false;    // 最後一軌是 Quaver 的刮盤軌（不計入 Quaver 難度）
    bool earlyVersion = false;  // v4 以前的 .osu（時間已加上官方的 24ms 偏移）
    double overallDifficulty = 8.0;  // [Difficulty] OverallDifficulty（.qua 無此欄位，取 8）
    std::vector<ManiaNote> notes;
    std::vector<std::vector<KeySound>> keySounds;  // 一個音符可同時觸發多個

    // 變速資料，依時間排序；換算見 ScrollMap
    std::vector<TimingPoint> timingPoints;
    std::vector<ScrollPoint> scrollPoints;
    double initialScroll = 1.0;     // 第一個變速點之前的倍率（僅 bpmAffectsScroll=false 時使用）
    bool bpmAffectsScroll = true;
    std::vector<ScrollPoint> scrollFactors;  // 預設群組的距離縮放，見 ScrollGroup::factors
    ScrollGroup globalScroll;                // 額外套用到每個群組（只用 velocities 與 factors）
    std::vector<ScrollGroup> scrollGroups;
};

// 譜面摘要，供選單顯示（不載入完整音符序列）
struct BeatmapInfo {
    std::string title;
    std::string artist;
    std::string version;        // 難度名
    std::string audioFilename;       // [General] AudioFilename
    std::string backgroundFilename;  // 背景圖（osu [Events] / Quaver BackgroundFile）
    int mode = -1;                   // osu 模式：0=std 1=taiko 2=catch 3=mania
    int keyCount = 0;
    int noteCount = 0;
    int lengthMs = 0;        // 最後一個音符時間
    int previewTimeMs = -1;  // [General] PreviewTime（試聽起點，副歌）；-1=未指定
};

// 譜面檔頭（篩選 + 清單標籤所需欄位，只讀到 [HitObjects] 前）
struct BeatmapHeader {
    int mode = -1;
    int keyCount = 0;
    std::string title;
    std::string artist;
    std::string version;
    bool isSupported() const {
        return mode == 3 && keyCount >= kMinKeys && keyCount <= kMaxKeys;
    }
    // 清單顯示名："Artist - Title [Diff]"；缺 title 時回傳空字串
    std::string label() const {
        if (title.empty()) return "";
        std::string s;
        if (!artist.empty()) s += artist + " - ";
        s += title;
        if (!version.empty()) s += " [" + version + "]";
        return s;
    }
};

// 極輕量探測：只讀到 [HitObjects] 前就停，用於大量譜面庫的快速篩選
BeatmapHeader probeBeatmap(const std::filesystem::path& filename);

// 讀取整張 osu!mania 7K 譜面（音訊檔名、標題、音符）
Beatmap loadBeatmap(const std::filesystem::path& filename);

// 輕量解析：只取摘要欄位並統計音符數/長度，不建立音符向量
BeatmapInfo loadBeatmapInfo(const std::filesystem::path& filename);

// 在譜面資料夾尋找主打擊取樣（normal/soft/drum-hitnormal）；找不到回傳空路徑
std::filesystem::path findHitSound(const std::filesystem::path& mapDir);

// 僅取得音符序列（沿用舊介面，內部呼叫 loadBeatmap）
std::vector<ManiaNote> parse7K(const std::filesystem::path& filename);

#endif
