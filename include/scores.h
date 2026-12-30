#ifndef SCORES_H
#define SCORES_H

#include <array>
#include <cstdint>
#include <filesystem>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "map.h"

// 成績可比較的範圍：只有倍率與計分規則都相同的成績才互相比較
struct ScoreGroup {
    double rate = 1.0;
    std::string rules;  // 影響計分的規則標籤；空 = 預設規則
    bool operator==(const ScoreGroup& o) const;
};

// 單一軌道的累計（統計各手指準度用）
struct LaneStats {
    int units = 0;         // 判定數
    int points = 0;        // 得分（每個判定滿分 300）
    int errSamples = 0;
    double errSumMs = 0.0; // 有號誤差總和（>0 = 偏晚）
};

// 一場遊玩的成績
struct ScoreRecord {
    // v2 延伸欄位的尺寸常數（kHistBins 需與 PlaySession::kHistBins 相同）
    static constexpr int kCountFields = 5;  // Perfect/Great/Good/Bad/Miss
    static constexpr int kHistBins = 41;

    std::string mapHash;       // 譜面內容雜湊（hashFile）；空 = 舊紀錄尚未對應到譜面
    std::string path;          // 遊玩當時的譜面路徑（僅供參考與舊紀錄遷移）
    std::int64_t playedAt = 0; // unix 秒；0 = 舊紀錄無此資料
    ScoreGroup group;
    int keyCount = 0;          // 0 = 舊紀錄無此資料
    std::array<LaneStats, kMaxKeys> lanes{};
    std::string replay;        // 重播檔名（replays/ 內）；空 = 沒有
    std::string mods;          // 不影響計分的 mod 標籤（僅供顯示）

    int score = 0;
    double accuracy = 0.0;   // 0..100
    std::string grade = "-";
    int maxCombo = 0;
    bool valid = false;      // 是否有實際紀錄
    bool failed = false;     // 中途失敗：留在歷史，但不列入最佳

    // ---- v2 延伸（選單回放完整結算畫面用）；舊存檔無此資料時保持預設零值 ----
    std::array<int, kCountFields> counts{};  // 各判定等級次數（Perfect..Miss）
    double meanErrMs = 0.0;                  // 平均有號誤差（>0 = 偏晚）
    int errSamples = 0;                      // 誤差樣本數（0 = 無誤差統計）
    int audioOffsetMs = 0;                   // 成績建立時的 audio offset（suggested 用）
    std::array<int, kHistBins> hist{};       // 誤差直方圖（0ms 居中）

    // ---- v3：依原遊戲規則判定的次數（算 pp / rating 用）；全 0 = 舊紀錄無此資料 ----
    std::array<int, 6> osuCounts{};     // 320/300/200/100/50/miss
    std::array<int, 6> quaverCounts{};  // Marv/Perf/Great/Good/Okay/Miss
    bool hasRating() const {
        for (const int c : osuCounts)
            if (c > 0) return true;
        return false;
    }
};

// 所有遊玩紀錄的存檔。以譜面內容雜湊辨識譜面，因此搬移或改名資料夾不影響成績。
class ScoreBook {
public:
    explicit ScoreBook(std::filesystem::path file);  // 建構時載入

    // 把舊版以路徑為 key 的紀錄對應到譜面雜湊（掃描譜面時逐張呼叫，之後需 saveIfMigrated）
    void adopt(const std::string& path, const std::string& mapHash);
    void saveIfMigrated();

    // 該譜面同一比較範圍內分數最高的一場；無紀錄回傳 valid=false 的預設值
    ScoreRecord best(const std::string& mapHash, const ScoreGroup& group = {}) const;
    std::vector<ScoreRecord> history(const std::string& mapHash) const;  // 由舊到新

    std::int64_t lastPlayed(const std::string& mapHash) const;  // unix 秒；0 = 無紀錄

    // 新增一場並立即寫入檔案；回傳是否刷新同範圍的最佳
    bool add(ScoreRecord r);

    std::set<std::string> bestReplays() const;  // 各譜面、各範圍最佳成績的重播檔名
    void forgetReplays(const std::set<std::string>& names);  // 重播檔已刪除；成績保留

    const std::vector<ScoreRecord>& all() const { return records_; }

private:
    void save() const;
    const ScoreRecord* findBest(const std::string& mapHash, const ScoreGroup& group) const;

    std::filesystem::path file_;
    std::vector<ScoreRecord> records_;  // 依寫入順序（舊到新）
    std::unordered_map<std::string, std::vector<std::size_t>> byHash_;
    std::unordered_map<std::string, std::vector<std::size_t>> unmatched_;  // key = 路徑
    bool migrated_ = false;
    bool legacyFile_ = false;  // 讀到舊格式：首次改寫前先留備份
};

// 檔案內容的雜湊（FNV-1a 64，16 位十六進位）；讀不到檔案回傳空字串
std::string hashFile(const std::filesystem::path& file);

#endif
