#include "map_preview.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "note_renderer.h"
#include "play.h"
#include "strutil.h"

using tui::kKittyClearPlacements;
using tui::kKittyDeleteAll;

namespace {

constexpr double kFadeSec = 0.18;  // 自動命中閃光漸淡秒數（同遊玩閃光）

}  // namespace

void MapPreview::open(Terminal& term) {
    active_ = true;
    time_ = -1.0;       // 首幀再依音訊位置初始化
    lastAudio_ = -1.0;  // 避免上一首的位置誤判為繞回
    flash_.fill(Clock::time_point{});
    term.write(kKittyDeleteAll);  // 預覽佔全畫面：封面/背景/軌道圓全部重來
    placements_ = {};
    sprites_.reset();
    bgFor_ = -1;
}

void MapPreview::close(Terminal& term) {
    active_ = false;
    // 清掉背景圖／圓形音符的放置（圖片資料保留，封面之後正常重載）
    term.write(kKittyClearPlacements);
    placements_ = {};
}

void MapPreview::seek(double deltaMs, Music* music) {
    if (music != nullptr) {
        const double len = GetMusicTimeLength(*music) * 1000.0;
        time_ = std::clamp(GetMusicTimePlayed(*music) * 1000.0 + deltaMs, 0.0,
                           std::max(0.0, len - 50.0));
        SeekMusicStream(*music, static_cast<float>(time_ / 1000.0));
    } else if (endMs_ > 0.0) {
        time_ = std::clamp(time_ + deltaMs, 0.0, endMs_);
    }
}

void MapPreview::frame(Terminal& term, PixelCanvas& canvas, Loader& loader, const Target& target,
                       const Settings& settings, const Mods& mods, Clock::time_point now,
                       double frameDtMs) {
    if (target.info != nullptr && builtFor_ != target.entry) {  // 換圖（或摘要補齊）
        builtFor_ = target.entry;
        buildDensity(*target.info, term.cols());
    }
    const double audioPos =
        target.music != nullptr ? GetMusicAudibleMs(*target.music, now).value_or(-1.0) : -1.0;
    advance(audioPos, frameDtMs, mods.rate());
    updateBackground(term, loader, target);
    if (settings.noteShape == 2 && target.info != nullptr) {
        const int keyCount = std::clamp(target.info->info.keyCount, kMinKeys, kMaxKeys);
        if (sprites_.prepare(term, keyCount, laneCellsFor(term.cols(), keyCount, settings)))
            placements_.invalidate();
    }
    if (!term.ready()) return;
    canvas.clear();
    draw(canvas, target, settings, mods, now);
    prevTime_ = time_;
    canvas.flush(out_, placements_.finish());
    term.write(out_);
}

void MapPreview::buildDensity(const MenuInfo& info, int cols) {
    endMs_ = 0.0;
    for (const ManiaNote& n : info.notes)
        endMs_ = std::max(endMs_,
                           static_cast<double>(std::max(n.startTime, n.endTime)));
    const int bins = std::clamp(cols - 4, 20, 160);
    density_.assign(bins, 0);
    if (endMs_ > 0.0)
        for (const ManiaNote& n : info.notes)
            ++density_[std::clamp(
                static_cast<int>(n.startTime / endMs_ * (bins - 1)), 0, bins - 1)];
}

// 平滑播放頭：跟隨副歌試聽（含繞回）；無音檔時自走整圖循環
void MapPreview::advance(double audioPosMs, double frameDtMs, double rate) {
    if (time_ < 0.0) {
        time_ = (audioPosMs >= 0.0) ? audioPosMs : 0.0;
    } else if (audioPosMs >= 0.0) {
        if (lastAudio_ >= 0.0 && audioPosMs < lastAudio_ - 500.0)
            time_ = audioPosMs;  // 試聽繞回副歌起點
        else {
            time_ += frameDtMs * rate;  // 微幅變速貼齊；明顯失準（seek/卡頓）才硬對齊
            const double err = audioPosMs - time_;
            time_ = std::abs(err) > 50.0 ? audioPosMs
                                          : time_ + SongClock::slew(err, frameDtMs);
        }
    } else {
        time_ += frameDtMs * rate;
        if (endMs_ > 0.0 && time_ > endMs_ + 1500.0 * rate) time_ = 0.0;
    }
    lastAudio_ = audioPosMs;
}

