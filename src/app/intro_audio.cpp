#include "intro_audio.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <vector>

namespace {

constexpr double kPi = std::numbers::pi_v<double>;
constexpr double kTwoPi = 2.0 * kPi;
constexpr double kSampleRate = IntroAudioBuffer::kSampleRate;
constexpr double kBpm = 240.0;
constexpr double kStep = 60.0 / kBpm / 4.0;  // 十六分音符 = 62.5 ms

float clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }

float smooth01(float v) {
    v = clamp01(v);
    return v * v * (3.0f - 2.0f * v);
}

float midiFrequency(int note) {
    return 440.0f * std::exp2((static_cast<float>(note) - 69.0f) / 12.0f);
}

// 固定種子的白噪聲。所有軌道共用同一序列，因此排版改動仍容易重現、比較。
class Noise {
public:
    float next() {
        state_ = state_ * 1664525u + 1013904223u;
        return static_cast<float>((state_ >> 8) & 0xFFFF) / 32768.0f - 1.0f;
    }

private:
    std::uint32_t state_ = 0x4F564552u;
};

struct StereoGain {
    float left, right;
};

StereoGain stereoGain(float pan) {
    const float angle = (std::clamp(pan, -1.0f, 1.0f) + 1.0f) *
                        static_cast<float>(kPi) * 0.25f;
    return {std::cos(angle), std::sin(angle)};
}

struct StereoTrack {
    explicit StereoTrack(std::size_t frames = 0) : left(frames, 0.0f), right(frames, 0.0f) {}

    void add(std::size_t i, float value, StereoGain gain) {
        if (i >= left.size()) return;
        left[i] += value * gain.left;
        right[i] += value * gain.right;
    }

    void add(std::size_t i, float value, float pan = 0.0f) {
        add(i, value, stereoGain(pan));
    }

    std::vector<float> left, right;
};

// band-limited step；在方波／鋸齒波的不連續處補償，避免高音符產生明顯 aliasing。
float polyBlep(float phase, float phaseDelta) {
    if (phase < phaseDelta) {
        const float t = phase / phaseDelta;
        return t + t - t * t - 1.0f;
    }
    if (phase > 1.0f - phaseDelta) {
        const float t = (phase - 1.0f) / phaseDelta;
        return t + t + t * t + 1.0f;
    }
    return 0.0f;
}

float saw(float& phase, float phaseDelta) {
    phase += phaseDelta;
    phase -= std::floor(phase);
    return 2.0f * phase - 1.0f - polyBlep(phase, phaseDelta);
}

class IntroSynth {
public:
    IntroSynth(std::size_t frames, double seconds, double impact)
        : frames_(frames), seconds_(seconds), impact_(impact), lead_(frames), counter_(frames),
          bass_(frames), chords_(frames), drums_(frames), fx_(frames) {}

