#!/usr/bin/env python3
"""在虛擬終端機裡實際執行 overkey-tui，檢查畫面文字與圖片位置。

用法：python3 tests/smoke.py build/overkey-tui
只用標準函式庫。每個測試都在獨立的暫存目錄執行，不會碰到使用者的設定與成績。
"""
import base64
import fcntl
import hashlib
import os
import pty
import re
import select
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import termios
import threading
import time
import unicodedata
import wave
import zlib

CELL_W, CELL_H = 10, 20
UP, DOWN, RIGHT, LEFT = "A", "B", "C", "D"
ENTER, ESC, TAB, SPACE = 13, 27, 9, 32
BACKGROUND_ID = 200
RESULT_PANEL_ID = 201


class Screen:
    """只解析 OverKey 會送出的序列：游標定位、文字、kitty 圖片。"""

    def __init__(self, cols, rows):
        self.lock = threading.RLock()
        self.buf = b""
        self.errors = []
        self.images = {}      # id -> 已傳完
        self.intro_updates = 0
        self.intro_sizes = []
        self.intro_png_valid = False
        self.intro_payload = None
        self.placements = {}  # (id, placement) -> dict(row, col, 其餘參數)
        self.pending = None
        self.x = self.y = 0
        self.color = (0, 0, 0)  # 目前的背景色
        self.settle_until = 0.0
        self.resize(cols, rows)

    def resize(self, cols, rows):
        with self.lock:
            self.cols, self.rows = cols, rows
            self.grid = [[" "] * cols for _ in range(rows)]
            self.background = [[(0, 0, 0)] * cols for _ in range(rows)]
            self.settle_until = time.time() + 0.5  # 舊尺寸的幀可能還在路上

    def text(self):
        with self.lock:
            return "\n".join("".join(r) for r in self.grid)

    def row(self, y):
        with self.lock:
            return "".join(self.grid[y])

    def error(self, message):
        if time.time() > self.settle_until and len(self.errors) < 20:
            self.errors.append(message)

    def feed(self, data):
        with self.lock:
            self.buf += data
            while self.buf:
                used = self.step()
                if used == 0:
                    break
                self.buf = self.buf[used:]

    def step(self):
        b = self.buf
        if b[0] != 0x1B:
            n = 1 if b[0] < 0x80 else 2 if b[0] < 0xE0 else 3 if b[0] < 0xF0 else 4
            if len(b) < n:
                return 0
            self.put(b[:n].decode("utf-8", "replace"))
            return n
        if len(b) < 2:
            return 0
        if b[1:2] == b"_":
            end = b.find(b"\x1b\\")
            if end < 0:
                return 0
            self.graphics(b[3:end].decode("ascii"))
            return end + 2
        if b[1:2] == b"[":
            m = re.match(rb"\x1b\[([0-9;:?<>=]*)([@-~])", b)
            if not m:
                return 0
            if m.group(2) == b"H":
                row, col = (m.group(1).decode() or "1;1").split(";")
                self.y, self.x = int(row) - 1, int(col) - 1
                if not (0 <= self.y < self.rows and 0 <= self.x < self.cols):
                    self.error(f"cursor outside the screen: row {row} col {col}")
            if m.group(2) == b"m":
                bg = re.search(rb"48;2;(\d+);(\d+);(\d+)", m.group(1))
                if bg:
                    self.color = tuple(int(v) for v in bg.groups())
                elif m.group(1) == b"0":
                    self.color = (0, 0, 0)
            return m.end()
        self.error(f"unexpected escape {b[:4]!r}")
        return 2

    def put(self, ch):
        width = 2 if unicodedata.east_asian_width(ch) in "WF" else 1
        if 0 <= self.y < self.rows and self.x + width <= self.cols:
            self.grid[self.y][self.x] = ch
            self.background[self.y][self.x] = self.color
            if width == 2:
                self.grid[self.y][self.x + 1] = ""
        self.x += width

    def graphics(self, body):
        control, _, payload = body.partition(";")
        p = dict(kv.split("=", 1) for kv in control.split(",") if kv)
        first = "a" in p
        if self.pending is not None and not first:  # 分塊傳輸的後續
            p = {**self.pending, "m": p.get("m", "0")}
        action = p.get("a", "t")
        if action == "d":
            if p["d"] == "A":
                self.images.clear()
                self.placements.clear()
            elif p["d"] == "a":
                self.placements.clear()
            else:
                self.placements.pop((int(p["i"]), int(p["p"])), None)
            return
        image = int(p.get("i", 0))
        if action in "tT":
            if first:
                self.intro_payload = bytearray() if image == 300 else None
            if image == 300 and self.intro_payload is not None:
                self.intro_payload.extend(payload.encode("ascii"))
            self.pending = p if p.get("m") == "1" else None
            if self.pending is None:
                self.images[image] = True
                if image == 300:
                    self.intro_updates += 1
                    png = base64.b64decode(self.intro_payload)
                    if png[:8] == b"\x89PNG\r\n\x1a\n":
                        self.intro_sizes.append(struct.unpack(">II", png[16:24]))
                    if not self.intro_png_valid:
                        # 不只檢查 IHDR：CRC 與完整 IDAT/zlib stream 也要正確，
                        # 避免快速 PNG encoder 產生 Kitty 無法解碼的資料。
                        try:
                            offset, compressed = 8, bytearray()
                            while offset < len(png):
                                size = struct.unpack(">I", png[offset:offset + 4])[0]
                                kind = png[offset + 4:offset + 8]
                                data = png[offset + 8:offset + 8 + size]
                                crc = struct.unpack(">I", png[offset + 8 + size:offset + 12 + size])[0]
                                assert zlib.crc32(kind + data) & 0xffffffff == crc
                                if kind == b"IDAT":
                                    compressed.extend(data)
                                offset += size + 12
                            raw = zlib.decompress(compressed)
                            assert len(raw) == (3840 * 4 + 1) * 2160
                            assert all(raw[y * (3840 * 4 + 1)] == 0 for y in range(2160))
                            self.intro_png_valid = True
                        except (AssertionError, IndexError, struct.error, zlib.error) as error:
                            self.error(f"invalid startup PNG: {error}")
                    self.intro_payload = None
                if action == "T":
                    self.place(image, int(p.get("p", 0)), p)
            return
        if image not in self.images:
            self.error(f"placing image {image} before it was sent")
        self.place(image, int(p.get("p", 0)), p)

    def place(self, image, placement, p):
        item = {k: int(v) for k, v in p.items() if v.lstrip("-").isdigit()}
        item.update(row=self.y, col=self.x)
        width = item.get("c") or -(-item.get("w", CELL_W) // CELL_W)
        if self.y < 0 or self.x < 0 or self.x + width > self.cols:
            self.error(f"image {image} outside the screen: {item}")
        self.placements[(image, placement)] = item


class Game:
    def __init__(self, binary, workdir, cols=120, rows=40):
        self.binary = binary
        self.pending = None
        self.screen = Screen(cols, rows)
        self.master, slave = pty.openpty()
        self.set_size(cols, rows)
        self.stderr = open(os.path.join(workdir, "stderr.txt"), "wb")
        self.proc = subprocess.Popen(
            [binary], cwd=workdir, stdin=slave, stdout=slave, stderr=self.stderr,
            start_new_session=True)
        os.close(slave)
        self.alive = True
        self.reader = threading.Thread(target=self.read, daemon=True)
        self.reader.start()

    def read(self):
        while self.alive:
            if not select.select([self.master], [], [], 0.05)[0]:
                continue
            try:
                data = os.read(self.master, 1 << 16)
            except OSError:
                return
            if not data:
                return
            self.screen.feed(data)

    def set_size(self, cols, rows):
        fcntl.ioctl(self.master, termios.TIOCSWINSZ,
                    struct.pack("HHHH", rows, cols, cols * CELL_W, rows * CELL_H))

    def resize(self, cols, rows):
        self.screen.resize(cols, rows)
        self.set_size(cols, rows)

    def send(self, key, event):
        if key in (UP, DOWN, LEFT, RIGHT):
            seq = f"\x1b[1;1:{event}{key}"
        elif isinstance(key, int):
            seq = f"\x1b[{key};1:{event}u"
        elif key.isupper():
            seq = f"\x1b[{ord(key.lower())}:{ord(key)};2:{event}u"
        elif key == "?":
            seq = f"\x1b[47:63;2:{event}u"
        else:
            seq = f"\x1b[{ord(key)};1:{event}u"
        if self.pending is not None:
            self.pending += seq.encode()
        else:
            os.write(self.master, seq.encode())

    def burst(self, *keys):
        """一次送出多個按鍵，讓遊戲在同一幀收到。"""
        self.pending = b""
        for key in keys:
            self.send(key, 1)
            self.send(key, 3)
        data, self.pending = self.pending, None
        os.write(self.master, data)

    def press(self, *keys):
        for key in keys:
            self.send(key, 1)
            self.send(key, 3)
            time.sleep(0.03)

    def wait(self, condition, what, timeout=10.0):
        deadline = time.time() + timeout
        while time.time() < deadline:
            if self.proc.poll() is not None:
                raise AssertionError(f"exited with {self.proc.returncode} waiting for {what}")
            with self.screen.lock:
                if condition(self.screen):
                    return
            time.sleep(0.02)
        raise AssertionError(f"timed out waiting for {what}\n{self.screen.text()}\n"
                             f"placements: {self.screen.placements}")

    def see(self, text, timeout=10.0):
        self.wait(lambda s: text in s.text(), repr(text), timeout)

    def gone(self, text, timeout=10.0):
        self.wait(lambda s: text not in s.text(), f"{text!r} to disappear", timeout)

    def quit(self):
        self.press("q")
        try:
            code = self.proc.wait(10)
        except subprocess.TimeoutExpired:
            raise AssertionError(f"did not quit\n{self.screen.text()}")
        if code != 0:
            raise AssertionError(f"exit code {code}")
        if self.screen.errors:
            raise AssertionError("\n".join(self.screen.errors))

    def close(self):
        if not self.alive:
            return
        if self.proc.poll() is None:
            os.killpg(self.proc.pid, signal.SIGKILL)
            self.proc.wait()
        self.alive = False
        self.reader.join()
        os.close(self.master)
        self.stderr.close()


# ---- 測試資料 ----

def write_png(path, width, height):
    def chunk(kind, data):
        body = kind + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body))
    rows = b"".join(b"\0" + bytes((x * 255 // width, y * 255 // height, 128)[i]
                                  for x in range(width) for i in range(3))
                    for y in range(height))
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" +
                chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) +
                chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def write_wav(path, seconds):
    with wave.open(path, "wb") as f:
        f.setnchannels(1)
        f.setsampwidth(2)
        f.setframerate(22050)
        f.writeframes(b"\0\0" * int(22050 * seconds))


