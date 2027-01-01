// rl_compat.h 的實作：以 miniaudio + stb + zlib 提供 TUI 需要的 raylib 音訊/影像子集。
// 設計取捨：音樂與音效都「一次全解碼成 PCM」再交給 miniaudio 引擎播放，而非串流。
//  - 好處：seek 變成 O(1)（直接跳 PCM frame），徹底避開 MP3 無 seek table、
//    從頭掃描解碼造成的卡頓（原本得靠背景執行緒閃避）。
//  - 代價：整首歌的 PCM 佔記憶體（約 s16 立體聲 3 分鐘 ≈ 30MB），對桌機/叢集皆可接受。

#include "rl_compat.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <zlib.h>

#if defined(__APPLE__)
#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <mach/mach_time.h>
#endif

#include "miniaudio.h"
#include "time_stretch.h"
#include "stb_image.h"
#include "stb_image_resize2.h"
#include "stb_image_write.h"

// stb_vorbis：僅取用這個入口（實作在 vendor/impl_stb_vorbis.c）。
extern "C" int stb_vorbis_decode_filename(const char* filename, int* channels,
                                          int* sample_rate, short** output);

namespace {

ma_engine g_engine;
bool g_engineReady = false;
std::atomic<double> g_outputLatencyMs{30.0};  // 「觸發→發聲」延遲；音訊執行緒每個 block 更新

// PulseAudio ABI 最小複寫（miniaudio 的 pulse 具體型別僅存在於其實作區，
// 公開標頭的 device/context 裡只有 ma_proc/ma_ptr 欄位，故依官方 ABI 自行定義）
struct OkPaSampleSpec {
    int format;
    uint32_t rate;
    uint8_t channels;
};
struct OkPaBufferAttr {
    uint32_t maxlength, tlength, prebuf, minreq, fragsize;
};

unsigned bytesPerFrameFromPulse(int format, unsigned channels) {
    switch (format) {
        case 0: return 1 * channels;         // U8
        case 3: case 4: return 2 * channels;  // S16LE/S16BE
        case 5: case 6: return 4 * channels;  // FLOAT32LE/BE
        case 7: case 8: return 4 * channels;  // S32LE/S32BE
        case 9:
        case 10: return 3 * channels;  // S24LE/S24BE
        default: return 0;
    }
}

// 估算「引擎混音點 → 實際發聲」的延遲（ms，wall-clock 域）。
// 組成：miniaudio 內部 ring 隊列 + PulseAudio server buffer（讀回實際 tlength）
// + 一個 period 的驅動／硬體排程餘量。pa_stream_get_latency（官方全段估計）
// 未被 miniaudio 載入、且需要 mainloop 執行緒語境，無法借用 —— 殘差靠
// 結算畫面的 mean error 校準吸收。
// 僅在沒有平台時間戳可用時採用。
double estimatePipelineMs(ma_device* d) {
    if (d->sampleRate == 0) return 30.0;
    double ms = (double)d->playback.internalPeriodSizeInFrames * d->playback.internalPeriods /
                d->sampleRate * 1000.0;  // 內部 ring 隊列（引擎混音點 → 裝置寫入點）
    double tail = (double)d->playback.internalPeriodSizeInFrames / d->sampleRate * 1000.0;
#if defined(MA_SUPPORT_PULSEAUDIO) && !defined(MA_NO_PULSEAUDIO)
    ma_context* ctx = ma_device_get_context(d);
    if (ctx->backend == ma_backend_pulseaudio && d->pulse.pStreamPlayback != nullptr) {
        using GetAttrProc = const OkPaBufferAttr* (*)(void*);
        using GetSpecProc = const OkPaSampleSpec* (*)(void*);
        const auto getAttr = (GetAttrProc)ctx->pulse.pa_stream_get_buffer_attr;
        const auto getSpec = (GetSpecProc)ctx->pulse.pa_stream_get_sample_spec;
        if (getAttr != nullptr && getSpec != nullptr) {
            void* stream = d->pulse.pStreamPlayback;
            const OkPaBufferAttr* a = getAttr(stream);
            const OkPaSampleSpec* ss = getSpec(stream);
            if (a != nullptr && a->tlength != (uint32_t)-1 && ss != nullptr && ss->rate > 0) {
                const unsigned bpf = bytesPerFrameFromPulse(ss->format, ss->channels);
                if (bpf > 0)
                    tail += (double)a->tlength / bpf / ss->rate * 1000.0;  // server 端 buffer
            }
        }
    }
#endif
    return ms + tail;
}

// 一段已解碼、可播放的音訊：PCM 由本物件持有，audio_buffer 參照它、sound 掛在引擎上。
// 把 TimeStretch 包成 miniaudio 資料來源。全部在音訊執行緒讀取與尋址；其他執行緒只
// 透過 atomic 設定速度、讀取位置
struct StretchSource {
    ma_data_source_base base;  // 必須是第一個成員
    std::unique_ptr<TimeStretch> stretch;
    ma_uint32 sampleRate = 0, channels = 0;
    ma_uint64 frameCount = 0;
    std::atomic<double> speed{1.0};
    std::atomic<double> position{0.0};
};

StretchSource* stretchOf(ma_data_source* ds) { return static_cast<StretchSource*>(ds); }

const ma_data_source_vtable kStretchVtable = {
    [](ma_data_source* ds, void* out, ma_uint64 count, ma_uint64* read) -> ma_result {
        StretchSource* s = stretchOf(ds);
        s->stretch->setSpeed(s->speed);
        const std::size_t n =
            s->stretch->read(static_cast<std::int16_t*>(out), static_cast<std::size_t>(count));
        s->position = s->stretch->position();
        if (read) *read = n;
        return n == 0 ? MA_AT_END : MA_SUCCESS;
    },
    [](ma_data_source* ds, ma_uint64 frame) -> ma_result {
        StretchSource* s = stretchOf(ds);
        s->stretch->seek(static_cast<double>(frame));
        s->position = s->stretch->position();
        return MA_SUCCESS;
    },
    [](ma_data_source* ds, ma_format* format, ma_uint32* channels, ma_uint32* rate,
       ma_channel* map, size_t mapCap) -> ma_result {
        const StretchSource* s = stretchOf(ds);
        if (format) *format = ma_format_s16;
        if (channels) *channels = s->channels;
        if (rate) *rate = s->sampleRate;
        if (map) ma_channel_map_init_standard(ma_standard_channel_map_default, map, mapCap, s->channels);
        return MA_SUCCESS;
    },
    [](ma_data_source* ds, ma_uint64* cursor) -> ma_result {
        *cursor = static_cast<ma_uint64>(stretchOf(ds)->position.load());
        return MA_SUCCESS;
    },
    [](ma_data_source* ds, ma_uint64* length) -> ma_result {
        *length = stretchOf(ds)->frameCount;
        return MA_SUCCESS;
    },
    nullptr, 0};

struct Clip {
    std::vector<short> pcm;  // 交錯 s16
    ma_uint32 sampleRate = 0;
    ma_uint32 channels = 0;
    ma_uint64 frameCount = 0;
    ma_audio_buffer buffer{};
    std::unique_ptr<StretchSource> stretch;  // 音樂用；短音效直接播放 buffer
    ma_sound sound{};
    bool bufferOk = false;
    bool soundOk = false;
    float pitch = 1.0f;  // 歌曲時間相對實際時間的速度
};

// ---- 音訊時間軸 ----
// 音訊執行緒每混完一個 block，就記下「歌曲位置 ↔ 該位置從喇叭發出的時刻」；主執行緒
// 據此外插任意時刻的位置，不受 block 大小與回呼抖動影響。
using SteadyClock = std::chrono::steady_clock;

struct AudibleStamp {
    double posMs = 0.0;
    SteadyClock::time_point at{};
    double rate = 1.0;
    bool valid = false;
};

std::atomic_flag g_trackLock = ATOMIC_FLAG_INIT;  // 保護以下三項；音訊執行緒只 try，不等待
Clip* g_tracked = nullptr;
AudibleStamp g_stamp;
int g_skipBlocks = 0;  // 操作可能落在混音途中，那個 block 的對應關係不可信

struct TrackGuard {
    TrackGuard() {
        while (g_trackLock.test_and_set(std::memory_order_acquire)) {
        }
    }
    ~TrackGuard() { g_trackLock.clear(std::memory_order_release); }
};

void track(Clip* c) {
    TrackGuard lk;
    g_tracked = c;
    g_stamp.valid = false;
    g_skipBlocks = 1;
}

void untrack(Clip* c) {
    TrackGuard lk;
    if (g_tracked != c) return;
    g_tracked = nullptr;
    g_stamp.valid = false;
}

SteadyClock::duration msDuration(double ms) {
    return std::chrono::duration_cast<SteadyClock::duration>(
        std::chrono::duration<double, std::milli>(ms));
}

#if defined(__APPLE__)
std::atomic<double> g_hwLatencyMs{0.0};  // 裝置＋串流延遲（block 播出時刻之後的部分）
// 以下兩項只在音訊執行緒使用
SteadyClock::time_point g_blockAt{};  // 目前 block 首個 sample 送達硬體的時刻
ma_uint64 g_blockFrames = 0;          // 目前 block 已混出的 frames

OSStatus onRender(void*, AudioUnitRenderActionFlags* flags, const AudioTimeStamp* ts, UInt32,
                  UInt32, AudioBufferList*) {
    if (!(*flags & kAudioUnitRenderAction_PreRender)) return noErr;
    g_blockFrames = 0;
    if (!(ts->mFlags & kAudioTimeStampHostTimeValid)) {
        g_blockAt = {};
        return noErr;
    }
    const uint64_t now = mach_absolute_time();
    const auto steady = SteadyClock::now();
    const bool ahead = ts->mHostTime >= now;
    const auto ns = std::chrono::nanoseconds(
        AudioConvertHostTimeToNanos(ahead ? ts->mHostTime - now : now - ts->mHostTime));
    g_blockAt = ahead ? steady + ns : steady - ns;
    return noErr;
}

double queryHwLatencyMs(AudioObjectID dev, double sampleRate) {
    auto u32 = [](AudioObjectID obj, AudioObjectPropertySelector sel,
                  AudioObjectPropertyScope scope) -> double {
        UInt32 v = 0, size = sizeof(v);
        const AudioObjectPropertyAddress a{sel, scope, 0};
        return AudioObjectGetPropertyData(obj, &a, 0, nullptr, &size, &v) == noErr ? v : 0;
    };
    double frames = u32(dev, kAudioDevicePropertyLatency, kAudioObjectPropertyScopeOutput);
    AudioObjectID streams[8];
    UInt32 size = sizeof(streams);
    const AudioObjectPropertyAddress a{kAudioDevicePropertyStreams,
                                       kAudioObjectPropertyScopeOutput, 0};
    if (AudioObjectGetPropertyData(dev, &a, 0, nullptr, &size, streams) == noErr &&
        size >= sizeof(AudioObjectID))
        frames += u32(streams[0], kAudioStreamPropertyLatency, kAudioObjectPropertyScopeGlobal);
    return sampleRate > 0 ? frames / sampleRate * 1000.0 : 0.0;
}
#endif

// 裝置啟動或切換輸出（如接上藍牙耳機）後，重新掛上時間戳並查詢硬體延遲
void onDeviceNotification(const ma_device_notification* n) {
#if defined(__APPLE__)
    if (n->type != ma_device_notification_type_started &&
        n->type != ma_device_notification_type_rerouted)
        return;
    ma_device* d = n->pDevice;
    if (d->pContext->backend != ma_backend_coreaudio) return;
    const auto unit = static_cast<AudioUnit>(d->coreaudio.audioUnitPlayback);
    if (unit == nullptr) return;
    AudioUnitRemoveRenderNotify(unit, onRender, nullptr);  // 避免重複掛載
    AudioUnitAddRenderNotify(unit, onRender, nullptr);
    g_hwLatencyMs = queryHwLatencyMs(d->coreaudio.deviceObjectIDPlayback,
                                     d->playback.internalSampleRate);
#else
    (void)n;
#endif
}

// 引擎每混完一段輸出後於音訊執行緒呼叫
void onEngineProcess(void*, float*, ma_uint64 frames) {
    const auto now = SteadyClock::now();
    ma_device* d = ma_engine_get_device(&g_engine);
    const double sr = ma_engine_get_sample_rate(&g_engine);
    if (d == nullptr || sr <= 0.0) return;
    const double blockMs = frames / sr * 1000.0;

    SteadyClock::time_point endAt;  // 本段最後一個 sample 發聲的時刻
    bool stamped = false;
#if defined(__APPLE__)
    if (g_blockAt != SteadyClock::time_point{}) {
        g_blockFrames += frames;
        endAt = g_blockAt + msDuration(g_blockFrames / sr * 1000.0 + g_hwLatencyMs);
        stamped = true;
    }
#endif
    if (!stamped) endAt = now + msDuration(estimatePipelineMs(d));

    // 觸發點平均落在 block 中間，還要等半個 block 才輪到混音
    const double lat =
        std::chrono::duration<double, std::milli>(endAt - now).count() - blockMs * 0.5;
    const double prev = g_outputLatencyMs;
    g_outputLatencyMs = std::abs(lat - prev) > 20.0 ? lat : prev + (lat - prev) * 0.05;

    if (g_trackLock.test_and_set(std::memory_order_acquire)) return;
    if (g_tracked != nullptr) {
        if (g_skipBlocks > 0) {
            --g_skipBlocks;
        } else if (Clip* c = g_tracked; ma_sound_is_playing(&c->sound)) {
            ma_uint64 cursor = 0;
            ma_sound_get_cursor_in_pcm_frames(&c->sound, &cursor);
            // 引擎以固定大小預混，游標會超前已輸出的部分，需扣掉仍在快取中的 frames
            const double cachedMs =
                g_engine.nodeGraph.processingCacheFramesRemaining / sr * 1000.0;
            g_stamp.posMs = static_cast<double>(cursor) / c->sampleRate * 1000.0 -
                            cachedMs * c->pitch;
            g_stamp.at = endAt;
            g_stamp.rate = c->pitch;
            g_stamp.valid = true;
        } else {
            g_stamp.valid = false;  // 播完：位置不再推進
        }
    }
    g_trackLock.clear(std::memory_order_release);
}

std::string lowerExt(const std::string& path) {
    const auto dot = path.find_last_of('.');
    if (dot == std::string::npos) return "";
    std::string e = path.substr(dot + 1);
    for (char& c : e) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return e;
}

// 用 miniaudio 內建解碼器（wav/flac/mp3）把整檔讀成交錯 s16。
bool decodeWithMiniaudio(const char* path, std::vector<short>& out, ma_uint32& sr,
                         ma_uint32& ch) {
    ma_decoder_config cfg = ma_decoder_config_init(ma_format_s16, 0, 0);  // 0=沿用原生
    ma_decoder dec;
    if (ma_decoder_init_file(path, &cfg, &dec) != MA_SUCCESS) return false;
    sr = dec.outputSampleRate;
    ch = dec.outputChannels;

    out.clear();
    constexpr ma_uint64 kChunk = 8192;
    std::vector<short> tmp(kChunk * ch);
    for (;;) {
        ma_uint64 got = 0;
        if (ma_decoder_read_pcm_frames(&dec, tmp.data(), kChunk, &got) != MA_SUCCESS && got == 0)
            break;
        if (got == 0) break;
        out.insert(out.end(), tmp.begin(), tmp.begin() + got * ch);
        if (got < kChunk) break;
    }
    ma_decoder_uninit(&dec);
    return !out.empty();
}

// Ogg/Vorbis 交給 stb_vorbis 一次解碼。
bool decodeWithVorbis(const char* path, std::vector<short>& out, ma_uint32& sr, ma_uint32& ch) {
    int channels = 0, sampleRate = 0;
    short* data = nullptr;
    const int frames = stb_vorbis_decode_filename(path, &channels, &sampleRate, &data);
    if (frames <= 0 || data == nullptr) {
        std::free(data);
        return false;
    }
    sr = static_cast<ma_uint32>(sampleRate);
    ch = static_cast<ma_uint32>(channels);
    out.assign(data, data + static_cast<size_t>(frames) * channels);
    std::free(data);
    return true;
}

// 由已解碼 PCM 建立可播放 Clip（掛上引擎）。失敗回 nullptr。
Clip* makeClip(std::vector<short>&& pcm, ma_uint32 sr, ma_uint32 ch, bool music) {
    if (!g_engineReady || pcm.empty() || ch == 0) return nullptr;
    Clip* c = new Clip();
    c->pcm = std::move(pcm);
    c->sampleRate = sr;
    c->channels = ch;
    c->frameCount = c->pcm.size() / ch;

    ma_audio_buffer_config bcfg =
        ma_audio_buffer_config_init(ma_format_s16, ch, c->frameCount, c->pcm.data(), nullptr);
    bcfg.sampleRate = sr;
    if (ma_audio_buffer_init(&bcfg, &c->buffer) != MA_SUCCESS) {
        delete c;
        return nullptr;
    }
    c->bufferOk = true;

    ma_data_source* source = &c->buffer;
    if (music) {
        c->stretch = std::make_unique<StretchSource>();
        ma_data_source_config cfg = ma_data_source_config_init();
        cfg.vtable = &kStretchVtable;
        ma_data_source_init(&cfg, &c->stretch->base);
        c->stretch->stretch = std::make_unique<TimeStretch>(
            c->pcm.data(), static_cast<std::size_t>(c->frameCount), static_cast<int>(ch),
            static_cast<int>(sr));
        c->stretch->sampleRate = sr;
        c->stretch->channels = ch;
        c->stretch->frameCount = c->frameCount;
        source = c->stretch.get();
    }
    if (ma_sound_init_from_data_source(&g_engine, source, 0, nullptr, &c->sound) !=
        MA_SUCCESS) {
        ma_audio_buffer_uninit(&c->buffer);
        delete c;
        return nullptr;
    }
    c->soundOk = true;
    return c;
}

Clip* loadClip(const char* path, bool music) {
    std::vector<short> pcm;
    ma_uint32 sr = 0, ch = 0;
    const std::string ext = lowerExt(path);
    const bool ok = (ext == "ogg") ? decodeWithVorbis(path, pcm, sr, ch)
                                   : decodeWithMiniaudio(path, pcm, sr, ch);
    if (!ok) return nullptr;
    return makeClip(std::move(pcm), sr, ch, music);
}

void destroyClip(Clip* c) {
    if (!c) return;
    untrack(c);
    if (c->soundOk) ma_sound_uninit(&c->sound);
    if (c->stretch) ma_data_source_uninit(&c->stretch->base);
    if (c->bufferOk) ma_audio_buffer_uninit(&c->buffer);
    delete c;
}

Clip* clipOf(void* buffer) { return static_cast<Clip*>(buffer); }

}  // namespace

