#!/usr/bin/env python3
# HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
# Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
# the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

"""HITMAN Co-op in-game tests: drives the real game through the mod's test channel, with the test
bot (HitmanCoop-NetTest.exe bot) as the partner and a local relay, and writes what it saw.

    python -I tools/gametest/gametest.py --game "C:/.../steamapps/common/HITMAN 3" [scenarios...]
        scenarios: smoke (default), npc, restart, netsim, installers; "all" runs every one
        --keep        leave the tested build installed (default: put back what was there)
        --version V   the build to test (default: the one in plugin/Src/CoopText.h), from
                      _dist/HitmanCoop-V (run tools/package.ps1 first)
        --no-shots    no screenshots

Each run gets tools/gametest/results/<time>/: report.md and report.json (every check, passed or
not, with what was seen), HitmanCoop.log, the bot's and the relay's output, the status timeline
(status.jsonl) and screenshots. Steam copies only (it starts the game the way Steam does), and the
game must be closed when it starts. The game's files are backed up first and put back after.

What the scenarios check:
  smoke    the mod loads (version, the build for this game, the log's header, patches applied),
           the title screen comes up, the game closes cleanly, no crash report.
  npc      into Freeform Training, host, the bot joins (through a local relay): in sync, the
           partner's stand-in shows; the bot stands away from 47 so the host hands it NPCs:
           they become puppets here, follow the bot's positions (walking and standing), the
           sync check finds them in place, their AI is skipped; the bot stops sending them:
           they get their own AI back; the bot comes back: they return to the host.
  restart  (after npc) the mission restarted with the bot in it: no crash, in sync again.
  installers  no game needed: fake 3.300.1 and 3.290.1 game folders (with another mod already in),
           the Windows installer and, through WSL, the Linux one: the right build goes in, the
           other mod stays, uninstall puts everything back.
  netsim   no game needed (any PC, CI): the bot's host mode and the bot through a local relay that
           adds 60 ms each way, jitter and 3% loss: NPC hand-over, puppets following the bot's
           walking NPCs, the sync check, puppets released when their stream stops, the health line.
"""

import argparse
import datetime
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import gamecfg  # noqa: E402  (the game's encrypted settings file, as the setup reads and writes it)
STEAM_APP_ID = "1659040"


class Failed(Exception):
    pass


class SomeoneIsHere(Failed):
    def __init__(self):
        super().__init__("stopped: somebody is using the PC")



def exe_version(path):
    """The version numbers in a PE file's VS_FIXEDFILEINFO ("3.300.1"), as the mod reads them."""
    with open(path, "rb") as f:
        data = f.read()
    at = data.find(b"\xbd\x04\xef\xfe")
    while at >= 0:
        if at + 16 <= len(data) and struct.unpack_from("<I", data, at + 4)[0] == 0x00010000:
            ms, ls = struct.unpack_from("<II", data, at + 8)
            return f"{ms >> 16}.{ms & 0xFFFF}.{ls >> 16}"
        at = data.find(b"\xbd\x04\xef\xfe", at + 1)
    return "unknown"


class Report:
    def __init__(self, folder):
        self.folder = folder
        self.checks = []
        self.metrics = {}
        self.notes = []
        self.started = time.time()

    def check(self, name, ok, seen=""):
        self.checks.append({"name": name, "ok": bool(ok), "seen": str(seen)[:600], "at": round(time.time() - self.started, 1)})
        print(f"  [{'PASS' if ok else 'FAIL'}] {name}" + (f": {str(seen)[:200]}" if seen != "" else ""), flush=True)
        return bool(ok)

    def note(self, text):
        self.notes.append(text)
        print(f"  - {text}", flush=True)

    def write(self):
        passed = sum(c["ok"] for c in self.checks)
        with open(os.path.join(self.folder, "report.json"), "w", encoding="utf-8") as f:
            json.dump({"passed": passed, "total": len(self.checks), "checks": self.checks, "metrics": self.metrics, "notes": self.notes}, f, indent=2)
        lines = [f"# HITMAN Co-op game test, {datetime.datetime.now():%Y-%m-%d %H:%M}", "", f"**{passed} of {len(self.checks)} checks passed.**", ""]
        lines += ["| | Check | Seen |", "|---|---|---|"]
        for c in self.checks:
            lines.append(f"| {'PASS' if c['ok'] else '**FAIL**'} | {c['name']} | {c['seen'].replace('|', '/')[:300]} |")
        if self.metrics:
            lines += ["", "## Measured", ""] + [f"- {k}: {v}" for k, v in self.metrics.items()]
        if self.notes:
            lines += ["", "## Notes", ""] + [f"- {n}" for n in self.notes]
        with open(os.path.join(self.folder, "report.md"), "w", encoding="utf-8") as f:
            f.write("\n".join(lines) + "\n")
        return passed, len(self.checks)


