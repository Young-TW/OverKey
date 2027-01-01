#ifndef APP_INTRO_AUDIO_H
#define APP_INTRO_AUDIO_H

#include <cstdint>
#include <vector>

// 開場音效的純 PCM 合成結果；以交錯 s16 立體聲保存，不依賴音訊裝置。
struct IntroAudioBuffer {
    static constexpr unsigned kSampleRate = 44100;
    static constexpr unsigned kChannels = 2;

    std::vector<std::int16_t> samples;
    unsigned sampleRate = kSampleRate;
    unsigned channels = kChannels;
};

// 原創 240 BPM 開場短句：Phrygian dominant、♭2／三全音旋律、失真 saw/pulse、
// FM pluck、切分 Reese bass 與電子鼓。impactSeconds 需與視覺 logo 衝擊點一致。
// 回傳值不含外部取樣；固定亂數序列讓每次啟動都得到相同音效。
IntroAudioBuffer synthesizeIntroAudio(double seconds, double impactSeconds);

#endif  // APP_INTRO_AUDIO_H
