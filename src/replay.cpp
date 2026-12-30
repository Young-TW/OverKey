#include "replay.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <sstream>

// 檔案格式：文字檔頭（每行 key=value），"events=N" 之後為二進位資料。
// 每個事件為 varint(與前一事件的時間差，µs，zigzag) + 1 byte（軌道 | 按下 << 7）。

namespace {

constexpr const char* kMagic = "overkey-replay 1";
constexpr std::size_t kMaxEvents = 10'000'000;

void putVarint(std::ostream& out, std::int64_t v) {
    std::uint64_t u = (static_cast<std::uint64_t>(v) << 1) ^ static_cast<std::uint64_t>(v >> 63);
    while (u >= 0x80) {
        out.put(static_cast<char>((u & 0x7F) | 0x80));
        u >>= 7;
    }
    out.put(static_cast<char>(u));
}

bool getVarint(std::istream& in, std::int64_t& v) {
    std::uint64_t u = 0;
    for (int shift = 0; shift < 64; shift += 7) {
        const int c = in.get();
        if (c < 0) return false;
        u |= static_cast<std::uint64_t>(c & 0x7F) << shift;
        if ((c & 0x80) == 0) {
            v = static_cast<std::int64_t>(u >> 1) ^ -static_cast<std::int64_t>(u & 1);
            return true;
        }
    }
    return false;
}

std::int64_t toMicros(double ms) { return std::llround(ms * 1000.0); }

}  // namespace

double Replay::quantize(double timeMs) { return static_cast<double>(toMicros(timeMs)) / 1000.0; }

bool Replay::save(const std::filesystem::path& file) const {
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << kMagic << "\nmap=" << mapHash << "\nrate=" << mods.ratePercent << "\nseed=" << seed
        << "\nmirror=" << mods.mirror << "\nrandom=" << mods.random << "\nnoln="
        << mods.noLongNotes << "\nhidden=" << mods.hidden << "\nfail=" << mods.failing
        << "\nreleases=" << mods.judgeReleases << "\njudge=" << static_cast<int>(mods.judge)
        << "\nevents=" << events.size() << '\n';
    std::int64_t prev = 0;
    for (const ReplayEvent& e : events) {
        const std::int64_t t = toMicros(e.timeMs);
        putVarint(out, t - prev);
        prev = t;
        out.put(static_cast<char>((e.lane & 0x7F) | (e.press ? 0x80 : 0)));
    }
    return static_cast<bool>(out.flush());
}

std::optional<Replay> Replay::load(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::string line;
    if (!std::getline(in, line) || line != kMagic) return std::nullopt;
    Replay r;
    std::size_t count = 0;
    try {
        while (std::getline(in, line)) {
            const auto eq = line.find('=');
            if (eq == std::string::npos) return std::nullopt;
            const std::string key = line.substr(0, eq), val = line.substr(eq + 1);
            if (key == "map") r.mapHash = val;
            else if (key == "rate") r.mods.ratePercent = std::clamp(std::stoi(val), 50, 200);
            else if (key == "seed") r.seed = static_cast<unsigned>(std::stoul(val));
            else if (key == "mirror") r.mods.mirror = val == "1";
            else if (key == "random") r.mods.random = val == "1";
            else if (key == "noln") r.mods.noLongNotes = val == "1";
            else if (key == "hidden") r.mods.hidden = val == "1";
            else if (key == "fail") r.mods.failing = val == "1";
            else if (key == "releases") r.mods.judgeReleases = val == "1";
            else if (key == "judge")
                r.mods.judge = static_cast<JudgeLevel>(std::clamp(std::stoi(val), 0, 2));
            else if (key == "events") {
                count = std::stoul(val);
                break;
            }
        }
    } catch (...) {
        return std::nullopt;
    }
    if (count > kMaxEvents) return std::nullopt;
    std::int64_t t = 0;
    for (std::size_t i = 0; i < count; ++i) {
        std::int64_t delta = 0;
        if (!getVarint(in, delta)) return std::nullopt;
        const int b = in.get();
        if (b < 0 || (b & 0x7F) >= PlaySession::kCols) return std::nullopt;
        t += delta;
        r.events.push_back({static_cast<double>(t) / 1000.0, b & 0x7F, (b & 0x80) != 0});
    }
    return r;
}