class Game:
    """The game, the mod's test channel (a command file and the status JSON) and its log."""

    def __init__(self, folder, results, shots):
        self.folder = folder
        self.retail = os.path.join(folder, "Retail")
        self.mods = os.path.join(self.retail, "mods")
        self.results = results
        self.shots = shots
        self.cmd = os.path.join(results, "coop-cmd.txt")
        self.status_path = self.cmd + ".status"
        self.log_path = os.path.join(self.mods, "HitmanCoop.log")
        self.backup = os.path.join(results, "backup")
        self.backed_up = []
        self.process = None
        self.timeline = open(os.path.join(results, "status.jsonl"), "a", encoding="utf-8")
        self.last_status_line = None

    # --- installing the build under test, and putting things back -----------------------------

    def install(self, stage, log_level="debug"):
        version = exe_version(os.path.join(self.retail, "HITMAN3.exe"))
        payload = os.path.join(stage, "files")
        if not os.path.isfile(os.path.join(payload, "mods", "HitmanCoop.dll")):
            raise Failed(f"no build in {payload}: run tools/package.ps1 first")
        os.makedirs(self.backup, exist_ok=True)
        keep = [os.path.relpath(os.path.join(d, n), payload) for d, _, files in os.walk(payload) for n in files]
        keep += ["mods.ini", os.path.join("mods", "HitmanCoop.ini"), "thumbs.dat"]
        for rel in keep:
            src = os.path.join(self.retail, rel)
            if os.path.exists(src):
                dst = os.path.join(self.backup, rel)
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                shutil.copy2(src, dst)
            self.backed_up.append(rel)
        for d, _, files in os.walk(payload):
            for n in files:
                rel = os.path.relpath(os.path.join(d, n), payload)
                os.makedirs(os.path.dirname(os.path.join(self.retail, rel)), exist_ok=True)
                shutil.copy2(os.path.join(d, n), os.path.join(self.retail, rel))
        # 0.13.96: the game's own settings file tuned as the setup tunes it (restore() puts the
        # game's file back): the game must start and play with it.
        thumbs = os.path.join(self.retail, "thumbs.dat")
        self.thumbs_tuned = False
        if os.path.exists(thumbs):
            plain, ok = gamecfg.decrypt(open(thumbs, "rb").read())
            if ok and b"OnlineDisableAutoReconnect=1" in plain:
                open(thumbs, "wb").write(gamecfg.encrypt(plain.replace(b"OnlineDisableAutoReconnect=1", b"OnlineDisableAutoReconnect=0")))
                self.thumbs_tuned = True
        ini = os.path.join(self.retail, "mods.ini")
        text = open(ini, encoding="utf-8", errors="replace").read() if os.path.exists(ini) else ""
        if not re.search(r"^\s*\[HitmanCoop\]\s*$", text, re.I | re.M):
            with open(ini, "a", encoding="utf-8") as f:
                f.write(("" if text.endswith("\n") or not text else "\n") + "[HitmanCoop]\n")
        # The mod loader's first-start "send crash reports?" box sat over the game's pause menu: the
        # game stayed paused, its AI never ran, and knock-outs and kills did nothing (the "body"
        # failures in some runs). Answered here, as the setup does.
        text = open(ini, encoding="utf-8", errors="replace").read()
        if not re.search(r"^\s*crash_reporting\s*=", text, re.I | re.M):
            if re.search(r"^\s*\[sdk\]\s*$", text, re.I | re.M):
                text = re.sub(r"^(\s*\[sdk\]\s*)$", r"\1\ncrash_reporting = false", text, count=1, flags=re.I | re.M)
            else:
                text = "[sdk]\ncrash_reporting = false\n" + text
            open(ini, "w", encoding="utf-8").write(text)
        self.set_ini({("general", "test_control"): self.cmd, ("log", "level"): log_level})
        return version, os.path.basename(payload)

    def set_ini(self, values):
        """Sets keys in mods/HitmanCoop.ini, keeping everything else."""
        path = os.path.join(self.mods, "HitmanCoop.ini")
        lines = open(path, encoding="utf-8", errors="replace").read().splitlines() if os.path.exists(path) else []
        for (section, key), value in values.items():
            start = next((i for i, l in enumerate(lines) if l.strip().lower() == f"[{section}]"), None)
            if start is None:
                lines += [f"[{section}]", f"{key} = {value}"]
                continue
            end = next((i for i in range(start + 1, len(lines)) if lines[i].strip().startswith("[")), len(lines))
            at = next((i for i in range(start + 1, end) if lines[i].split("=")[0].strip().lower() == key), None)
            if at is None:
                lines.insert(end, f"{key} = {value}")
            else:
                lines[at] = f"{key} = {value}"
        with open(path, "w", encoding="utf-8") as f:
            f.write("\n".join(lines) + "\n")

    def restore(self):
        for rel in self.backed_up:
            saved = os.path.join(self.backup, rel)
            live = os.path.join(self.retail, rel)
            if os.path.exists(saved):
                shutil.copy2(saved, live)
            elif os.path.exists(live):
                os.remove(live)  # we added it

    # --- the game process -------------------------------------------------------------------

    def running(self):
        out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq HITMAN3.exe", "/NH"], capture_output=True, text=True).stdout
        return "HITMAN3.exe" in out

    def start_steam(self):
        """The game shows "Failed to initialize Steam" and stops there without it. Started in the
        background, and closed again at the end only if it was started here."""
        def up():
            out = subprocess.run(["reg", "query", r"HKCU\Software\Valve\Steam\ActiveProcess", "/v", "ActiveUser"],
                                 capture_output=True, text=True).stdout
            found = re.search(r"0x([0-9a-f]+)", out)
            listed = "steam.exe" in subprocess.run(["tasklist", "/FI", "IMAGENAME eq steam.exe"], capture_output=True, text=True).stdout.lower()
            return listed and found and int(found.group(1), 16) != 0
        if up():
            return
        out = subprocess.run(["reg", "query", r"HKCU\Software\Valve\Steam", "/v", "SteamExe"], capture_output=True, text=True).stdout
        exe = out.split("REG_SZ")[-1].strip()
        if not os.path.exists(exe):
            raise Failed("Steam isn't running, and wasn't found to start")
        subprocess.Popen([exe, "-silent"])
        self.steam_exe = exe
        end = time.time() + 120
        while time.time() < end:
            if up():
                time.sleep(5)
                return
            time.sleep(1)
        raise Failed("Steam was started, but nobody is signed in to it after 120 s")

    def stop_steam(self):
        if getattr(self, "steam_exe", None):
            subprocess.run([self.steam_exe, "-shutdown"], capture_output=True)
            self.steam_exe = None

    def dialog(self):
        """The text of a message box the game is stuck behind, or None."""
        import ctypes
        from ctypes import wintypes
        user, texts = ctypes.windll.user32, []
        kind = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

        def text(h):
            buf = ctypes.create_unicode_buffer(512)
            user.GetWindowTextW(h, buf, 512)
            return buf.value

        def child(h, _):
            if text(h):
                texts.append(text(h))
            return True

        def top(h, _):
            pid, name = wintypes.DWORD(), ctypes.create_unicode_buffer(64)
            user.GetWindowThreadProcessId(h, ctypes.byref(pid))
            user.GetClassNameW(h, name, 64)
            if self.process and pid.value == self.process.pid and name.value == "#32770" and user.IsWindowVisible(h):
                user.EnumChildWindows(h, kind(child), 0)
            return True
        user.EnumWindows(kind(top), 0)
        return " / ".join(texts) or None

    def idle(self):
        """Seconds since anyone touched the PC. Only good before the game runs: it counts as input all the time."""
        import ctypes

        class Info(ctypes.Structure):
            _fields_ = [("size", ctypes.c_uint), ("time", ctypes.c_uint)]
        info = Info(8, 0)
        ctypes.windll.user32.GetLastInputInfo(ctypes.byref(info))
        return ((ctypes.windll.kernel32.GetTickCount() - info.time) & 0xFFFFFFFF) / 1000.0

    def launch(self):
        self.start_steam()
        for name in (self.cmd, self.status_path, self.cmd + ".trace", self.cmd + ".crash", self.cmd + ".crash.caught"):
            if os.path.exists(name):
                os.remove(name)
        env = dict(os.environ, SteamAppId=STEAM_APP_ID, SteamGameId=STEAM_APP_ID)
        self.idle_at_start = self.idle()
        self.process = subprocess.Popen([os.path.join(self.retail, "HITMAN3.exe")], cwd=self.retail, env=env)
        self.launched_at = time.time()
        self.reported_at = None  # when the mod first said how it is

    def close(self, timeout=60):
        """Asks the game to close (as the window's X does); forced only if it hangs."""
        if not self.running():
            return "not running"
        subprocess.run(["powershell", "-NoProfile", "-Command",
                        "Get-Process HITMAN3 -ErrorAction SilentlyContinue | ForEach-Object { $_.CloseMainWindow() | Out-Null }"], capture_output=True)
        end = time.time() + timeout
        while time.time() < end:
            if not self.running():
                return "closed"
            time.sleep(1)
        subprocess.run(["taskkill", "/F", "/IM", "HITMAN3.exe"], capture_output=True)
        time.sleep(3)
        return "killed (didn't close in time)"

    # --- the test channel -------------------------------------------------------------------

    def status(self):
        for _ in range(10):
            try:
                with open(self.status_path, encoding="utf-8") as f:
                    text = f.read()
                data = json.loads(text)
                if self.reported_at is None:
                    self.reported_at = time.time()
                if text != self.last_status_line:
                    self.last_status_line = text
                    self.timeline.write(json.dumps({"t": round(time.time() - self.launched_at, 2), "s": data}) + "\n")
                return data
            except (OSError, ValueError):
                time.sleep(0.1)
        return None

    def someone_is_here(self):
        """Real input since the game was started (the harness presses keys inside the game only, which
        Windows doesn't count): with COOP_STOP_ON_INPUT set, the PC is given back at once."""
        if not os.environ.get("COOP_STOP_ON_INPUT"):
            return False
        import ctypes

        class Info(ctypes.Structure):
            _fields_ = [("size", ctypes.c_uint), ("time", ctypes.c_uint)]
        info = Info(8, 0)
        ctypes.windll.user32.GetLastInputInfo(ctypes.byref(info))
        idle = ((ctypes.windll.kernel32.GetTickCount() - info.time) & 0xFFFFFFFF) / 1000.0
        # The game's start counts as input to Windows once, as its window takes over (0.3 s after the
        # mod's "level state 10", twice in a row on a PC nobody touched): only what comes later is a person.
        return self.reported_at is not None and idle < time.time() - self.reported_at - 10

    def wait(self, what, test, timeout):
        """Waits until test(status) is true; returns that status. Raises Failed with the last one."""
        end = time.time() + timeout
        last = None
        while time.time() < end:
            if not self.running():
                raise Failed(f"the game closed while waiting for {what}")
            if self.someone_is_here():
                raise SomeoneIsHere()
            s = self.status()
            if s is None and self.dialog():
                raise Failed(f"the game is stuck behind a message: {self.dialog()}")
            if s is not None:
                last = s
                try:
                    if test(s):
                        return s
                except (KeyError, TypeError, IndexError):
                    pass
            time.sleep(0.5)
        raise Failed(f"no {what} in {timeout} s (last status: state {last and last.get('state')}, scene {last and last.get('scene')})")

    def command(self, text, timeout=10):
        """Writes one command; returns once the mod has taken it (it deletes the file)."""
        if self.someone_is_here():
            raise SomeoneIsHere()
        end = time.time() + timeout
        while os.path.exists(self.cmd) and time.time() < end:
            time.sleep(0.1)
        with open(self.cmd, "w", encoding="utf-8") as f:
            f.write(text + "\n")
        while os.path.exists(self.cmd):
            if time.time() > end:
                raise Failed(f"the mod didn't take the command '{text}'")
            time.sleep(0.1)

    def press(self, action, then=1.5):
        self.command("press " + action)
        time.sleep(then)

    def log(self):
        try:
            with open(self.log_path, encoding="utf-8", errors="replace") as f:
                return f.read().splitlines()
        except OSError:
            return []

    def wait_log(self, pattern, timeout, since=0):
        end = time.time() + timeout
        rx = re.compile(pattern)
        while time.time() < end:
            for line in self.log()[since:]:
                if rx.search(line):
                    return line
            time.sleep(0.5)
        return None

    def shot(self, name):
        if not self.shots:
            return
        out = os.path.join(self.results, name + ".png")
        subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", os.path.join(HERE, "shot.ps1"), "-Out", out,
                        "-Process", "HITMAN3", "-MaxWidth", "1280"], capture_output=True)


class Partner:
    """A local relay and the test bot joining through it."""

    def __init__(self, results, nettest):
        self.results = results
        self.nettest = nettest
        self.cmd = os.path.join(results, "bot-cmd.txt")
        self.out_path = os.path.join(results, "bot.log")
        self.relay = None
        self.bot = None

    def start_relay(self, port=47100):
        self.relay_out = open(os.path.join(self.results, "relay.log"), "w")
        self.relay = subprocess.Popen([sys.executable, "-I", os.path.join(ROOT, "server", "relay.py"), "--bind", "127.0.0.1", "--port", str(port)],
                                      stdout=self.relay_out, stderr=subprocess.STDOUT)
        time.sleep(1.5)
        if self.relay.poll() is not None:
            raise Failed("the relay didn't start (see relay.log)")
        return f"127.0.0.1:{port}"

    def join(self, code, relay):
        self.bot_out = open(self.out_path, "w")
        self.bot = subprocess.Popen([self.nettest, "bot", code, self.cmd, "--relay", relay], stdout=self.bot_out, stderr=subprocess.STDOUT,
                                    stdin=subprocess.DEVNULL)

    def send(self, text):
        end = time.time() + 10
        while os.path.exists(self.cmd) and time.time() < end:
            time.sleep(0.1)
        with open(self.cmd, "w", encoding="utf-8") as f:
            f.write(text + "\n")
        time.sleep(0.6)

    def output(self):
        try:
            with open(self.out_path, encoding="utf-8", errors="replace") as f:
                return f.read().splitlines()
        except OSError:
            return []

    def stop(self):
        for p in (self.bot, self.relay):
            if p and p.poll() is None:
                p.terminate()
                try:
                    p.wait(10)
                except subprocess.TimeoutExpired:
                    p.kill()


# --- reading the mod's log ---------------------------------------------------------------------

def last_line(lines, pattern):
    rx = re.compile(pattern)
    for line in reversed(lines):
        if rx.search(line):
            return line
    return None


def numbers(line, pattern):
    m = re.search(pattern, line or "")
    return [float(x) for x in m.groups()] if m else None


# --- the menus ---------------------------------------------------------------------------------

def to_title(g, r):
    s = g.wait("the title screen", lambda s: "frontend/mainmenu" in s.get("scene", "").lower(), 180)
    time.sleep(8)  # the title screen takes input a moment after it shows
    return s


def press_freeform(g, from_title=True):
    """From the title screen to Play on ICA Facility, Freeform Training (menus as of game 3.300.0, 2026-12)."""
    if from_title:
        g.press("KBMButtonA", 25)   # PRESS ENTER TO PLAY
        g.press("KBMButtonB", 3)    # a popup, if any
    g.press("KBMButtonR1", 3)   # Destinations: ICA Facility first (the second tab; the third until 3.300)
    g.shot("menu-destinations")
    g.press("KBMButtonA", 4)    # ICA Facility
    g.shot("menu-facility")
    # Which tile it opens on depends on the profile (seen on 3.300.1: the last one). From the right-hand
    # end, The Final Test, Freeform Training is one to the left.
    for _ in range(4):
        g.press("KBMButtonRight", 0.7)
    g.press("KBMButtonLeft")    # Freeform Training
    g.shot("menu-mission")
    g.press("KBMButtonA", 4)    # spoiler alert
    g.press("KBMButtonA", 5)    # confirm
    # Play, bottom left, from whichever tile is marked (it differs from one time to the next).
    g.press("KBMButtonLeft", 0.7); g.press("KBMButtonDown", 0.7); g.press("KBMButtonDown")
    g.press("KBMButtonA", 5)


def to_freeform(g, r):
    press_freeform(g)
    g.wait("Freeform Training loaded", lambda s: s.get("inScene") and s.get("location") == "thefacility", 180)
    time.sleep(40)              # the intro
    g.press("KBMButtonA", 4)    # the "Freeform Training" box
    g.shot("freeform")
    # The guided training next to it looks alike, and its NPCs ignore every hit (2026-12-23).
    scene = g.status().get("scene", "")
    r.check("the mission is Freeform Training, not the guided one", "module_002_b." in scene.lower(), scene)


# --- scenarios -----------------------------------------------------------------------------------