    IntroAudioBuffer render() {
        writeRiser();
        writeCountIn();
        writeHarmony();
        writeLead();
        writeBass();
        writeDrums();
        writeTransitions();

        // 交叉 ping-pong delay；回授小於 1，尾端另有全域淡出收拾殘響。
        pingPong(lead_, static_cast<int>(3.0 * kStep * kSampleRate), 0.17f);
        pingPong(counter_, static_cast<int>(2.0 * kStep * kSampleRate), 0.22f);

        IntroAudioBuffer result;
        result.samples.resize(frames_ * IntroAudioBuffer::kChannels);
        // 去除短音符相位與類比式飽和造成的超低頻偏移；14 Hz 遠低於 E1。
        constexpr float dcR = 0.998005f;  // exp(-2*pi*14/44100)
        float dcInL = 0.0f, dcInR = 0.0f, dcOutL = 0.0f, dcOutR = 0.0f;
        for (std::size_t i = 0; i < frames_; ++i) {
            const double t = static_cast<double>(i) / kSampleRate;
            float duck = 1.0f;
            for (double kick : kickTimes_) {
                const float age = static_cast<float>(t - kick);
                if (age >= 0.0f && age < 0.12f)
                    duck = std::min(duck, 0.56f + 0.44f * smooth01(age / 0.12f));
            }

            float l = (lead_.left[i] * 0.76f + counter_.left[i] * 0.82f +
                       chords_.left[i] * 0.62f + bass_.left[i] * 0.90f) *
                      duck;
            float r = (lead_.right[i] * 0.76f + counter_.right[i] * 0.82f +
                       chords_.right[i] * 0.62f + bass_.right[i] * 0.90f) *
                      duck;
            l += drums_.left[i] * 0.88f + fx_.left[i] * 0.82f;
            r += drums_.right[i] * 0.88f + fx_.right[i] * 0.82f;

            // 很短的無回授多點空間反射，保留高速樂句的清晰度。
            constexpr std::array<double, 4> taps{0.037, 0.053, 0.079, 0.113};
            constexpr std::array<float, 4> gains{0.10f, 0.075f, 0.055f, 0.035f};
            for (std::size_t tap = 0; tap < taps.size(); ++tap) {
                const auto delay = static_cast<std::size_t>(taps[tap] * kSampleRate);
                if (i < delay) continue;
                const float sendL = lead_.left[i - delay] + chords_.left[i - delay] +
                                    counter_.right[i - delay] * 0.6f;
                const float sendR = lead_.right[i - delay] + chords_.right[i - delay] +
                                    counter_.left[i - delay] * 0.6f;
                l += sendL * gains[tap] * duck;
                r += sendR * gains[tap] * duck;
            }

            const float filteredL = l - dcInL + dcR * dcOutL;
            const float filteredR = r - dcInR + dcR * dcOutR;
            dcInL = l;
            dcInR = r;
            dcOutL = l = filteredL;
            dcOutR = r = filteredR;

            const float fadeIn = smooth01(static_cast<float>(t / 0.008));
            const float remaining = static_cast<float>(frames_ - 1 - i) /
                                    static_cast<float>(kSampleRate);
            const float fadeOut = smooth01(remaining / 0.35f);
            const float fade = fadeIn * fadeOut;
            l = std::tanh(l * 1.16f) * 0.86f * fade;
            r = std::tanh(r * 1.16f) * 0.86f * fade;
            result.samples[i * 2] = static_cast<std::int16_t>(std::lround(l * 32767.0f));
            result.samples[i * 2 + 1] = static_cast<std::int16_t>(std::lround(r * 32767.0f));
        }
        return result;
    }

private:
    template <typename Fn>
    void samples(double start, double duration, Fn&& fn) {
        if (duration <= 0.0 || start >= seconds_ || start + duration <= 0.0) return;
        const auto first = static_cast<std::size_t>(std::max(0.0, start * kSampleRate));
        const auto last = static_cast<std::size_t>(
            std::min(seconds_, start + duration) * kSampleRate);
        for (std::size_t i = first; i < std::min(last, frames_); ++i) {
            const float t = static_cast<float>(static_cast<double>(i) / kSampleRate - start);
            fn(i, t);
        }
    }

    void supersaw(double start, double duration, int note, float amplitude, float pan) {
        constexpr std::array<float, 5> cents{-8.0f, -3.5f, 0.0f, 3.5f, 8.0f};
        constexpr std::array<float, 5> initial{0.07f, 0.23f, 0.41f, 0.67f, 0.83f};
        const float base = midiFrequency(note);
        std::array<float, 5> phases = initial;
        std::array<float, 5> filtered{};
        std::array<float, 5> increments{};
        std::array<float, 5> cutoff{};
        std::array<StereoGain, 5> gains{};
        for (std::size_t v = 0; v < cents.size(); ++v) {
            const float frequency = base * std::exp2(cents[v] / 1200.0f);
            increments[v] = frequency / static_cast<float>(kSampleRate);
            const float lowpass = std::min(10500.0f, std::max(1300.0f, frequency * 6.0f));
            cutoff[v] = 1.0f - std::exp(-2.0f * static_cast<float>(kPi) * lowpass /
                                        static_cast<float>(kSampleRate));
            const float spread = (static_cast<float>(v) - 2.0f) * 0.16f;
            gains[v] = stereoGain(pan + spread);
        }
        samples(start, duration, [&](std::size_t i, float t) {
            const float attack = 1.0f - std::exp(-t * 520.0f);
            const float release = smooth01((static_cast<float>(duration) - t) / 0.025f);
            const float env = attack * release * (0.48f + 0.52f * std::exp(-t * 12.0f));
            for (std::size_t v = 0; v < phases.size(); ++v) {
                const float raw = saw(phases[v], increments[v]);
                filtered[v] += cutoff[v] * (raw - filtered[v]);
                lead_.add(i, filtered[v] * env * amplitude * 0.20f, gains[v]);
            }
        });
    }

