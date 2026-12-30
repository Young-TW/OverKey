#include "scores.h"

#include <fstream>
#include <sstream>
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

// 解析 v3 一行（不含開頭的 "v3\t"）；格式錯誤回傳 false
bool parseV3(const std::string& line, ScoreRecord& r, std::string& key) {
    std::size_t pos = 0;
    try {
        while (pos < line.size()) {
            const std::size_t eq = line.find('=', pos);
            if (eq == std::string::npos) return false;
            const std::string name = line.substr(pos, eq - pos);
            if (name == "path") {
                key = line.substr(eq + 1);
                return !key.empty();
            }
            const std::size_t tab = line.find('\t', eq);
            if (tab == std::string::npos) return false;
            const std::string val = line.substr(eq + 1, tab - eq - 1);
            pos = tab + 1;
            if (name == "score") r.score = std::stoi(val);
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

}  // namespace

ScoreBook::ScoreBook(std::filesystem::path file) : file_(std::move(file)) {
    std::ifstream in(file_);
    if (!in.is_open()) return;

    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("v3\t", 0) == 0) {
            ScoreRecord r;
            std::string key;
            if (parseV3(line.substr(3), r, key)) {
                r.valid = true;
                records_[key] = r;
            }
            continue;
        }
        std::istringstream ss(line);
        ScoreRecord r;
        std::string scoreStr, accStr, comboStr, rest, key;
        if (!std::getline(ss, scoreStr, '\t')) continue;
        if (!std::getline(ss, accStr, '\t')) continue;
        if (!std::getline(ss, r.grade, '\t')) continue;
        if (!std::getline(ss, comboStr, '\t')) continue;
        if (!std::getline(ss, rest)) continue;  // 其餘為 v2 欄位 + key（v1 則整段是 key）
        try {
            r.score = std::stoi(scoreStr);
            r.accuracy = std::stod(accStr);
            r.maxCombo = std::stoi(comboStr);
        } catch (...) {
            continue;
        }

        key = rest;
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
                key = tok[6];
                for (std::size_t i = 7; i < tok.size(); ++i) key += '\t' + tok[i];
            }
            // 延伸欄位毀損：整段當 v1 key（對不上任何譜面路徑，無害）
        }
        if (key.empty()) continue;
        r.valid = true;
        records_[key] = r;
    }
}

ScoreRecord ScoreBook::best(const std::string& key) const {
    const auto it = records_.find(key);
    return it != records_.end() ? it->second : ScoreRecord{};
}

bool ScoreBook::submit(const std::string& key, const ScoreRecord& r) {
    const auto it = records_.find(key);
    if (it != records_.end() && r.score <= it->second.score) return false;
    ScoreRecord rec = r;
    rec.valid = true;
    records_[key] = rec;
    save();
    return true;
}

void ScoreBook::save() const {
    std::ofstream out(file_, std::ios::trunc);
    if (!out.is_open()) return;
    for (const auto& [key, r] : records_) {
        out << "v3\tscore=" << r.score << "\tacc=" << r.accuracy << "\tgrade=" << r.grade
            << "\tcombo=" << r.maxCombo << "\tcounts=";
        writeCsv(out, r.counts);
        out << "\tmean=" << r.meanErrMs << "\tsamples=" << r.errSamples
            << "\toffset=" << r.audioOffsetMs << "\thist=";
        writeCsv(out, r.hist);
        out << "\tosu=";
        writeCsv(out, r.osuCounts);
        out << "\tquaver=";
        writeCsv(out, r.quaverCounts);
        out << "\tpath=" << key << '\n';
    }
}