def scenario_smoke(g, r, ctx):
    g.launch()
    s = to_title(g, r)
    r.check("the mod reports this version", s.get("version") == ctx["version"], s.get("version"))
    r.check("it knows the game version", s.get("game") == ctx["game"], s.get("game"))
    log = g.log()
    head = "\n".join(log[:12])
    r.check("the log opens with the build line", f"HitmanCoop build for game {ctx['game']}" in head, (last_line(log[:12], r"\bstart\b") or "")[:200])
    r.check("the log names Windows and the hardware", re.search(r"Windows \d+\.\d+ build", head) is not None)
    r.check("the log names the mod loader", "mod loader ZHMModSDK.dll" in head, last_line(log[:12], "mod loader"))
    patches = numbers(last_line(log[:15], "game patches:"), r"game patches: (\d+) of (\d+)")
    calls = last_line(log[:20], "engine functions:")
    r.check("every engine function the mod calls was found", calls is not None and "all " in calls and "MISSING" not in calls, calls)
    r.check("every game patch applied", patches is not None and patches[0] == patches[1] and patches[1] > 0, patches)
    r.check("log lines carry date, game time, level and category", re.match(r"\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d{3} +[+-]\d+\.\d\d  (INFO|WARN|ERROR|DEBUG|TRACE) ", log[0] if log else "") is not None,
            log[0][:120] if log else "(no log)")
    r.check("the log is at debug level for testing", s.get("log", {}).get("level") == "DEBUG", s.get("log"))
    files = last_line(log[:25], r"game files:")
    r.check("the game starts with its settings file tuned for co-op, and the mod sees it", getattr(g, "thumbs_tuned", False) and
            "tuned for co-op" in (files or ""), (files or "")[-120:])

    # 0.13.95: the watch on Steam and IOI's servers, and the update signature check, in the game.
    s0 = len(g.log())
    g.command("online")
    line = g.wait_log(r"online *\| IOI servers:", 6, s0)
    r.check("the online watch reads the game's online state and Steam", line is not None and "Steam:" in line, (line or "")[-200:])
    upd = os.path.join(ROOT, "_dist", f"update-{ctx['version']}", "update.txt")
    if os.path.exists(upd) and os.path.exists(upd + ".sig"):
        g.command("verifysig " + upd)
        # (The log's category column is 8 wide: "verifysi".)
        r.check("the mod accepts its signed update.txt", g.wait_log(r"verifysi\w* *\| signed", 6, s0) is not None)
    g.shot("title")
    # The CO-OP window on the title screen (F2 works in the menus).
    g.command("openwindow on")
    time.sleep(1.5)
    g.shot("ui-title")
    g.command("openwindow off")
    time.sleep(1.0)


def scenario_npc(g, r, ctx):
    if not g.running():
        g.launch()
        to_title(g, r)
    to_freeform(g, r)
    p = ctx["partner"]
    relay = p.start_relay()
    g.command(f"relay {relay}")
    g.command("host")
    s = g.wait("a join code", lambda s: s.get("relay", {}).get("code"), 30)
    code = s["relay"]["code"]
    r.check("hosting gives a join code", bool(code), code)
    start = len(g.log())
    p.join(code, relay)
    s = g.wait("the bot in sync", lambda s: s.get("synced"), 60)
    r.check("the bot joins and syncs", s.get("synced"), s.get("state"))
    g.wait("the stand-in shown", lambda s: s.get("partnerSpawned"), 30)
    time.sleep(3)
    g.shot("together")
    # The CO-OP window, as F2 opens it: the Play page with the partner, then Settings.
    g.command("openwindow on")
    time.sleep(1.5)
    g.shot("ui-play-together")
    g.command("page 3")
    time.sleep(1.0)
    g.shot("ui-settings")
    g.command("page 0")
    g.command("openwindow off")
    time.sleep(1.0)
    # The partner's silhouette in Instinct (the game's glow on the stand-in), for two glow types:
    # Ctrl (Instinct) held while the screenshot is taken.
    import ctypes
    # Every glow type the game has, each without and with Instinct (Ctrl held, sent as a hardware
    # scan code: the game reads raw input), 0 (none) first to compare against:
    # tools/gametest/glowcolours.py measures each one's colour around the partner.
    import ctypes
    from ctypes import wintypes

    class KEYBDINPUT(ctypes.Structure):
        _fields_ = [("wVk", wintypes.WORD), ("wScan", wintypes.WORD), ("dwFlags", wintypes.DWORD), ("time", wintypes.DWORD),
                    ("dwExtraInfo", ctypes.c_size_t)]

    class INPUT(ctypes.Structure):
        class _U(ctypes.Union):
            _fields_ = [("ki", KEYBDINPUT), ("pad", ctypes.c_byte * 32)]
        _anonymous_ = ("u",)
        _fields_ = [("type", wintypes.DWORD), ("u", _U)]

    def ctrl(down):
        i = INPUT(type=1)
        i.ki = KEYBDINPUT(0, 0x1D, 0x0008 | (0 if down else 0x0002), 0, 0)
        ctypes.windll.user32.SendInput(1, ctypes.byref(i), ctypes.sizeof(INPUT))

    # Where the game keeps its glow colours (the trace file lists them).
    g.command("glowsettings")
    g.command("shotnoise")  # a shot by our 47: the calm NPCs in earshot (trace)
    r.check("the game's Instinct colours took the partner colour", g.wait_log(r"instinct colours: [1-9]\d* render settings recoloured", 10, 0) is not None)
    for glow in (-1, 0):  # -1 (the default): the game's own glow, allies type recoloured; 0: the mod draws it
        g.command(f"glow {glow}")
        time.sleep(1.0)
        g.shot("no-instinct")
        ctrl(True)
        try:
            time.sleep(1.3)
            g.shot(f"instinct-glow{glow}")
            g.command("standindump")
        finally:
            ctrl(False)
        time.sleep(0.6)
    g.command("glow -1")
    r.check("the log says they are together", g.wait_log(r"sync +\| together in the mission", 10, start) is not None)

    # Standing together, the host runs every NPC. The AI-skip counter counts the stand-in's too:
    # its rate now (stand-in only) against the rate with puppets says whether theirs is skipped.
    s0, t0 = g.status()["npc"]["skippedThinks"], time.time()
    time.sleep(12)
    s = g.status()
    rate0 = (s["npc"]["skippedThinks"] - s0) / (time.time() - t0)
    r.check("standing together, every NPC is the host's", s["npc"]["puppets"] == 0 and s["npc"]["clientOwns"] == 0, s.get("shared"))
    stats = last_line(g.log(), r"stats +\| together")
    r.check("a health line every 10 s", stats is not None, (stats or "")[:300])
    check = s["npc"]["check"]
    r.check("the sync check ran and found the games agree", check["compared"] > 0 and check["outOfPlace"] == 0, check)

    # The bot stands where a calm NPC is ~25 m from 47: the host hands NPCs near it to the bot.
    spot = numbers(s.get("shared", ""), r"spot (-?[\d.]+) (-?[\d.]+) (-?[\d.]+)")
    if not spot:
        r.check("found a spot with NPCs away from 47", False, s.get("shared"))
        return
    p.send("at {:.1f} {:.1f} {:.1f}".format(*spot))
    s = g.wait("NPCs handed to the bot", lambda s: s["npc"]["clientOwns"] > 0, 30)
    r.check("NPCs near the bot are handed to it", s["npc"]["clientOwns"] > 0, s.get("shared"))
    s = g.wait("puppets", lambda s: s["npc"]["puppets"] > 0, 15)
    r.check("they become puppets here once their positions arrive", s["npc"]["puppets"] > 0, s["npc"])
    skipped0, t1 = s["npc"]["skippedThinks"], time.time()

    p.send("npcwalk 1.2")
    time.sleep(22)
    s = g.status()
    g.shot("puppets-walking")
    rate1 = (s["npc"]["skippedThinks"] - skipped0) / (time.time() - t1)
    r.metrics["AI thinks skipped per second (stand-in only / with puppets)"] = (round(rate0, 1), round(rate1, 1))
    r.check("the puppets' AI is skipped (more skipped with puppets than for the stand-in alone)", rate1 > rate0 * 1.3 + 0.5,
            f"{rate0:.1f}/s before, {rate1:.1f}/s with {s['npc']['puppets']} puppets")
    log = g.log()
    stats = last_line(log, r"stats +\| together")
    drift = numbers(stats, r"puppet drift avg ([\d.]+) m, max ([\d.]+) m")
    r.metrics["puppet drift (walking)"] = drift
    r.check("puppets stay where they are put (drift under 0.3 m)", drift is not None and drift[0] < 0.3, (stats or "")[-250:])
    check = s["npc"]["check"]
    r.metrics["sync check (bot runs NPCs)"] = check
    # The bot walks its NPCs on made-up circles, through walls: the game pushes one back out, and
    # the mod gives that one its own AI ("doesn't stay where it is put"). Those are counted apart.
    stuck = {l.split("| ", 1)[-1].split(" ")[0] for l in g.log()[start:] if "doesn't stay where it is put" in l}
    # Every one that is out of place (over 5 m) must be named and flagged, however many there are.
    worst_id = [i for i, m in re.findall(r"([0-9a-f]{12,16}) ([\d.]+) m", check.get("worst") or "") if float(m) > 5]
    flagged = 0 < check["outOfPlace"] == len(worst_id) and all(i in stuck for i in worst_id)
    if flagged:
        r.note(f"sync check: {worst_id} out of place, flagged by the mod as not staying put (the bot's path for it goes through the level)")
    r.check("the sync check finds them in place (but NPCs the mod flagged as not staying put)", check["compared"] > 0 and (check["outOfPlace"] == 0 or flagged), check)
    perf = last_line(log, r"perf +\|")
    r.metrics["perf"] = (perf or "")[40:]
    r.check("no 'AI isn't being skipped' warning", "ISN'T BEING SKIPPED" not in (perf or ""), (perf or "")[-200:])

    # 0.13.96: world pins. Every puppet's skeleton is held where the bot's game has it. First as
    # things are, then with every puppet's body put down turned by 90 degrees on purpose: the pins
    # must turn each one back by that much (and the screenshot must look like the first one).
    # pins: NPCs, put right, max, <10, 10-45, 45-80, 80-100, 100+, already right, unusable
    pin_rx = (r"pins: (\d+) NPCs, (\d+) poses put right \(up to (\d+) deg; by angle <10:(\d+) 10-45:(\d+) 45-80:(\d+) 80-100:(\d+) 100\+:(\d+)\), "
              r"(\d+) already right, (\d+) unusable")
    line = g.wait_log(r"perf +\|.*pins: ", 25, len(g.log()))
    pins = numbers(line, pin_rx)
    r.metrics["pins (walking)"] = (line or "")[-230:]
    total = (pins[1] + pins[8] + pins[9]) if pins else 0
    r.check("pins: puppets are pinned, the engine's world matrix is recognised, few poses unusable (under 10%)",
            pins is not None and pins[0] > 0 and pins[9] < 0.1 * total and "not recognised" not in (line or ""), (line or "")[-230:])
    # (47 stays where it is: walked up to the bot's puppets, the host's game takes them back, as it
    # should since 0.15.0's ranges, and there would be none left to check.)
    g.shot("pins-on")
    g.command("pins yaw 90")
    time.sleep(3)
    line = g.wait_log(r"perf +\|.*pins: ", 25, len(g.log()))
    pins = numbers(line, pin_rx)
    r.metrics["pins (bodies turned 90 deg)"] = (line or "")[-230:]
    r.check("pins: bodies put down turned by 90 degrees are turned back by 80-100 degrees (most corrections)",
            pins is not None and pins[1] > 0 and pins[6] > 0.8 * pins[1], (line or "")[-230:])
    g.shot("pins-on-turned-90")
    g.command("pins off")
    time.sleep(2)
    g.shot("pins-off-turned-90")
    g.command("pins on")
    g.command("pins yaw 0")
    time.sleep(1)
    r.check("no crash with the pins", g.running())

    p.send("npcstill")
    time.sleep(12)
    r.metrics["sync check (standing)"] = g.status()["npc"]["check"]

    # The bot stops sending them: they run their own AI again after 5 s.
    before = g.status()["npc"]["puppets"]
    p.send("npcdrop")
    s = g.wait("puppets released", lambda s: s["npc"]["puppets"] < before, 15)
    r.check("NPCs the partner stops sending get their own AI back", s["npc"]["puppets"] < before, f"{before} -> {s['npc']['puppets']}")
    r.check("the log says why", g.wait_log(r"no positions from the partner for 5 s", 5, start) is not None)
    p.send("npcback")
    s = g.wait("puppets again", lambda s: s["npc"]["puppets"] > 0, 15)
    r.check("they become puppets again when the positions come back", s["npc"]["puppets"] > 0, s["npc"])

    # The bot comes back to 47: after the hold, every NPC is the host's again.
    p.send("orbit")
    s = g.wait("NPCs back with the host", lambda s: s["npc"]["clientOwns"] == 0 and s["npc"]["puppets"] == 0, 40)
    r.check("NPCs return to the host when the bot comes back", s["npc"]["puppets"] == 0, s.get("shared"))
    changes = [l for l in g.log()[start:] if "NPCs change hands" in l]
    r.metrics["hand-over messages"] = len(changes)
    r.check("no flipping back and forth (under 12 hand-over messages)", len(changes) < 12, len(changes))
    g.shot("back-together")
    r.note("bot: " + " / ".join(l for l in p.output() if "Shared NPCs" in l)[-400:])


