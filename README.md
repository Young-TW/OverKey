# OverKey

[![CI](https://github.com/Young-TW/OverKey/actions/workflows/ci.yml/badge.svg)](https://github.com/Young-TW/OverKey/actions/workflows/ci.yml)

A falling-rhythm game (osu!mania-style) in C++20 that runs **entirely in the
terminal** (TUI). Supports **1K to 10K** mania beatmaps in the `.osu`
and `.qua` formats.

```
選歌（1K–10K 鍵數篩選，hover 試聽副歌）→ 倒數 → 下落遊玩（長押、可調速、聲光）
→ 暫停選單 → 結算（評級、誤差直方圖、offset 建議）→ 回選單
```

## Features

- **Terminal-native**: no window, no OpenGL — pure truecolor TUI with a
  raylib-free logic core (`PlaySession` + `SongClock`) underneath.
- **Animated startup**: an osu!lazer-inspired, original ring-and-particle animation rendered
  as native 3840×2160 RGBA frames through the Kitty graphics protocol, with optional headless
  Vulkan compute, bounded asynchronous PNG workers and a CPU fallback. It has an uncapped
  latest-frame-wins submission loop, pixel-block `OverKey` logo, and an original 240 BPM
  multi-track synth cue (supersaw/FM leads, syncopated bass, electronic drums and stereo FX)
  synchronized to three lead-in beats and the logo impact. Press any key to skip, or disable
  *Startup intro* in settings.
- **1K–10K** mania support, including Quaver's 7K+1 scratch lane (played as 8K), each key
  count with its own default and rebindable key layout.
- **5-tier judgment**: Perfect / Great / Good / Bad / Miss, with combo and accuracy.
- **Vertical hit-error meter** beside the playfield: an
  osu-style judgment bar drawn vertically — center line is 0 ms, up = early,
  down = late, bands colored per judgment window. Each hit paints a fading tick
  at its signed offset; a white dash marks the recent average error.
- **Exact osu!mania and Quaver ratings**: star rating, pp, Quaver difficulty and Quaver
  rating are ports of the games' current official code, checked against its output. Your
  key presses are also judged by each game's own rules (osu!mania hit windows from the
  map's OD, Quaver Standard windows), so the numbers match what the same play is worth there.
- **Live QR / pp counter** in the gameplay HUD, computed the way each game does it: pp uses
  the star rating of the map up to now, Quaver rating uses the whole map's difficulty.
- **Long notes**: hold through the end by default, or turn on *LN release* in the mod menu to
  be judged on when you let go.
- **Map hit sounds**: each note plays the samples its map assigns to it, from osu! hit sounds
  and per-note files or Quaver key sounds. Turn it off in the settings for one sound.
- **Scroll velocity**: follows the map's SV and BPM changes in both formats, including stops
  and Quaver's reverse scrolling and timing groups. Turn it off in
  the settings for constant speed.
- **Smooth, constant-velocity scroll clock** (frame-delta driven, audio used only as a
  drift anchor — no judder from the quantized audio position).
- **Song select** with metadata panel and **chorus preview** on hover (osu `PreviewTime`),
  plus **live search** (press `/`, `Esc` clears). Type words to match
  artist/title/difficulty, and add conditions such as `star>4`, `qd<20`, `keys=7`,
  `length<3:00`, `notes>=1000`, `acc<95`, `grade>=A` or `played<7` (days ago).
- **Favorites**: `f` marks the selected map, `Shift+F` shows only favorites. Sort by
  *recently played* to get back to what you were working on.
- **Collections** (`c`): sort maps into named groups and show only one of them. `i` imports
  osu! collections: for osu!(lazer) run the importer below, for osu!stable copy its
  `collection.db` into `maps/`.
- **Key-count filter** (Quaver-style): the number keys (`0` = 10K) show or hide the key counts
  found in your library; at least one always stays on.
- **Map preview** (Quaver-style): press `F1` or `p` in song select for a full-screen
  autoplay mini-playfield synced to the looping chorus preview (self-running loop when
  the map has no audio) with the current mods applied, plus a full-map note-density bar along the bottom — `←`/`→`
  scrubs ±5s, `↑`/`↓` switches maps without leaving, `F1`/`p`/`Esc` closes.
- **Sortable / grouped song list**: press `S` to cycle sort keys — title, difficulty
  (Quaver/osu★), best grade, length, note count, recently played — and `Shift+S` to flip the direction.
  The list is grouped with headers (`SS`/`S`/`A`…`UNPLAYED`, `0 - 2 ★`/`2 - 4 ★`…, `A`–`Z`,
  time and note buckets); metrics are computed in a background thread with a progress
  indicator, then **cached to `overkey-cache.txt`** (mtime/size validated) together with
  the sort state and the last selected map, so relaunching restores the menu exactly
  where you left it without recomputing.
- **Appearance**: five lane color themes plus a custom one (in the
  settings: `←`/`→` changes the hue, `Enter` types an RRGGBB value), lane width and judgment line height.
- **Settings** (persisted to `overkey.cfg`): audio offset, visual offset,
  scroll speed, music/effect volume, startup animation, per-lane keybinds for every key count.
- **Play history**: the song panel shows your recent accuracy trend, and `h` opens every
  play of a map with an accuracy chart, rating and pp; `Enter` reopens any result screen.
- **Mods** (`m`):

  | Mod | Effect | Best score |
  |---|---|---|
  | Rate | 0.5x–2.0x speed, with or without changing the pitch (in the settings); difficulty, pp and rating follow | separate per rate |
  | Mirror / Random | flip / shuffle the lanes | shared |
  | No LN | long notes become taps; rated without them | separate |
  | Hidden | notes vanish before the judgment line | shared |
  | Fail | the song ends when health runs out | shared, failed runs excluded |
  | Judgment | Easy / Normal / Hard hit windows; pp and rating unaffected | separate |
  | LN release | long-note tails are judged on release | separate |
  | Auto-play | watch a perfect play | not recorded |

  Judgment and LN release are remembered; the rest resets when you quit.
- **Statistics** (`t`), for all plays or one key count: weighted pp and Quaver totals and how
  they grew, best grades, top plays, activity and accuracy per lane, which shows the finger
  that lags behind.
- **Practice mode** (`x`): pick a section on the density chart (the hardest part is
  preselected), set the rate and loop it, with the accuracy of the last and best loop. While
  playing you can change the rate and move the loop's start or end to where you are. With a
  target accuracy set, every loop that reaches it speeds the song up by 0.05x.
- **Race your best play**: the HUD shows how far you are ahead of or behind your best score at
  the same moment, taken from its replay.
- **Replays**: every finished play is saved to `replays/` (a few KB each). Press `w` in the
  history to watch it (pause, seek and change speed; the pressed keys light up), `d` to delete it. When the folder passes the *Replay storage* limit
  (200 MB by default) the oldest ones are removed; replays of your best plays are always kept.
- **osu! and Quaver replays**: put `.osr` (osu!mania) or `.qr` files in `replays/` and press `i`
  to watch them. `e` in the history exports a play to `replays/exported/` in the format of the
  game the map belongs to; `playerName` in `overkey.cfg` sets the name in it. Random lanes cannot
  be exchanged, since every game shuffles differently.
- **Scores follow the map, not the folder**: every play is kept in `overkey-scores.txt`
  under a hash of the map file, so moving or renaming folders loses nothing. Older score
  files are converted on first launch (the original is kept as `.bak`).
- **Result screen**: grade, accuracy, per-tier counts, timing-error histogram, and a
  suggested offset for calibration. The full stats are persisted with your best score —
  press `r` on a map you have played to bring that best run's result screen back up.
- **Pause menu** (Resume / Retry / Quit), **quick retry**, **live speed adjust**.
- Solid eighth-block rendering (rows×8 vertical resolution), Kitty keyboard
  protocol for key-release (needed for long notes), synchronized output for smoothness.

## Download

Prebuilt packages are attached to each
[GitHub Release](https://github.com/Young-TW/OverKey/releases):

- **Linux**: `.tar.gz` / `.zip` / `.deb`. Needs libstdc++/libc and zlib; audio is `dlopen`ed at
  runtime (ALSA/PulseAudio via miniaudio). A Vulkan loader (`libvulkan1`) is optional and
  accelerates only the startup; without it, the startup uses the CPU renderer.
- **macOS 11+**: `.tar.gz` / `.zip`, universal (Apple Silicon and Intel). The binary is not
  notarized, so macOS blocks it after a browser download; clear that once with
  `xattr -d com.apple.quarantine overkey-tui`.

## Build

Requires CMake ≥ 3.20, a C++20 compiler (GCC ≥ 10 / Clang ≥ 17), and the zlib development
package (`zlib1g-dev` on Debian/Ubuntu, `zlib` on Arch). Other dependencies (miniaudio + stb
for audio/image; miniz for archive unpacking in the core) are fetched automatically via
`FetchContent`. If `glslc` is installed, the build also fetches Vulkan-Headers and enables the
startup's headless compute backend; neither a display server nor a Vulkan development SDK is
needed. Configure with `-DOVERKEY_ENABLE_VULKAN=OFF` to build only the CPU renderer.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

Produces one executable in `build/`:

- `overkey-tui` — the game

The build is fully headless: audio comes from
[miniaudio](https://github.com/mackron/miniaudio) and image handling (for the Kitty
cover art) from [stb](https://github.com/nothings/stb), so there is
**no OpenGL / X11 / windowing dependency** and it compiles on headless machines
(e.g. compute clusters). Vulkan is loaded dynamically and uses compute/readback only—no
surface or swapchain. Set `OVERKEY_DISABLE_VULKAN=1` to force the CPU fallback, or
`OVERKEY_VULKAN_DEBUG=1` to print the selected device and submitted-frame rate.

## Run

```bash
./build/overkey-tui         # scans ./maps (needs kitty/ghostty — see below)
./build/overkey-tui /path/to/maps
```

### Maps

The repo ships one bundled chart, **`maps/OverKey Sample/7K Tutorial.osu`** — a short
7K pattern with no audio or background, so the game has something to play on first
launch. Drop your own beatmaps into `maps/` alongside it (they stay out of git).

Point the game at a folder of beatmaps (1K–10K); non-mania and other key counts are
filtered out automatically. Both formats are supported:

- **osu!mania** `.osu` (archives: `.osz`)
- **Quaver** `.qua` (archives: `.qp`)

**Just drop the archive in.** On launch the game spawns a background thread that scans
`maps/` for `.osz`/`.qp` packages and unpacks each into a sibling folder (`My Song.osz`
→ `My Song/`). It's **incremental**: every package appears in the song list the moment it
finishes extracting — no need to restart, and you can drop archives in before launch. The
original archive is left untouched, and a package whose folder already exists is skipped
(no re-extract, no overwrite), so it's safe to relaunch.

You can still extract by hand if you prefer:

```bash
unzip "Some Song.osz" -d maps/SomeSong    # osu
unzip "12345.qp"      -d maps/SomeQuaver  # quaver
```

> osu! **lazer** stores beatmaps in a Realm database + hashed content store, so its
> folder is not directly readable — use the bundled importer instead (see below).

### Import from osu!(lazer) & Quaver — `tools/map-import/`

A small Node.js tool that pulls your **existing local** libraries into `maps/` —
no re-downloading, no manual exporting:

```bash
cd tools/map-import
npm install        # one-time (fetches the realm package for reading lazer's DB)
node import.js
```

- **osu!(lazer)**: reads `client.realm` read-only (dynamic schema, never touches
  the DB) and materialises each mania beatmap set as `maps/Lazer/<OnlineID> <Artist> - <Title>/`.
  Use `--all` to import every ruleset, not just mania. Your collections are written to
  `maps/Lazer/collection.db`; press `c`, then `i` in the game to add them.
- **Quaver**: finds your Steam install (all libraries, incl. Flatpak; honors a
  custom `SongDirectory` in `quaver.cfg`) and mirrors every song folder into
  `maps/Quaver/`.
- Files are **hard-linked** (zero extra disk; `--copy` to force copying), existing
  folders are skipped, and lazer-side deletions are respected — so re-running it
  after downloading new maps is instant and safe. `--dry-run` previews, `--maps`
  changes the target, `--no-lazer` / `--no-quaver` skip a source.

If your npm blocks install scripts and `require("realm")` fails afterwards, run
`npm install-scripts approve realm && npm rebuild realm` once inside
`tools/map-import/`.

### Controls

| | |
|---|---|
| Lanes (7K default) | `S D F Space J K L` |
| Lanes (6K default) | `S D F J K L` |
| Lanes (5K default) | `D F Space J K` |
| Lanes (4K default) | `D F J K` |
| Lanes (8K / 9K / 10K default) | `A S D F J K L ;` / with `Space` in the middle / with `V N` in the middle |
| Lanes (1K / 2K / 3K default) | `Space` / `F J` / `F Space J` |
| Pause | `Esc` |
| Quick retry | `` ` `` / `~` |
| Scroll speed | `3` slower / `4` faster |
| Settings (from menu) | `Tab` |
| Mods (from menu) | `m`, then `↑` `↓` select / `←` `→` change / `a` auto-play / `r` reset all |
| Search maps (in menu) | `/`, Esc clears |
| Key-count filter (in menu) | `1`–`9`, `0` = 10K |
| Sort/group songs | `s` key, `S` order |
| View best-run result (in menu) | `r` |
| Play history (in menu) | `h`, then `Enter` details / `w` watch replay / `e` export / `d` delete replay |
| osu! and Quaver replays (in menu) | `i`, then `Enter` watch |
| Watching a replay | `Space` pause / `←` `→` 5 s / `h` `l` 30 s / `↑` `↓` speed 0.25x–4x |
| Statistics (in menu) | `t`, then `←` `→` key count |
| Practice a section (in menu) | `x`, then `↑` `↓` start or end / `←` `→` `h` `l` move / `-` `=` rate / `t` `g` target; while playing `↑` `↓` rate / `←` `→` start or end here |
| Favorite / favorites only (in menu) | `f` / `F` |
| Collections (in menu) | `c`, then `Space` add or remove the map / `Enter` show / `n` new / `d` delete / `i` import |
| Map preview (in menu) | `F1` or `p`, then `←` `→` seek / `↑` `↓` map / `F1` `p` `Esc` close |
| All keys (in menu) | `?` |
| Menu navigate | `↑↓` or `j k`, Enter, `q` |

**Requires a terminal that supports the Kitty keyboard protocol** (kitty,
ghostty, …) — key-release events are needed to judge long notes. High-refresh terminals
give the smoothest scrolling.

### Calibration

After a play, the result screen shows your mean timing error and a suggested audio
offset. Set it under `Tab → Audio offset` so judgment lines up with the music.

Set the audio offset first. If notes then still *look* early or late against the
judgment line, adjust `Visual offset`: it moves only the picture, never judgment.
Or turn on `Auto audio offset`: after every
recorded play the audio offset follows the timing errors of your last 10 plays.
Recalibrate when you change headphones or speakers.

## Architecture

```
include/play.h, src/play.cpp     core: PlaySession, SongClock, Judgment
include/map.h,  src/map.cpp       .osu parsing: loadBeatmap / loadBeatmapInfo / probeBeatmap
include/pp.h, src/pp.cpp          star rating, pp and Quaver difficulty (official algorithms)
include/rating_tracker.h, src/rating_tracker.cpp  judges input by osu!mania / Quaver rules
include/library.h, src/library.cpp  song-list sort keys, group buckets, metric loading
include/search.h, src/search.cpp  search query parsing and matching
include/mods.h, src/mods.cpp      mods, play rules and score groups
include/scores.h, src/scores.cpp  play history file, bests per map / rate / rules
include/replay.h, src/replay.cpp  input recording
include/replay_store.h, src/replay_store.cpp  replay folder size limit
include/calibration.h, src/calibration.cpp  audio offset from recent plays
include/hitsounds.h, src/hitsounds.cpp  sample files of each note
include/time_stretch.h, src/time_stretch.cpp  changes speed without changing pitch
include/ghost.h, src/ghost.cpp    score of a replay over time
include/collections.h, src/collections.cpp  named groups of maps, osu! collection.db
include/foreign_replay.h, src/foreign_replay.cpp  .osr and .qr files (with lzma, md5, binary_io)
include/practice.h, src/practice.cpp  practice section selection
include/scroll.h, src/scroll.cpp  SV / BPM changes to scroll positions
include/stats.h, src/stats.cpp    statistics across all plays
include/metric_cache.h, src/metric_cache.cpp  menu state + sort/difficulty metrics disk cache
include/map_import.h, src/map_import.cpp  background .osz/.qp unpacker (MapImporter, miniz)
include/settings.*                Settings struct + load/save
include/tui.h, src/tui.cpp        terminal layer: raw mode, Kitty input, eighth-block canvas
include/kitty_gfx.h, src/kitty_gfx.cpp  Kitty image placement (round notes, backgrounds)
include/frame_pacer.h, src/frame_pacer.cpp  frame cadence and thread scheduling
src/tui_main.cpp                  entry point and screen switching
src/app/                          screens: menu, gameplay, settings, mods, history, stats, ... + shared UI helpers
include/rl_compat.h, src/rl_compat.cpp  raylib-compatible audio/image shim (miniaudio + stb)
include/raii.h                    RAII wrappers for music/sound resources
tests/test_core.cpp               unit tests for the logic core
tests/smoke.py                    runs the game in a virtual terminal
tools/map-import/                 Node tool: import osu!(lazer) + Quaver libraries into maps/
```

CMake builds an `overkey_core` static library linked into the `overkey-tui` executable.

## Tests

The logic core (map parsing, judgment, scoring, clock) is covered by headless unit
tests:

```bash
cmake --build build -j
ctest --test-dir build --output-on-failure
```

`tests/smoke.py` (also run by `ctest` when Python 3 is installed) starts the real game in a
virtual terminal and checks text and image positions: menu, preview, auto-play, a played
song with its replay, and window resizing. Run a single one with
`python3 tests/smoke.py build/overkey-tui test_play`.
