#include "scores.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <system_error>
#include <utility>
#include <vector>

// 檔案格式：每行一筆，tab 分隔。
//   v3（現行）: v3 \t 欄位=值 \t ... \t path=譜面路徑（固定在最後）。未知欄位略過，便於日後擴充
// 仍可讀入的舊格式：
//   v1: score \t accuracy \t grade \t maxCombo \t key
//   v2: score \t accuracy \t grade \t maxCombo \t v2 \t P,G,Go,B,M \t meanErr \t
//       errSamples \t audioOffset \t h0,...,h40 \t key

namespace {

// 逗號分隔整數 → 固定長度陣列；數量必須恰好相符（例外由呼叫端捕捉）
template <std::size_t N>
bool parseCsvInts(const std::string& s, std::array<int, N>& out) {
    std::istringstream cs(s);
    std::string tok;
    for (std::size_t i = 0; i < N; ++i) {
        if (!std::getline(cs, tok, ',')) return false;
        out[i] = std::stoi(tok);
    }
    return !std::getline(cs, tok, ',');
}

template <std::size_t N>
void writeCsv(std::ostream& out, const std::array<int, N>& v) {
    for (std::size_t i = 0; i < N; ++i) out << (i ? "," : "") << v[i];
}

// 每軌 units:points:errSamples:errSum，以逗號分隔
void parseLanes(const std::string& s, std::array<LaneStats, kMaxKeys>& out) {
    std::istringstream ss(s);
    for (LaneStats& l : out) {
        char c = 0;
        if (!(ss >> l.units >> c >> l.points >> c >> l.errSamples >> c >> l.errSumMs)) return;
        ss >> c;
    }
}

// 解析 v3 一行（不含開頭的 "v3\t"）；格式錯誤回傳 false
bool parseV3(const std::string& line, ScoreRecord& r) {
    std::size_t pos = 0;
    try {
        while (pos < line.size()) {
            const std::size_t eq = line.find('=', pos);
            if (eq == std::string::npos) return false;
            const std::string name = line.substr(pos, eq - pos);
            if (name == "path") {
                r.path = line.substr(eq + 1);
                return !r.path.empty();
            }
            const std::size_t tab = line.find('\t', eq);
            if (tab == std::string::npos) return false;
            const std::string val = line.substr(eq + 1, tab - eq - 1);
            pos = tab + 1;
            if (name == "map") r.mapHash = val;
            else if (name == "time") r.playedAt = std::stoll(val);
            else if (name == "rate") r.group.rate = std::stod(val);
            else if (name == "rules") r.group.rules = val;
            else if (name == "mods") r.mods = val;
            else if (name == "failed") r.failed = val == "1";
            else if (name == "keys") r.keyCount = std::stoi(val);
            else if (name == "lanes") parseLanes(val, r.lanes);
            else if (name == "replay") r.replay = val;
            else if (name == "score") r.score = std::stoi(val);
            else if (name == "acc") r.accuracy = std::stod(val);
            else if (name == "grade") r.grade = val;
            else if (name == "combo") r.maxCombo = std::stoi(val);
            else if (name == "counts") parseCsvInts(val, r.counts);
            else if (name == "mean") r.meanErrMs = std::stod(val);
            else if (name == "samples") r.errSamples = std::stoi(val);
            else if (name == "offset") r.audioOffsetMs = std::stoi(val);
            else if (name == "hist") parseCsvInts(val, r.hist);
            else if (name == "osu") parseCsvInts(val, r.osuCounts);
            else if (name == "quaver") parseCsvInts(val, r.quaverCounts);
        }
    } catch (...) {
    }
    return false;
}

// 解析 v1 / v2 一行
bool parseLegacy(const std::string& line, ScoreRecord& r) {
    std::istringstream ss(line);
    std::string scoreStr, accStr, comboStr, rest;
    if (!std::getline(ss, scoreStr, '\t')) return false;
    if (!std::getline(ss, accStr, '\t')) return false;
    if (!std::getline(ss, r.grade, '\t')) return false;
    if (!std::getline(ss, comboStr, '\t')) return false;
    if (!std::getline(ss, rest)) return false;  // 其餘為 v2 欄位 + key（v1 則整段是 key）
    try {
        r.score = std::stoi(scoreStr);
        r.accuracy = std::stod(accStr);
        r.maxCombo = std::stoi(comboStr);
    } catch (...) {
        return false;
    }

    r.path = rest;
    if (rest.rfind("v2\t", 0) == 0) {  // v2：延伸欄位以 tab 分隔，key 壓在最後
        std::vector<std::string> tok;
        std::istringstream ts(rest);
        std::string t;
        while (std::getline(ts, t, '\t')) tok.push_back(t);
        // tok[0]="v2"、tok[1..5] 延伸欄位、tok[6..] key（key 含 tab 時會更多）
        bool ok = tok.size() >= 7;
        if (ok) {
            try {
                ScoreRecord ext;
                ok = parseCsvInts(tok[1], ext.counts) && parseCsvInts(tok[5], ext.hist);
                if (ok) {
                    ext.meanErrMs = std::stod(tok[2]);
                    ext.errSamples = std::stoi(tok[3]);
                    ext.audioOffsetMs = std::stoi(tok[4]);
                    r.counts = ext.counts;
                    r.hist = ext.hist;
                    r.meanErrMs = ext.meanErrMs;
                    r.errSamples = ext.errSamples;
                    r.audioOffsetMs = ext.audioOffsetMs;
                }
            } catch (...) {
                ok = false;
            }
        }
        if (ok) {
            r.path = tok[6];
            for (std::size_t i = 7; i < tok.size(); ++i) r.path += '\t' + tok[i];
        }
        // 延伸欄位毀損：整段當 v1 key（對不上任何譜面路徑，無害）
    }
    return !r.path.empty();
}

void writeRecord(std::ostream& out, const ScoreRecord& r) {
    out << "v3\tmap=" << r.mapHash << "\ttime=" << r.playedAt << "\trate=" << r.group.rate
        << "\trules=" << r.group.rules << "\tmods=" << r.mods << "\tfailed=" << (r.failed ? 1 : 0) << "\tscore=" << r.score
        << "\tacc=" << r.accuracy << "\tgrade=" << r.grade << "\tcombo=" << r.maxCombo
        << "\tcounts=";
    writeCsv(out, r.counts);
    out << "\tmean=" << r.meanErrMs << "\tsamples=" << r.errSamples
        << "\toffset=" << r.audioOffsetMs << "\thist=";
    writeCsv(out, r.hist);
    out << "\tosu=";
    writeCsv(out, r.osuCounts);
    out << "\tquaver=";
    writeCsv(out, r.quaverCounts);
    out << "\tkeys=" << r.keyCount << "\tlanes=";
    for (std::size_t i = 0; i < r.lanes.size(); ++i) {
        const LaneStats& l = r.lanes[i];
        out << (i ? "," : "") << l.units << ':' << l.points << ':' << l.errSamples << ':'
            << l.errSumMs;
    }
    if (!r.replay.empty()) out << "\treplay=" << r.replay;
    out << "\tpath=" << r.path << '\n';
}

}  // namespace

