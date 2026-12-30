#ifndef TIME_STRETCH_H
#define TIME_STRETCH_H

#include <cstddef>
#include <cstdint>
#include <vector>

// 改變播放速度而不改變音高（WSOLA）。每段輸出取自理想位置附近波形最吻合處，並與前一段
// 交叉淡化；加速時優先保留敲擊聲。輸出第 n 格對應的歌曲位置恆為「起點 + n × speed」，可直接當作時鐘。
class TimeStretch {
public:
    // pcm 為交錯 s16，使用期間須保持有效
    TimeStretch(const std::int16_t* pcm, std::size_t frames, int channels, int sampleRate);

    void seek(double frame);
    void setSpeed(double speed);  // 播放中可隨時變更
    double position() const { return position_; }  // 下一格輸出對應的輸入位置
    // 回傳實際產生的格數；小於 count 表示已到結尾
    std::size_t read(std::int16_t* out, std::size_t count);

private:
    void nextHop();
    void findOnsets();
    double onsetsKept(std::int64_t start) const;
    std::int64_t bestMatch(std::int64_t around) const;
    int mono(std::int64_t frame) const;
    int sample(std::int64_t frame, int channel) const;

    const std::int16_t* pcm_;
    std::int64_t frames_;
    int channels_;
    std::int64_t hop_, tolerance_;
    std::vector<float> fadeIn_;
    std::vector<float> onsets_;
    double speed_ = 1.0;
    double position_ = 0.0;
    bool stretching_ = false;      // 原速且從未變速時直接複製
    std::int64_t continuation_ = 0;  // 前一段自然延續的位置
    std::vector<std::int16_t> hopOut_;
    std::size_t hopUsed_ = 0;
};

#endif