    // 短促 FM 玻璃音：非整數 modulation index 讓高音保持電子感，而非普通正弦提示音。
    void pluck(double start, double duration, int note, float amplitude, float pan,
               float decay = 18.0f) {
        const float frequency = midiFrequency(note);
        const StereoGain gain = stereoGain(pan);
        samples(start, duration, [&](std::size_t i, float t) {
            const float phase = static_cast<float>(kTwoPi) * frequency * t;
            const float modulation = std::sin(phase * 1.497f) * 3.1f * std::exp(-t * 27.0f);
            const float body = std::sin(phase + modulation) +
                               0.24f * std::sin(phase * 2.003f) * std::exp(-t * 20.0f) +
                               0.11f * std::sin(phase * 3.997f) * std::exp(-t * 31.0f);
            const float env = (1.0f - std::exp(-t * 780.0f)) * std::exp(-t * decay) *
                              smooth01((static_cast<float>(duration) - t) / 0.022f);
            counter_.add(i, body * env * amplitude, gain);
        });
    }

    void padNote(double start, double duration, int note, float amplitude, float pan) {
        constexpr std::array<float, 3> cents{-5.0f, 0.0f, 5.0f};
        constexpr std::array<float, 3> initial{0.13f, 0.47f, 0.79f};
        const float base = midiFrequency(note);
        std::array<float, 3> phases = initial;
        std::array<float, 3> increments{};
        std::array<float, 3> filtered{};
        std::array<StereoGain, 3> gains{};
        for (std::size_t v = 0; v < phases.size(); ++v) {
            increments[v] = base * std::exp2(cents[v] / 1200.0f) /
                            static_cast<float>(kSampleRate);
            gains[v] = stereoGain(pan + (static_cast<float>(v) - 1.0f) * 0.38f);
        }
        const float cutoff = 1.0f - std::exp(-2.0f * static_cast<float>(kPi) * 2800.0f /
                                             static_cast<float>(kSampleRate));
        samples(start, duration, [&](std::size_t i, float t) {
            const float env = smooth01(t / 0.028f) *
                              smooth01((static_cast<float>(duration) - t) / 0.13f) *
                              (0.72f + 0.28f * std::exp(-t * 2.8f));
            for (std::size_t v = 0; v < phases.size(); ++v) {
                const float raw = saw(phases[v], increments[v]);
                filtered[v] += cutoff * (raw - filtered[v]);
                chords_.add(i, filtered[v] * env * amplitude / 3.0f, gains[v]);
            }
        });
    }

    void bassNote(double start, double duration, int note, float amplitude) {
        const float frequency = midiFrequency(note);
        float sawPhase = 0.17f, subPhase = 0.0f, filtered = 0.0f;
        const float sawDelta = frequency / static_cast<float>(kSampleRate);
        const float cutoff = 1.0f - std::exp(-2.0f * static_cast<float>(kPi) *
                                             std::min(1000.0f, frequency * 8.0f) /
                                             static_cast<float>(kSampleRate));
        const StereoGain center = stereoGain(0.0f);
        samples(start, duration, [&](std::size_t i, float t) {
            const float raw = saw(sawPhase, sawDelta);
            filtered += cutoff * (raw - filtered);
            subPhase += sawDelta;
            subPhase -= std::floor(subPhase);
            const float sub = std::sin(static_cast<float>(kTwoPi) * subPhase);
            const float env = (1.0f - std::exp(-t * 440.0f)) *
                              smooth01((static_cast<float>(duration) - t) / 0.04f) *
                              (0.58f + 0.42f * std::exp(-t * 5.5f));
            const float value = std::tanh(sub * 1.15f + filtered * 0.52f) * env * amplitude;
            bass_.add(i, value, center);
        });
    }