// ==== 音訊裝置 ====
void InitAudioDevice(void) {
    if (g_engineReady) return;
    ma_engine_config cfg = ma_engine_config_init();
    // 低延遲：5ms 更新期（同 osu!/Quaver 的 BASS 5-10ms 等級）。
    // 預設值在 PulseAudio 上會被擴成 ~19ms period × 4 period 的內部緩衝（實測），
    // 音樂與打擊聲從引擎送出的到實際發聲可達 ~30-45ms，聽節拍打會系統性偏晚；
    // 這裡的音樂全部預先解碼成 PCM，混音負載極輕，5ms 回呼頻率不成問題。
    cfg.periodSizeInFrames = 240;  // 5ms @48kHz（其他取樣率同樣是 ~5ms 等級）
    cfg.onProcess = onEngineProcess;
    cfg.notificationCallback = onDeviceNotification;
    if (ma_engine_init(&cfg, &g_engine) == MA_SUCCESS) g_engineReady = true;
}

void CloseAudioDevice(void) {
    if (!g_engineReady) return;
    ma_engine_uninit(&g_engine);
    g_engineReady = false;
}

bool IsAudioDeviceReady(void) { return g_engineReady; }

float GetAudioOutputLatencyMs(void) {
    return static_cast<float>(g_outputLatencyMs.load());
}

