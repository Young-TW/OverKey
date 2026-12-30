#include "menu.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <future>
#include <memory>
#include <optional>
#include <random>
#include <string>

#include "fps_meter.h"
#include "frame_pacer.h"
#include "graphics.h"
#include "help_screen.h"
#include "loader.h"
#include "note_renderer.h"
#include "pp.h"
#include "raii.h"
#include "scroll.h"
#include "search.h"
#include "strutil.h"

using tui::kKeyDown;
using tui::kKeyF1;
using tui::kKeyLeft;
using tui::kKeyRight;
using tui::kKeyUp;
using tui::kKittyClearPlacements;
using tui::kKittyDeleteAll;

namespace {

// 顯示列：一般項目（entry 為 entries 索引）或群組標頭（entry = -1）
struct MenuRow {
    int entry;
    std::string header;
};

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

// 預覽背景圖的背景建構結果（同遊玩：調暗、image id 200、只傳不顯示）
struct BgLoad {
    std::string seq;
    int w = 0, h = 0;
    int entry = -1;
};

// 選單詳情：摘要 + 預先算好的難度（背景執行緒產生）
struct MenuInfo {
    BeatmapInfo info;
    std::vector<ManiaNote> notes;  // 套用 Mods 後的完整音符（F1 預覽用；摘要解析時順便載入）
    ScrollMap scroll;
    NotePositions positions;
    double quaverDiff = 0.0;
    double osuStar = 0.0;
};

constexpr Rgb kFavorite{255, 110, 150};

// 選單預覽（F1）版面常數
constexpr double kPreviewFadeSec = 0.18;  // 自動命中閃光漸淡秒數（同遊玩閃光）

// Quaver 式選單預覽：全畫面自動播放迷你軌道（跟隨 hover 副歌試聽同步滾動；無音檔時自走
// 整圖循環），底部為全圖音符密度圖兼播放位置條。版面與音符樣式皆對齊實際遊玩
// （laneCells 公式、approach＝設定的 scroll speed、軌道中央暗色 combo 大字）。
// flash 就地更新：音符頭/尾在本幀越線即記。
void drawMapPreview(PixelCanvas& canvas, const std::string& label, const MenuInfo* info,
                    double timeMs, double prevTimeMs,
                    std::array<Clock::time_point, 7>& flash, const std::vector<int>& density,
                    double endMs, Clock::time_point now, double approachMs, int bgImgW,
                    int bgImgH, const Settings& settings, const Mods& mods, const RoundSprites& sprites,
                    PlacementDiff& placements) {
    const int cols = canvas.cols();
    const int rows = canvas.rows();
    canvas.putText(2, 0, "MAP PREVIEW", kGold);
    canvas.putText(14, 0, strutil::ellipsizeDisplay(label, std::max(0, cols - 16)), kGray);
    const std::string help = "f1/p/esc close   up/down map   left/right seek 5s";
    canvas.putText(2, 1, help, kGray);
    if (const std::string label = mods.label(); !label.empty())
        canvas.putText(2 + (int)help.size() + 3, 1, "MODS " + label, kGold);

    if (info == nullptr || info->notes.empty()) {
        const char* msg = (info == nullptr) ? "analyzing map..." : "no notes";
        canvas.putText(cols / 2 - (int)std::strlen(msg) / 2, rows / 2, msg, kGray);
        return;
    }
    const int keyCount = std::clamp(info->info.keyCount, 4, 7);
    const int laneCells = laneCellsFor(cols, keyCount, settings);
    const int playCells = laneCells * keyCount;
    const int originCol = (cols - playCells) / 2;
    const int judgePxY = judgeRowFor(rows - 3, settings) * 8;
    const double pxPerMs = judgePxY / approachMs;

    // 自動命中閃光（恆 Perfect）：判定線上方依判定著色、淡出的亮塊（每軌獨立）
    for (int c = 0; c < keyCount; ++c) {
        const double dt = std::chrono::duration<double>(now - flash[c]).count();
        if (dt < 0.0 || dt >= kPreviewFadeSec) continue;
        const float a = static_cast<float>(1.0 - dt / kPreviewFadeSec);
        const int cx0 = originCol + c * laneCells;
        canvas.fillRect(cx0, judgePxY - 10, cx0 + laneCells - 1, judgePxY - 2,
                        fadeToBg(judgeRgb(Judgment::Perfect), a));
    }
    // 判定線（3 像素粗）
    canvas.fillRect(originCol, judgePxY - 1, originCol + playCells - 1, judgePxY + 1, kWhite);

    placeBackground(placements, cols, rows, originCol, playCells, bgImgW, bgImgH);

    // Combo（自動全中）：頭＋長押尾各算一個判定單位（同 PlaySession 的計法），
    // 以遊玩同款的暗色大字畫在軌道中央、音符下層
    const auto& notes = info->notes;
    // 圖片圓會從上緣逐步露出，要早一個半徑開始放
    const double enterMs = (settings.noteShape == 2) ? sprites.radiusPx() / pxPerMs : 0.0;
    int combo = 0;
    for (const ManiaNote& n : notes) {
        if (n.startTime <= timeMs) ++combo;
        if (n.endTime > 0 && n.endTime <= timeMs) ++combo;
    }
    if (combo > 0)
        drawBigDigits(canvas, combo, originCol + playCells / 2, judgePxY / 2, kComboDim);

    const double scrollNow = info->scroll.at(timeMs);
    const NoteRenderer renderer{canvas,   sprites,   placements, originCol, laneCells,
                                keyCount, judgePxY, settings.noteShape, settings.noteScale,
                                mods.hidden ? hiddenClipPx(judgePxY) : canvas.pxH()};
    // 音符（樣式跟隨設定的 noteShape/noteScale，與遊玩渲染相同）：已越線的視為命中不畫；
    // 長押按住時頭貼判定線。頭/尾在本幀越線 → 記閃光
    for (std::size_t i = 0; i < notes.size(); ++i) {
        const ManiaNote& n = notes[i];
        const int last = (n.endTime > 0) ? n.endTime : n.startTime;
        if (last < timeMs) continue;
        const double head = info->positions.head[i] - scrollNow;
        const double tail = info->positions.tail[i] - scrollNow;
        if (std::min(head, tail) > approachMs + enterMs) continue;
        const bool holding = n.endTime > 0 && timeMs >= n.startTime;
        renderer.draw(n.column, n.endTime > 0,
                      holding ? judgePxY : judgePxY - head * pxPerMs,
                      judgePxY - tail * pxPerMs, static_cast<int>(i) + 1);
        if ((n.startTime > prevTimeMs && n.startTime <= timeMs) ||
            (n.endTime > 0 && n.endTime > prevTimeMs && n.endTime <= timeMs))
            flash[n.column] = now;
    }

    // 時間標籤 + 全圖音符密度（最底列）：密度長條 + 播放位置游標，兼作 seek 進度條
    char tbuf[40];
    const int curS = static_cast<int>(std::max(0.0, timeMs) / 1000.0);
    const int totS = static_cast<int>(endMs / 1000.0);
    std::snprintf(tbuf, sizeof(tbuf), "%d:%02d / %d:%02d", curS / 60, curS % 60, totS / 60,
                  totS % 60);
    canvas.putText(2, rows - 2, tbuf, kGray);
    canvas.putText(cols / 2 - 4, rows - 2, "autoplay", kGold);
    const int bins = static_cast<int>(density.size());
    if (bins > 0 && endMs > 0.0) {
        int peak = 1;
        for (int v : density) peak = std::max(peak, v);
        const int gx = 2;
        const int gw = cols - 4;
        const int gy = (rows - 1) * 8 + 1;  // 圖頂像素
        constexpr int gh = 5;               // 圖高（像素）
        for (int i = 0; i < bins; ++i) {
            if (density[i] == 0) continue;
            const int x0 = gx + i * gw / bins;
            const int x1 = gx + (i + 1) * gw / bins - 1;
            const double v = static_cast<double>(density[i]) / peak;
            const int h = std::max(1, static_cast<int>(std::lround(v * (gh - 1))));
            canvas.fillRect(x0, gy + gh - h, x1, gy + gh - 1,
                            fadeToBg(kSky, 0.35f + 0.65f * static_cast<float>(v)));
        }
        canvas.fillRect(gx, gy + gh, gx + gw - 1, gy + gh, kScrollTrack);  // 底線
        const int xc =
            gx + static_cast<int>(std::clamp(timeMs / endMs, 0.0, 1.0) * (gw - 2));
        canvas.fillRect(xc, gy, xc + 1, gy + gh, kWhite);  // 播放游標
    }
}

}  // namespace