def scenario_bodies_setup(g, r, ctx):
    """In a mission with the bot (as the npc scenario starts), unless already."""
    if g.status() and g.status().get("synced"):
        return
    if not g.running():
        g.launch()
        to_title(g, r)
    to_freeform(g, r)
    p = ctx["partner"]
    relay = p.start_relay()
    g.command(f"relay {relay}")
    g.command("host")
    code = g.wait("a join code", lambda s: s.get("relay", {}).get("code"), 30)["relay"]["code"]
    p.join(code, relay)
    r.check("the bot joins and syncs", g.wait("the bot in sync", lambda s: s.get("synced"), 60).get("synced"))
    time.sleep(5)


def make_body(g, r, start):
    """Someone knocked out, else killed, by our 47: each try is another NPC. The log line, or None."""
    for place, down in [("lonely 0.7", "knockout 3 1"), ("lonely 0.7", "knockout 3 1"), ("lonely 0.7", "takedown 2 1"), ("behind 0.7", "takedown 2 1")]:
        g.command(place)
        time.sleep(2)
        g.command(down)
        time.sleep(9)  # it falls and comes to rest
        g.command("body")
        line = g.wait_log(r"body +\| .* at \(-?[\d.]+, -?[\d.]+, -?[\d.]+\)", 5, start)
        if line:
            return line
        r.note(f"no body after '{place}' + '{down}'")
    return None


def scenario_bodies(g, r, ctx):
    """A body knocked out by 47: moved as the partner's word moves it (out of sight), pulled where
    it can be seen, and dragged as the partner's stream drags it; then the pause screen."""
    scenario_bodies_setup(g, r, ctx)
    start = len(g.log())
    # A body: the loneliest civilian knocked out, else killed, else the nearest NPC (one ignored
    # both the knock-out and the kill once, right after coming back from the bot: 2026-11-03).
    line = None
    line = make_body(g, r, start)
    r.check("a body to move (knocked out, or killed)", line is not None, line)
    if not line:
        return
    g.shot("body-before")
    done_rx = r"body +\| .* (lies where the partner left it|couldn't be pulled)"

    def moved(what, command, shot_after=None, wait=12, at_least=1.0):
        s0 = len(g.log())
        g.command(command)
        if shot_after:
            time.sleep(shot_after)
            g.shot(what + "-moving")
        done = g.wait_log(done_rx, wait, s0)
        # (0.13.95: "(0.26 m off, pulled 2.6 m, moved 2.4 m, 0 hops, try 1)": how far it really went.)
        off = numbers(done, r"\(([\d.]+) m off, pulled [\d.]+ m, moved ([\d.]+) m")
        r.metrics[what + ": m off, m moved"] = off
        r.check(f"{what}: it really moved (over {at_least:g} m) and lies where it was put (under 0.6 m off)",
                done is not None and "lies where" in done and off and off[1] > at_least and off[0] < 0.6, done)
        g.shot(what + "-done")
        return s0

    moved("moved out of sight (the partner's word)", "bodymove here")
    moved("pulled in sight", "bodymove pull", shot_after=0.8)
    # (The drag's target is a fixed spot ahead of our 47: how far that is from where the body lies
    # depends on where it fell, under a metre this layout.)
    s0 = moved("dragged (the partner's stream)", "bodymove drag", shot_after=1.5, wait=15, at_least=0.5)
    r.check("dragged, it is pulled along", g.wait_log(r"pulled along with their drag", 2, s0) is not None)
    # Far, through whatever stands in between (a body pushed there with impulses never arrived), and back.
    moved("moved 12 m through the scenery", "bodymove off 12 0 0", wait=12, at_least=8)
    moved("and back again", "bodymove off -12 0 0", wait=12, at_least=8)
    g.command("bodymove")
    r.note(g.wait_log(r"bodymove *\| \d+ being placed", 5, s0) or "(no bodymove summary)")

    # The partner's pause screen (its preview: the game isn't paused for it).
    g.command("pausescreen")
    time.sleep(1.2)
    g.shot("pause-screen")
    r.check("no crash through all of it", g.running() and not os.path.exists(g.cmd + ".crash"))

def scenario_bodyprobe(g, r, ctx):
    """Engine probe: each way of moving a body, on a knocked out NPC, where it really ends up."""
    scenario_bodies_setup(g, r, ctx)
    start = len(g.log())
    g.command("lonely 0.7"); time.sleep(2)
    g.command("knockout 3 1"); time.sleep(9)
    for m in (0, 1, 4, 2, 3):
        s0 = len(g.log())
        g.command(f"bodyprobe {m} 3")
        time.sleep(1.0)
        g.shot(f"probe-{m}-1s")
        time.sleep(2.5)
        g.shot(f"probe-{m}-end")
        for line in g.log()[s0:]:
            if "bodyprobe" in line:
                r.note(line.split("| ", 1)[-1])
        time.sleep(1.5)
    r.check("no crash through the probe", g.running() and not os.path.exists(g.cmd + ".crash"))


def scenario_restart(g, r, ctx):
    if not g.status() or not g.status().get("synced"):
        r.check("restart needs the npc scenario first", False)
        return
    start = len(g.log())
    g.command("restart")
    s = g.wait("the mission back after the restart", lambda s: s.get("inScene") and s.get("synced"), 150)
    r.check("restart: back in the mission and in sync", s.get("synced"), s.get("state"))
    r.check("no crash on restart", g.running() and not os.path.exists(g.cmd + ".crash"))
    r.check("the log has the restart", g.wait_log(r"together in the mission", 10, start) is not None)
    g.shot("after-restart")


def scenario_pausemenu(g, r, ctx):
    """The game's pause menu, page by page, in pictures: where Exit to Menu is (for the exit scenario,
    which must leave a mission as a player does: loading the main menu from code crashed on its own)."""
    scenario_bodies_setup(g, r, ctx)
    g.press("KBMButtonStart", 2.5)
    g.shot("pause-0")
    for i in range(1, 5):
        g.press("KBMButtonR1", 1.2)
        g.shot(f"pause-r{i}")
    g.press("KBMButtonB", 2)
    g.shot("pause-closed")
    r.check("no crash in the pause menu", g.running() and not os.path.exists(g.cmd + ".crash"))


def leave_mission(g, r):
    g.press("KBMButtonStart", 2.5)
    g.press("KBMButtonDown", 0.6); g.press("KBMButtonDown", 0.6); g.press("KBMButtonDown", 0.6)  # stops at the last
    g.shot("exit-chosen")
    g.press("KBMButtonA", 2)
    g.shot("exit-confirm")
    g.press("KBMButtonA", 2)
    end = time.time() + 90
    out = False
    while time.time() < end and g.running() and not out:
        out = "frontend/mainmenu" in (g.status() or {}).get("scene", "").lower()
        time.sleep(0.5)
    r.check("Exit to Menu leaves the mission", out, (g.status() or {}).get("scene"))
    time.sleep(20)  # the crash reports have it soon after
    g.shot("exit-menu")
    r.check("the game still runs after leaving", g.running())
    r.check("no crash on leaving", not os.path.exists(g.cmd + ".crash"))


def scenario_exit(g, r, ctx):
    s0 = len(g.log())
    g.command("targets")
    line = g.wait_log(r"targets *\| \d+ (in the mission|people)", 8, s0) or ""
    r.check("the mission's target is known as one", "in the mission |" in line, line[-150:])
    """Leaving a mission as a player does (pause menu, Exit to Menu) with the partner's 47 there: some
    players' games close at that moment."""
    scenario_bodies_setup(g, r, ctx)
    r.metrics["exit: before"] = {k: g.status().get(k) for k in ("scene", "synced", "partnerSpawned", "partnerActor", "victims", "bodies")}
    leave_mission(g, r)


def scenario_menus(g, r, ctx):
    """A look only: what comes up after the title screen, then each tab of the menu. Starts nothing."""
    to_title(g, r)
    g.shot("m00-title")
    g.press("KBMButtonA", 2)
    for i in range(1, 9):
        g.shot(f"m{i:02}-after-{i * 3}s")
        time.sleep(2)
    for i in range(9, 14):
        g.press("KBMButtonR1", 3)
        g.shot(f"m{i:02}-tab")
    r.check("the game still runs", g.running())