    void kick(double start, float amplitude, bool sidechain = true) {
        float phase = 0.0f, noiseMemory = 0.0f;
        const StereoGain center = stereoGain(0.0f);
        if (sidechain) kickTimes_.push_back(start);
        samples(start, 0.34, [&](std::size_t i, float t) {
            const float frequency = 47.0f + 142.0f * std::exp(-t * 24.0f);
            phase += static_cast<float>(kTwoPi) * frequency / static_cast<float>(kSampleRate);
            const float noise = noise_.next();
            noiseMemory += 0.24f * (noise - noiseMemory);
            const float body = std::sin(phase) * std::exp(-t * 11.5f);
            const float click = (noise - noiseMemory) * std::exp(-t * 72.0f) * 0.24f;
            const float env = 1.0f - std::exp(-t * 920.0f);
            drums_.add(i, std::tanh((body + click) * 1.45f) * env * amplitude, center);
        });
    }

    void snare(double start, float amplitude, float pan = 0.0f) {
        float low = 0.0f, band = 0.0f;
        const StereoGain gain = stereoGain(pan);
        samples(start, 0.20, [&](std::size_t i, float t) {
            const float noise = noise_.next();
            low += 0.21f * (noise - low);
            band += 0.36f * ((noise - low) - band);
            const float tone = std::sin(static_cast<float>(kTwoPi) * 186.0f * t) * 0.55f +
                               std::sin(static_cast<float>(kTwoPi) * 329.0f * t) * 0.22f;
            const float env = (1.0f - std::exp(-t * 1100.0f)) *
                              smooth01((0.20f - t) / 0.035f);
            const float value = (band * std::exp(-t * 18.0f) * 0.90f +
                                 tone * std::exp(-t * 25.0f)) *
                                env * amplitude;
            drums_.add(i, value, gain);
        });
    }

    void hat(double start, float amplitude, bool open, float pan) {
        float low = 0.0f;
        const float duration = open ? 0.13f : 0.046f;
        const float decay = open ? 31.0f : 92.0f;
        const StereoGain gain = stereoGain(pan);
        samples(start, duration, [&](std::size_t i, float t) {
            const float noise = noise_.next();
            low += 0.17f * (noise - low);
            const float high = noise - low;
            const float metal = std::sin(static_cast<float>(kTwoPi) * 6137.0f * t) * 0.15f +
                                std::sin(static_cast<float>(kTwoPi) * 7919.0f * t) * 0.10f;
            const float env = (1.0f - std::exp(-t * 1400.0f)) * std::exp(-t * decay) *
                              smooth01((duration - t) / 0.012f);
            drums_.add(i, (high * 0.58f + metal) * env * amplitude, gain);
        });
    }

    void writeRiser() {
        float phase = 0.0f, lowNoise = 0.0f;
        samples(0.0, impact_, [&](std::size_t i, float t) {
            const float p = std::min(1.0f, t / static_cast<float>(impact_));
            const float noise = noise_.next();
            lowNoise += 0.055f * (noise - lowNoise);
            phase += static_cast<float>(kTwoPi) * (85.0f + 780.0f * p * p * p) /
                     static_cast<float>(kSampleRate);
            const float env = smooth01(p / 0.20f) * (1.0f - smooth01((p - 0.82f) / 0.18f));
            const float gate = 0.72f + 0.28f *
                std::sin(static_cast<float>(kTwoPi) * (2.0f * t + 10.0f * t * t * t));
            const float airy = (noise - lowNoise) * 0.14f + std::sin(phase) * 0.045f;
            fx_.add(i, airy * env * gate * (0.22f + p), -0.82f + p * 1.64f);
        });
    }

