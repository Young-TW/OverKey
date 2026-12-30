# Implementation notes

Hard-won fixes and design decisions in OverKey — the non-obvious things that
took real debugging, kept here so they aren't rediscovered.

## Smooth scrolling

- **Never read the play cursor as "now".** It jumps once per audio block, and the
  engine pre-mixes in fixed 240-frame chunks, so it also runs ahead of what was
  output by a varying amount (±3 ms measured, 1.4 ms rms).
- **Use stamped blocks instead.** After each block the audio thread records "song
  position ↔ time it leaves the speaker"; `GetMusicAudibleMs(music, t)`
  extrapolates to any `t` (0.006 ms rms). It returns nothing right after
  play/seek/resume, when stopped, or if the device stalls.
- **`SongClock` advances by frame delta and slews toward that position** (500 ms
  time constant, at most 1 % speed change). It used to ignore any error under
  100 ms, so start-up error and sound-card drift stayed for the whole song.
  Slewing toward the *raw cursor* is what caused the old ~13 Hz wobble; it is only
  safe on the continuous position. Start, seek and resume align directly.

## TUI rendering & smoothness

- **Synchronized output:** wrap each frame in DEC mode 2026
  (`\e[?2026h` … `\e[?2026l`) so kitty/ghostty present frames atomically (no
  tearing).
- **Pacing:** `FramePacer` sleeps until shortly before the deadline, then spins
  the rest. The spin length adapts to the measured wake-up lateness (50 µs–1 ms).
  Never `sleep_for(delta)` (accumulates jitter), and never `yield()` in the spin:
  on a busy machine that gives the core away and misses the deadline. Frame
  target is 500 fps; a clearly late frame restarts the cadence from now, so it
  isn't followed by an extra-short one.
- **Real-time scheduling:** `RealtimeScope` puts the frame loop and the terminal
  writer in the time-constraint class on macOS, or `SCHED_RR` on Linux. Linux
  needs an `rtprio` limit (`/etc/security/limits.d`); without it the call fails
  silently and normal scheduling is used. Difficulty workers run at low priority,
  so the frame thread only ever `try_lock`s data shared with them.
- **Backpressure — skip frames, never queue them.** The writer queue used to be
  unbounded: with a terminal that drained slower than 500 fps produced, the FPS
  meter still read ~500 while the picture fell *seconds* behind the music. Now a
  frame is drawn only when `Terminal::ready()` (everything before it is written);
  input, judgment and audio still run every tick. The FPS meter counts only
  frames that were sent, so it shows what the terminal can really take.
- **Send less:** unchanged frames emit nothing, only changed colour components
  are sent, and kitty placements are re-sent only when they change
  (`PlacementDiff`), inside the same synchronized update as the text. Call
  `PlacementDiff::invalidate()` after retransmitting an image: that drops its
  placements even though the placement strings are identical.
- **Scan only live notes:** `PlaySession` sorts by start time and exposes
  `firstActive()`, so per-frame loops cost the visible notes, not the whole map.
- Measured on an M1, 9.4k-note map, 170x50 pty, before → after. Frame loop
  interval max: 26 → 2.06 ms idle, 23 → 2.00 ms with 8 CPU hogs. Output latency
  p99 on a 600 KB/s terminal: 8600 → 2 ms.
- **Keep O(ms) recomputes off the frame thread.** Difficulty is computed once when a map
  loads: `OsuTimedStars` stores the star rating after every note, so the live pp counter
  is a table lookup.
- **Make the FPS meter cheap.** Fully sorting the sample window every 20 frames
  made the meter itself a periodic frametime spike. It now partial-sorts just the
  worst 1 % into a reused buffer, twice a second.
- **Eighth-block canvas:** glyphs U+2581..2588 give `rows*8` vertical
  resolution with full per-cell truecolor; `PixelCanvas` diffs against the
  previous frame and emits only changed cells.

## TUI input (Kitty keyboard protocol)

- Push the protocol with flags `1|2|4|8` (`\e[>15u`). Flag 4 adds the shifted
  character; `KeyEvent::code` stays the unshifted key (lanes), `text()` is what was typed. Flag 8 (report all keys as
  escapes) + flag 2 (event types) are required to get key **release** events for
  plain letters, which long notes need.
- Kitty reports letters as lowercase codepoints; normalize to lowercase when
  matching against `Settings` (which store letter binds uppercase).

## Asynchronous loading — the big one

Symptom: hovering a new song in the menu dropped the 1 % low to ~10 FPS, while
staying perfectly smooth on the same song. A per-frame timing log pinned the
cause exactly.