void SetTraceLogLevel(int) {}

// ==== 串流音樂 ====
Music LoadMusicStream(const char* fileName) {
    Music m{};
    m.stream.buffer = loadClip(fileName, true);
    return m;
}

void UnloadMusicStream(Music music) { destroyClip(clipOf(music.stream.buffer)); }

void PlayMusicStream(Music music) {
    if (Clip* c = clipOf(music.stream.buffer)) {
        ma_sound_start(&c->sound);
        track(c);
    }
}

void StopMusicStream(Music music) {
    if (Clip* c = clipOf(music.stream.buffer)) {
        ma_sound_stop(&c->sound);
        ma_sound_seek_to_pcm_frame(&c->sound, 0);  // raylib 的 Stop 會倒回開頭
    }
}

void PauseMusicStream(Music music) {
    if (Clip* c = clipOf(music.stream.buffer)) ma_sound_stop(&c->sound);
}

void ResumeMusicStream(Music music) { PlayMusicStream(music); }

void UpdateMusicStream(Music) {}  // 引擎自有執行緒，免手動補緩衝

void SeekMusicStream(Music music, float position) {
    if (Clip* c = clipOf(music.stream.buffer)) {
        const ma_uint64 frame = static_cast<ma_uint64>(std::max(0.0f, position) * c->sampleRate);
        ma_sound_seek_to_pcm_frame(&c->sound, frame);
        track(c);
    }
}