// 譜面背景圖：於背景執行緒建構傳輸序列（同遊玩的調暗/縮小）
void MapPreview::updateBackground(Terminal& term, Loader& loader, const Target& target) {
    if (target.info && target.entry != bgFor_ && target.entry != bgLoadingFor_ &&
        !bgLoad_.valid()) {
        fs::path bg;
        if (!target.info->info.backgroundFilename.empty()) {
            const fs::path p =
                target.path.parent_path() / target.info->info.backgroundFilename;
            std::error_code ec;
            if (fs::exists(p, ec)) bg = p;
        }
        bgLoadingFor_ = target.entry;
        const int sel = target.entry;
        bgLoad_ = loader.submit([bg, sel] {
            BgLoad r;
            r.entry = sel;
            if (!bg.empty()) r.seq = transmitBackground(bg, r.w, r.h);
            return r;
        });
    }
    if (bgLoad_.valid() &&
        bgLoad_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        const BgLoad r = bgLoad_.get();
        bgLoadingFor_ = -1;
        if (r.entry == target.entry) {  // 只傳輸（a=t），放置每幀重建
            if (!r.seq.empty()) {
                term.write(r.seq);
                placements_.invalidate();
                bgW_ = r.w;
                bgH_ = r.h;
            } else {
                bgW_ = 0;  // 無背景或解碼失敗：記住避免重試
            }
            bgFor_ = r.entry;
        }
    }
}

// 版面與音符樣式皆對齊實際遊玩（laneCells 公式、捲動速度、軌道中央暗色 combo 大字）
void MapPreview::draw(PixelCanvas& canvas, const Target& target, const Settings& settings,
                      const Mods& mods, Clock::time_point now) {
    const MenuInfo* info = target.info;
    const double approachMs = kBaseApproachMs / settings.scrollSpeed;
    const int bgW = bgFor_ == target.entry ? bgW_ : 0;
    const int cols = canvas.cols();
    const int rows = canvas.rows();
    canvas.putText(2, 0, "MAP PREVIEW", kGold);
    canvas.putText(14, 0, strutil::ellipsizeDisplay(target.label, std::max(0, cols - 16)), kGray);
    const std::string help = "f1/p/esc close   up/down map   left/right seek 5s";
    canvas.putText(2, 1, help, kGray);
    if (const std::string label = mods.label(); !label.empty())
        canvas.putText(2 + (int)help.size() + 3, 1, "MODS " + label, kGold);

    if (info == nullptr || info->notes.empty()) {
        const char* msg = (info == nullptr) ? "analyzing map..." : "no notes";
        canvas.putText(cols / 2 - (int)std::strlen(msg) / 2, rows / 2, msg, kGray);
        return;
    }
    const int keyCount = std::clamp(info->info.keyCount, kMinKeys, kMaxKeys);
    const int laneCells = laneCellsFor(cols, keyCount, settings);
    const int playCells = laneCells * keyCount;
    const int originCol = (cols - playCells) / 2;
    const int judgePxY = judgeRowFor(rows - 3, settings) * 8;
    const double pxPerMs = judgePxY / approachMs;

    // 自動命中閃光（恆 Perfect）：判定線上方依判定著色、淡出的亮塊（每軌獨立）
    for (int c = 0; c < keyCount; ++c) {
        const double dt = std::chrono::duration<double>(now - flash_[c]).count();
        if (dt < 0.0 || dt >= kFadeSec) continue;
        const float a = static_cast<float>(1.0 - dt / kFadeSec);
        const int cx0 = originCol + c * laneCells;
        canvas.fillRect(cx0, judgePxY - 10, cx0 + laneCells - 1, judgePxY - 2,
                        fadeToBg(judgeRgb(Judgment::Perfect), a));
    }
    // 判定線（3 像素粗）
    canvas.fillRect(originCol, judgePxY - 1, originCol + playCells - 1, judgePxY + 1, kWhite);

    placeBackground(placements_, cols, rows, originCol, playCells, bgW, bgH_);

    // Combo（自動全中）：頭＋長押尾各算一個判定單位（同 PlaySession 的計法），
    // 以遊玩同款的暗色大字畫在軌道中央、音符下層
    const auto& notes = info->notes;
    // 圖片圓會從上緣逐步露出，要早一個半徑開始放
    const double enterMs = (settings.noteShape == 2) ? sprites_.radiusPx() / pxPerMs : 0.0;
    int combo = 0;
    for (const ManiaNote& n : notes) {
        if (n.startTime <= time_) ++combo;
        if (n.endTime > 0 && n.endTime <= time_) ++combo;
    }
    if (combo > 0)
        drawBigDigits(canvas, combo, originCol + playCells / 2, judgePxY / 2, kComboDim);

    info->scroll.viewAt(time_, views_);
    const NoteRenderer renderer{canvas,   sprites_,   placements_, originCol, laneCells,
                                keyCount, judgePxY, settings.noteShape, settings.noteScale,
                                mods.hidden ? hiddenClipPx(judgePxY) : canvas.pxH()};
    // 音符（樣式跟隨設定的 noteShape/noteScale，與遊玩渲染相同）：已越線的視為命中不畫；
    // 長押按住時頭貼判定線。頭/尾在本幀越線 → 記閃光
    for (std::size_t i = 0; i < notes.size(); ++i) {
        const ManiaNote& n = notes[i];
        const int last = (n.endTime > 0) ? n.endTime : n.startTime;
        if (last < time_) continue;
        const ScrollField::View& view = views_[static_cast<std::size_t>(info->scroll.groupOf(n))];
        const double head = view.distance(info->positions.head[i]);
        const double tail = view.distance(info->positions.tail[i]);
        if (std::min(head, tail) > approachMs + enterMs) continue;
        const bool holding = n.endTime > 0 && time_ >= n.startTime;
        renderer.draw(n.column, n.endTime > 0,
                      holding ? judgePxY : judgePxY - head * pxPerMs,
                      judgePxY - tail * pxPerMs, static_cast<int>(i) + 1);
        if ((n.startTime > prevTime_ && n.startTime <= time_) ||
            (n.endTime > 0 && n.endTime > prevTime_ && n.endTime <= time_))
            flash_[n.column] = now;
    }
    drawTimeline(canvas);
}

