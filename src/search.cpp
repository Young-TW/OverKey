#include "search.h"

#include <cctype>
#include <optional>
#include <sstream>

#include "strutil.h"

namespace {

std::optional<double> parseNumber(const std::string& s) {
    if (s.empty()) return std::nullopt;
    try {
        std::size_t used = 0;
        const double v = std::stod(s, &used);
        if (used == s.size()) return v;
    } catch (...) {
    }
    return std::nullopt;
}

// "3:05" 或 "185" → 秒
std::optional<double> parseLength(const std::string& s) {
    const auto colon = s.find(':');
    if (colon == std::string::npos) return parseNumber(s);
    const auto min = parseNumber(s.substr(0, colon)), sec = parseNumber(s.substr(colon + 1));
    if (!min || !sec) return std::nullopt;
    return *min * 60.0 + *sec;
}

std::optional<double> parseGrade(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (s != "SS" && s != "S" && s != "A" && s != "B" && s != "C" && s != "D") return std::nullopt;
    ScoreRecord r;
    r.grade = s;
    r.valid = true;
    return gradeRank(&r);
}

}  // namespace

bool SearchQuery::parseTerm(const std::string& token, Term& out) {
    const auto opPos = token.find_first_of("<>=:");
    if (opPos == std::string::npos || opPos == 0) return false;
    std::string name = token.substr(0, opPos);
    for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    std::size_t valuePos = opPos + 1;
    const bool orEqual = valuePos < token.size() && token[valuePos] == '=';
    if (orEqual) ++valuePos;
    switch (token[opPos]) {
        case '<': out.op = orEqual ? Op::LessEqual : Op::Less; break;
        case '>': out.op = orEqual ? Op::GreaterEqual : Op::Greater; break;
        default: out.op = Op::Equal; break;
    }
    const std::string raw = token.substr(valuePos);

    std::optional<double> value = parseNumber(raw);
    out.step = 1.0;
    if (name == "star" || name == "stars" || name == "sr") out.field = Field::Star;
    else if (name == "qd" || name == "diff") out.field = Field::QuaverDiff;
    else if (name == "keys" || name == "key" || name == "k") out.field = Field::Keys;
    else if (name == "notes") out.field = Field::Notes;
    else if (name == "acc") out.field = Field::Accuracy;
    else if (name == "played") out.field = Field::Played;
    else if (name == "length" || name == "len") {
        out.field = Field::Length;
        value = parseLength(raw);
    } else if (name == "grade") {
        out.field = Field::Grade;
        value = parseGrade(raw);
    } else {
        return false;
    }
    if (!value) return false;
    out.value = *value;
    if (raw.find('.') != std::string::npos) out.step = 0.1;  // star=4.5 → 4.5 ~ 4.6
    return true;
}

SearchQuery::SearchQuery(const std::string& text) {
    std::istringstream ss(text);
    for (std::string token; ss >> token;) {
        Term t;
        if (!parseTerm(token, t)) {
            t = Term{};
            t.text = token;
        }
        terms_.push_back(t);
    }
}

bool SearchQuery::usesMetrics() const {
    for (const Term& t : terms_)
        if (t.field == Field::Star || t.field == Field::QuaverDiff || t.field == Field::Length ||
            t.field == Field::Notes)
            return true;
    return false;
}

bool SearchQuery::matches(const SortRow& row, int keyCount, std::int64_t now) const {
    for (const Term& t : terms_) {
        std::optional<double> v;
        const auto& info = row.metrics->info;
        switch (t.field) {
            case Field::Text:
                if (!strutil::icontains(*row.label, t.text)) return false;
                continue;
            case Field::Star: v = row.metrics->osuStar; break;
            case Field::QuaverDiff: v = row.metrics->quaverDiff; break;
            case Field::Keys: v = keyCount; break;
            case Field::Length:
                if (info) v = info->lengthMs / 1000;
                break;
            case Field::Notes:
                if (info) v = info->noteCount;
                break;
            case Field::Accuracy:
                if (row.best && row.best->valid) v = row.best->accuracy;
                break;
            case Field::Grade:
                if (row.best && row.best->valid) v = gradeRank(row.best);
                break;
            case Field::Played:
                if (row.lastPlayed > 0)
                    v = static_cast<double>(now - row.lastPlayed) / 86400.0;
                break;
        }
        if (!v) return false;
        bool ok = false;
        switch (t.op) {
            case Op::Less: ok = *v < t.value; break;
            case Op::LessEqual: ok = *v <= t.value; break;
            case Op::Equal: ok = *v >= t.value - 1e-9 && *v < t.value + t.step; break;
            case Op::GreaterEqual: ok = *v >= t.value; break;
            case Op::Greater: ok = *v > t.value; break;
        }
        if (!ok) return false;
    }
    return true;
}