void SetMusicVolume(Music music, float volume) {
    if (Clip* c = clipOf(music.stream.buffer)) ma_sound_set_volume(&c->sound, volume);
}

void SetMusicRate(Music music, float rate, bool keepPitch) {
    if (Clip* c = clipOf(music.stream.buffer)) {
        ma_sound_set_pitch(&c->sound, keepPitch ? 1.0f : rate);
        c->stretch->speed = keepPitch ? rate : 1.0;
        c->pitch = rate;
    }
}

float GetMusicTimePlayed(Music music) {
    Clip* c = clipOf(music.stream.buffer);
    if (!c) return 0.0f;
    float cursor = 0.0f;
    ma_sound_get_cursor_in_seconds(&c->sound, &cursor);
    return cursor;
}

std::optional<double> GetMusicAudibleMs(Music music, SteadyClock::time_point t) {
    AudibleStamp s;
    {
        TrackGuard lk;
        if (g_tracked == nullptr || g_tracked != clipOf(music.stream.buffer)) return {};
        s = g_stamp;
    }
    const double ms = std::chrono::duration<double, std::milli>(t - s.at).count();
    if (!s.valid || ms > 200.0) return {};  // 裝置停擺時不外插過久的資料
    return s.posMs + ms * s.rate;
}

float GetMusicTimeLength(Music music) {
    Clip* c = clipOf(music.stream.buffer);
    if (!c || c->sampleRate == 0) return 0.0f;
    return static_cast<float>(static_cast<double>(c->frameCount) / c->sampleRate);
}