int runMenu(Terminal& term, std::vector<Entry>& entries, int& selected,
            const Settings& settings, const Mods& mods, ScoreBook& scores,
            MapImporter& importer, const fs::path& mapsDir, SortKey& sortKey, bool& sortAsc,
            int& keyFilter, MenuCache& cache, Favorites& favorites, bool& favoritesOnly) {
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

    // 譜面預覽（F1，Quaver 式自動播放）狀態
    bool previewing = false;
    double pvTime = -1.0;      // 平滑播放頭（ms）；<0 ＝ 進場首幀再初始化
    double pvPrevTime = 0.0;   // 上一幀播放頭（自動命中偵測用）
    double pvLastAudio = -1.0;  // 上一幀音訊位置（試聽繞回偵測用）
    std::array<Clock::time_point, 7> pvFlash{};  // 各軌自動命中閃光時間
    std::vector<int> pvDensity;  // 全圖音符密度（底部 seek 條）
    double pvEndMs = 0.0;      // 最後音符時間（密度圖/時間軸右端）
    int pvBuiltFor = -1;       // 密度圖已為哪個 entry 建構
    RoundSprites pvSprites;    // kitty 圓形音符（shape 2）
    int pvBgFor = -1;          // 背景圖已傳輸的 entry（-1＝無）
    int pvBgW = 0, pvBgH = 0;  // 已傳輸背景的像素尺寸（放置 source crop 用）
    int pvBgLoadingFor = -1;   // 背景建構中的 entry
    std::future<BgLoad> pvBgLoad;
    PlacementDiff pvPlacements;

    // 搜尋（/ 進入、Esc 清除）：query 為即時子字串篩選；filtered 存 entries 索引（顯示順序）
    std::string query;
    bool searching = false;
    std::vector<int> filtered;
    std::vector<MenuRow> rows;  // 項目 + 群組標頭混排的顯示列（捲動以列為單位）
    bool filterDirty = true;
    std::size_t lastCount = 0;
    // 每譜面最佳成績的快取：等第排序／分組與列首等第徽標共用。scores 在選單期間不會
    // 變動（打完譜回選單會整個重建 runMenu），只在譜面數量變動時整批重查。
    std::vector<ScoreRecord> bests;
    std::vector<std::int64_t> lastPlayed;
    auto refilter = [&] {
        if (bests.size() != entries.size()) {
            bests.assign(entries.size(), ScoreRecord{});
            lastPlayed.assign(entries.size(), 0);
            for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
                bests[i] = scores.best(entries[i].hash, mods.scoreGroup());
                lastPlayed[i] = scores.lastPlayed(entries[i].hash);
            }
        }
        auto rowOf = [&](int i) {
            return SortRow{&entries[i].label, &entries[i].metrics, &bests[i], lastPlayed[i]};
        };
        const std::int64_t now = std::time(nullptr);
        const SearchQuery search{query};
        filtered.clear();
        for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
            if (!keyFilterAllows(keyFilter, entries[i].keyCount)) continue;
            if (favoritesOnly && !favorites.contains(entries[i].hash)) continue;
            if (search.matches(rowOf(i), entries[i].keyCount, now)) filtered.push_back(i);
        }
        std::sort(filtered.begin(), filtered.end(), [&](int a, int b) {
            return sortRowLess(sortKey, sortAsc, rowOf(a), rowOf(b));
        });
        // 重建顯示列（搜尋中不插群組標頭，維持平清單）
        rows.clear();
        std::string lastGroup;
        for (const int idx : filtered) {
            if (query.empty()) {
                std::string g = groupName(sortKey, rowOf(idx), now);
                if (g != lastGroup) {
                    rows.push_back(MenuRow{-1, g});
                    lastGroup = std::move(g);
                }
            }
            rows.push_back(MenuRow{idx, {}});
        }
        if (!filtered.empty() &&
            std::find(filtered.begin(), filtered.end(), selected) == filtered.end())
            selected = filtered[0];  // 舊選取被篩掉 → 跳到第一個符合項
        filterDirty = false;
        lastCount = entries.size();
    };
    auto stepSel = [&](int dir) {  // 在 filtered 視圖內移動（環狀）
        if (filtered.empty()) return;
        const auto it = std::find(filtered.begin(), filtered.end(), selected);
        const int pos = (it == filtered.end()) ? 0 : static_cast<int>(it - filtered.begin());
        const int n = static_cast<int>(filtered.size());
        selected = filtered[((pos + dir) % n + n) % n];
    };

    // 背景指標計算（長度／音符／難度）：獨立執行緒避免擋住試聽與摘要載入。
    // 離開選單時翻動 stop 旗標，讓佇列中的任務快速返回。
    Loader metricLoader{true};
    auto metricStop = std::make_shared<std::atomic<bool>>(false);
    struct MetricJob {
        fs::path path;
        std::future<MapMetrics> fut;
    };
    std::vector<MetricJob> metricJobs;
    int metricTotal = 0;
    bool metricScanning = false;

    // 離開選單：排序狀態與已算好的指標寫回磁碟快取（無變更時 save 為 no-op）
    auto leave = [&](int r) {
        *metricStop = true;
        cache.setSort(static_cast<int>(sortKey), sortAsc);
        cache.save();
        if (!coverPath.empty()) term.write(kKittyDeleteAll);
        return r;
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
            pvPlacements.invalidate();
            // 封面位置與大小取決於終端尺寸：先移除，尺寸穩定後依新版面重放
            resizedAt = frameStart;
            canvas.setReserved(0, 0, -1, -1);
            if (!coverPath.empty()) term.write(kKittyDeleteAll);
            coverPath.clear();
            coverRows = 0;
        }
        const int coverCol = term.cols() / 2 + 2;  // 面板起始欄（1-based）

        ingestNewMaps(importer, mapsDir, entries, selected,
                      cache, scores);  // 背景解壓的新譜面即時進清單
        if (filterDirty || entries.size() != lastCount) refilter();

        for (const KeyEvent& e : term.poll()) {
            if (e.type != KeyEvent::Press) continue;
            if (e.code == 3) return leave(kMenuQuit);  // Ctrl-C 任何狀態都離開
            if (searching) {  // 搜尋輸入模式：字元優先，命令鍵讓位
                if (e.code == 27) {  // Esc：清掉搜尋（再按一次才離開選單）
                    searching = false;
                    if (!query.empty()) {
                        query.clear();
                        filterDirty = true;
                    }
                    continue;
                }
                if (e.code == 13) {  // Enter 直接遊玩目前選取
                    if (!filtered.empty()) return leave(selected);
                    continue;
                }
                if (e.code == kKeyUp) { stepSel(-1); continue; }
                if (e.code == kKeyDown) { stepSel(1); continue; }
                if (e.code == 127 || e.code == 8) {  // Backspace 刪一個字
                    if (!query.empty()) {
                        strutil::popUtf8(query);
                        filterDirty = true;
                    }
                    continue;
                }
                // 可列印字元與 unicode codepoint（kitty CSI-u）；排除 PUA 功能鍵
                const int ch = e.text();
                if (ch >= 32 && !(ch >= 0xD800 && ch <= 0xF8FF) && ch <= 0x10FFFF) {
                    strutil::appendUtf8(query, static_cast<uint32_t>(ch));
                    filterDirty = true;
                }
                continue;
            }
            if (previewing) {  // 預覽模式：攔截輸入（只留換圖與 seek）
                if (e.code == kKeyF1 || e.code == 'p' || e.code == 27 || e.code == 'q') {
                    previewing = false;
                    pvTime = -1.0;
                    // 清掉背景圖／圓形音符的放置（圖片資料保留，封面之後正常重載）
                    term.write(kKittyClearPlacements);
                    pvPlacements = {};
                    continue;
                }
                if (e.code == 'j' || e.code == kKeyDown) { stepSel(1); continue; }
                if (e.code == 'k' || e.code == kKeyUp) { stepSel(-1); continue; }
                if (e.code == kKeyLeft || e.code == kKeyRight) {  // ±5s seek
                    const double d = (e.code == kKeyRight) ? 5000.0 : -5000.0;
                    if (preview && preview->valid()) {
                        const double len = GetMusicTimeLength(preview->get()) * 1000.0;
                        pvTime = std::clamp(GetMusicTimePlayed(preview->get()) * 1000.0 + d,
                                            0.0, std::max(0.0, len - 50.0));
                        SeekMusicStream(preview->get(), static_cast<float>(pvTime / 1000.0));
                    } else if (pvEndMs > 0.0) {
                        pvTime = std::clamp(pvTime + d, 0.0, pvEndMs);
                    }
                    continue;
                }
                continue;
            }
            if (e.text() == '?') {  // 完整按鍵表；封面會蓋住文字，先移除（回來後正常重載）
                if (!coverPath.empty()) term.write(kKittyDeleteAll);
                coverPath.clear();
                coverRows = 0;
                canvas.setReserved(0, 0, -1, -1);
                runHelp(term);
                canvas.forceRedraw();
                prev = Clock::now();
                break;
            }
            if (e.text() == '/') { searching = true; continue; }
            if (e.text() == 's' || e.text() == 'S') {  // s 換排序鍵；S（Shift+s）反轉方向
                if (e.text() == 's') sortKey = nextSortKey(sortKey);
                else sortAsc = !sortAsc;
                filterDirty = true;
                continue;
            }
            if (e.code == 27 || e.code == 'q') return leave(kMenuQuit);
            if (e.code == 9) return leave(kMenuSettings);  // Tab
            if (e.code == 'm') return leave(kMenuMods);
            if (e.code == 't') return leave(kMenuStats);
            if (e.code >= '0' + kKeyFilterMin && e.code <= '0' + kKeyFilterMax) {
                // 數字鍵 4–7 切換鍵數篩選（至少保留一種）
                keyFilter = toggleKeyFilter(keyFilter, e.code - '0');
                filterDirty = true;
                continue;
            }
            if ((e.code == kKeyF1 || e.code == 'p') && !filtered.empty()) {
                // 譜面預覽（Quaver 式自動播放）；無 F 鍵的鍵盤可用 p
                previewing = true;
                pvTime = -1.0;       // 首幀再依音訊位置初始化
                pvLastAudio = -1.0;  // 避免上一首的位置誤判為繞回
                for (auto& f : pvFlash) f = Clock::time_point{};
                term.write(kKittyDeleteAll);  // 預覽佔全畫面：封面/背景/軌道圓全部重來
                pvPlacements = {};
                coverPath.clear();
                coverRows = 0;
                canvas.setReserved(0, 0, -1, -1);
                pvSprites.reset();
                pvBgFor = -1;
                continue;
            }
            if (e.text() == 'F') {
                favoritesOnly = !favoritesOnly;
                filterDirty = true;
                continue;
            }
            if (filtered.empty()) continue;
            if (e.code == 'f') {
                favorites.toggle(entries[selected].hash);
                if (favoritesOnly) filterDirty = true;
                continue;
            }
            if (e.code == 'j' || e.code == kKeyDown) stepSel(1);
            if (e.code == 'k' || e.code == kKeyUp) stepSel(-1);
            if (e.code == 'r' && scores.best(entries[selected].hash, mods.scoreGroup()).valid)
                return leave(kMenuResult);  // 回放歷史最佳結算
            if (e.code == 'x') return leave(kMenuPractice);
            if (e.code == 'h' && !scores.history(entries[selected].hash).empty())
                return leave(kMenuHistory);
            if (e.code == 13 || e.code == 32) return leave(selected);
        }
        if (filterDirty) refilter();

        // 背景指標計算：缺摘要或難度的譜面丟給獨立執行緒補算（算完存進快取，只需一次）
        if (!metricScanning) {
            metricStop = std::make_shared<std::atomic<bool>>(false);  // 每輪新旗標
            const auto stop = metricStop;
            for (const Entry& en : entries) {
                if (en.metrics.info && en.metrics.quaverDiff) continue;
                const fs::path p = en.path;
                metricJobs.push_back({p, metricLoader.submit([p, stop] {
                    if (*stop) return MapMetrics{};
                    MapMetrics m;
                    loadMetrics(p, m, true);
                    return m;
                })});
            }
            metricTotal = static_cast<int>(metricJobs.size());
            metricScanning = !metricJobs.empty();
        }
        {  // 收成已完成工作，併入 Entry 快取並標記重排
            bool merged = false;
            for (auto it = metricJobs.begin(); it != metricJobs.end();) {
                if (it->fut.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                    ++it;
                    continue;
                }
                const fs::path path = it->path;
                MapMetrics m = it->fut.get();
                it = metricJobs.erase(it);
                const auto jt = std::find_if(entries.begin(), entries.end(),
                                             [&](const Entry& en) { return en.path == path; });
                if (jt == entries.end()) continue;
                if (!jt->metrics.info && m.info) jt->metrics.info = m.info;
                if (!jt->metrics.quaverDiff && m.quaverDiff) {
                    jt->metrics.quaverDiff = m.quaverDiff;
                    jt->metrics.osuStar = m.osuStar;
                }
                cache.store(path, jt->metrics);  // 算好的指標留給下次啟動
                merged = true;
            }
            if (metricJobs.empty()) metricScanning = false;
            if (merged && (sortNeedsInfo(sortKey) || sortNeedsDiff(sortKey) ||
                           SearchQuery{query}.usesMetrics()))
                filterDirty = true;
        }

        if (selected != lastSel) {  // 換選取：重啟防抖（先不停試聽）
            lastSel = selected;
            selChangedAt = Clock::now();
            cache.setSelected(entries[selected].path.string());  // 只標 dirty，leave() 才寫碟
        }

        // 譜面摘要於背景執行緒解析；停穩 80ms 才啟動，避免連續捲動時每步都生執行緒
        const double sinceChange =
            std::chrono::duration<double>(Clock::now() - selChangedAt).count();
        if (!filtered.empty() && selected != infoFor && selected != infoLoadFor &&
            !infoLoad.valid() && sinceChange > 0.08) {
            infoLoadFor = selected;
            infoLoad = loader.submit([p = entries[selected].path, mods, group = mods.scoreGroup(),
                                       useSv = settings.scrollVelocity] {
                MenuInfo mi;
                mi.info = loadBeatmapInfo(p);
                const Beatmap bm = loadBeatmap(p);
                mi.notes = mods.apply(bm, std::random_device{}()).notes;
                if (useSv) mi.scroll = ScrollMap{bm};
                mi.positions = NotePositions{mi.notes, mi.scroll};
                const Beatmap rated = applyRules(bm, group);
                mi.quaverDiff = quaverDifficulty(rated.notes, rated.keyCount, group.rate);
                mi.osuStar = osuStarRating(rated.notes, rated.keyCount, group.rate);
                return mi;
            });
        }
        if (infoLoad.valid() &&
            infoLoad.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            info = infoLoad.get();
            infoFor = infoLoadFor;
        }
        const bool infoReady = !filtered.empty() && info.has_value() && infoFor == selected;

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
                     vol = settings.musicVolume, rate = mods.rate()] {
                        PreviewLoad pl;
                        pl.music = LoadMusicStream(p.c_str());
                        if (pl.music.stream.buffer) {  // 慢速的 seek 也在背景做，避免卡主迴圈
                            SetMusicVolume(pl.music, vol);
                            SetMusicPitch(pl.music, static_cast<float>(rate));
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
        if (settled && !previewing && !resizing) {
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
            if (previewing || stale) {  // 捨棄；正常流程會依目前版面重載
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
        if (previewing) {
            double audioPos = -1.0;
            if (preview && preview->valid())
                audioPos = GetMusicAudibleMs(preview->get(), frameStart).value_or(-1.0);
            if (infoReady && pvBuiltFor != selected) {  // 換圖（或摘要補齊）時重建密度圖
                pvBuiltFor = selected;
                pvEndMs = 0.0;
                for (const ManiaNote& n : info->notes)
                    pvEndMs = std::max(pvEndMs,
                                       static_cast<double>(std::max(n.startTime, n.endTime)));
                const int bins = std::clamp(term.cols() - 4, 20, 160);
                pvDensity.assign(bins, 0);
                if (pvEndMs > 0.0)
                    for (const ManiaNote& n : info->notes)
                        ++pvDensity[std::clamp(
                            static_cast<int>(n.startTime / pvEndMs * (bins - 1)), 0, bins - 1)];
            }
            // 平滑播放頭：跟隨副歌試聽（含繞回）；無音檔時自走整圖循環
            if (pvTime < 0.0) {
                pvTime = (audioPos >= 0.0) ? audioPos : 0.0;
            } else if (audioPos >= 0.0) {
                if (pvLastAudio >= 0.0 && audioPos < pvLastAudio - 500.0)
                    pvTime = audioPos;  // 試聽繞回副歌起點
                else {
                    pvTime += frameDtMs * mods.rate();  // 微幅變速貼齊；明顯失準（seek/卡頓）才硬對齊
                    const double err = audioPos - pvTime;
                    pvTime = std::abs(err) > 50.0 ? audioPos
                                                  : pvTime + SongClock::slew(err, frameDtMs);
                }
            } else {
                pvTime += frameDtMs * mods.rate();
                if (pvEndMs > 0.0 && pvTime > pvEndMs + 1500.0 * mods.rate()) pvTime = 0.0;
            }
            pvLastAudio = audioPos;

            // 譜面背景圖：預覽中於背景執行緒建構傳輸序列（同遊玩的調暗/縮小，image id 200）
            if (infoReady && selected != pvBgFor && selected != pvBgLoadingFor &&
                !pvBgLoad.valid()) {
                fs::path bg;
                if (!info->info.backgroundFilename.empty()) {
                    const fs::path p =
                        entries[selected].path.parent_path() / info->info.backgroundFilename;
                    std::error_code ec;
                    if (fs::exists(p, ec)) bg = p;
                }
                pvBgLoadingFor = selected;
                const int sel = selected;
                pvBgLoad = loader.submit([bg, sel] {
                    BgLoad r;
                    r.entry = sel;
                    if (!bg.empty()) r.seq = transmitBackground(bg, r.w, r.h);
                    return r;
                });
            }
            if (pvBgLoad.valid() &&
                pvBgLoad.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                const BgLoad r = pvBgLoad.get();
                pvBgLoadingFor = -1;
                if (previewing && r.entry == selected) {  // 只傳輸（a=t），放置每幀重建
                    if (!r.seq.empty()) {
                        term.write(r.seq);
                        pvPlacements.invalidate();
                        pvBgW = r.w;
                        pvBgH = r.h;
                    } else {
                        pvBgW = 0;  // 無背景或解碼失敗：記住避免重試
                    }
                    pvBgFor = r.entry;
                }
            }
            if (settings.noteShape == 2 && infoReady) {
                const int kc = std::clamp(info->info.keyCount, 4, 7);
                if (pvSprites.prepare(term, kc, laneCellsFor(term.cols(), kc, settings)))
                    pvPlacements.invalidate();
            }
            if (!term.ready()) {  // 終端機還沒消化完上一幀：略過繪製
                pacer.wait();
                continue;
            }
            canvas.clear();
            // approach 同遊玩：kBaseApproachMs / scrollSpeed，預覽所見節奏＝實機
            drawMapPreview(canvas, entries[selected].label, infoReady ? &*info : nullptr,
                           pvTime, pvPrevTime, pvFlash, pvDensity, pvEndMs, frameStart,
                           kBaseApproachMs / settings.scrollSpeed,
                           (pvBgFor == selected) ? pvBgW : 0, pvBgH, settings, mods,
                           pvSprites, pvPlacements);
            pvPrevTime = pvTime;
            canvas.flush(out, pvPlacements.finish());
            term.write(out);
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
            int x = term.cols() - 2 - (kKeyFilterMax - kKeyFilterMin + 1) * 3;
            canvas.putText(x - 6, 3, "keys:", kGray);
            for (int k = kKeyFilterMin; k <= kKeyFilterMax; ++k) {
                char kb[4];
                std::snprintf(kb, sizeof(kb), "%dK ", k);
                canvas.putText(x, 3, kb, keyFilterAllows(keyFilter, k) ? kGold : kGray);
                x += 3;
            }
        }
        // 計數器（接在狀態列後）：有列可顯示時才畫；selPos 為選取項在項目列中的次序
        char cbuf[24] = "";
        if (!rows.empty()) {
            int selPos = 0;
            for (int i = 0, pos = 0; i < static_cast<int>(rows.size()); ++i) {
                if (rows[i].entry >= 0) ++pos;
                if (rows[i].entry == selected) {
                    selPos = pos;
                    break;
                }
            }
            std::snprintf(cbuf, sizeof(cbuf), "   %d/%d", selPos,
                          static_cast<int>(filtered.size()));
        }
        if (searching || !query.empty()) {  // 搜尋狀態列
            const std::string line =
                "search: " + query + (searching ? "_" : "") + cbuf;
            canvas.putText(2, 3, line, searching ? kGold : kGray);
        } else {  // 排序／分組狀態列（背景指標計算中附進度）
            char sbuf[64];
            std::snprintf(sbuf, sizeof(sbuf), "sort: %s %s", sortKeyName(sortKey),
                          sortAsc ? "asc" : "desc");
            std::string line = sbuf;
            line += cbuf;
            if (favoritesOnly) line += "   favorites only";
            if (metricScanning && metricTotal > 0) {
                char abuf[32];
                const int done = metricTotal - static_cast<int>(metricJobs.size());
                std::snprintf(abuf, sizeof(abuf), "   analyzing %d/%d", done, metricTotal);
                line += abuf;
            }
            canvas.putText(2, 3, line, kGold);
        }
        std::string modLine = mods.label();
        if (mods.autoPlay) modLine += modLine.empty() ? "AUTO" : " AUTO";
        if (!modLine.empty()) canvas.putText(term.cols() / 2 - 2, 1, "MODS " + modLine, kGold);

        if (rows.empty()) {
            canvas.putText(2, 4,
                           favoritesOnly ? "no favorites here - F shows all maps"
                           : query.empty() ? "no mania 4K-7K maps found" : "no match",
                           judgeRgb(Judgment::Miss));
        } else {
            const int top = 4;
            const int visible = term.rows() - top - 2;
            // 以列（項目 + 標頭混排）為單位捲動；找到選取項所在列
            int selRow = 0;
            for (int i = 0; i < static_cast<int>(rows.size()); ++i)
                if (rows[i].entry == selected) {
                    selRow = i;
                    break;
                }
            int scroll = std::max(0, selRow - visible / 2);
            scroll = std::min(scroll, std::max(0, (int)rows.size() - visible));
            const int listW = term.cols() / 2 - 2;  // 清單文字寬（格）；列佔 cx 1..listW+1
            for (int i = 0; i < visible && scroll + i < (int)rows.size(); ++i) {
                const MenuRow& r = rows[scroll + i];
                if (r.entry < 0) {  // 群組標頭：金字 + 延伸細線
                    canvas.putText(2, top + i, r.header, kGold);
                    const int hx = 2 + strutil::displayWidth(r.header) + 1;
                    if (hx <= listW) {
                        std::string rule;
                        for (int k = hx; k <= listW + 1; ++k) rule += "\xE2\x94\x80";  // ─
                        canvas.putText(hx, top + i, rule, kRule);
                    }
                    continue;
                }
                const bool sel = (r.entry == selected);
                if (sel)  // 選取列：整條高亮背景
                    canvas.fillRectBg(1, top + i, listW + 1, top + i, kSelBg);
                const Entry& en = entries[r.entry];
                if (sel) canvas.putText(2, top + i, ">", kGold);
                // 列首等第徽標（osu/Quaver 式）：有最佳紀錄才顯示，無紀錄留空對齊
                const ScoreRecord& best = bests[r.entry];
                if (best.valid)
                    canvas.putText(3, top + i, best.grade, gradeRgb(best.grade.c_str()));
                if (favorites.contains(en.hash)) canvas.putText(5, top + i, "\xE2\x99\xA5", kFavorite);
                constexpr int kLabelX = 7;  // cx 3..4 等第（SS 最寬 2 格）、cx 5 收藏、cx 6 留白
                // 右側資訊：已快取的難度值（色階著色） + 鍵數標籤
                char right[24];
                if (en.metrics.quaverDiff)
                    std::snprintf(right, sizeof(right), "%.1f  %dK", *en.metrics.quaverDiff,
                                  en.keyCount);
                else
                    std::snprintf(right, sizeof(right), "%dK", en.keyCount);
                const int rightW = strutil::displayWidth(right);
                const int rightX = listW + 1 - rightW;
                const int labelMax = rightX - 1 - kLabelX;  // kLabelX 起算，與右側留 1 格
                canvas.putText(kLabelX, top + i,
                               strutil::ellipsizeDisplay(en.label, labelMax),
                               sel ? kWhite : kGray);
                if (en.metrics.quaverDiff) {
                    char dbuf[12];
                    std::snprintf(dbuf, sizeof(dbuf), "%.1f", *en.metrics.quaverDiff);
                    canvas.putText(rightX, top + i, dbuf, diffRgb(*en.metrics.quaverDiff));
                    canvas.putText(rightX + (int)std::strlen(dbuf) + 2, top + i,
                                   right + std::strlen(dbuf) + 2,
                                   sel ? kWhite : kGray);
                } else {
                    canvas.putText(rightX, top + i, right, sel ? kWhite : kGray);
                }
            }
            if (static_cast<int>(rows.size()) > visible) {  // 捲軸（清單右緣）
                const int barX = listW + 2;
                canvas.fillRectBg(barX, top, barX, top + visible - 1, kScrollTrack);
                const int total = static_cast<int>(rows.size());
                const int thumbH =
                    std::max(1, static_cast<int>(std::lround((double)visible * visible / total)));
                const int trackH = visible - thumbH;
                const int thumbTop =
                    top + (total > 1 ? static_cast<int>(std::lround(
                                           (double)trackH * scroll / (total - visible)))
                                     : 0);
                canvas.fillRectBg(barX, thumbTop, barX, thumbTop + thumbH - 1, kScrollThumb);
            }
            if (infoReady) {
                const int px = term.cols() / 2 + 2;
                // 有封面時文字排在封面下方
                int y = coverRows > 0 ? (coverRow - 1 + coverRows + 1) : 4;
                const int pw = term.cols() - px - 1;  // 詳情面板文字寬（以顯示格數截斷）
                canvas.putText(px, y++, strutil::ellipsizeDisplay(info->info.title, pw), kWhite);
                canvas.putText(px, y++, strutil::ellipsizeDisplay(info->info.artist, pw), kGray);
                canvas.putText(px, y++, strutil::ellipsizeDisplay(info->info.version, pw), kGold);
                char difbuf[48];
                std::snprintf(difbuf, sizeof(difbuf), "Q Diff  %.2f", info->quaverDiff);
                canvas.putText(px, y++, difbuf, kSky);
                std::snprintf(difbuf, sizeof(difbuf), "osu!    %.2f*", info->osuStar);
                canvas.putText(px, y++, difbuf, kSky);
                ++y;
                const int sec = info->info.lengthMs / 1000;
                canvas.putText(px, y++, "notes  " + std::to_string(info->info.noteCount), kWhite);
                char buf[48];
                std::snprintf(buf, sizeof(buf), "length %d:%02d", sec / 60, sec % 60);
                canvas.putText(px, y++, buf, kWhite);
                ++y;
                const ScoreRecord rec = scores.best(entries[selected].hash, mods.scoreGroup());
                canvas.putText(px, y++, "BEST  " + groupLabel(mods.scoreGroup()), kGray);
                if (rec.valid) {
                    std::snprintf(buf, sizeof(buf), "%s  %.2f%%", rec.grade.c_str(),
                                  rec.accuracy);
                    canvas.putText(px, y++, buf, kGold);
                    std::snprintf(buf, sizeof(buf), "%d  x%d", rec.score, rec.maxCombo);
                    canvas.putText(px, y++, buf, kWhite);
                } else {
                    canvas.putText(px, y++, "not played", kGray);
                }
                const std::vector<ScoreRecord> plays = scores.history(entries[selected].hash);
                if (plays.size() > 1) {  // 最近幾場的準度走勢與紀錄
                    constexpr std::size_t kTrend = 20, kRecent = 5;
                    std::vector<double> trend;
                    for (std::size_t i = plays.size() - std::min(plays.size(), kTrend);
                         i < plays.size(); ++i)
                        trend.push_back(plays[i].accuracy);
                    ++y;
                    std::snprintf(buf, sizeof(buf), "RECENT  (%zu plays)", plays.size());
                    canvas.putText(px, y++, buf, kGray);
                    canvas.putText(px, y++, sparkline(trend), kSky);
                    for (std::size_t i = 0;
                         i < std::min(plays.size(), kRecent) && y < term.rows() - 1; ++i) {
                        const ScoreRecord& r = plays[plays.size() - 1 - i];
                        canvas.putText(px, y, r.grade, gradeRgb(r.grade.c_str()));
                        std::snprintf(buf, sizeof(buf), "%6.2f%%  %d  %s", r.accuracy, r.score,
                                      groupLabel(r.group).c_str());
                        canvas.putText(px + 3, y++, buf, kGray);
                    }
                }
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