def write_map(folder, title, keys, notes, version="Normal", audio=True, background=True):
    os.makedirs(folder, exist_ok=True)
    if background:
        write_png(os.path.join(folder, "bg.png"), 160, 90)
    if audio:
        write_wav(os.path.join(folder, "audio.wav"), 12)
    lines = ["osu file format v14", "", "[General]",
             "AudioFilename: " + ("audio.wav" if audio else ""), "Mode: 3", "PreviewTime: 0", "",
             "[Metadata]", f"Title:{title}", "Artist:Smoke", f"Version:{version}", "",
             "[Difficulty]", f"CircleSize:{keys}", "OverallDifficulty:7", "", "[Events]"]
    if background:
        lines.append('0,0,"bg.png",0,0')
    lines += ["", "[TimingPoints]", "0,500,4,1,0,60,1,0", "", "[HitObjects]"]
    for lane, start, end in notes:
        x = (lane * 512 + 256) // keys
        lines.append(f"{x},192,{start},{128 if end else 1},0,{f'{end}:' if end else ''}0:0:0:0:")
    with open(os.path.join(folder, f"{version}.osu"), "w") as f:
        f.write("\n".join(lines) + "\n")


SETTINGS = {"musicVolume": 0, "effectVolume": 0, "noteShape": 2, "scrollSpeed": 1,
            "showIntro": 0}


