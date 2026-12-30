#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

#include "settings.h"

namespace {

std::string trim(const std::string& s) {
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return "";
    const auto e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

}  // namespace

Settings loadSettings(const std::filesystem::path& file) {
    Settings s;
    std::ifstream in(file);
    if (!in.is_open()) return s;  // 沒有設定檔就用預設值

    std::string line;
    while (std::getline(in, line)) {
        const auto pos = line.find('=');
        if (pos == std::string::npos) continue;
        const std::string key = trim(line.substr(0, pos));
        const std::string val = trim(line.substr(pos + 1));
        if (val.empty()) continue;
        try {
            if (key == "audioOffsetMs") {
                s.audioOffsetMs = std::stoi(val);
            } else if (key == "autoOffset") {
                s.autoOffset = std::stoi(val) != 0;
            } else if (key == "visualOffsetMs") {
                s.visualOffsetMs = std::stoi(val);
            } else if (key == "scrollSpeed") {
                s.scrollSpeed = std::stof(val);
            } else if (key == "musicVolume") {
                s.musicVolume = std::stof(val);
            } else if (key == "effectVolume") {
                s.effectVolume = std::stof(val);
            } else if (key == "noteScale") {
                s.noteScale = std::stof(val);
            } else if (key == "judgeLevel") {
                s.judgeLevel = std::clamp(std::stoi(val), 0, 2);
            } else if (key == "judgeReleases") {
                s.judgeReleases = std::stoi(val) != 0;
            } else if (key == "mapHitSounds") {
                s.mapHitSounds = std::stoi(val) != 0;
            } else if (key == "scrollVelocity") {
                s.scrollVelocity = std::stoi(val) != 0;
            } else if (key == "replayLimitMB") {
                s.replayLimitMB = std::max(0, std::stoi(val));
            } else if (key == "theme") {
                s.theme = std::max(0, std::stoi(val));
            } else if (key == "customColors") {  // 十六進位 RRGGBB，逗號分隔
                std::stringstream ss(val);
                std::string tok;
                for (int& c : s.customColors)
                    if (std::getline(ss, tok, ',')) c = std::stoi(trim(tok), nullptr, 16) & 0xFFFFFF;
            } else if (key == "laneWidth") {
                s.laneWidth = std::clamp(std::stoi(val), Settings::kLaneWidthMin,
                                         Settings::kLaneWidthMax);
            } else if (key == "judgeLineRow") {
                s.judgeLineRow = std::clamp(std::stoi(val), Settings::kJudgeRowMin,
                                            Settings::kJudgeRowMax);
            } else if (key == "noteShape") {
                s.noteShape = std::stoi(val);
            } else if (key == "roundNotes") {  // 舊版相容
                s.noteShape = (std::stoi(val) != 0) ? 1 : 0;
            } else if (key == "keys") {
                std::stringstream ss(val);
                std::string tok;
                int i = 0;
                while (i < 7 && std::getline(ss, tok, ',')) {
                    s.keys[i++] = std::stoi(trim(tok));
                }
            } else if (key == "keys6") {
                std::stringstream ss(val);
                std::string tok;
                int i = 0;
                while (i < 6 && std::getline(ss, tok, ',')) {
                    s.keys6[i++] = std::stoi(trim(tok));
                }
            } else if (key == "keys5") {
                std::stringstream ss(val);
                std::string tok;
                int i = 0;
                while (i < 5 && std::getline(ss, tok, ',')) {
                    s.keys5[i++] = std::stoi(trim(tok));
                }
            } else if (key == "keys4") {
                std::stringstream ss(val);
                std::string tok;
                int i = 0;
                while (i < 4 && std::getline(ss, tok, ',')) {
                    s.keys4[i++] = std::stoi(trim(tok));
                }
            }
        } catch (...) {
            // 忽略損壞的數值，保留預設
        }
    }
    return s;
}

void saveSettings(const Settings& s, const std::filesystem::path& file) {
    std::ofstream out(file, std::ios::trunc);
    if (!out.is_open()) return;
    out << "audioOffsetMs=" << s.audioOffsetMs << "\n";
    out << "autoOffset=" << (s.autoOffset ? 1 : 0) << "\n";
    out << "visualOffsetMs=" << s.visualOffsetMs << "\n";
    out << "scrollSpeed=" << s.scrollSpeed << "\n";
    out << "musicVolume=" << s.musicVolume << "\n";
    out << "effectVolume=" << s.effectVolume << "\n";
    out << "noteScale=" << s.noteScale << "\n";
    out << "judgeLevel=" << s.judgeLevel << "\n";
    out << "judgeReleases=" << (s.judgeReleases ? 1 : 0) << "\n";
    out << "mapHitSounds=" << (s.mapHitSounds ? 1 : 0) << "\n";
    out << "scrollVelocity=" << (s.scrollVelocity ? 1 : 0) << "\n";
    out << "replayLimitMB=" << s.replayLimitMB << "\n";
    out << "theme=" << s.theme << "\n";
    char colors[32];
    std::snprintf(colors, sizeof(colors), "%06X,%06X,%06X", s.customColors[0], s.customColors[1],
                  s.customColors[2]);
    out << "customColors=" << colors << "\n";
    out << "laneWidth=" << s.laneWidth << "\n";
    out << "judgeLineRow=" << s.judgeLineRow << "\n";
    out << "noteShape=" << s.noteShape << "\n";
    out << "keys=";
    for (int i = 0; i < 7; ++i) out << (i ? "," : "") << s.keys[i];
    out << "\n";
    out << "keys6=";
    for (int i = 0; i < 6; ++i) out << (i ? "," : "") << s.keys6[i];
    out << "\n";
    out << "keys5=";
    for (int i = 0; i < 5; ++i) out << (i ? "," : "") << s.keys5[i];
    out << "\n";
    out << "keys4=";
    for (int i = 0; i < 4; ++i) out << (i ? "," : "") << s.keys4[i];
    out << "\n";
}
