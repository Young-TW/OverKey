#include "menu.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <future>
#include <optional>
#include <string>

#include "fps_meter.h"
#include "frame_pacer.h"
#include "graphics.h"
#include "help_screen.h"
#include "loader.h"
#include "map_preview.h"
#include "menu_info.h"
#include "metric_worker.h"
#include "raii.h"
#include "search.h"
#include "strutil.h"

using tui::kKeyDown;
using tui::kKeyF1;
using tui::kKeyLeft;
using tui::kKeyRight;
using tui::kKeyUp;
using tui::kKittyDeleteAll;

namespace {

// 背景載入的試聽（已在背景 Play+Seek 到副歌點，避免主執行緒 MP3 seek 卡頓）
struct PreviewLoad {
    Music music{};
    double start = 0.0;
};

// 背景建構封面圖片序列的結果
struct CoverResult {
    std::string seq;
    int rows = 0;
    int cols = 0;     // 實際放置寬（格，等比 fit 後）
    int leftCol = 0;  // 置中後的左緣（0-based）
    fs::path path;
    int termCols = 0, termRows = 0;  // 版面計算當時的終端尺寸
};

int presentKeyCounts(const std::vector<Entry>& entries) {
    int mask = 0;
    for (const Entry& e : entries) mask |= 1 << e.keyCount;
    return mask;
}

}  // namespace