def make_workdir(root, **settings):
    work = tempfile.mkdtemp(dir=root)
    write_map(os.path.join(work, "maps", "alpha"), "Alpha Song", 4,
              [(i % 4, 500 + i * 200, 800 + i * 200 if i % 5 == 0 else 0) for i in range(12)])
    write_map(os.path.join(work, "maps", "beta"), "Beta Song", 7,
              [(i % 7, 500 + i * 150, 0) for i in range(14)], audio=False, background=False)
    with open(os.path.join(work, "overkey.cfg"), "w") as f:
        for key, value in {**SETTINGS, **settings}.items():
            f.write(f"{key}={value}\n")
    return work


# ---- 測試 ----

def has_cover(s):
    return (0, 0) in s.placements


def in_panel(s):
    """封面須完整落在右側面板內。"""
    p = s.placements.get((0, 0))
    return p is not None and p["col"] >= s.cols // 2 and p["row"] >= 4 and \
        p["col"] + p["c"] <= s.cols and p["row"] + p["r"] <= s.rows


def test_menu(game, work):
    game.see("Alpha Song")
    game.see("Beta Song")
    game.wait(in_panel, "the cover inside the panel")
    game.press(DOWN)
    game.wait(lambda s: not has_cover(s), "the cover to go away on a map without one")
    game.press(UP)
    game.wait(in_panel, "the cover to come back")
    for cols, rows in ((90, 30), (60, 20), (150, 45)):
        game.resize(cols, rows)
        time.sleep(0.6)
        game.see("OVERKEY")
        game.wait(in_panel, f"the cover at {cols}x{rows}")
    game.quit()