**Root cause:** the preview *adopt* step ran `SeekMusicStream` **on the main
thread**, and **MP3 has no seek table** — the decoder scans/decodes from the
start of the file to the target. Seeking to a chorus point ~44 s in cost
**77–226 ms**, stalling the frame.

Two things the TUI main loop must therefore never do:

1. `LoadMusicStream` / `SeekMusicStream` an MP3 (decode-bound, tens–hundreds of ms).
2. A large `write()` to the terminal (a kitty image is tens of KB; a full PTY
   buffer blocks `write()`).

**Fixes in place:**

- **Background writer thread** — `Terminal::write` only enqueues; a dedicated
  thread drains the queue to stdout. The main loop never blocks on terminal I/O,
  so big kitty image writes are free.
- **Single persistent loader thread** — a queue-based worker
  (`Loader::submit` returns a `future`; `Loader::post` is fire-and-forget)
  replaces per-switch `std::async`, eliminating thread-creation churn. All three
  loads (beatmap info, audio, cover) run on it.
- **Preview load+play+seek all on the loader.** It returns an already-playing,
  already-seeked `Music`; the main thread just swaps it in and hands the old
  stream back to the loader for `UnloadMusicStream` (`MusicRes::release`).
- **Async info + cover.** Info parsing is debounced 80 ms so scrolling doesn't
  spawn work per step. Cover decode/encode/base64 runs on the loader; a cover
  change repaints only the panel region (`PixelCanvas::invalidate`) instead of a
  full-screen `forceRedraw`.

**Debugging heuristic:** if something is "already async" but still drops frames,
suspect main-thread work in the *adopt* step (seek / unload / large write), not
the load itself.

## Headless build — raylib-free audio/image (`OVERKEY_HEADLESS`)

The game needs **audio** (music + hit sounds) and **image** handling (Kitty
cover art / round-note PNGs) without any windowing stack. An earlier
raylib-based build failed on headless machines (`OPENGL_INCLUDE_DIR NOTFOUND`
on a compute cluster) because raylib's CMake always builds its full
GLFW/OpenGL/X11 stack. (Note: the old raylib GUI frontend has since been
removed entirely; the TUI is the only frontend.)