bool ScoreGroup::operator==(const ScoreGroup& o) const {
    return std::abs(rate - o.rate) < 1e-3 && rules == o.rules;
}

ScoreBook::ScoreBook(std::filesystem::path file) : file_(std::move(file)) {
    std::ifstream in(file_);
    std::string line;
    while (std::getline(in, line)) {
        ScoreRecord r;
        const bool v3 = line.rfind("v3\t", 0) == 0;
        if (!(v3 ? parseV3(line.substr(3), r) : parseLegacy(line, r))) continue;
        if (!v3) legacyFile_ = true;
        r.valid = true;
        const std::size_t idx = records_.size();
        if (r.mapHash.empty()) unmatched_[r.path].push_back(idx);
        else byHash_[r.mapHash].push_back(idx);
        records_.push_back(std::move(r));
    }
}

void ScoreBook::adopt(const std::string& path, const std::string& mapHash) {
    if (unmatched_.empty() || mapHash.empty()) return;
    const auto it = unmatched_.find(path);
    if (it == unmatched_.end()) return;
    auto& list = byHash_[mapHash];
    for (const std::size_t idx : it->second) records_[idx].mapHash = mapHash;
    list.insert(list.begin(), it->second.begin(), it->second.end());
    unmatched_.erase(it);
    migrated_ = true;
}