int runMenu(Terminal& term, std::vector<Entry>& entries, int& selected,
            const Settings& settings, const Mods& mods, ScoreBook& scores,
            MapImporter& importer, const fs::path& mapsDir, SongListView& view,
            MenuCache& cache, Favorites& favorites, const Collections& collections) {
    PixelCanvas canvas(term.cols(), term.rows());
    std::string out;
    Loader loader;  // 常駐背景載入執行緒
    std::optional<MenuInfo> info;
    int infoFor = -1;
    std::future<MenuInfo> infoLoad;  // 背景解析中的摘要（含難度）
    int infoLoadFor = -1;

    std::optional<MusicRes> preview;      // hover 副歌試聽
    fs::path previewPath;                 // 正在播放的音訊檔（空＝無）
    std::future<PreviewLoad> pendingLoad; // 背景載入（含 Play+Seek）
    fs::path pendingPath;
    auto selChangedAt = Clock::now();
    auto resizedAt = Clock::time_point{};
    double previewStart = 0.0;
    int lastSel = selected;
    auto prev = Clock::now();
    FpsMeter fps;

    fs::path coverPath;   // 已顯示的封面檔（空＝無）
    int coverRows = 0;    // 封面佔用列數
    std::future<CoverResult> coverLoad;  // 背景解碼中的封面
    fs::path coverPending;
    const int coverRow = 5;                     // 面板起始列（1-based；避開第 4 列的鍵數篩選指示）

    MapPreview mapPreview;
    SongList list{entries, selected, view, scores, favorites, collections, mods.scoreGroup()};
    bool searching = false;  // 正在輸入搜尋文字（/ 進入、Esc 清除）
    MetricWorker metrics;

    // 離開選單：排序狀態與已算好的指標寫回磁碟快取（無變更時 save 為 no-op）
    auto leave = [&](int r) {
        cache.setSort(static_cast<int>(view.sortKey), view.sortAsc);
        cache.save();
        if (!coverPath.empty()) term.write(kKittyDeleteAll);
        return r;
    };

    auto forgetCover = [&] {  // 圖片已從終端機刪除；之後依目前版面重新載入
        coverPath.clear();
        coverRows = 0;
        canvas.setReserved(0, 0, -1, -1);
    };
    auto previewMusic = [&]() -> Music* {
        return preview && preview->valid() ? &preview->get() : nullptr;
    };

    const RealtimeScope realtime{kMenuPeriod};
    FramePacer pacer{kMenuPeriod};
    while (true) {
        const auto frameStart = Clock::now();
        const double frameDtMs =
            std::chrono::duration<double, std::milli>(frameStart - prev).count();
        prev = frameStart;

        term.refreshSize();
        if (canvas.cols() != term.cols() || canvas.rows() != term.rows()) {
            canvas.resize(term.cols(), term.rows());
            mapPreview.invalidate();
            // 封面位置與大小取決於終端尺寸：先移除，尺寸穩定後依新版面重放
            resizedAt = frameStart;
            if (!coverPath.empty()) term.write(kKittyDeleteAll);
            forgetCover();
        }
        const int coverCol = term.cols() / 2 + 2;  // 面板起始欄（1-based）

        ingestNewMaps(importer, mapsDir, entries, selected,
                      cache, scores);  // 背景解壓的新譜面即時進清單
        list.refresh();

        for (const KeyEvent& e : term.poll()) {
            if (e.type != KeyEvent::Press) continue;
            if (e.code == 3) return leave(kMenuQuit);  // Ctrl-C 任何狀態都離開
            if (searching) {  // 搜尋輸入模式：字元優先，命令鍵讓位
                if (e.code == 27) {  // Esc：清掉搜尋（再按一次才離開選單）
                    searching = false;
                    if (!list.query.empty()) {
                        list.query.clear();
                        list.markDirty();
                    }
                    continue;
                }
                if (e.code == 13) {  // Enter 直接遊玩目前選取
                    if (!list.empty()) return leave(selected);
                    continue;
                }
                if (e.code == kKeyUp) { list.step(-1); continue; }
                if (e.code == kKeyDown) { list.step(1); continue; }
                if (e.code == 127 || e.code == 8) {  // Backspace 刪一個字
                    if (!list.query.empty()) {
                        strutil::popUtf8(list.query);
                        list.markDirty();
                    }
                    continue;
                }
                // 可列印字元與 unicode codepoint（kitty CSI-u）；排除 PUA 功能鍵
                const int ch = e.text();
                if (ch >= 32 && !(ch >= 0xD800 && ch <= 0xF8FF) && ch <= 0x10FFFF) {
                    strutil::appendUtf8(list.query, static_cast<uint32_t>(ch));
                    list.markDirty();
                }
                continue;
            }
            if (mapPreview.active()) {  // 預覽模式：攔截輸入（只留換圖與 seek）
                if (e.code == kKeyF1 || e.code == 'p' || e.code == 27 || e.code == 'q')
                    mapPreview.close(term);
                if (e.code == 'j' || e.code == kKeyDown) list.step(1);
                if (e.code == 'k' || e.code == kKeyUp) list.step(-1);
                if (e.code == kKeyLeft) mapPreview.seek(-5000.0, previewMusic());
                if (e.code == kKeyRight) mapPreview.seek(5000.0, previewMusic());
                continue;
            }
            if (e.text() == '?') {  // 完整按鍵表；封面會蓋住文字，先移除（回來後正常重載）
                if (!coverPath.empty()) term.write(kKittyDeleteAll);
                forgetCover();
                runHelp(term);
                canvas.forceRedraw();
                prev = Clock::now();
                break;
            }
            if (e.text() == '/') { searching = true; continue; }
            if (e.text() == 's' || e.text() == 'S') {  // s 換排序鍵；S（Shift+s）反轉方向
                if (e.text() == 's') view.sortKey = nextSortKey(view.sortKey);
                else view.sortAsc = !view.sortAsc;
                list.markDirty();
                continue;
            }
            if (e.code == 27 || e.code == 'q') return leave(kMenuQuit);
            if (e.code == 9) return leave(kMenuSettings);  // Tab
            if (e.code == 'm') return leave(kMenuMods);
            if (e.code == 't') return leave(kMenuStats);
            if (e.code == 'c') return leave(kMenuCollections);
            if (e.code == 'i') return leave(kMenuForeign);
            if (e.code >= '0' && e.code <= '9') {  // 數字鍵切換鍵數篩選，0 = 10K
                view.keyFilter = toggleKeyFilter(
                    view.keyFilter, e.code == '0' ? 10 : e.code - '0', presentKeyCounts(entries));
                list.markDirty();
                continue;
            }
            if ((e.code == kKeyF1 || e.code == 'p') && !list.empty()) {
                // 譜面預覽（Quaver 式自動播放）；無 F 鍵的鍵盤可用 p
                mapPreview.open(term);
                forgetCover();
                continue;
            }
            if (e.text() == 'F') {
                view.favoritesOnly = !view.favoritesOnly;
                list.markDirty();
                continue;
            }
            if (list.empty()) continue;
            if (e.code == 'f') {
                favorites.toggle(entries[selected].hash);
                if (view.favoritesOnly) list.markDirty();
                continue;
            }
            if (e.code == 'j' || e.code == kKeyDown) list.step(1);
            if (e.code == 'k' || e.code == kKeyUp) list.step(-1);
            if (e.code == 'r' && scores.best(entries[selected].hash, mods.scoreGroup()).valid)
                return leave(kMenuResult);  // 回放歷史最佳結算
            if (e.code == 'x') return leave(kMenuPractice);
            if (e.code == 'h' && !scores.history(entries[selected].hash).empty())
                return leave(kMenuHistory);
            if (e.code == 13 || e.code == 32) return leave(selected);
        }
        list.refresh();

        if (metrics.update(entries, cache) &&
            (sortNeedsInfo(view.sortKey) || sortNeedsDiff(view.sortKey) ||
             SearchQuery{list.query}.usesMetrics()))
            list.markDirty();

        if (selected != lastSel) {  // 換選取：重啟防抖（先不停試聽）
            lastSel = selected;
            selChangedAt = Clock::now();
            cache.setSelected(entries[selected].path.string());  // 只標 dirty，leave() 才寫碟
        }

        // 譜面摘要於背景執行緒解析；停穩 80ms 才啟動，避免連續捲動時每步都生執行緒
        const double sinceChange =
            std::chrono::duration<double>(Clock::now() - selChangedAt).count();
        if (!list.empty() && selected != infoFor && selected != infoLoadFor &&
            !infoLoad.valid() && sinceChange > 0.08) {
            infoLoadFor = selected;
            infoLoad = loader.submit([p = entries[selected].path, mods, sv = settings.scrollVelocity] {
                return loadMenuInfo(p, mods, sv);
            });
        }
        if (infoLoad.valid() &&
            infoLoad.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            info = infoLoad.get();
            infoFor = infoLoadFor;
        }
        const bool infoReady = !list.empty() && info.has_value() && infoFor == selected;

        // 副歌試聽：停穩後於背景執行緒載入音檔（避免讀檔阻塞主迴圈導致舊試聽破音）
        const bool settled =
            infoReady &&
            std::chrono::duration<double>(Clock::now() - selChangedAt).count() > 0.25;
        if (settled) {
            fs::path desired;
            if (!info->info.audioFilename.empty())
                desired = entries[selected].path.parent_path() / info->info.audioFilename;
            if (desired.empty()) {  // 無音檔 → 停播
                preview.reset();
                previewPath.clear();
            } else if (desired != previewPath && desired != pendingPath && !pendingLoad.valid()) {
                pendingPath = desired;
                pendingLoad = loader.submit(
                    [p = desired.string(), pv = info->info.previewTimeMs,
                     vol = settings.musicVolume, rate = mods.rate(),
                     keepPitch = settings.keepPitch] {
                        PreviewLoad pl;
                        pl.music = LoadMusicStream(p.c_str());
                        if (pl.music.stream.buffer) {  // 慢速的 seek 也在背景做，避免卡主迴圈
                            SetMusicVolume(pl.music, vol);
                            SetMusicRate(pl.music, static_cast<float>(rate), keepPitch);
                            PlayMusicStream(pl.music);
                            pl.start = pv >= 0 ? pv / 1000.0 : GetMusicTimeLength(pl.music) * 0.4;
                            SeekMusicStream(pl.music, (float)pl.start);
                        }
                        return pl;
                    });
            }
        }
        // 背景載入完成（已 Play+Seek）→ 瞬間交接（舊的丟背景卸載）
        if (pendingLoad.valid() &&
            pendingLoad.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            PreviewLoad pl = pendingLoad.get();
            fs::path curDesired;
            if (settled && info && !info->info.audioFilename.empty())
                curDesired = entries[selected].path.parent_path() / info->info.audioFilename;
            if (pl.music.stream.buffer && pendingPath == curDesired) {
                Music old = preview ? preview->release() : Music{};
                preview.emplace(pl.music);  // 已在背景播放並定位到副歌點
                previewPath = pendingPath;
                previewStart = pl.start;
                if (old.stream.buffer) loader.post([old] { UnloadMusicStream(old); });
            } else if (pl.music.stream.buffer) {
                loader.post([m = pl.music] { UnloadMusicStream(m); });  // 已過期
            }
            pendingPath.clear();
        }
        if (preview && preview->valid()) {
            UpdateMusicStream(preview->get());
            if (GetMusicTimePlayed(preview->get()) >=
                GetMusicTimeLength(preview->get()) - 0.1f)
                SeekMusicStream(preview->get(), (float)previewStart);
        }

        // 封面（kitty graphics）：停穩後於背景執行緒解碼（避免阻塞主迴圈）；預覽中暫停
        const bool resizing = frameStart - resizedAt < std::chrono::milliseconds(150);
        if (settled && !mapPreview.active() && !resizing) {
            fs::path desired;
            if (!info->info.backgroundFilename.empty()) {
                const fs::path bg = entries[selected].path.parent_path() / info->info.backgroundFilename;
                std::error_code ec;
                if (fs::exists(bg, ec)) desired = bg;
            }
            if (desired.empty() && !coverPath.empty()) {  // 無封面 → 清除
                term.write(kKittyDeleteAll);
                coverPath.clear();
                coverRows = 0;
                // 只重畫原本被保留（蓋住）的面板區域
                canvas.invalidate(coverCol - 1, coverRow - 1, term.cols() - 1, term.rows() - 1);
                canvas.setReserved(0, 0, -1, -1);
            } else if (!desired.empty() && desired != coverPath && desired != coverPending &&
                       !coverLoad.valid()) {
                coverPending = desired;
                const int boxCols = std::max(4, term.cols() - coverCol - 1);
                const int boxRowsMax = std::max(3, (term.rows() - coverRow) / 2);
                const int termCols = term.cols(), termRows = term.rows();
                coverLoad = loader.submit([=] {
                    CoverResult r;
                    r.path = desired;
                    r.termCols = termCols;
                    r.termRows = termRows;
                    r.seq = buildKittyCover(desired, coverCol, coverRow, boxCols, boxRowsMax,
                                            r.cols, r.rows, r.leftCol);
                    return r;
                });
            }
        }
        // 封面解碼完成 → 顯示（預覽中捨棄結果，離開預覽後正常流程會重載）
        if (coverLoad.valid() &&
            coverLoad.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            const CoverResult r = coverLoad.get();
            coverPending.clear();
            const bool stale = r.termCols != term.cols() || r.termRows != term.rows();
            if (mapPreview.active() || stale) {  // 捨棄；正常流程會依目前版面重載
            } else if (!r.seq.empty() && r.rows > 0) {
                term.write(r.seq);
                coverPath = r.path;
                coverRows = r.rows;
                canvas.setReserved(r.leftCol, coverRow - 1, r.leftCol + r.cols - 1,
                                   coverRow - 1 + coverRows - 1);
            } else {  // 解碼失敗：記住此路徑避免重試
                coverPath = r.path;
                coverRows = 0;
            }
        }

        // 預覽模式：全畫面自動播放取代選單（背景載入／試聽更新照常在上方推進）
        if (mapPreview.active()) {
            mapPreview.frame(term, canvas, loader,
                             {selected, entries[selected].path, entries[selected].label,
                              infoReady ? &*info : nullptr, previewMusic()},
                             settings, mods, frameStart, frameDtMs);
            pacer.wait();
            continue;
        }

        if (!term.ready()) {  // 終端機還沒消化完上一幀：略過繪製
            pacer.wait();
            continue;
        }
        fps.frame(frameStart);
        canvas.clear();
        canvas.putText(2, 1, "OVERKEY  (TUI)", kGold);
        canvas.putText(2, 2,
                       strutil::ellipsizeDisplay(
                           searching ? "words, or conditions like star>4 keys=7   enter play   esc clear"
                                     : "enter play   / search   m mods   tab settings   ? all keys   q quit",
                           term.cols() - 3),
                       kGray);
        {  // 鍵數篩選指示（右側）：亮金＝顯示、灰＝隱藏
            const int present = presentKeyCounts(entries);
            int x = term.cols() - 2;
            for (int k = kKeyFilterMax; k >= kKeyFilterMin; --k) {  // 只列出譜庫裡有的鍵數
                if ((present & (1 << k)) == 0) continue;
                const std::string chip = std::to_string(k) + "K ";
                x -= (int)chip.size();
                canvas.putText(x, 3, chip, keyFilterAllows(view.keyFilter, k) ? kGold : kGray);
            }
            canvas.putText(x - 6, 3, "keys:", kGray);
        }
        char cbuf[24] = "";  // 計數器（接在狀態列後）
        if (!list.empty())
            std::snprintf(cbuf, sizeof(cbuf), "   %d/%d", list.position(), list.size());
        if (searching || !list.query.empty()) {  // 搜尋狀態列
            const std::string line =
                "search: " + list.query + (searching ? "_" : "") + cbuf;
            canvas.putText(2, 3, line, searching ? kGold : kGray);
        } else {  // 排序／分組狀態列（背景指標計算中附進度）
            char sbuf[64];
            std::snprintf(sbuf, sizeof(sbuf), "sort: %s %s", sortKeyName(view.sortKey),
                          view.sortAsc ? "asc" : "desc");
            std::string line = sbuf;
            line += cbuf;
            if (view.favoritesOnly) line += "   favorites only";
            if (!view.collection.empty()) line += "   in " + view.collection;
            if (metrics.busy()) {
                char abuf[32];
                std::snprintf(abuf, sizeof(abuf), "   analyzing %d/%d", metrics.done(),
                              metrics.total());
                line += abuf;
            }
            canvas.putText(2, 3, line, kGold);
        }
        std::string modLine = mods.label();
        if (mods.autoPlay) modLine += modLine.empty() ? "AUTO" : " AUTO";
        if (!modLine.empty()) canvas.putText(term.cols() / 2 - 2, 1, "MODS " + modLine, kGold);

        if (list.empty()) {
            canvas.putText(2, 4,
                           view.favoritesOnly ? "no favorites here - F shows all maps"
                           : !view.collection.empty() ? "nothing here - c chooses another collection"
                           : list.query.empty() ? "no mania maps found" : "no match",
                           judgeRgb(Judgment::Miss));
        } else {
            list.draw(canvas);
            if (infoReady) {  // 有封面時文字排在封面下方
                const std::string& hash = entries[selected].hash;
                drawInfoPanel(canvas, term.cols() / 2 + 2,
                              coverRows > 0 ? (coverRow - 1 + coverRows + 1) : 4, *info,
                              mods.scoreGroup(), scores.best(hash, mods.scoreGroup()),
                              scores.history(hash));
            }
        }

        {  // FPS（右上角）
            char fbuf[48];
            std::snprintf(fbuf, sizeof(fbuf), "FPS %.0f  1%%%.0f  .1%%%.0f", fps.avg, fps.low1,
                          fps.low01);
            canvas.putText(term.cols() - (int)std::string(fbuf).size() - 1, 0, fbuf, kGray);
        }

        canvas.flush(out);
        term.write(out);
        pacer.wait();
    }
}