void MapPreview::drawTimeline(PixelCanvas& canvas) const {
    const int cols = canvas.cols();
    const int rows = canvas.rows();
    // 時間標籤 + 全圖音符密度（最底列）：密度長條 + 播放位置游標，兼作 seek 進度條
    char tbuf[40];
    const int curS = static_cast<int>(std::max(0.0, time_) / 1000.0);
    const int totS = static_cast<int>(endMs_ / 1000.0);
    std::snprintf(tbuf, sizeof(tbuf), "%d:%02d / %d:%02d", curS / 60, curS % 60, totS / 60,
                  totS % 60);
    canvas.putText(2, rows - 2, tbuf, kGray);
    canvas.putText(cols / 2 - 4, rows - 2, "autoplay", kGold);
    const int bins = static_cast<int>(density_.size());
    if (bins > 0 && endMs_ > 0.0) {
        int peak = 1;
        for (int v : density_) peak = std::max(peak, v);
        const int gx = 2;
        const int gw = cols - 4;
        const int gy = (rows - 1) * 8 + 1;  // 圖頂像素
        constexpr int gh = 5;               // 圖高（像素）
        for (int i = 0; i < bins; ++i) {
            if (density_[i] == 0) continue;
            const int x0 = gx + i * gw / bins;
            const int x1 = gx + (i + 1) * gw / bins - 1;
            const double v = static_cast<double>(density_[i]) / peak;
            const int h = std::max(1, static_cast<int>(std::lround(v * (gh - 1))));
            canvas.fillRect(x0, gy + gh - h, x1, gy + gh - 1,
                            fadeToBg(kSky, 0.35f + 0.65f * static_cast<float>(v)));
        }
        canvas.fillRect(gx, gy + gh, gx + gw - 1, gy + gh, kScrollTrack);  // 底線
        const int xc =
            gx + static_cast<int>(std::clamp(time_ / endMs_, 0.0, 1.0) * (gw - 2));
        canvas.fillRect(xc, gy, xc + 1, gy + gh, kWhite);  // 播放游標
    }
}