def scenario_wake(g, r, ctx):
    """An NPC knocked out here and got up as the partner's word does it."""
    scenario_bodies_setup(g, r, ctx)
    r.check("someone to wake", make_body(g, r, len(g.log())) is not None)
    start = len(g.log())
    g.command("wake")
    line = g.wait_log(r"wake +\| .* dead=\d", 5, start)
    r.check("woken: no longer reads as dead", line is not None and "dead=0" in line and "down=0" in line, line)
    time.sleep(6)
    g.shot("woken")
    g.command("wake")
    r.note(g.wait_log(r"wake +\| (no body|.* dead=\d)", 5, start + 2) or "(no second answer)")
    r.check("no crash on waking", g.running() and not os.path.exists(g.cmd + ".crash"))


def key_sender():
    """key(scan code, down): a real key press, for what the game's input actions don't reach."""
    import ctypes
    from ctypes import wintypes

    class KEYBDINPUT(ctypes.Structure):
        _fields_ = [("wVk", wintypes.WORD), ("wScan", wintypes.WORD), ("dwFlags", wintypes.DWORD), ("time", wintypes.DWORD),
                    ("dwExtraInfo", ctypes.c_size_t)]

    class INPUT(ctypes.Structure):
        class _U(ctypes.Union):
            _fields_ = [("ki", KEYBDINPUT), ("pad", ctypes.c_byte * 32)]
        _anonymous_ = ("u",)
        _fields_ = [("type", wintypes.DWORD), ("u", _U)]

    def key(scan, down):
        i = INPUT(type=1)
        i.ki = KEYBDINPUT(0, scan, 0x0008 | (0 if down else 0x0002), 0, 0)
        ctypes.windll.user32.SendInput(1, ctypes.byref(i), ctypes.sizeof(INPUT))

    return key


def aim_button(g):
    """aim(down): the right mouse button, for real; False (and nothing sent) unless the game is in front and
    nobody was at the PC when it was started."""
    import ctypes
    from ctypes import wintypes

    class MOUSEINPUT(ctypes.Structure):
        _fields_ = [("dx", wintypes.LONG), ("dy", wintypes.LONG), ("mouseData", wintypes.DWORD), ("dwFlags", wintypes.DWORD),
                    ("time", wintypes.DWORD), ("dwExtraInfo", ctypes.c_size_t)]

    class INPUT(ctypes.Structure):
        _fields_ = [("type", wintypes.DWORD), ("mi", MOUSEINPUT)]

    user = ctypes.windll.user32

    def aim(down):
        if down:
            title = ctypes.create_unicode_buffer(80)
            user.GetWindowTextW(user.GetForegroundWindow(), title, 80)
            if "HITMAN" not in title.value.upper() or g.idle_at_start < 30:
                aim.why = f"in front: {title.value!r}, last input {g.idle_at_start:.0f} s before the game was started"
                return False
        i = INPUT(0, MOUSEINPUT(0, 0, 0, 0x0008 if down else 0x0010, 0, 0))
        return user.SendInput(1, ctypes.byref(i), ctypes.sizeof(INPUT)) == 1

    aim.why = ""
    return aim


def scenario_switches(g, r, ctx):
    """The level's own interactions (switches, machines, papers): what the engine signals when one is used is
    told to the partner, record and all, and the partner's is done here. Signalled as the engine does, by a
    test command: a real press by a player is not tested here."""
    scenario_bodies_setup(g, r, ctx)

    def script(arg, wait=1.0):
        s0 = len(g.log())
        g.command("script " + arg)
        time.sleep(wait)
        return g.log()[s0:]

    def counts():
        line = last_line(script("list 0"), r"interactions watched") or ""
        n = numbers(line, r"(\d+) pins seen, (\d+) told, (\d+) applied")
        return n or [0, 0, 0]

    out = script("list 400", 2.0)
    calls = numbers("\n".join(out), r"(\d+) pins signalled in the whole game")
    r.check("the engine's pins reach the mod", calls is not None and calls[0] > 0, calls)
    found = re.findall(r"#\d+ key (\d+) type (-?[0-9a-f]+) shared '([^']*)' ([0-9.]+) m", "\n".join(out))
    r.metrics["shared interactions"] = len(found)
    if not found:
        r.check("an interaction to use", False)
        return
    key = found[0][0]
    before = counts()
    script(f"goto {key} 0", 4.0)
    walked = counts()
    r.check("standing at an interaction isn't told as using it", walked[1] == before[1], f"{before} -> {walked}")
    s0 = len(g.log())
    used = "\n".join(script(f"use {key}", 2.5))
    r.check("the engine's record of a use can be built", "with its record" in used, used[-200:])
    after = counts()
    r.check("a use is told to the partner, Activated and ActivatedVoid", after[1] == walked[1] + 2, f"{walked} -> {after}")
    told = [l[-110:] for l in g.log()[s0:] if "our 47 set off" in l]
    r.check("the pins are known by name", any("Activated (b2fd713e)" in l for l in told) and any("ActivatedVoid" in l for l in told), told)
    # From across the level (a remote, a camera): the record says it was 47.
    far = next((k for k, _, _, d in reversed(found) if k != key), None)
    if far:
        script(f"use {far}", 2.5)
        away = counts()
        r.check("a use from afar is told too", away[1] == after[1] + 2, f"{after} -> {away}")
        after = away
    # The partner's own, on another interaction: 'Activated' with its record, then the empty one.
    other = next((k for k, _, _, _ in found if k not in (key, far)), key)
    s0 = len(g.log())
    script(f"fire {other} {0xB2FD713E} 5 0", 0.5)
    script(f"fire {other} {0xB3F3B675} 0 0", 0.5)
    script(f"fire {other} {0x8B08B746} 1 1", 1.5)
    end = counts()
    text = "\n".join(g.log()[s0:])
    r.check("the partner's use is done here, their prompt isn't", end[2] == after[2] + 2 and "can't be built" not in text, f"{after} -> {end}")
    r.check("the partner's use isn't told back", end[1] == after[1], f"{after} -> {end}")
    r.check("still running after using the level's interactions", g.running() and not os.path.exists(g.cmd + ".crash"))


def scenario_pickup(g, r, ctx):
    """A real pickup by our 47 (E pressed by an item): ZHMModSDK issue #362 says the game crashes on
    every pickup on 3.300 with the mod loader in. In a mission (after npc)."""
    if not g.status() or not g.status().get("inScene"):
        r.check("pickup needs the npc scenario first", False)
        return
    key = key_sender()
    start = len(g.log())
    picked = None
    for attempt in range(3):
        s0 = len(g.log())
        # The nearest loose item laid on the floor in front of 47 (no walking to it: a spot by an
        # item can be inside a wall or off the level).
        g.command("pickup bring")
        line = g.wait_log(r"pickup *\| ", 6, s0) or ""
        m = re.search(r"pickup *\| (\d+) (.*) brought to", line)
        if not m:
            r.check("a loose item to pick up near 47", False, line[-150:])
            return
        item, name = m.group(1), m.group(2)
        time.sleep(2.0)
        g.shot(f"pickup-before-{attempt}")
        # F (pick up, as the game's prompt shows): tapped, then held a moment (some items take a hold).
        key(0x21, True); time.sleep(0.15); key(0x21, False)
        time.sleep(1.0)
        key(0x21, True); time.sleep(0.9); key(0x21, False)
        time.sleep(2.5)
        if not g.running():
            break
        s1 = len(g.log())
        g.command(f"pickup check {item}")
        held = g.wait_log(r"pickup *\| ", 6, s1) or ""
        if "held by 47" in held:
            picked = name
            break
    r.metrics["pickup"] = picked or "nothing picked up"
    r.check("the game runs on after 47 picks an item up (SDK issue #362)", g.running() and not os.path.exists(g.cmd + ".crash"))
    r.check("47 holds the item", picked is not None, picked)
    g.shot("pickup-after")
    time.sleep(3)
    r.check("still running 3 s after the pickup", g.running())


def scenario_extras(g, r, ctx):
    """0.13.96, in a mission with the bot: the flight recorder, the guarded calls, held items given
    to the stand-in over and over (the rifle crash), the script sync's list, NPC ids, game files."""
    if not g.status() or not g.status().get("synced"):
        r.check("extras needs the npc scenario first", False)
        return
    start = len(g.log())
    log = g.log()
    r.check("the log says how the game's settings file stands", last_line(log[:25], r"game files: thumbs\.dat") is not None,
            (last_line(log[:25], "game files:") or "")[-140:])
    names = numbers(last_line(log[:25], "crash reports:"), r"crash reports: (\d+) of the mod's functions")
    r.check("crash reports can name the mod's functions", names is not None and names[0] > 1000, last_line(log[:25], "crash reports:"))

    # A fault inside a guarded call: caught, the game goes on, and it is in the crash file as caught.
    g.command("guardtest")
    time.sleep(2)
    crash = g.cmd + ".crash.caught"
    text = open(crash, encoding="utf-8", errors="replace").read() if os.path.exists(crash) else ""
    r.check("a fault in a guarded call is caught and the game goes on", g.running() and "caught by the mod" in text and "guardtest" in text, text[:200])
    r.check("the report names the mod's function and what the mod was doing", "FaultForTest" in text and "the mod was in:" in text and "code:" in text,
            [l for l in text.splitlines() if "hitmancoop" in l.lower()][:2])

    # Items for the stand-in: given, taken, given again, hand and back (the 0.13.95 rifle crash was
    # the second give after a take). What 47 has on him is used.
    for i in range(4):
        g.command("standinitem 0 1 mine")
        time.sleep(2.5)
        g.command("standinitem 3 1 mine")
        time.sleep(2.5)
        g.command("standinitem 0 1 off")
        g.command("standinitem 3 1 off")
        time.sleep(1.0)
    held = [l for l in g.log()[start:] if "stand-in" in l]
    r.metrics["stand-in items"] = [l.split("| ", 1)[-1][:90] for l in held[-4:]]
    r.check("the stand-in is given and relieved of items again and again without a crash", g.running() and
            sum("in the stand-in's hand" in l or "on the stand-in's back" in l for l in held) >= 4 and not any("faulted" in l for l in held), len(held))

    # The flight recorder: holds the detail the log leaves out, and saves.
    g.command("blackbox")
    time.sleep(1.5)
    box = g.cmd + ".blackbox.txt"
    lines = open(box, encoding="utf-8", errors="replace").read().splitlines() if os.path.exists(box) else []
    cats = {l[26:36].strip() for l in lines if len(l) > 38}
    r.metrics["flight recorder"] = f"{len(lines)} lines, categories {sorted(cats)[:14]}"
    r.check("the flight recorder saves, with more than the log has", len(lines) > 100 and {"standin", "npctable"} <= cats, sorted(cats)[:12])
    stale = [l for l in lines if "stale refs cleared" in l]
    cleared = [numbers(l, r"\((-?\d+) stale refs cleared") for l in stale]
    r.metrics["stale item references cleared"] = [int(c[0]) for c in cleared if c][:8]
    # (Usually the game lets go of everything itself, and there is nothing left to clear: 0.)
    r.check("taking an item from the stand-in looks through what the game still holds of it (its memory as expected)",
            len(cleared) > 0 and all(c and c[0] >= 0 for c in cleared), stale[:2])

    # The level's interactions, for the script sync, and NPCs by repository id.
    s0 = len(g.log())
    g.command("script list 6")
    g.command("pins")
    time.sleep(2)
    out = g.log()[s0:]
    sc = numbers(last_line(out, r"interactions watched"), r"(\d+) interactions watched, (\d+) of a shared kind")
    r.metrics["script sync"] = (last_line(out, r"interactions watched") or "")[-170:]
    r.check("the level's interactions are found for the script sync", sc is not None and sc[0] > 5 and sc[1] > 0, sc)
    # 47 used nothing all this time: the level's own pins (its "use" prompts repeat one all the
    # time) must never have been told to the partner as his doing.
    told = numbers(last_line(out, r"interactions watched"), r"pins seen, (\d+) told")
    r.check("the script sync tells nothing while 47 uses nothing (repeating pins: see PinJudge's tests)",
            told is not None and told[0] == 0, (last_line(out, r"interactions watched") or "")[-170:])
    ids = numbers(last_line(out, r"known by repository id"), r"(\d+) of (\d+) NPCs known by repository id")
    r.metrics["NPC ids"] = (last_line(out, r"known by repository id") or "")[-90:]
    r.check("NPCs are known by repository id (for claims from the game's own events)", ids is not None and ids[0] > 0, ids)
    r.check("still running", g.running())
    g.shot("extras")