// ==== 短音效 ====
Sound LoadSound(const char* fileName) {
    Sound s{};
    s.stream.buffer = loadClip(fileName, false);
    return s;
}

Sound LoadSoundFromWave(Wave wave) {
    Sound s{};
    if (wave.data == nullptr || wave.channels == 0) return s;
    const short* src = static_cast<const short*>(wave.data);
    std::vector<short> pcm(src, src + static_cast<size_t>(wave.frameCount) * wave.channels);
    s.stream.buffer = makeClip(std::move(pcm), wave.sampleRate, wave.channels, false);
    return s;
}

void UnloadSound(Sound sound) { destroyClip(clipOf(sound.stream.buffer)); }

void PlaySound(Sound sound) {
    if (Clip* c = clipOf(sound.stream.buffer)) {
        ma_sound_seek_to_pcm_frame(&c->sound, 0);  // 每次從頭觸發（單聲道，與 raylib 預設一致）
        ma_sound_start(&c->sound);
    }
}

void StopSound(Sound sound) {
    if (Clip* c = clipOf(sound.stream.buffer)) {
        ma_sound_stop(&c->sound);
        ma_sound_seek_to_pcm_frame(&c->sound, 0);
    }
}

void SetSoundVolume(Sound sound, float volume) {
    if (Clip* c = clipOf(sound.stream.buffer)) ma_sound_set_volume(&c->sound, volume);
}