def test_menu_hints(game, work):
    game.resize(70, 24)
    time.sleep(0.6)
    game.see("? all keys")
    game.see("q quit")
    game.wait(in_panel, "the cover")
    game.press("?")
    game.see("KEYS")
    game.wait(lambda s: not s.placements, "the cover to be hidden by the key list")
    for _ in range(60):
        if "grade>=A" in game.screen.text():
            break
        game.press(DOWN)
    game.see("grade>=A")
    game.press(ESC)
    game.see("OVERKEY")
    game.wait(in_panel, "the cover after closing the key list")
    game.quit()


def notes_on_screen(s):
    return {k: p for k, p in s.placements.items() if 1 <= k[0] <= 10}


def test_preview(game, work):
    game.wait(in_panel, "the cover")
    game.press("p")
    game.see("MAP PREVIEW")
    game.wait(lambda s: notes_on_screen(s), "round notes in the preview")
    game.wait(lambda s: (BACKGROUND_ID, 1) in s.placements, "the preview background")
    game.resize(100, 30)
    game.wait(lambda s: notes_on_screen(s), "round notes after resizing the preview")
    game.press("p")
    game.see("OVERKEY")
    game.wait(in_panel, "the cover after closing the preview")
    game.wait(lambda s: not notes_on_screen(s), "preview notes to be removed")
    game.quit()


def test_preview_mods(game, work):
    """Hidden：預覽標示 Mods，且音符不進入判定線附近的遮蔽區。"""
    game.see("Alpha Song")
    game.press("m", DOWN, DOWN, DOWN, DOWN, ENTER, UP, ENTER, ESC)
    game.see("MODS NLN HD")
    game.press("p")
    game.see("MODS NLN HD")
    game.wait(lambda s: notes_on_screen(s), "round notes in the preview")
    judge = game.screen.rows - 3 - 3
    deadline = time.time() + 3
    while time.time() < deadline:
        with game.screen.lock:
            low = max((p["row"] for p in notes_on_screen(game.screen).values()), default=0)
        if low > judge * 0.55:
            raise AssertionError(f"hidden note drawn at row {low}, judgment line {judge}")
        time.sleep(0.01)
    game.press("p", "q")
    game.proc.wait(10)