def scenario_netsim(r, ctx):
    """No game: the bot's host mode (a fake mission, NPCs walking circles) and the bot, through a
    local relay that adds lag, jitter and loss. Checks NPC sharing end to end over a bad link."""
    results, nettest = ctx["results"], ctx["nettest"]
    relay_log = open(os.path.join(results, "relay.log"), "w")
    relay = subprocess.Popen([sys.executable, "-I", os.path.join(ROOT, "server", "relay.py"), "--bind", "127.0.0.1", "--port", "47199",
                              "--lag", "60", "--jitter", "25", "--loss", "3"], stdout=relay_log, stderr=subprocess.STDOUT)
    host_out = open(os.path.join(results, "host.log"), "w")
    procs = [relay]
    try:
        time.sleep(1.5)
        host = subprocess.Popen([nettest, "host", "--relay", "127.0.0.1:47199", "--seconds", "300"], stdout=host_out, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        procs.append(host)

        def host_lines():
            with open(os.path.join(results, "host.log"), encoding="utf-8", errors="replace") as f:
                return f.read().splitlines()

        def wait_host(pattern, timeout, since=0):
            end = time.time() + timeout
            while time.time() < end:
                for line in host_lines()[since:]:
                    if re.search(pattern, line):
                        return line
                time.sleep(0.25)
            return None

        line = wait_host(r"JOIN CODE:\s+(\S+)", 20)
        r.check("netsim: the host gets a join code from the relay", line is not None, line)
        if not line:
            return
        code = re.search(r"JOIN CODE:\s+(\S+)", line).group(1)
        partner = Partner(results, nettest)
        partner.join(code, "127.0.0.1:47199")
        procs.append(partner.bot)
        r.check("netsim: the bot joins and they are together", wait_host(r"sync: together in the mission", 30) is not None)

        time.sleep(14)
        stats = last_line(host_lines(), r"INFO stats: together")
        r.check("netsim: a health line every 10 s, with the link figures", stats is not None and "link rtt" in stats, (stats or "")[:250])
        rtt = numbers(stats, r"link rtt (\d+) ms")
        r.metrics["netsim rtt (relay adds 2 x 60 ms + jitter)"] = rtt
        r.check("netsim: the measured round trip reflects the added lag", rtt is not None and rtt[0] >= 100, rtt)
        check = wait_host(r"sync check: \d+ NPCs", 15)  # the first comes 5 s in; a part may be lost
        r.check("netsim: the sync check finds every NPC in place", check is not None and " 0 over 5 m" in check, (check or "")[:250])

        # The bot stands among NPCs far from the host: the host hands them over.
        since = len(host_lines())
        partner.send("at 80 0 40")  # (among NPCs: 25 m from them at most, and over 40 m from the host)
        r.check("netsim: NPCs near the bot are handed to it", wait_host(r"to the client", 15, since) is not None)
        partner.send("npcwalk 1.2")
        time.sleep(24)
        lines = host_lines()
        stats = last_line(lines, r"INFO stats: together")
        puppets = numbers(stats, r"(\d+) puppets")
        r.check("netsim: they are puppets on the host", puppets is not None and puppets[0] > 0, (stats or "")[:300])
        check = last_line(lines, r"sync check: \d+ NPCs")
        r.metrics["netsim sync check (bot runs NPCs, walking, lossy link)"] = (check or "")[40:]
        r.check("netsim: walking puppets are where the bot has them", check is not None and " 0 over 5 m" in check, (check or "")[:300])
        held = numbers(stats, r"(\d+) held a frame, (\d+) dropped")
        r.metrics["netsim messages held a frame / dropped"] = held

        # The bot stops sending them: the host gives them their own AI back.
        since = len(host_lines())
        partner.send("npcdrop")
        r.check("netsim: NPCs the bot stops sending get their own AI back", wait_host(r"no positions from the partner for 5 s", 14, since) is not None)
        since = len(host_lines())
        partner.send("npcback")
        time.sleep(12)
        stats = last_line(host_lines()[since:], r"INFO stats: together")
        puppets = numbers(stats, r"(\d+) puppets")
        r.check("netsim: and become puppets again when they come back", puppets is not None and puppets[0] > 0, (stats or "")[:200])

        # The bot comes back: the host runs everything again once the hold is over.
        partner.send("orbit")
        time.sleep(16)
        stats = last_line(host_lines(), r"INFO stats: together")
        puppets = numbers(stats, r"(\d+) puppets")
        r.check("netsim: NPCs go back to the host when the bot comes back", puppets is not None and puppets[0] == 0, (stats or "")[:200])
        changes = [l for l in host_lines() if "change hands" in l]
        r.check("netsim: no flipping back and forth", len(changes) < 12, len(changes))

        since = len(host_lines())
        partner.send("quit")
        r.check("netsim: the host logs the partner leaving, with the link summary", wait_host(r"partner gone: .*rtt", 15, since) is not None)
    finally:
        for p in reversed(procs):
            if p.poll() is None:
                p.terminate()
                try:
                    p.wait(10)
                except subprocess.TimeoutExpired:
                    p.kill()


def fake_game(folder, version, loader):
    """A game folder whose Retail/HITMAN3.exe says it is game `version`: a copy of a small PE file
    (an SDK DLL) with its version numbers changed."""
    retail = os.path.join(folder, "Retail")
    os.makedirs(retail, exist_ok=True)
    data = bytearray(open(loader, "rb").read())
    at = data.find(b"\xbd\x04\xef\xfe")
    while at >= 0 and struct.unpack_from("<I", data, at + 4)[0] != 0x00010000:
        at = data.find(b"\xbd\x04\xef\xfe", at + 1)
    major, minor, build = (int(x) for x in version.split("."))
    struct.pack_into("<IIII", data, at + 8, (major << 16) | minor, build << 16, (major << 16) | minor, build << 16)
    open(os.path.join(retail, "HITMAN3.exe"), "wb").write(bytes(data))
    return retail


def sha(path):
    import hashlib
    return hashlib.sha256(open(path, "rb").read()).hexdigest() if os.path.exists(path) else None


def scenario_installers(r, ctx):
    """No game: fake game folders (3.300.1 and 3.290.1, one with another mod and its loader), the
    Windows installer (and the Linux one through WSL, if there is one): the right build goes in,
    the other mod stays, uninstall puts the folder back as it was."""
    stage = ctx["stage"]
    root = os.path.join(ctx["results"], "installers")
    for version, folder in (("3.300.1", "files"), ("3.290.1", "files")):
        game = os.path.join(root, "win-" + version, "HITMAN 3")
        retail = fake_game(game, version, os.path.join(stage, "files", "ZHMModSDK.dll"))
        # Someone else's mod and mod loader there already.
        os.makedirs(os.path.join(retail, "mods"), exist_ok=True)
        open(os.path.join(retail, "ZHMModSDK.dll"), "wb").write(b"their loader")
        open(os.path.join(retail, "mods", "Other.dll"), "wb").write(b"their mod")
        open(os.path.join(retail, "mods.ini"), "w").write("[sdk]\n[Other]\n")
        before = {os.path.relpath(os.path.join(d, n), retail): sha(os.path.join(d, n)) for d, _, fs in os.walk(retail) for n in fs}
        out = subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", os.path.join(stage, "installer.ps1"),
                              "-GamePath", game, "-Quiet", "-NoFirewall"], capture_output=True, text=True, timeout=120)
        ours = sha(os.path.join(stage, folder, "ZHMModSDK.dll"))
        r.check(f"installers: Windows, game {version}: the {folder} build goes in", out.returncode == 0 and sha(os.path.join(retail, "ZHMModSDK.dll")) == ours and
                sha(os.path.join(retail, "mods", "HitmanCoop.dll")) == sha(os.path.join(stage, folder, "mods", "HitmanCoop.dll")),
                (out.stdout + out.stderr).strip().splitlines()[-1:] if out.returncode else "")
        ini = open(os.path.join(retail, "mods.ini")).read()
        r.check(f"installers: Windows, game {version}: the other mod is kept on", "[Other]" in ini and "[HitmanCoop]" in ini, ini.replace("\n", " "))
        out = subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", os.path.join(stage, "installer.ps1"),
                              "-GamePath", game, "-Uninstall", "-Quiet", "-NoFirewall"], capture_output=True, text=True, timeout=120)
        after = {os.path.relpath(os.path.join(d, n), retail): sha(os.path.join(d, n)) for d, _, fs in os.walk(retail) for n in fs if not n.startswith("HitmanCoop-install")}
        r.check(f"installers: Windows, game {version}: uninstall puts it back as it was", out.returncode == 0 and after == before,
                sorted(set(after.items()) ^ set(before.items()))[:4])

    # The setup (no PowerShell): install, an update over an older install (the backups must stay the
    # player's own files, not our older ones), uninstall back to the original folder.
    setup = os.path.join(ctx["stage"], "HitmanCoop-Setup.exe")
    if not os.path.exists(setup):
        r.note("installers: no HitmanCoop-Setup.exe in the stage")
    else:
        for version, folder in (("3.300.1", "files"), ("3.290.1", "files")):
            game = os.path.join(root, "setup-" + version, "HITMAN 3")
            retail = fake_game(game, version, os.path.join(stage, "files", "ZHMModSDK.dll"))
            os.makedirs(os.path.join(retail, "mods"), exist_ok=True)
            open(os.path.join(retail, "ZHMModSDK.dll"), "wb").write(b"their loader")
            open(os.path.join(retail, "mods", "Other.dll"), "wb").write(b"their mod")
            open(os.path.join(retail, "mods.ini"), "w").write("[sdk]\n[Other]\n")
            # 0.13.96: a settings file as the game ships it (3.300.1: with the line; 3.290.1: without).
            thumbs = os.path.join(retail, "thumbs.dat")
            shipped = b"# System config file for the engine\r\n\r\n[application]\r\nForceVSync=0\r\n" + \
                (b"OnlineDisableAutoReconnect=1\r\n" if version == "3.300.1" else b"") + b"NO_RESOURCEDB=1\r\n\r\n[Hitman5]\r\nusegamecontroller=1\r\n"
            open(thumbs, "wb").write(gamecfg.encrypt(shipped))
            before = {os.path.relpath(os.path.join(d, n), retail): sha(os.path.join(d, n)) for d, _, fs in os.walk(retail) for n in fs}
            log = os.path.join(root, "setup-" + version + ".log")

            def run(*extra):
                return subprocess.run([setup, "--silent", "--game", game, "--log", log, *extra], capture_output=True, text=True, timeout=180)

            out = run()
            said = open(log, encoding="utf-8", errors="replace").read().strip().splitlines()[-1:] if os.path.exists(log) else []
            r.check(f"installers: setup, game {version}: the {folder} build goes in", out.returncode == 0 and
                    sha(os.path.join(retail, "ZHMModSDK.dll")) == sha(os.path.join(stage, folder, "ZHMModSDK.dll")) and
                    sha(os.path.join(retail, "mods", "HitmanCoop.dll")) == sha(os.path.join(stage, folder, "mods", "HitmanCoop.dll")), said)
            tuned, ok = gamecfg.decrypt(open(thumbs, "rb").read())
            kept = os.path.join(retail, "thumbs.dat.before-hitmancoop")
            r.check(f"installers: setup, game {version}: the game's settings file is tuned, still valid, and the original kept",
                    ok and b"OnlineDisableAutoReconnect=0\r\n" in tuned and b"OnlineDisableAutoReconnect=1" not in tuned and
                    tuned.replace(b"OnlineDisableAutoReconnect=0\r\n", b"OnlineDisableAutoReconnect=1\r\n" if version == "3.300.1" else b"") == shipped and
                    os.path.exists(kept) and gamecfg.decrypt(open(kept, "rb").read())[0] == shipped, tuned[-120:])
            r.check(f"installers: setup, game {version}: the mod's function names are installed", os.path.getsize(os.path.join(retail, "mods", "HitmanCoop.sym")) > 50000)
            # An "older version" of ours in place, then the update over it: the backup must still hold
            # their loader only.
            open(os.path.join(retail, "mods", "HitmanCoop.dll"), "wb").write(b"our older version")
            open(os.path.join(retail, "ZHMModSDK.dll"), "wb").write(b"our older loader")
            out2 = run()
            backups = [os.path.join(d, n) for d, _, fs in os.walk(os.path.join(retail, "HitmanCoop-backup")) for n in fs]
            r.check(f"installers: setup, game {version}: an update backs up nothing of ours", out2.returncode == 0 and
                    all(open(b, "rb").read() in (b"their loader",) for b in backups) and len(backups) == 1, [os.path.relpath(b, retail) for b in backups])
            out3 = run("--uninstall", "--remove-settings")
            after = {os.path.relpath(os.path.join(d, n), retail): sha(os.path.join(d, n)) for d, _, fs in os.walk(retail) for n in fs if not n.startswith("HitmanCoop-install")}
            r.check(f"installers: setup, game {version}: uninstall puts it back as it was", out3.returncode == 0 and after == before,
                    sorted(set(after.items()) ^ set(before.items()))[:4])
            # Asked not to touch the game's settings: not touched.
            out4 = run("--no-game-tweaks")
            r.check(f"installers: setup, game {version}: --no-game-tweaks leaves the game's settings file alone", out4.returncode == 0 and
                    sha(thumbs) == before["thumbs.dat"] and not os.path.exists(kept))
            run("--uninstall", "--remove-settings")

    wsl = shutil.which("wsl.exe") or shutil.which("wsl")
    if not wsl:
        r.note("installers: no WSL here, the Linux installer wasn't run")
        return

    def linux(path):
        p = os.path.abspath(path).replace("\\", "/")
        return "/mnt/" + p[0].lower() + p[2:]

    for version, folder in (("3.300.1", "files"), ("3.290.1", "files")):
        game = os.path.join(root, "linux-" + version, "HITMAN 3")
        retail = fake_game(game, version, os.path.join(stage, "files", "ZHMModSDK.dll"))
        out = subprocess.run([wsl, "bash", linux(os.path.join(stage, "installer.sh")), "--game", linux(game), "--quiet", "--no-firewall"],
                             capture_output=True, text=True, timeout=180)
        ours = sha(os.path.join(stage, folder, "ZHMModSDK.dll"))
        r.check(f"installers: Linux, game {version}: the {folder} build goes in", out.returncode == 0 and sha(os.path.join(retail, "ZHMModSDK.dll")) == ours,
                (out.stdout + out.stderr).strip().splitlines()[-2:])
        out = subprocess.run([wsl, "bash", linux(os.path.join(stage, "installer.sh")), "--game", linux(game), "--uninstall", "--quiet", "--no-firewall"],
                             capture_output=True, text=True, timeout=180)
        left = sorted(os.path.relpath(os.path.join(d, n), retail) for d, _, fs in os.walk(retail) for n in fs)
        r.check(f"installers: Linux, game {version}: uninstall leaves only the game", out.returncode == 0 and left == ["HITMAN3.exe"], left[:5])