    void writeCountIn() {
        constexpr std::array<double, 3> cues{0.18, 0.43, 0.68};
        constexpr std::array<int, 3> notes{76, 79, 83};  // E5－G5－B5，對齊三個視覺環
        for (std::size_t i = 0; i < cues.size(); ++i) {
            const float pan = i == 1 ? 0.42f : -0.38f;
            pluck(cues[i], 0.28, notes[i], 0.19f, pan, 16.0f);
            supersaw(cues[i], 0.12, notes[i], 0.15f, pan);
            kick(cues[i], 0.12f, false);
            hat(cues[i], 0.07f, true, -pan);
        }

        // E harmonic minor；D－D#－E 末端的半音導向讓衝擊點更有拉力。
        constexpr std::array<int, 8> run{76, 78, 79, 83, 84, 86, 87, 88};
        const double runStart = impact_ - run.size() * kStep * 0.5;
        for (std::size_t i = 0; i < run.size(); ++i) {
            const double start = runStart + i * kStep * 0.5;
            const float pan = (i & 1) ? 0.52f : -0.52f;
            pluck(start, 0.075, run[i], 0.105f, pan, 28.0f);
            if ((i & 1) == 0) hat(start, 0.032f, false, -pan);
        }
        bassNote(std::max(0.0, impact_ - 0.39), 0.17, 40, 0.16f);
        bassNote(std::max(0.0, impact_ - 0.075), 0.07, 39, 0.12f);  // D#2 導音
    }

    void writeHarmony() {
        struct ChordEvent {
            double offset, duration;
            std::array<int, 5> notes;
        };
        // Em(add9) → Cmaj9 → D9 → Em(add9)。大七／九音讓短句維持明亮色彩。
        const std::array<ChordEvent, 4> events{{
            {0.00, 0.53, {52, 55, 59, 62, 66}},
            {0.50, 0.53, {48, 55, 59, 62, 64}},
            {1.00, 0.50, {50, 57, 60, 64, 66}},
            {1.47, 0.66, {52, 55, 59, 62, 66}},
        }};
        for (std::size_t c = 0; c < events.size(); ++c) {
            const auto& event = events[c];
            for (std::size_t n = 0; n < event.notes.size(); ++n) {
                const float pan = (static_cast<float>(n) - 2.0f) * 0.23f;
                padNote(impact_ + event.offset, event.duration, event.notes[n], 0.115f, pan);
            }
        }
        // Logo 逐字出現時的寬聲部和弦分解；每次間隔與視覺 55ms 錯開一點。
        constexpr std::array<int, 5> impactChord{64, 67, 71, 74, 78};
        for (std::size_t i = 0; i < impactChord.size(); ++i)
            pluck(impact_ + 0.018 + i * 0.055, 0.48, impactChord[i], 0.085f,
                  -0.64f + static_cast<float>(i) * 0.32f, 8.5f);
    }

    void writeLead() {
        // 三段分解和弦共用固定口音，最後八音轉向 D9，再回到 E 收尾。
        constexpr std::array<int, 24> melody{
            76, 79, 83, 78, 88, 86, 83, 79,
            84, 83, 79, 76, 86, 83, 79, 88,
            86, 81, 78, 76, 86, 90, 93, 88,
        };
        constexpr std::array<float, 8> accents{1.0f, 0.48f, 0.65f, 0.52f,
                                               0.84f, 0.46f, 0.72f, 0.56f};
        for (std::size_t i = 0; i < melody.size(); ++i) {
            const double start = impact_ + static_cast<double>(i) * kStep;
            const float accent = accents[i % accents.size()];
            const float pan = ((i / 2) & 1) ? 0.31f : -0.31f;
            supersaw(start, i % 8 == 0 ? 0.12 : 0.072, melody[i], 0.22f * accent, pan);
            if (i % 8 == 6)
                supersaw(start, 0.085, melody[i] + 12, 0.060f, -pan);
        }

        // 另一軌以 3+3+2 的空隙穿插低八度 FM pluck，避免所有聲部齊奏同一節奏。
        constexpr std::array<int, 9> responseSteps{2, 5, 7, 10, 13, 15, 18, 21, 23};
        for (int step : responseSteps) {
            const double start = impact_ + step * kStep + kStep * 0.22f;
            pluck(start, 0.13, melody[static_cast<std::size_t>(step)] - 12,
                  0.105f, (step & 1) ? -0.58f : 0.58f, 22.0f);
        }
        pluck(impact_ + 1.455, 0.42, 100, 0.115f, 0.0f, 9.5f);  // E7 收尾亮点
    }