void ScoreBook::saveIfMigrated() {
    if (!migrated_) return;
    migrated_ = false;
    save();
}

const ScoreRecord* ScoreBook::findBest(const std::string& mapHash,
                                       const ScoreGroup& group) const {
    const auto it = byHash_.find(mapHash);
    const ScoreRecord* top = nullptr;
    if (it != byHash_.end())
        for (const std::size_t idx : it->second)
            if (!records_[idx].failed && records_[idx].group == group && (!top || records_[idx].score > top->score))
                top = &records_[idx];
    return top;
}

ScoreRecord ScoreBook::best(const std::string& mapHash, const ScoreGroup& group) const {
    const ScoreRecord* top = findBest(mapHash, group);
    return top ? *top : ScoreRecord{};
}

std::set<std::string> ScoreBook::bestReplays() const {
    std::set<std::string> out;
    for (const ScoreRecord& r : records_)
        if (!r.replay.empty() && findBest(r.mapHash, r.group) == &r) out.insert(r.replay);
    return out;
}

void ScoreBook::forgetReplays(const std::set<std::string>& names) {
    bool changed = false;
    for (ScoreRecord& r : records_)
        if (names.count(r.replay) != 0) {
            r.replay.clear();
            changed = true;
        }
    if (changed) save();
}

std::vector<ScoreRecord> ScoreBook::history(const std::string& mapHash) const {
    std::vector<ScoreRecord> out;
    if (const auto it = byHash_.find(mapHash); it != byHash_.end())
        for (const std::size_t idx : it->second) out.push_back(records_[idx]);
    return out;
}

std::int64_t ScoreBook::lastPlayed(const std::string& mapHash) const {
    std::int64_t latest = 0;
    if (const auto it = byHash_.find(mapHash); it != byHash_.end())
        for (const std::size_t idx : it->second)  // 舊紀錄沒有時間，以 1 表示「很久以前」
            latest = std::max<std::int64_t>({latest, records_[idx].playedAt, 1});
    return latest;
}

bool ScoreBook::add(ScoreRecord r) {
    const ScoreRecord prev = best(r.mapHash, r.group);
    const bool improved = !r.failed && (!prev.valid || r.score > prev.score);
    r.valid = true;
    byHash_[r.mapHash].push_back(records_.size());
    records_.push_back(std::move(r));
    if (legacyFile_ || migrated_) {
        migrated_ = false;
        save();
    } else {
        std::ofstream out(file_, std::ios::app);
        writeRecord(out, records_.back());
    }
    return improved;
}

void ScoreBook::save() const {
    std::error_code ec;
    if (legacyFile_) {
        std::filesystem::path backup = file_;
        backup += ".bak";
        std::filesystem::copy_file(file_, backup, std::filesystem::copy_options::skip_existing,
                                   ec);
    }
    // 先寫暫存檔再換上，中途中斷不會弄壞成績
    std::filesystem::path tmp = file_;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        for (const ScoreRecord& r : records_) writeRecord(out, r);
        if (!out.flush()) return;
    }
    std::filesystem::rename(tmp, file_, ec);
}

std::string hashFile(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in.is_open()) return "";
    std::uint64_t h = 14695981039346656037ull;
    char buf[1 << 16];
    while (in.read(buf, sizeof(buf)) || in.gcount() > 0) {
        for (std::streamsize i = 0; i < in.gcount(); ++i) {
            h ^= static_cast<unsigned char>(buf[i]);
            h *= 1099511628211ull;
        }
    }
    char hex[17];
    std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(h));
    return hex;
}