SNIPER_MAPS = ("hawk", "salty", "caged")
SWAP_MAPS = {
    "paris": ("Paris", "assembly:/_PRO/Scenes/Missions/Paris/_scene_paris.entity"),
    "coastaltown": ("Sapienza", "assembly:/_PRO/Scenes/Missions/CoastalTown/Mission01.entity"),
    "miami": ("Miami", "assembly:/_PRO/Scenes/Missions/Miami/scene_flamingo.entity|assembly:/_PRO/Scenes/Missions/Miami/mission_flamingo.brick"),
    "mumbai": ("Mumbai", "assembly:/_PRO/Scenes/Missions/Mumbai/scene_mongoose.entity|assembly:/_PRO/Scenes/Missions/Mumbai/mission_mongoose.brick"),
    "golden": ("Dubai", "assembly:/_PRO/Scenes/Missions/golden/mission_gecko/scene_gecko_basic.entity|assembly:/_PRO/Scenes/Missions/golden/mission_gecko/mission_gecko.brick"),
    "edgy": ("Berlin", "assembly:/_PRO/Scenes/Missions/Edgy/mission_fox/scene_fox_basic.entity|assembly:/_PRO/Scenes/Missions/Edgy/mission_fox/mission_fox.brick"),
    "ancestral": ("Dartmoor", "assembly:/_PRO/Scenes/Missions/Ancestral/scene_bulldog.entity|assembly:/_PRO/Scenes/Missions/Ancestral/mission_bulldog.brick"),
    "hawk": ("Himmelstein", "assembly:/_pro/scenes/missions/Hawk/scene_hawk.entity|assembly:/_pro/scenes/missions/hawk/singleplayer_hawk.brick"),
    "salty": ("Hantu Port", "assembly:/_pro/scenes/missions/Salty/mission_seagull/scene_seagull.entity|assembly:/_pro/scenes/missions/Salty/mission_seagull/mission_seagull.brick|assembly:/_pro/scenes/missions/Salty/mission_seagull/singleplayer_seagull.brick"),
    "caged": ("Siberia", "assembly:/_pro/scenes/missions/caged/mission_falcon/scene_falcon_sniper.entity|assembly:/_pro/scenes/missions/caged/mission_falcon/mission_falcon.brick|assembly:/_pro/scenes/missions/caged/mission_falcon/singleplayer_falcon.brick"),
}


def same_spot(g, r, p, name, scoped=False):
    """Both players start a mission on one spot: the partner's 47 is drawn beside ours, and where it is once they walk off."""
    at = g.status().get("local")
    if not r.check(f"{name}: our 47's place is known", bool(at), at):
        return

    def apart():
        s = g.status()
        a, b = s.get("local"), s.get("partner")
        return round(((a[0] - b[0]) ** 2 + (a[1] - b[1]) ** 2) ** 0.5, 2) if a and b else None

    s0 = len(g.log())
    p.send("at %.2f %.2f %.2f" % tuple(at))
    time.sleep(6)
    d = apart()
    g.command("room")
    room = g.wait_log(r"room *\|", 5, s0) or ""
    told = g.wait_log(r"on our spot, shown beside us", 2, s0)
    if " free" in room:
        # (The bot sends no pose, so the game's AI walks its 47 there, sometimes by way of ours: that far more is fine.)
        now = g.status().get("local") or at
        pushed = ((now[0] - at[0]) ** 2 + (now[1] - at[1]) ** 2) ** 0.5
        r.check(f"{name}: on our very spot, the partner's 47 stands beside us (0.6 to 0.8 m, and as far as ours was pushed)",
                told is not None and d is not None and 0.6 <= d <= 0.8 + pushed, {"apart": d, "pushed": round(pushed, 2)})
    else:  # (Paris without its contract: 47 on the river)
        r.check(f"{name}: no floor around us, the partner's 47 stays where the partner is", d is not None and d < 0.1, d)
    g.shot("same-spot")
    p.send("at %.2f %.2f %.2f" % (at[0] + 2.0, at[1], at[2]))
    time.sleep(5)
    s = g.status()
    b, moved = s.get("partner") or [0, 0], s.get("local") or [0, 0]
    d = round(((b[0] - at[0] - 2.0) ** 2 + (b[1] - at[1]) ** 2) ** 0.5, 2)
    r.note(f"our 47 was moved {((moved[0] - at[0]) ** 2 + (moved[1] - at[1]) ** 2) ** 0.5:.2f} m meanwhile")
    # Aiming, with the partner right before us, and gone again.
    s0 = len(g.log())
    p.send("front")
    time.sleep(3)
    aim = aim_button(g)
    if scoped and aim(True):
        try:
            zoomed = g.wait_log(r"sight +\| zoomed in", 6, s0)
            r.check(f"{name}: through the scope", zoomed is not None, zoomed)
            r.check(f"{name}: the scope counts as one (6x), not as the camera's own view", "6.0x" in (zoomed or ""), zoomed)
            time.sleep(1)
            g.shot("scope")
            hidden = g.wait_log(r"before our scope, not drawn", 3, s0)
            r.check(f"{name}: the partner right before the scope isn't drawn", hidden is not None)
        finally:
            aim(False)
        back = g.wait_log(r"scope's way, drawn again", 6, s0)
        r.check(f"{name}: and is drawn again after it", back is not None)
        g.shot("scope-down")
        # Marking what we look at: a wall or a hill is hit where it is, not where its floor would be.
        g.command("mark")
        r.note(g.wait_log(r"(?i)mark", 5, s0) or "(no word of the mark)")
    elif scoped:
        r.note("not aimed: " + aim.why)
    r.check(f"{name}: two metres off, it is where the partner is (off by less than 0.1 m)", d < 0.1, d)
    p.send("orbit")