    void writeBass() {
        constexpr std::array<int, 3> roots{40, 36, 38};  // E2、C2、D2
        constexpr std::array<int, 3> steps{0, 3, 6};
        constexpr std::array<int, 3> intervals{0, 7, 12};
        for (std::size_t segment = 0; segment < roots.size(); ++segment) {
            for (std::size_t hit = 0; hit < steps.size(); ++hit) {
                const double start = impact_ + segment * 8.0 * kStep + steps[hit] * kStep;
                bassNote(start, hit == 0 ? 0.25 : 0.15,
                         roots[segment] + intervals[(hit + segment) % intervals.size()],
                         hit == 0 ? 0.32f : 0.23f);
            }
        }
        bassNote(impact_ + 1.47, 0.60, 40, 0.33f);
        bassNote(impact_ + 1.47, 0.48, 28, 0.15f);  // E1 只管衝擊重量，旋律仍在 E2
    }

    void writeDrums() {
        constexpr std::array<int, 10> kickPattern{0, 3, 6, 8, 10, 13, 14, 16, 19, 22};
        for (std::size_t i = 0; i < kickPattern.size(); ++i) {
            const double start = impact_ + kickPattern[i] * kStep;
            kick(start, i % 3 == 0 ? 0.68f : 0.54f);
        }
        for (int segment = 0; segment < 3; ++segment) {
            const double base = impact_ + segment * 8.0 * kStep;
            snare(base + 4.0 * kStep, 0.37f, segment == 1 ? 0.12f : -0.08f);
            if (segment > 0) snare(base + 7.0 * kStep, 0.105f, -0.30f);
        }
        for (int step = 0; step < 24; ++step) {
            const double start = impact_ + step * kStep;
            const float accent = (step % 4 == 0) ? 0.115f : 0.073f;
            hat(start, accent, step % 8 == 7, step % 2 ? 0.54f : -0.48f);
            if (step >= 8 && step % 2 == 1)
                hat(start + kStep * 0.5f, 0.038f, false, 0.16f);
        }
        kick(impact_ + 1.47, 0.52f);
        snare(impact_ + 1.44, 0.16f, 0.18f);
    }

    void writeTransitions() {
        // Logo impact：快速向下掃頻與高通噪聲 snap，而非直接使用取樣音檔。
        float phase = 0.0f, lowNoise = 0.0f;
        samples(impact_, 0.66, [&](std::size_t i, float t) {
            const float frequency = 43.0f + 178.0f * std::exp(-t * 8.5f);
            phase += static_cast<float>(kTwoPi) * frequency / static_cast<float>(kSampleRate);
            const float noise = noise_.next();
            lowNoise += 0.18f * (noise - lowNoise);
            const float attack = 1.0f - std::exp(-t * 820.0f);
            const float drop = std::sin(phase) * std::exp(-t * 8.8f) * 0.31f;
            const float snap = (noise - lowNoise) * std::exp(-t * 21.0f) * 0.31f;
            fx_.add(i, (drop + snap) * attack, 0.0f);
        });

        // 收尾前最後四個玻璃音，保留 E 平調式的 F#－G－B 色彩。
        constexpr std::array<int, 4> sparkle{78, 79, 83, 88};
        for (std::size_t i = 0; i < sparkle.size(); ++i)
            pluck(impact_ + 1.18 + i * 0.07, 0.23, sparkle[i], 0.055f,
                  -0.72f + static_cast<float>(i) * 0.48f, 16.0f);
    }

    static void pingPong(StereoTrack& track, int delay, float amount) {
        if (delay <= 0) return;
        for (std::size_t i = static_cast<std::size_t>(delay); i < track.left.size(); ++i) {
            const auto previous = i - static_cast<std::size_t>(delay);
            const float delayedLeft = track.left[previous];
            const float delayedRight = track.right[previous];
            track.left[i] += delayedRight * amount;
            track.right[i] += delayedLeft * amount;
        }
    }

    std::size_t frames_;
    double seconds_, impact_;
    StereoTrack lead_, counter_, bass_, chords_, drums_, fx_;
    Noise noise_;
    std::vector<double> kickTimes_;
};

}  // namespace

IntroAudioBuffer synthesizeIntroAudio(double seconds, double impactSeconds) {
    if (!std::isfinite(seconds) || !std::isfinite(impactSeconds) || seconds <= 0.0)
        return {};
    const auto frames = static_cast<std::size_t>(std::ceil(seconds * kSampleRate));
    IntroSynth synth(frames, seconds, std::clamp(impactSeconds, 0.0, seconds));
    return synth.render();
}