void UnloadWave(Wave wave) { std::free(wave.data); }

// ==== 影像（純 CPU）====
namespace {
constexpr int kRGBA = 4;

inline void blendPixel(unsigned char* px, Color color) {
    const float a = color.a / 255.0f;
    px[0] = static_cast<unsigned char>(color.r * a + px[0] * (1.0f - a));
    px[1] = static_cast<unsigned char>(color.g * a + px[1] * (1.0f - a));
    px[2] = static_cast<unsigned char>(color.b * a + px[2] * (1.0f - a));
    px[3] = static_cast<unsigned char>(color.a + px[3] * (1.0f - a));
}
}  // namespace

Image LoadImage(const char* fileName) {
    Image im{};
    int w = 0, h = 0, comp = 0;
    unsigned char* data = stbi_load(fileName, &w, &h, &comp, kRGBA);  // 一律轉 RGBA
    if (!data) return im;  // data == nullptr 代表載入失敗
    im.data = data;
    im.width = w;
    im.height = h;
    im.mipmaps = 1;
    im.format = kRGBA;
    return im;
}

Image GenImageColor(int width, int height, Color color) {
    Image im{};
    if (width <= 0 || height <= 0) return im;
    auto* data = static_cast<unsigned char*>(
        std::malloc(static_cast<size_t>(width) * height * kRGBA));
    if (!data) return im;
    for (size_t i = 0; i < static_cast<size_t>(width) * height; ++i) {
        data[i * kRGBA + 0] = color.r;
        data[i * kRGBA + 1] = color.g;
        data[i * kRGBA + 2] = color.b;
        data[i * kRGBA + 3] = color.a;
    }
    im.data = data;
    im.width = width;
    im.height = height;
    im.mipmaps = 1;
    im.format = kRGBA;
    return im;
}