def kills_count(g, r, p, name):
    """One of the mission's people killed by the partner and one by us: dead in both games, and a kill for the game's own rules."""
    def targets():
        s0 = len(g.log())
        g.command("targets")
        line = g.wait_log(r"targets *\| \d+ (in the mission|people)", 8, s0) or ""
        return dict((m.group(1), m.group(2)) for m in re.finditer(r"\| ([0-9a-f]{16}) (alive|down)", line))

    before = [k for k, v in targets().items() if v == "alive"]
    if not r.check(f"{name}: people to kill", len(before) > 1, before):
        return
    theirs, ours = before[:2]

    s0 = len(g.log())
    p.send(f"kill {theirs}")
    line = g.wait_log(r'"Name":"Kill"', 12, s0)
    r.check(f"{name}: someone the partner kills is killed for the game here too", line is not None, (line or "(no Kill event)")[:60])
    time.sleep(1)
    r.check(f"{name}: and is dead here", targets().get(theirs) == "down", targets())

    s0 = len(g.log())
    g.command(f"killid {ours}")
    line = g.wait_log(r'"Name":"Kill"', 12, s0)
    r.check(f"{name}: someone we kill counts here", line is not None, (line or "(no Kill event)")[:60])
    seen = None
    for _ in range(10):
        p.send(f"npc {ours}")
        time.sleep(0.6)
        seen = last_line(p.output(), f"NPC {ours} is")
        if seen and "dead" in seen:
            break
    r.check(f"{name}: and is dead for the partner", bool(seen and "dead" in seen), seen)
    state = last_line(p.output(), r"Host state: .* kills \d+")
    r.check(f"{name}: the partner is told of the kills", (numbers(state, r"kills (\d+)") or [0])[0] >= 1, state)


def swapped_map(g, r, ctx, key, first=True):
    """Another map (Sniper Assassin, or the campaign), loaded where the intro's Freeform Training would (the game is offline, where
    its own menu doesn't offer them), and the bot in it with us. Nothing is saved for it."""
    first = first and ctx["partner"].bot is None  # not the first, if we play already
    name, scene = SWAP_MAPS[key]
    start = len(g.log())
    g.command("nextscene " + scene)
    press_freeform(g, first)
    line = g.wait_log(r"(?i)loading assembly:/_pro/scenes/missions/|not loaded, assembly", 40, start)
    if line is None:
        g.shot("map-not-started")
    if not r.check(f"{name}: the game takes the scene (as a guest is taken to the host's mission)", line is not None and "not loaded" not in line, (line or "(nothing was loaded)")[-160:]):
        return
    s = g.wait(name + " loaded", lambda s: s.get("inScene") and s.get("location") == key, 150)
    r.check(f"{name}: the map loads", s.get("location") == key, s.get("scene"))
    time.sleep(20)
    if os.environ.get("COOP_SOLO"):  # what the game does by itself, without a partner
        leave_mission(g, r)
        return
    if first:  # the second map is played in the same session
        p = ctx["partner"]
        relay = p.start_relay()
        g.command(f"relay {relay}")
        g.command("host")
        s = g.wait("a join code", lambda s: s.get("relay", {}).get("code"), 30)
        p.join(s["relay"]["code"], relay)
    s = g.wait("the bot in sync", lambda s: s.get("synced"), 60)
    r.check(f"{name}: the partner joins it", bool(s.get("synced")), s.get("state"))
    for _ in range(3):  # the game's hints ("Intel" in Sapienza) pause it until they are closed
        g.press("KBMButtonA", 1.2)
    s = g.wait("the stand-in shown", lambda s: s.get("partnerSpawned"), 30)
    r.check(f"{name}: the partner's 47 stands in it", bool(s.get("partnerSpawned")))
    time.sleep(12)
    g.shot("map-" + key)
    s = g.status()
    tracked = s.get("npcsTracked") or 0
    r.check(f"{name}: its people are shared", tracked > 5, {"tracked": tracked, "listed": s.get("npcsListed")})
    g.command("partnerpeople 4")
    line = g.wait_log(r"partner people: (\d+) targets", 8, start)
    r.check(f"{name}: the partner's targets are found among them", line is not None and not line.rstrip().startswith("0") and " 0 found" not in line, (line or "")[-120:])
    time.sleep(1.5)
    g.shot("map-" + key + "-people")
    same_spot(g, r, ctx["partner"], name, scoped=key in SNIPER_MAPS)
    kills_count(g, r, ctx["partner"], name)
    r.check(f"{name}: still running", g.running())
    if os.environ.get("COOP_HOLD"):  # leave as until 0.16.0: the mod's entities and templates left behind
        g.command("holdtemplates on")
    leave_mission(g, r)


def scenario_hawk(g, r, ctx):
    swapped_map(g, r, ctx, "hawk")


def scenario_salty(g, r, ctx):
    swapped_map(g, r, ctx, "salty")


def scenario_samespot(g, r, ctx):
    scenario_bodies_setup(g, r, ctx)
    same_spot(g, r, ctx["partner"], "Intro")


def scenario_tour(g, r, ctx):
    """From one map to another through the menu, in one session: the game unloads the first map's packages."""
    for key in ("hawk", "ancestral", "caged"):
        swapped_map(g, r, ctx, key)
        if not g.running():
            return


def scenario_campaign(g, r, ctx):
    """Maps from all three games, and the third sniper map, one after the other in one session."""
    # COOP_MAPS=miami,mumbai: only these.
    for key in (os.environ.get("COOP_MAPS") or "paris,coastaltown,miami,mumbai,golden,edgy,salty").split(","):
        try:
            swapped_map(g, r, ctx, key)
        except Failed as e:
            if isinstance(e, SomeoneIsHere) or not g.running():
                raise
            r.check(f"{SWAP_MAPS[key][0]}: got through", False, str(e))
            return


def scenario_dartmoor(g, r, ctx):
    swapped_map(g, r, ctx, "ancestral")


def scenario_caged(g, r, ctx):
    swapped_map(g, r, ctx, "caged")


GAME_SCENARIOS = {"tour": scenario_tour, "campaign": scenario_campaign, "samespot": scenario_samespot, "dartmoor": scenario_dartmoor, "hawk": scenario_hawk, "salty": scenario_salty, "caged": scenario_caged, "extras": scenario_extras, "smoke": scenario_smoke, "npc": scenario_npc, "bodies": scenario_bodies, "bodyprobe": scenario_bodyprobe, "restart": scenario_restart, "wake": scenario_wake, "pausemenu": scenario_pausemenu, "exit": scenario_exit, "pickup": scenario_pickup, "menus": scenario_menus, "switches": scenario_switches}
SCENARIOS = list(GAME_SCENARIOS) + ["netsim", "installers"]


def main():
    # (Piped, Windows gives stdout its ANSI code page: a log line with a BOM or a name with an accent stopped the run.)
    for s_Stream in (sys.stdout, sys.stderr):
        s_Stream.reconfigure(encoding="utf-8", errors="replace")
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--game", help="the game folder (the one with Retail in it), a Steam copy; not needed for netsim")
    ap.add_argument("--version")
    ap.add_argument("--keep", action="store_true")
    ap.add_argument("--no-shots", action="store_true")
    ap.add_argument("scenarios", nargs="*", default=["smoke"])
    a = ap.parse_args()

    names = SCENARIOS if a.scenarios == ["all"] else a.scenarios
    for n in names:
        if n not in SCENARIOS:
            sys.exit(f"unknown scenario {n} (have: {', '.join(SCENARIOS)})")

    version = a.version or re.search(r'c_ModVersion = "([^"]+)"', open(os.path.join(ROOT, "plugin", "Src", "CoopText.h")).read()).group(1)
    stage = os.path.join(ROOT, "_dist", f"HitmanCoop-{version}")
    nettest = os.path.join(stage, "Test-Connection.exe")
    if not os.path.isdir(stage):
        sys.exit(f"no {stage}: run tools/package.ps1 first")

    game_names = [n for n in names if n in GAME_SCENARIOS]
    folder = None
    if game_names:
        if not a.game:
            sys.exit("--game is needed for " + ", ".join(game_names))
        folder = os.path.abspath(a.game)
        if not os.path.isfile(os.path.join(folder, "Retail", "HITMAN3.exe")):
            sys.exit(f"no Retail/HITMAN3.exe under {folder}")
        if "steamapps" not in folder.lower():
            sys.exit("Steam copies only: this starts the game the way Steam does")

    results = os.path.join(HERE, "results", datetime.datetime.now().strftime("%Y%m%d-%H%M%S"))
    while True:  # (two runs started in the same second each need their own)
        try:
            os.makedirs(results)
            break
        except FileExistsError:
            results += "b"
    r = Report(results)
    print(f"HITMAN Co-op {version} tests: {', '.join(names)}\nresults in {results}", flush=True)
    ctx = {"version": version, "results": results, "nettest": nettest, "stage": stage}

    if "installers" in names:
        print("== installers", flush=True)
        scenario_installers(r, ctx)

    if "netsim" in names:
        print("== netsim", flush=True)
        scenario_netsim(r, ctx)

    if game_names:
        g = Game(folder, results, not a.no_shots)
        if g.running():
            sys.exit("HITMAN is running: close it first")
        game, payload = g.install(stage)
        r.note(f"game {game}, installed {payload} from {stage}")
        ctx.update({"game": game, "partner": Partner(results, nettest)})
        try:
            for n in game_names:
                print(f"== {n}", flush=True)
                try:
                    GAME_SCENARIOS[n](g, r, ctx)
                except Failed as e:
                    r.check(f"{n}: got through", False, str(e))
                    if not isinstance(e, SomeoneIsHere):
                        g.shot(f"failed-{n}")
                    break
        finally:
            ctx["partner"].stop()
            closed = g.close()
            g.stop_steam()
            # Put the game folder back first: nothing after this may stop that (a locked report
            # file once did, and the next run backed up the tested build as "the original").
            if not a.keep:
                g.restore()
            r.check("the game closes cleanly", closed == "closed", closed)
            r.check("no crash report", not os.path.exists(g.cmd + ".crash") and not os.path.exists(os.path.join(g.mods, "HitmanCoop-crash.txt")))
            for name in ("HitmanCoop.log", "HitmanCoop-crash.txt"):
                if os.path.exists(os.path.join(g.mods, name)):
                    shutil.copy2(os.path.join(g.mods, name), results)
            for name in (g.cmd + ".crash", g.cmd + ".crash.caught"):
                if os.path.exists(name):
                    try:
                        shutil.copy2(name, results)
                    except OSError as e:
                        r.note(f"couldn't copy {os.path.basename(name)}: {e}")

    passed, total = r.write()
    print(f"{passed} of {total} checks passed: {os.path.join(results, 'report.md')}", flush=True)
    sys.exit(0 if passed == total else 1)


if __name__ == "__main__":
    main()
