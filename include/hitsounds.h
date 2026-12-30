#ifndef HITSOUNDS_H
#define HITSOUNDS_H

#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "map.h"

// 一次打擊要播放的一個取樣。path 為空 = 遊戲內建的打擊聲
struct HitSample {
    std::filesystem::path path;
    int volume = 100;  // 百分比
};

// 依音符的 hitsound / keysound 資訊，找出譜面資料夾內對應的取樣檔
class SampleFolder {
public:
    explicit SampleFolder(std::filesystem::path dir);

    // 音符頭：keysound 優先；否則為主打擊聲加上 whistle / finish / clap（沒有檔案的略過）
    std::vector<HitSample> head(const NoteSound& sound, const Beatmap& map) const;
    // 長押尾：只有主打擊聲；keysound 音符不發聲
    std::vector<HitSample> tail(const NoteSound& sound) const;

private:
    std::filesystem::path find(const std::string& file) const;  // 副檔名不符時改找其他格式
    std::filesystem::path sampleFile(int set, const char* name, int index) const;

    std::filesystem::path dir_;
    std::map<std::string, std::filesystem::path> files_;  // 小寫相對路徑 → 實際檔案
    std::filesystem::path fallback_;  // 譜包的主打擊取樣
};

#endif