void ImageDrawCircle(Image* dst, int centerX, int centerY, int radius, Color color) {
    if (!dst || !dst->data || radius <= 0) return;
    auto* px = static_cast<unsigned char*>(dst->data);
    const int r2 = radius * radius;
    const int x0 = std::max(0, centerX - radius), x1 = std::min(dst->width - 1, centerX + radius);
    const int y0 = std::max(0, centerY - radius), y1 = std::min(dst->height - 1, centerY + radius);
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            const int dx = x - centerX, dy = y - centerY;
            if (dx * dx + dy * dy <= r2)
                blendPixel(px + (static_cast<size_t>(y) * dst->width + x) * kRGBA, color);
        }
    }
}

void ImageResize(Image* image, int newWidth, int newHeight) {
    if (!image || !image->data || newWidth <= 0 || newHeight <= 0) return;
    unsigned char* out = stbir_resize_uint8_srgb(
        static_cast<const unsigned char*>(image->data), image->width, image->height, 0, nullptr,
        newWidth, newHeight, 0, STBIR_RGBA);
    if (!out) return;
    std::free(image->data);
    image->data = out;
    image->width = newWidth;
    image->height = newHeight;
}

namespace {

void appendPngU32(std::vector<unsigned char>& out, uint32_t value) {
    out.push_back(static_cast<unsigned char>(value >> 24));
    out.push_back(static_cast<unsigned char>(value >> 16));
    out.push_back(static_cast<unsigned char>(value >> 8));
    out.push_back(static_cast<unsigned char>(value));
}

void appendPngChunk(std::vector<unsigned char>& out, const char type[4],
                    const unsigned char* data, std::size_t size) {
    appendPngU32(out, static_cast<uint32_t>(size));
    const std::size_t crcStart = out.size();
    out.insert(out.end(), type, type + 4);
    if (size > 0) out.insert(out.end(), data, data + size);
    appendPngU32(out, static_cast<uint32_t>(
                          crc32(0, out.data() + crcStart, out.size() - crcStart)));
}

}  // namespace