Fix: a small raylib-compatible shim (`include/rl_compat.h` + `src/rl_compat.cpp`)
that reimplements exactly the raylib audio/image API the game uses, over
[miniaudio](https://github.com/mackron/miniaudio) (audio) and
[stb](https://github.com/nothings/stb) (`stb_image` / `stb_image_write` /
`stb_image_resize2`, plus `stb_vorbis` for Ogg, which miniaudio doesn't bundle).
Types/signatures match raylib so the calling code barely changes. With
`OVERKEY_HEADLESS` defined, `raii.h` pulls the shim (it is the only build mode
now). The binary needs only libstdc++/m/c (ALSA/PulseAudio are `dlopen`ed by
miniaudio at runtime).

**Bonus:** the shim **fully decodes** each track to PCM up front (mp3/wav/flac
via `ma_decoder`, ogg via stb_vorbis) and plays it through a `ma_audio_buffer` on
the miniaudio engine. That makes `SeekMusicStream` an **O(1) PCM-frame jump** —
the "MP3 has no seek table" stall below simply cannot happen on the TUI anymore
(the async-adopt machinery still stands but the seek itself is now free). Cost:
~30 MB RAM for a decoded 3-minute stereo track, fine anywhere. `UpdateMusicStream`
is a no-op because the engine mixes on its own thread.

## Audio output latency vs. judgment clock (TUI)

Symptom: "music feels later than the chart" even with `audioOffsetMs=0`, while
osu!/Quaver feel accurate untouched.

- **Cause 1 — device buffering:** miniaudio's default device config gives the
  PulseAudio backend ~19 ms periods × 4 periods of internal queueing (measured
  75 ms). The engine now requests `periodSizeInFrames=240` (5 ms, the
  osu!/Quaver BASS 5–10 ms class). Safe here because every clip is pre-decoded
  PCM, so the audio callback load is trivial.
- **Cause 2 — submission ≠ audible:** the speakers lag the mixer by the whole
  pipeline. Judging against the raw cursor = music systematically late.
  - **macOS:** an AudioUnit render notification gives the exact host time each
    block reaches the hardware; device + stream latency are added on top. Both are
    refreshed when the output device changes (e.g. Bluetooth).
  - **Elsewhere:** estimated from the device internals plus PulseAudio's actual
    `tlength`. Residual error is absorbed by the result-screen calibration.
  - The pulse struct types live in miniaudio's implementation region, so
    `rl_compat.cpp` duplicates the small ABI structs.
- **Keys are timed on arrival.** A reader thread stamps input bytes
  (`KeyEvent::at`); judgment uses the song time at that instant, not at the frame
  that processed it (mean error 1.23 → 0.05 ms). The clock ticks *before* input.
- **Two offsets:** audio offset moves judgment and picture together; visual offset
  moves only the picture, for display lag. Both are real milliseconds and are
  scaled by the rate mod.
- **Auto-play hit sounds are sent early** by the output latency so they land on the
  music. That makes auto-play a by-ear check of chart vs. music timing.

## Kitty image notes (Round, shape 2)

- **Never emit a row below 1.** Notes entering from the top produced
  `\e[-2;5H`. The terminal ignores that, so the image was drawn wherever the
  cursor happened to be: a note flashing in the wrong place, in another lane's
  colour. `placeCircle` crops the source image at the screen edges instead.
- **Move by re-placing the same image + placement id**, which replaces it without
  flicker. `PlacementDiff` deletes only what disappeared; clearing everything each
  frame flickered.
- **Position in pixels** with the `Y` cell offset. Whole-cell steps never lined up
  with the 1/8-cell long-note body.
- **Generate sprites at the exact pixel size and fill transparent pixels with the
  note colour.** Scaled, transparent-black pixels bleed a dark fringe.

## Text above images

- Kitty images cover text by default (`z` >= 0). While the pause menu is open the round notes are
  placed with `z=-1`, which draws them under text but above cell backgrounds.
- `drawBigLabel` therefore writes `█▀▄` as *text*. `drawBigText` uses the pixel layer, which any
  text in the same cell replaces, and whose top-aligned cells are painted with the background
  colour, so an image would cover them.

## Replay playback

- Seeking rebuilds the session and feeds every event up to the target. That gives exactly the
  state normal playback reaches, and costs far less than keeping snapshots.
- Playback speed changes the clock and the music, never event times, so the result is the same at
  any speed. Offsets are real milliseconds and scale with it.
- `SongClock::seek` must forget the last audio position. Otherwise audio is ignored after a
  backward jump until it passes the old position again.

## osu! and Quaver replays

- The osu!mania judge was checked against 143 real lazer scores: the counts of every recent score
  without long notes match exactly. With long notes a few tails differ by one step, because replays store
  whole milliseconds while the tail window is divided by 1.5. The original play was judged on
  fractional times, so the file cannot reproduce it, not even in osu!.
- Letting go in the middle of a long note breaks the combo in lazer without adding a judgement.
- The Quaver judge was checked against `VirtualReplayPlayer` with 72 generated plays (1K-10K, scratch,
  rates, mods): counts, combo and accuracy agree. Scores can differ by up to 0.05 %, since the
  order of judgements within one millisecond changes the multiplier.
- `VirtualReplayPlayer` handles time-outs only at frames, so exported `.qr` files need a frame at every
  time-out, like the real client writes.
- Quaver signs a replay with an MD5 over its fields, with the accuracy formatted like C#
  `float.ToString()` (shortest text that reads back to the same value).

## Smoke test

`tests/smoke.py` parses only the escape sequences the game emits. A new kind of sequence is reported
as an error: teach `Screen` about it. For half a second after a resize, positions are not checked,
because frames for the old size may still be in the pipe.

## Music stop/retry quirk

`StopMusicStream` on a **paused** stream doesn't rewind — resume first, then
stop, so retry restarts audio from 0.

## Difficulty, pp and rating

`pp.cpp` ports ppy/osu (`ManiaDifficultyCalculator` 20241007) and Quaver.API
(`DifficultyProcessorKeys` 0.0.5). Apparent upstream bugs are kept on purpose:

- osu!: notes go through the unstable legacy .NET sort; the order of simultaneous notes
  changes the star rating.
- Quaver: for odd key counts the whole note list is appended again for the second pass,
  on top of the first pass's merged chords and accumulated strain.
- Compile with `-ffp-contract=off`; C# never fuses multiply-add.

- Quaver: scratch-lane notes count towards note density but not towards strain.

Reference values in `testOfficialDifficulty` come from running the official C# packages on
the same generated charts. When upstream changes, regenerate them and bump
`kDifficultyVersion` so cached difficulties are recomputed.

`rating_tracker.cpp` replays input through each game's rules. The Quaver side matches
`VirtualReplayPlayer`, which is what the Quaver client uses for its rating display.
