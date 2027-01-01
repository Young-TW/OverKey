#include "intro_audio.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace {

int failures = 0;
int checks = 0;

void check(bool condition, const char* expression, int line) {
    ++checks;
    if (condition) return;
    ++failures;
    std::printf("FAIL test_intro_audio.cpp:%d  %s\n", line, expression);
}

#define CHECK(expression) check((expression), #expression, __LINE__)

}  // namespace

int main() {
    constexpr double seconds = 2.90;
    constexpr double impact = 1.05;
    const IntroAudioBuffer audio = synthesizeIntroAudio(seconds, impact);
    const std::size_t frames = static_cast<std::size_t>(std::ceil(
        seconds * static_cast<double>(IntroAudioBuffer::kSampleRate)));
    CHECK(audio.sampleRate == 44100);
    CHECK(audio.channels == 2);
    CHECK(audio.samples.size() == frames * 2);

    int peak = 0;
    double sum = 0.0;
    double preEnergy = 0.0, postEnergy = 0.0;
    std::size_t stereoDifferences = 0;
    const std::size_t impactFrame = static_cast<std::size_t>(impact * audio.sampleRate);
    for (std::size_t i = 0; i < frames; ++i) {
        const auto left = audio.samples[i * 2];
        const auto right = audio.samples[i * 2 + 1];
        peak = std::max(peak, std::abs(static_cast<int>(left)));
        peak = std::max(peak, std::abs(static_cast<int>(right)));
        sum += static_cast<double>(left) + right;
        stereoDifferences += left != right;
        double& energy = i < impactFrame ? preEnergy : postEnergy;
        energy += static_cast<double>(left) * left + static_cast<double>(right) * right;
    }
    CHECK(peak > 12000);  // logo 後應有明確衝擊，而不是近乎靜音
    CHECK(peak <= 29000); // soft clip 後仍留 headroom
    CHECK(postEnergy > preEnergy * 1.5);
    CHECK(stereoDifferences > frames / 2);
    // 有限長淡出仍會留下極小的大域平均；以 0.01% full-scale 為工程門檻。
    CHECK(std::abs(sum / static_cast<double>(audio.samples.size())) < 32767.0 * 0.0001);
    CHECK(audio.samples.front() == 0 && audio.samples[1] == 0);
    CHECK(audio.samples[audio.samples.size() - 2] == 0 && audio.samples.back() == 0);

    // 合成過程完全確定性；相同參數不可受全域亂數或音訊裝置狀態影響。
    const IntroAudioBuffer again = synthesizeIntroAudio(seconds, impact);
    CHECK(audio.samples == again.samples);

    CHECK(synthesizeIntroAudio(0.0, 0.0).samples.empty());
    CHECK(synthesizeIntroAudio(-1.0, 0.0).samples.empty());
    CHECK(synthesizeIntroAudio(std::numeric_limits<double>::quiet_NaN(), 0.0).samples.empty());
    const IntroAudioBuffer tiny = synthesizeIntroAudio(0.01, 0.0);
    CHECK(tiny.samples.size() ==
          static_cast<std::size_t>(std::ceil(0.01 * tiny.sampleRate)) * tiny.channels);
    CHECK(tiny.samples.front() == 0 && tiny.samples.back() == 0);

    std::printf("intro audio: %d checks, %d failures (peak=%d, DC=%.4f, stereo=%zu frames)\n",
                checks, failures, peak,
                sum / static_cast<double>(audio.samples.size()), stereoDifferences);
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