unsigned char* ExportImageToMemory(Image image, const char* fileType, int* fileSize,
                                   int compressionLevel) {
    if (fileSize) *fileSize = 0;
    if (!image.data || image.width <= 0 || image.height <= 0) return nullptr;
    (void)fileType;  // TUI 只匯出 PNG

    // stb 的內建 deflate 在 4K 動畫每幀需約 300ms，且 quality < 5 會被強制改回 5。
    // 直接使用 zlib 最快等級；filter 0 保留 Sprite/Logo 的銳利像素，也避開逐列試五種 filter。
    const std::size_t rowSize = static_cast<std::size_t>(image.width) * kRGBA;
    std::vector<unsigned char> filtered((rowSize + 1) * image.height);
    const auto* pixels = static_cast<const unsigned char*>(image.data);
    for (int y = 0; y < image.height; ++y) {
        unsigned char* row = filtered.data() + static_cast<std::size_t>(y) * (rowSize + 1);
        row[0] = 0;
        std::memcpy(row + 1, pixels + static_cast<std::size_t>(y) * rowSize, rowSize);
    }

    uLongf compressedSize = compressBound(static_cast<uLong>(filtered.size()));
    std::vector<unsigned char> compressed(compressedSize);
    const int status = compress2(compressed.data(), &compressedSize, filtered.data(),
                                 static_cast<uLong>(filtered.size()),
                                 std::clamp(compressionLevel, 0, 9));
    if (status != Z_OK) return nullptr;

    std::vector<unsigned char> png;
    png.reserve(compressedSize + 128);
    constexpr unsigned char signature[] = {137, 80, 78, 71, 13, 10, 26, 10};
    png.insert(png.end(), std::begin(signature), std::end(signature));
    const uint32_t width = static_cast<uint32_t>(image.width);
    const uint32_t height = static_cast<uint32_t>(image.height);
    unsigned char ihdr[13] = {
        static_cast<unsigned char>(width >> 24), static_cast<unsigned char>(width >> 16),
        static_cast<unsigned char>(width >> 8), static_cast<unsigned char>(width),
        static_cast<unsigned char>(height >> 24), static_cast<unsigned char>(height >> 16),
        static_cast<unsigned char>(height >> 8), static_cast<unsigned char>(height),
        8, 6, 0, 0, 0,  // 8-bit RGBA、無交錯
    };
    appendPngChunk(png, "IHDR", ihdr, sizeof(ihdr));
    appendPngChunk(png, "IDAT", compressed.data(), compressedSize);
    appendPngChunk(png, "IEND", nullptr, 0);

    auto* out = static_cast<unsigned char*>(std::malloc(png.size()));
    if (!out) return nullptr;
    std::memcpy(out, png.data(), png.size());
    if (fileSize) *fileSize = static_cast<int>(png.size());
    return out;
}

void UnloadImage(Image image) { std::free(image.data); }

void MemFree(void* ptr) { std::free(ptr); }