def playfield(s, keys, lane_width=12):
    """軌道左緣與右緣（格），公式同 laneCellsFor。"""
    lane = max(2, min((s.cols - 4) // keys, lane_width))
    left = (s.cols - lane * keys) // 2
    return left, left + lane * keys


def check_playfield(s, keys):
    left, right = playfield(s, keys)
    for (image, placement), p in s.placements.items():
        if image == BACKGROUND_ID:
            inside = p["col"] + p["c"] <= left or p["col"] >= right
            if not inside:
                raise AssertionError(f"background covers the playfield {left}..{right}: {p}")
        elif not left <= p["col"] < right:
            raise AssertionError(f"note outside the playfield {left}..{right}: {p}")


def check_result_backdrop(s, keys):
    """結算背景延伸到軌道下，獨立黑面板則完整覆蓋成績區並位於文字下。"""
    left, right = playfield(s, keys)
    background = s.placements.get((BACKGROUND_ID, 1))
    if not background or background["col"] > left or background["col"] + background["c"] < right:
        raise AssertionError(f"result background does not cover the playfield {left}..{right}: {background}")
    center = s.cols // 2
    stats_top = 10 if s.rows >= 20 else 6
    panel_left = max(0, center - 24)
    panel_top = max(0, stats_top - 1)
    panel_width = min(s.cols - 1, center + 18) - panel_left + 1
    panel_height = min(s.rows - 1, stats_top + 7) - panel_top + 1
    panel = s.placements.get((RESULT_PANEL_ID, 1))
    if not panel or (panel["row"], panel["col"], panel["c"], panel["r"], panel["z"]) != (
            panel_top, panel_left, panel_width, panel_height, -1):
        raise AssertionError(f"result score panel is not one opaque rectangle below text: {panel}")
    if panel["r"] == s.rows:
        raise AssertionError("result score panel still hides the full-height playfield background")
    if not background["z"] < panel["z"] < 0:
        raise AssertionError(f"incorrect result layer order: {background}, {panel}")


def lit_keys(s, keys):
    """判定線下方亮著的鍵位（軌道編號）。"""
    left, right = playfield(s, keys)
    width = (right - left) // keys
    return {k for k in range(keys) if s.background[s.rows - 2][left + k * width] != (0, 0, 0)}


def test_autoplay(game, work):
    game.see("Alpha Song")
    game.press("m", "a", ESC)
    game.see("MODS AUTO")
    game.press(ENTER)
    game.see("SCORE")
    game.see("AUTO")
    for cols, rows in ((120, 40), (80, 24), (140, 45)):
        game.resize(cols, rows)
        time.sleep(0.6)
        game.wait(lambda s: notes_on_screen(s) and (BACKGROUND_ID, 1) in s.placements,
                  f"notes and background at {cols}x{rows}")
        with game.screen.lock:
            check_playfield(game.screen, 4)
    game.see("RESULT")
    game.see("100.00%")
    game.see("MISS     0")
    game.wait(lambda s: (RESULT_PANEL_ID, 1) in s.placements,
              "the opaque result score panel")
    with game.screen.lock:
        check_result_backdrop(game.screen, 4)
    game.press(ENTER)
    game.see("OVERKEY")
    game.wait(in_panel, "the cover after playing")
    game.quit()
    if os.path.exists(os.path.join(work, "overkey-scores.txt")):
        raise AssertionError("auto-play was recorded as a score")


def test_play(game, work):
    """實際按鍵遊玩：暫停、重試、成績與重播存檔、觀看重播。"""
    def score():
        return re.search(r"SCORE +(\d+)", game.screen.text()).group(1)

    def status():
        return re.search(r"\d+:\d\d / \d+:\d\d", game.screen.text()).group(0)

    game.see("Alpha Song")
    game.press(DOWN)
    game.wait(lambda s: "> " in s.row(6) and "Beta" in s.row(6), "Beta Song to be selected")
    game.press(ENTER)
    game.see("SCORE")
    game.wait(notes_on_screen, "notes")
    for cols, rows in ((120, 40), (60, 20)):
        game.resize(cols, rows)
        time.sleep(0.6)
        game.press(ESC)
        game.wait(lambda s: s.text().count("\u2588") > 60, f"the pause menu at {cols}x{rows}")
        game.wait(lambda s: all(p.get("z", 0) < 0 for p in notes_on_screen(s).values()),
                  "notes to go below the pause menu")
        if os.environ.get("SMOKE_SHOW"):
            print(game.screen.text())
        game.press(ESC)
        game.wait(lambda s: s.text().count("\u2588") < 30, "the pause menu to close")
    game.press("`")
    deadline = time.time() + 20
    while "RESULT" not in game.screen.text() and time.time() < deadline:
        game.press(*"sdfjkl")  # 不按空白鍵：它同時會關閉結算畫面
    game.see("RESULT")
    played = score()
    game.press(ENTER)
    game.see("OVERKEY")
    replays = os.listdir(os.path.join(work, "replays"))
    if len(replays) != 1:
        raise AssertionError(f"expected one replay, found {replays}")
    game.press("h")
    game.see("HISTORY")
    game.press("d")
    game.see("always kept")
    game.press("e")
    game.see("saved replays/exported/")
    exported = os.path.join(work, "replays", "exported")
    for name in os.listdir(exported):
        shutil.copy(os.path.join(exported, name), os.path.join(work, "replays"))
    game.press(ESC)
    game.see("OVERKEY")
    game.press("i")
    game.see("judged here")
    lines = {k: re.search(k + r" +([\d /]+)", game.screen.text()).group(1).strip()
             for k in ("in the file", "judged here")}
    if lines["in the file"] != lines["judged here"]:
        raise AssertionError(f"exported counts differ: {lines}")
    game.press(ENTER)
    game.see("REPLAY")
    game.press(ESC, DOWN, DOWN, ENTER)
    game.see("REPLAYS FROM")
    game.press(ESC)
    game.see("OVERKEY")
    game.press("h")
    game.see("HISTORY")
    game.press("w")
    game.see("REPLAY")
    # 播放控制：暫停後時間不動，跳轉、變速，最後結果須與原成績相同
    game.press(SPACE)
    game.see("PAUSED")
    before = status()
    time.sleep(0.5)
    if status() != before:
        raise AssertionError(f"time moved while paused: {before} -> {status()}")
    game.press(RIGHT)
    game.wait(lambda s: status() != before, "a seek to change the time")
    game.press(LEFT, LEFT)
    game.see("0:00 / ")
    game.press(SPACE, UP, UP)
    game.see("4x")
    game.see("RESULT")
    if score() != played:
        raise AssertionError(f"replay scored {score()}, played {played}")
    game.press(ENTER)
    game.see("HISTORY")
    game.press(ESC)
    game.see("OVERKEY")
    # 第二場：與最佳成績即時比分
    game.resize(150, 45)
    game.press(ENTER)
    game.see("VS BEST")
    game.press(ESC, DOWN, DOWN, ENTER)
    game.see("OVERKEY")
    game.press("t")
    game.see("OSU PP TOTAL")
    game.press(RIGHT)
    game.see("LANE ACCURACY")
    game.see("needs at least two plays")
    if os.environ.get("SMOKE_SHOW"):
        print(game.screen.text())
    game.press(ESC)
    game.see("OVERKEY")
    game.quit()


def test_settings(game, work):
    game.resize(80, 24)
    game.see("Alpha Song")
    game.press(TAB)
    game.see("Audio offset")
    game.press(RIGHT)
    game.see("+5 ms")
    game.press(*[DOWN] * 11, ENTER, *"12ab3f")  # 外側軌道的顏色
    game.see("12AB3F")
    game.see("Custom")
    game.press(*[UP] * 11)
    game.press(UP)  # 環狀移到最後一個鍵位，須捲動才看得到
    game.wait(lambda s: re.search(r"> lane 4 +K", s.text()), "the last key binding")
    game.press(ENTER)
    game.see("press...")
    game.press("p")
    game.press(ESC)
    game.see("OVERKEY")
    game.quit()
    with open(os.path.join(work, "overkey.cfg")) as f:
        saved = f.read()
    for line in ("audioOffsetMs=5", "keys4=68,70,74,80", "replayLimitMB=200", "showIntro=0",
                 "customColors=12AB3F,EBEBEB,FFCB00", "theme=5"):
        if line not in saved:
            raise AssertionError(f"{line} not saved:\n{saved}")


def test_ten_keys(game, work):
    write_map(os.path.join(work, "maps", "ten"), "Ten Song", 10,
              [(i % 10, 500 + i * 100, 0) for i in range(20)], audio=False, background=False)
    game.press("q")
    game.proc.wait(10)
    game.close()
    game.__init__(game.binary, work, 150, 40)
    game.see("4K 7K 10K")
    game.press("4", "7")
    game.gone("Alpha Song")
    game.press("m", "a", ESC)
    game.see("AUTO")
    game.press(ENTER)
    game.see("SCORE")
    game.wait(lambda s: any(k[0] == 10 for k in s.placements), "a note in lane 10")
    with game.screen.lock:
        check_playfield(game.screen, 10)
    # 每 100ms 一個單點：鍵位按下時亮起、隨即熄滅，不會越積越多
    most = 0
    deadline = time.time() + 1.2
    while time.time() < deadline:
        with game.screen.lock:
            most = max(most, len(lit_keys(game.screen, 10)))
        time.sleep(0.005)
    if not 1 <= most <= 2:
        raise AssertionError(f"{most} keys lit at once")
    game.see("RESULT")
    game.see("100.00%")
    game.press(ENTER)
    game.see("OVERKEY")
    game.quit()


def test_practice(game, work):
    """自動遊玩的練習：達標後自動加速，遊玩中調整倍率與段落。"""
    game.see("Alpha Song")
    game.press("m", "a", ESC)
    game.see("MODS AUTO")
    game.press("x")
    game.see("PRACTICE")
    game.press("t")
    game.see("Target  85%")
    game.press(ENTER)
    game.see("loop 1")
    game.see("1.05x", 20)  # 第一輪 100%，自動加速
    game.press(UP, UP, UP)
    game.see("1.20x")
    game.press(DOWN)
    game.see("1.15x")
    game.wait(notes_on_screen, "notes")
    time.sleep(1.5)
    game.press(RIGHT)  # 終點移到這裡：段落變短，仍在循環
    game.wait(notes_on_screen, "notes after moving the end")
    game.press(ESC, DOWN, DOWN, ENTER)
    game.see("Rate    1.")
    game.wait(lambda s: "B" in s.text() and "0:02.7" not in s.text(), "the new end in the setup")
    game.press(ESC)
    game.see("OVERKEY")
    game.quit()


def test_collections(game, work):
    beta = open(os.path.join(work, "maps", "beta", "Normal.osu"), "rb").read()
    digest = hashlib.md5(beta).hexdigest().encode()
    with open(os.path.join(work, "maps", "collection.db"), "wb") as f:
        f.write(struct.pack("<ii", 20240101, 1) + b"\x0b\x08Imported" + struct.pack("<i", 2) +
                b"\x0b\x20" + digest + b"\x0b\x20" + b"0" * 32)
    game.see("Alpha Song")
    game.press("c")
    game.see("COLLECTIONS")
    game.burst("n", *"mine", ENTER)
    game.see('created "mine"')
    game.press("i")
    game.see("added 1 maps to 1 collections, 1 maps not in your library")
    game.press(ENTER)
    game.see("in mine   ")
    game.gone("Beta Song")
    game.press("c", UP, ENTER)
    game.see("in Imported")
    game.see("Beta Song")
    game.gone("Alpha Song")
    game.press("c", UP, ENTER)
    game.see("Alpha Song")
    game.quit()


def test_intro(game, work):
    """Kitty 全畫面動畫會連續更新、適應縮放；按鍵略過與自然結束都清理乾淨。"""
    def intro_gone(s):
        return all(image != 300 for image, _ in s.placements)

    game.wait(lambda s: s.intro_updates >= 1, "the first Kitty startup frame")
    game.wait(lambda s: s.intro_sizes and s.intro_sizes[-1] == (3840, 2160),
              "native 3840x2160 startup pixels")
    game.wait(lambda s: s.intro_png_valid, "a complete CRC-valid 4K PNG stream")
    game.press(SPACE)
    game.see("Alpha Song")
    game.wait(intro_gone, "the skipped startup image to be removed")
    game.quit()
    game.close()

    # 第二次啟動不按鍵，確認完整時間軸、4K 連續更新與縮放後自行交還選單。
    game.__init__(game.binary, work)
    game.wait(lambda s: s.intro_updates >= 3, "several Kitty startup frames")
    game.resize(90, 30)
    # 900x600 的終端等比放入 16:9，4K 圖佔 90x25 格，置中於第 3 列。
    game.wait(lambda s: any(image == 300 and p.get("c") == 90 and p.get("r") == 25 and
                            p.get("row") == 2
                            for (image, _), p in s.placements.items()), "the resized startup frame")
    game.see("Alpha Song")
    game.wait(intro_gone, "the finished startup image to be removed")
    if game.screen.intro_updates < 3:
        raise AssertionError("startup played fewer than three frames")
    game.quit()


test_intro.settings = {"showIntro": 1, "effectVolume": 0.01}


TESTS = [test_intro, test_collections, test_practice, test_ten_keys, test_settings, test_menu, test_menu_hints, test_preview, test_preview_mods, test_autoplay, test_play]


def main():
    binary = os.path.abspath(sys.argv[1])
    wanted = sys.argv[2:]
    root = tempfile.mkdtemp(prefix="overkey-smoke-")
    failed = 0
    try:
        for test in TESTS:
            name = test.__name__
            if wanted and name not in wanted:
                continue
            work = make_workdir(root, **getattr(test, "settings", {}))
            game = Game(binary, work)
            started = time.time()
            try:
                test(game, work)
                print(f"ok    {name}  ({time.time() - started:.1f}s)", flush=True)
            except AssertionError as e:
                failed += 1
                print(f"FAIL  {name}\n{e}", flush=True)
                if game.screen.errors:
                    print("\n".join(game.screen.errors))
            finally:
                game.close()
    finally:
        shutil.rmtree(root, ignore_errors=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
