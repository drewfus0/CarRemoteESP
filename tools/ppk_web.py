"""Small read-only web viewer for the PPK2 logs that tools/ppk_log.py writes (tables and graphs).

Runs on the Raspberry Pi trip logger next to the `ppk-trip` service, or on the PC.
Standard library only, so the Pi needs nothing installed.

  python3 ppk_web.py                           # http://<host>:8080, reads ./ppk_runs
  python3 ppk_web.py --port 8080 --runs ~/ppk/ppk_runs
  PPK_WEB_PASSWORD=secret python3 ppk_web.py   # ask for a password (any user name)
  python3 ppk_web.py --list                    # print each file's place on the timeline

All files are shown on one timeline. Each file is placed by its last row: the Pi has no RTC,
so a file can start on a stale clock, but by the end the clock has synced. Its elapsed time
column (t_s) then gives every earlier row. A small per-minute index of each file is kept in
<runs>/.ppk_web_index/, so days of logging load quickly; short windows use the 100 ms rows.
The newest CSV can still be growing: it is read on from where it left off.
"""
import argparse
import base64
import bisect
import csv
import datetime as dt
import hmac
import io
import json
import math
import os
import re
import threading
import time
from array import array
from collections import OrderedDict, deque
from itertools import compress
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

# numpy is optional: with it, points and totals are built with array operations (much less CPU
# on the Pi); without it, the standard-library code below does the same. PPK_WEB_NUMPY=0 turns
# it off (for comparing the two).
np = None
if os.environ.get("PPK_WEB_NUMPY", "1") != "0":
    try:
        import numpy as np
    except ImportError:
        pass

BIN_S = 0.1
PHASES = ["Off", "Boot", "Wifi", "Lte", "Gnss", "Send", "Ota", "Live", "Ok", "OkCell", "Queued",
          "Fail", "LowBatt", "MotionCheck", "Tracking", "NoLink"]   # 13-15: firmware 0.27+
AWAKE_MA = 20.0          # a 100 ms bin above this counts as awake (sleep floor is ~8 mA)
# Component lanes. Codes come from the logic port phase (docs/ppk2_phase_codes.csv); the phase is
# one code at a time, so lanes from it never overlap. "awake" is from the current itself, and
# "nophase" is awake time with phase code 0 (a step the firmware doesn't label). Before firmware
# 0.27 the motion check had no code and the LED's result code (8-11) stayed on while tracking.
LANES = [
    {"key": "awake", "name": f"Awake (>{AWAKE_MA:.0f} mA)"},
    {"key": "nophase", "name": "Awake, no phase"},
    {"key": "motioncheck", "name": "Motion check", "codes": [13]},
    {"key": "wifi", "name": "Wi-Fi connect", "codes": [2]},
    {"key": "lte", "name": "Modem up + LTE", "codes": [3]},
    {"key": "gnss", "name": "GNSS wait", "codes": [4]},
    {"key": "send", "name": "Send report", "codes": [5]},
    {"key": "tracking", "name": "Tracking", "codes": [14]},
    {"key": "ota", "name": "OTA / Live", "codes": [6, 7]},
    {"key": "result", "name": "Result (LED)", "codes": [8, 9, 10, 11, 12, 15]},
    # Radio levels: these can overlap the phase and each other.
    {"key": "gnss_on", "name": "GNSS on (D6)", "radio": True},    # firmware after 0.26
    {"key": "wifi_on", "name": "Wi-Fi on (D7)", "radio": True},   # firmware after 0.26
    {"key": "modem", "name": "Modem on (RI high)"},   # RI is low while the modem is unpowered
    {"key": "motion", "name": "Motion INT low"},
]
RAW_MAX_BUCKET_S = 10    # windows needing coarser points than this use the per-minute index
SESSION_GAP_S = 24 * 3600  # files further apart than this start a new session (power cuts in a run are shorter)
WAKES_MAX_S = 36 * 3600
LIVE_S = 30              # a file written within this many seconds is live
INDEX_WRITE_S = 600      # the live file's index is saved at most this often (SD card wear)
CACHE_ROWS = 2_500_000   # parsed runs kept in memory besides the live one, by total 100 ms rows
                         # (~21 bytes a row: ~50 MB; a 35 h file is 1.26 M rows). At least one is kept.
SCAN_S = 60
AUTH_FAILS = 20          # wrong passwords allowed per AUTH_WINDOW_S (from everyone: behind Caddy and
AUTH_WINDOW_S = 60       # playit every client is 127.0.0.1), then all logins wait out the window
HERE = os.path.dirname(os.path.abspath(__file__))
NAME_RE = re.compile(r"^[\w.-]+\.csv$")
STAMP_RE = re.compile(r"^(\d{8})-(\d{6})-?(.*)\.csv$")
INDEX_VERSION = 4        # 3: awake-with-no-phase bins; 4: GNSS-on and Wi-Fi-on bins


def phase_name(code):
    return PHASES[code] if 0 <= code < len(PHASES) else f"code{code}"


def wall_secs(s):
    """'HH:MM:SS.f' or 'YYYY-MM-DDTHH:MM:SS.f' -> seconds of the day."""
    try:
        h, m, sec = s[-10:].split(":") if "T" in s else s.split(":")
        return int(h) * 3600 + int(m) * 60 + float(sec)
    except ValueError:
        return float("nan")


def local_epoch(day, secs):
    return (dt.datetime.combine(day, dt.time()) + dt.timedelta(seconds=secs)).timestamp()


def new_minute(k):
    # [k, bins, sum mA, min mA, max mA, awake bins, awake sum, int-low bins, ri-low bins,
    #  {phase code: [bins, sum mA, max mA]}, awake bins with phase code 0, GNSS-on bins,
    #  Wi-Fi-on bins]
    return [k, 0, 0.0, math.inf, 0.0, 0, 0.0, 0, 0, {}, 0, 0, 0]


class Run:
    """One CSV in memory as flat arrays plus per-minute totals, read on as the logger appends."""

    def __init__(self, path):
        self.path = path
        self.name = os.path.basename(path)
        m = STAMP_RE.match(self.name)
        self.date = dt.datetime.strptime(m.group(1), "%Y%m%d").date() if m else None
        self.label = m.group(3) if m else ""
        self.lock = threading.Lock()
        self.offset = 0
        self.size = -1
        self.mtime = 0
        self.cols = None
        self.has_logic = False
        self.has_radio = False   # gnss_on / wifi_on columns (logic D6/D7)
        self.t = array("d")
        self.mean = array("f")
        self.mx = array("f")
        self.phase = array("b")
        self.int_low = array("b")
        self.ri_low = array("b")
        self.gnss_on = array("b")
        self.wifi_on = array("b")
        self.minutes = []
        self.last_wall = ""
        self._day = 0.0          # day rollovers seen so far (old time-of-day-only files)
        self._hh = None          # hour of the previous row's wall time

    def refresh(self):
        with self.lock:
            st = os.stat(self.path)
            if st.st_size == self.size and st.st_mtime == self.mtime:
                return self
            if st.st_size < self.offset:          # file replaced: start again
                self.__init__(self.path)
            with open(self.path, "rb") as fh:
                fh.seek(self.offset)
                chunk = fh.read()
            end = chunk.rfind(b"\n") + 1          # only whole lines; the rest comes next time
            self.offset += end
            self.size, self.mtime = st.st_size, st.st_mtime
            self._parse(chunk[:end].decode("utf-8", "replace").splitlines())
            return self

    def _parse(self, lines):
        it = iter(lines)
        if self.cols is None:
            head = next(it, None)
            if head is None:
                return
            self.cols = head.strip().split(",")
            self.has_logic = "phase" in self.cols
            self.has_radio = "wifi_on" in self.cols
        has_logic, has_radio = self.has_logic, self.has_radio
        go, wo = self.gnss_on.append, self.wifi_on.append
        t, mean, mx = self.t.append, self.mean.append, self.mx.append
        ph, il, rl = self.phase.append, self.int_low.append, self.ri_low.append
        minutes = self.minutes
        rec = minutes[-1] if minutes else None
        last_wall = None
        hh, day = self._hh, self._day
        for line in it:
            p = line.split(",")
            if len(p) < 4:
                continue
            try:
                tv, mv, xv = float(p[0]), float(p[2]), float(p[3])
            except ValueError:
                continue
            last_wall = p[1]
            # Day rollovers, row by row, for old files (time of day only) that can't be dated
            # another way. Only the hour is compared, and only when it changes; new-format rows
            # start with the year, so this costs nothing for them.
            if last_wall[:2] != hh:
                if hh is not None and "T" not in last_wall:
                    try:
                        if int(last_wall[:2]) < int(hh) - 12:
                            day += 86400
                    except ValueError:
                        pass
                hh = last_wall[:2]
            t(tv); mean(mv); mx(xv)
            k = int(tv // 60)
            if rec is None or rec[0] != k:
                rec = new_minute(k)
                minutes.append(rec)
            rec[1] += 1
            rec[2] += mv
            if mv < rec[3]:
                rec[3] = mv
            if xv > rec[4]:
                rec[4] = xv
            if mv > AWAKE_MA:
                rec[5] += 1
                rec[6] += mv
            if has_logic:
                try:
                    c, i_, r_ = int(p[4]), int(p[6]), int(p[7])
                except (ValueError, IndexError):
                    c, i_, r_ = 0, 0, 0
                ph(c); il(i_); rl(r_)
                rec[7] += i_
                rec[8] += r_
                if c == 0 and mv > AWAKE_MA:
                    rec[10] += 1
            if has_radio:
                try:
                    g_, w_ = int(p[8]), int(p[9])
                except (ValueError, IndexError):
                    g_, w_ = 0, 0
                go(g_); wo(w_)
                rec[11] += g_
                rec[12] += w_
                e = rec[9].get(c)
                if e is None:
                    e = rec[9][c] = [0, 0.0, 0.0]
                e[0] += 1
                e[1] += mv
                if xv > e[2]:
                    e[2] = xv
        self._hh, self._day = hh, day
        if last_wall is not None:
            self.last_wall = last_wall

    def end_epoch(self):
        """When the last row was logged, as a Unix time."""
        w = self.last_wall
        if "T" in w:                              # ppk_log.py since 2026-12-13: full date
            try:
                return dt.datetime.fromisoformat(w).timestamp()
            except ValueError:
                pass
        tod = wall_secs(w)
        if math.isnan(tod):
            return self.mtime
        # The file's mtime is when its last row was written (on the Pi; copies keep it with
        # scp -p). If the times of day agree, mtime gives the date.
        md = dt.date.fromtimestamp(self.mtime)
        for d in (md, md - dt.timedelta(days=1)):
            e = local_epoch(d, tod)
            if abs(e - self.mtime) < 300:
                return e
        return local_epoch(self.date or md, self._day + tod)

    def anchor(self):
        """Unix time of t_s = 0: Unix time of a row = anchor + t_s."""
        return self.end_epoch() - self.t[-1] if self.t else None

    def index_range(self, t0, t1):
        n = len(self.t)
        i0 = bisect.bisect_left(self.t, t0)
        i1 = bisect.bisect_right(self.t, t1)
        return max(0, min(i0, n)), max(0, min(i1, n))

    def index_entry(self):
        a = self.anchor()
        return {"v": INDEX_VERSION, "name": self.name, "label": self.label, "size": self.size,
                "mtime": self.mtime, "has_logic": self.has_logic, "has_radio": self.has_radio, "anchor": a,
                "t_first": self.t[0] if self.t else None, "t_last": self.t[-1] if self.t else None,
                "minutes": self.minutes}


# ---------- aggregation (shared by the per-minute index and 100 ms rows) ----------

class Acc:
    """Totals for a window: charge, quiet/awake split, lanes and phases."""

    def __init__(self):
        self.n = 0
        self.sum = 0.0
        self.mx = 0.0
        self.awake_n = 0
        self.awake_sum = 0.0
        self.int_n = 0
        self.ri_n = 0
        self.unl_n = 0           # awake bins with phase code 0
        self.gnss_n = 0
        self.wifi_n = 0
        self.codes = {}
        self.mins = []           # per-minute minimum (for the floor estimate)
        self.floor_exact = None
        self.entries = None      # phase entries (100 ms rows only)

    def add_minute(self, r):
        self.n += r[1]
        self.sum += r[2]
        self.mx = max(self.mx, r[4])
        self.awake_n += r[5]
        self.awake_sum += r[6]
        self.int_n += r[7]
        self.ri_n += r[8]
        self.unl_n += r[10]
        self.gnss_n += r[11]
        self.wifi_n += r[12]
        if r[1] >= 300:          # only well-filled minutes for the floor
            self.mins.append(r[3])
        for c, e in r[9].items():
            c = int(c)
            s = self.codes.get(c)
            if s is None:
                s = self.codes[c] = [0, 0.0, 0.0]
            s[0] += e[0]
            s[1] += e[1]
            s[2] = max(s[2], e[2])

    def summary(self, t0, t1):
        n = self.n
        out = {"t0": t0, "t1": t1, "span_s": t1 - t0, "logged_s": n * BIN_S}
        if not n:
            return out
        floor = self.floor_exact
        if floor is None and self.mins:
            srt = sorted(self.mins)
            floor = srt[len(srt) // 2]
        quiet_n = n - self.awake_n
        out.update({
            "mah": self.sum * BIN_S / 3600,
            "avg_ma": self.sum / n,
            "quiet_ma": (self.sum - self.awake_sum) / quiet_n if quiet_n else None,
            "awake_share": self.awake_n / n * 100,
            "floor_ma": floor,
            "peak_ma": self.mx,
        })
        out["days_3000"] = 3000 / out["avg_ma"] / 24 if out["avg_ma"] > 0 else None
        return out

    def lanes(self, has_logic, has_radio=False):
        total = self.sum or 1
        rows = []
        for ln in LANES:
            if ln["key"] == "awake":
                n, s = self.awake_n, self.awake_sum
            elif ln.get("radio"):
                if not has_radio:
                    continue
                n, s = (self.gnss_n if ln["key"] == "gnss_on" else self.wifi_n), None
            elif ln["key"] in ("motion", "modem", "nophase"):
                if not has_logic:
                    continue
                n = {"motion": self.int_n, "modem": self.n - self.ri_n, "nophase": self.unl_n}[ln["key"]]
                s = None
            else:
                if not has_logic:
                    continue
                n = sum(self.codes.get(c, [0])[0] for c in ln["codes"])
                s = sum(self.codes.get(c, [0, 0.0])[1] for c in ln["codes"])
            rows.append({"key": ln["key"], "name": ln["name"], "time_s": n * BIN_S,
                         "share_time": n / self.n * 100 if self.n else 0,
                         "mah": None if s is None else s * BIN_S / 3600,
                         "share_charge": None if s is None else s / total * 100})
        return rows

    def phases(self):
        if not self.codes:
            return None
        total = self.sum or 1
        rows = [{"phase": phase_name(c), "code": c, "time_s": s[0] * BIN_S,
                 "mah": s[1] * BIN_S / 3600, "share": s[1] / total * 100, "peak_ma": s[2],
                 "times": (self.entries or {}).get(c)} for c, s in self.codes.items()]
        rows.sort(key=lambda r: -r["mah"])
        return rows


_FLAG = [bytes(1 if k == c else 0 for k in range(256)) for c in range(256)]   # translate: code c -> 1
_CODE_LANE = {c: li for li, ln in enumerate(LANES) for c in ln.get("codes", ())}   # phase code -> lane
_LANE_AT = {ln["key"]: li for li, ln in enumerate(LANES)}


def lane_fracs_codes(n, codes, awake_n, int_n, ri_n, unl_n, logic=True, gnss_n=0, wifi_n=0):
    """Fraction of a bucket's time in each lane. codes: {phase code: count, or (count, ...)}."""
    v = [0] * len(LANES)
    if not n:
        return v
    if logic:
        for c, e in codes.items():
            li = _CODE_LANE.get(c)
            if li is not None:
                v[li] += e if isinstance(e, int) else e[0]
        v[_LANE_AT["nophase"]], v[_LANE_AT["motion"]], v[_LANE_AT["modem"]] = unl_n, int_n, n - ri_n
    v[_LANE_AT["awake"]], v[_LANE_AT["gnss_on"]], v[_LANE_AT["wifi_on"]] = awake_n, gnss_n, wifi_n
    # Most lanes are all or nothing in a point: skip round() for those.
    return [0.0 if x == 0 else 1.0 if x == n else round(x / n, 3) for x in v]


class Store:
    def __init__(self, runs_dir):
        self.dir = runs_dir
        self.idx_dir = os.path.join(runs_dir, ".ppk_web_index")
        os.makedirs(self.idx_dir, exist_ok=True)
        old = os.path.join(runs_dir, ".ppk_web_summaries.json")   # earlier version's cache
        if os.path.exists(old):
            try:
                os.remove(old)
            except OSError:
                pass
        self.runs = OrderedDict()
        self.live = None
        self.lock = threading.Lock()
        self.index = {}
        self.written = {}
        self.written_size = {}   # size of the file each saved index was made from
        for fn in os.listdir(self.idx_dir):
            if fn.endswith(".json"):
                try:
                    with open(os.path.join(self.idx_dir, fn)) as fh:
                        e = json.load(fh)
                    if e.get("v") == INDEX_VERSION:
                        for r in e["minutes"]:
                            r[9] = {int(c): v for c, v in r[9].items()}
                        self.index[e["name"]] = e
                        self.written_size[e["name"]] = e["size"]
                except (OSError, ValueError, KeyError):
                    pass

    def names(self):
        try:
            return sorted(n for n in os.listdir(self.dir) if NAME_RE.match(n))
        except OSError:
            return []

    def newest(self):
        best = None
        for n in self.names():
            try:
                m = os.path.getmtime(os.path.join(self.dir, n))
            except OSError:
                continue
            if best is None or m > best[1]:
                best = (n, m)
        return best

    def get(self, name):
        if not NAME_RE.match(name or "") or not os.path.exists(os.path.join(self.dir, name)):
            return None
        with self.lock:
            if self.live is not None and self.live.name == name:
                run = self.live
            else:
                run = self.runs.pop(name, None) or Run(os.path.join(self.dir, name))
                self.runs[name] = run
                # Evict the least recently used until under budget (a window over several short
                # files, e.g. after power cuts, used to re-parse one of them on every request).
                while len(self.runs) > 1 and sum(len(r.t) for r in self.runs.values()) > CACHE_ROWS:
                    self.runs.popitem(last=False)
        return run.refresh()

    def _write_index(self, e):
        try:
            path = os.path.join(self.idx_dir, e["name"] + ".json")
            tmp = path + ".tmp"
            with open(tmp, "w") as fh:
                json.dump(e, fh, separators=(",", ":"))
            os.replace(tmp, path)
            self.written[e["name"]] = time.time()
            self.written_size[e["name"]] = e["size"]
        except OSError:
            pass

    scan_lock = threading.RLock()   # guards the index and the live run (requests hold it)
    live_name = None

    def update_live(self, force_write=False):
        """Find the live (growing) file and read on. Cheap; called by every request."""
        with self.scan_lock:
            newest = self.newest()
            live_name = newest[0] if newest and time.time() - newest[1] < LIVE_S else None
            self.live_name = live_name
            if not live_name:
                self.live = None
                return
            if self.live is None or self.live.name != live_name:
                with self.lock:
                    self.live = self.runs.pop(live_name, None) or Run(os.path.join(self.dir, live_name))
            run = self.live.refresh()
            e = self.index.get(live_name)
            if run.t and (e is None or e["size"] != run.size):
                e = self.index[live_name] = run.index_entry()
                if force_write or time.time() - self.written.get(live_name, 0) > INDEX_WRITE_S:
                    self._write_index(e)

    def update(self, force_write=False):
        """Bring the index up to date with the files (new, grown, removed). Big files are
        parsed outside the lock, so pages keep loading while the Pi indexes them."""
        self.update_live(force_write)
        names = self.names()
        for name in names:
            path = os.path.join(self.dir, name)
            try:
                st = os.stat(path)
            except OSError:
                continue
            e = self.index.get(name)
            if name == self.live_name:
                continue
            if e and e["size"] == st.st_size and e["mtime"] == st.st_mtime:
                if self.written_size.get(name) != e["size"]:
                    self._write_index(e)    # a file that was live: save its final index
                continue
            run = Run(path).refresh()
            if not run.t:
                continue
            e = run.index_entry()
            self._write_index(e)
            with self.scan_lock:
                self.index[name] = e
                with self.lock:
                    self.runs.pop(name, None)   # cached copy is out of date
        with self.scan_lock:
            for name in list(self.index):
                if name not in names:
                    del self.index[name]
                    try:
                        os.remove(os.path.join(self.idx_dir, name + ".json"))
                    except OSError:
                        pass

    def scan_forever(self):
        while True:
            try:
                self.update()
            except Exception as ex:      # keep the viewer up whatever one file does
                print(f"scan: {ex}", flush=True)
            time.sleep(SCAN_S)

    def files(self):
        """Index entries in time order, each with start and end Unix times."""
        out = []
        for e in self.index.values():
            if e["anchor"] is None:
                continue
            out.append(dict(e, start=e["anchor"] + e["t_first"] - BIN_S, end=e["anchor"] + e["t_last"]))
        out.sort(key=lambda e: e["start"])
        return out

    def sessions(self, files):
        ses = []
        for f in files:
            if ses and f["start"] - ses[-1]["end"] < SESSION_GAP_S:
                s = ses[-1]
                s["end"] = max(s["end"], f["end"])
                s["files"].append(f["name"])
            else:
                ses.append({"start": f["start"], "end": f["end"], "files": [f["name"]]})
        return ses

    # ---------- timeline ----------
    def _window(self, files, t0, t1):
        if t0 is None or t1 is None or t1 <= t0:
            return self.sessions(files)[-1]["start"], max(f["end"] for f in files)
        return t0, t1

    def _overlapping(self, t0, t1, points=None):
        """Names of the files a window needs as 100 ms rows (none if it uses the index)."""
        files = self.files()
        if not files:
            return []
        t0, t1 = self._window(files, t0, t1)
        if points is not None and (t1 - t0) / max(points, 1) > RAW_MAX_BUCKET_S:
            return []
        return [f["name"] for f in files if f["end"] >= t0 and f["start"] <= t1]

    def _load(self, names):
        """Parse runs without holding scan_lock, so other requests aren't held up."""
        return {n: self.get(n) for n in names}

    def timeline(self, t0, t1, points, follow=None, since=None):
        """follow: "slide" keeps the window's length and puts its end on the live file's newest
        row; "grow" moves only the end there. The page's clock and the logger's lag play no part,
        so following never runs ahead of the data."""
        with self.scan_lock:
            self.update_live()
            if follow in ("slide", "grow") and t0 is not None and t1 is not None and t1 > t0:
                live = next((f for f in self.files() if f["name"] == self.live_name), None)
                if live:
                    t0, t1 = (live["end"] - (t1 - t0) if follow == "slide" else t0), live["end"]
            names = self._overlapping(t0, t1, points)
            if since is not None:   # incremental: only the files that hold the new points
                ends = {f["name"]: f["end"] for f in self.files()}
                names = [n for n in names if ends.get(n, 0) >= since]
        runs = self._load(names)
        with self.scan_lock:
            return self._timeline(t0, t1, points, runs, since)

    def _timeline(self, t0, t1, points, runs=None, since=None):
        """since (100 ms row windows only): just the points starting at or after this time, the
        page's last point included (it may have grown), and no totals ("partial"). The page
        appends them; points line up across requests because they're aligned to the file."""
        files = self.files()
        if not files:
            return {"rows": [], "files": [], "sessions": []}
        first, last = files[0]["start"], max(f["end"] for f in files)
        t0, t1 = self._window(files, t0, t1)
        span = t1 - t0
        bucket = span / max(points, 1)
        over = [f for f in files if f["end"] >= t0 and f["start"] <= t1]
        acc = Acc()
        rows = []
        raw = bucket <= RAW_MAX_BUCKET_S
        partial = raw and since is not None
        if raw:
            step = max(1, math.ceil(bucket / BIN_S))
            floors = []
            entries = {}
            for fi, f in enumerate(over):
                if partial and f["end"] < since:
                    continue            # nothing new in it; don't load it
                run = (runs or {}).get(f["name"]) or self.get(f["name"])
                if run is None:
                    continue
                a = run.anchor()
                i0, i1 = run.index_range(t0 - a, t1 - a)
                if partial:
                    # A point starts at a + t[lo] - BIN_S; back to the start of its step.
                    js = bisect.bisect_left(run.t, since - a + BIN_S - BIN_S / 2)
                    i0 = max(i0, js - js % step)
                    if i0 >= i1:
                        continue
                (self._raw_rows_np if np else self._raw_rows)(run, a, i0, i1, step, fi, rows, acc, entries)
                if i1 > i0 and not partial:
                    if np:
                        k = (i1 - i0) // 10
                        p10 = float(np.partition(np.frombuffer(run.mean[i0:i1], np.float32), k)[k])
                    else:
                        p10 = sorted(run.mean[i0:i1])[(i1 - i0) // 10]
                    floors.append((p10, i1 - i0))
            if floors:
                acc.floor_exact = min(floors, key=lambda x: -x[1])[0]
            acc.entries = entries
            bucket_s = step * BIN_S
        else:
            per = max(1, math.ceil(bucket / 60))
            for fi, f in enumerate(over):
                a = f["anchor"]
                # Minutes whose midpoint is in the window, so edge minutes aren't counted whole.
                k0, k1 = math.ceil((t0 - a - 30) / 60), math.ceil((t1 - a - 30) / 60) - 1
                group = None
                for r in f["minutes"]:
                    if r[0] < k0 or r[0] > k1:
                        continue
                    acc.add_minute(r)
                    g = int((a + r[0] * 60) // (per * 60))
                    if group is None or group[0] != g:
                        if group is not None:
                            rows.append(self._minute_row(group, a, fi))
                        group = [g, []]
                    group[1].append(r)
                if group is not None:
                    rows.append(self._minute_row(group, a, fi))
            bucket_s = per * 60
        live = next((f for f in files if f["name"] == self.live_name), None)
        has_logic = any(f["has_logic"] for f in over)
        has_radio = any(f.get("has_radio") for f in over)
        return {
            "view": [t0, t1], "range": [first, last], "bucket_s": bucket_s,
            "level": "100 ms rows" if raw else "per-minute index",
            "live_end": live["end"] if live else None,
            # kind: "phase" = a step from the phase code (one at a time); "state" = an on/off
            # level that can overlap anything (from the current or a logic pin).
            "lanes": [{"key": l["key"], "name": l["name"], "kind": "phase" if "codes" in l else "state"}
                      for l in LANES],
            "phases_names": PHASES, "has_logic": has_logic, "has_radio": has_radio,
            "cols": ["epoch", "dur_s", "mean_mA", "min_mA", "max_mA", "bins", "phase", "file"]
                    + [l["key"] for l in LANES],
            "files": [{"name": f["name"], "start": f["start"], "end": f["end"],
                       "has_logic": f["has_logic"]} for f in over],
            "rows": rows,
            "partial": partial,
            "summary": None if partial else acc.summary(t0, t1),
            "lane_totals": None if partial else acc.lanes(has_logic, has_radio),
            "phases": None if partial else acc.phases(),
        }

    @staticmethod
    def _minute_row(group, a, fi):
        rs = group[1]
        n = sum(r[1] for r in rs)
        s = sum(r[2] for r in rs)
        codes = {}
        for r in rs:
            for c, e in r[9].items():
                codes.setdefault(c, [0])
                codes[c][0] += e[0]
        dom = max(codes, key=lambda c: codes[c][0]) if codes else 0
        start = a + rs[0][0] * 60
        dur = (rs[-1][0] - rs[0][0] + 1) * 60
        return [round(start, 1), dur, round(s / n, 3) if n else 0, round(min(r[3] for r in rs), 3),
                round(max(r[4] for r in rs), 1), n, dom, fi] + lane_fracs_codes(
            n, codes, sum(r[5] for r in rs), sum(r[7] for r in rs), sum(r[8] for r in rs),
            sum(r[10] for r in rs), bool(codes), sum(r[11] for r in rs), sum(r[12] for r in rs))

    @staticmethod
    def _raw_rows(run, a, i0, i1, step, fi, rows, acc, entries):
        """Totals over rows i0..i1 into acc, and the points (one per `step` rows) into rows.
        Built from slices, bytes.count/translate and itertools.compress, so the per-row work
        runs in C: ~5x faster than a Python loop on the Pi."""
        if i1 <= i0:
            return
        t, ms, xs = run.t, run.mean[i0:i1], run.mx[i0:i1]
        logic, radio = run.has_logic, run.has_radio
        n = i1 - i0
        # Totals over the exact window.
        awf = bytes([m > AWAKE_MA for m in ms])           # 1 where awake
        acc.n += n
        acc.sum += sum(ms)
        acc.mx = max(acc.mx, max(xs))
        acc.awake_n += awf.count(1)
        acc.awake_sum += sum(compress(ms, awf))
        if logic:
            ph = run.phase[i0:i1].tobytes()
            il, rl = run.int_low[i0:i1].tobytes(), run.ri_low[i0:i1].tobytes()
            for c in set(ph):
                f = ph.translate(_FLAG[c])
                s = acc.codes.get(c)
                if s is None:
                    s = acc.codes[c] = [0, 0.0, 0.0]
                s[0] += f.count(1)
                s[1] += sum(compress(ms, f))
                s[2] = max(s[2], max(compress(xs, f)))
                entries[c] = entries.get(c, 0) + (b"\0" + f).count(b"\0\1")   # runs of c
            acc.int_n += il.count(1)
            acc.ri_n += rl.count(1)
            # Awake with phase 0: AND of two 0/1 byte strings, done on big ints.
            unl = (int.from_bytes(ph.translate(_FLAG[0]), "little") & int.from_bytes(awf, "little"))
            acc.unl_n += unl.bit_count()
            unlf = unl.to_bytes(n, "little")
        if radio:
            gn, wn = run.gnss_on[i0:i1].tobytes(), run.wifi_on[i0:i1].tobytes()
            acc.gnss_n += gn.count(1)
            acc.wifi_n += wn.count(1)
        # Points, aligned to whole steps of the file so they don't jitter as the window moves.
        start = i0 - (i0 % step)
        for b0 in range(start, i1, step):
            r0, r1 = max(b0, i0) - i0, min(b0 + step, i1) - i0
            k = r1 - r0
            if k <= 0:
                continue
            sl = ms[r0:r1]
            if logic:
                seg = ph[r0:r1]
                codes = {c: seg.count(c) for c in sorted(set(seg))}
                dom = max(codes, key=codes.get)     # ties: the lowest code (as the numpy path)
                ic, rc, uc = il.count(1, r0, r1), rl.count(1, r0, r1), unlf.count(1, r0, r1)
            else:
                codes, dom, ic, rc, uc = {}, 0, 0, 0, 0
            rows.append([round(a + t[i0 + r0] - BIN_S, 2), round(k * BIN_S, 1), round(sum(sl) / k, 3),
                         round(min(sl), 3), round(max(xs[r0:r1]), 1), k, dom, fi]
                        + lane_fracs_codes(k, codes, awf.count(1, r0, r1), ic, rc, uc, logic,
                                           gn.count(1, r0, r1) if radio else 0,
                                           wn.count(1, r0, r1) if radio else 0))

    @staticmethod
    def _raw_rows_np(run, a, i0, i1, step, fi, rows, acc, entries):
        """_raw_rows with numpy: the same totals and points (checked equal), as array operations.
        Slices of the run's arrays are copied before numpy sees them, so the live run can keep
        growing (an array.array can't resize while a numpy view of it exists)."""
        if i1 <= i0:
            return
        n = i1 - i0
        f8 = lambda arr, dt: np.frombuffer(arr[i0:i1], dt).astype(np.float64)
        ms, xs = f8(run.mean, np.float32), f8(run.mx, np.float32)
        logic, radio = run.has_logic, run.has_radio
        aw = ms > AWAKE_MA
        acc.n += n
        acc.sum += float(ms.sum())
        acc.mx = max(acc.mx, float(xs.max()))
        acc.awake_n += int(aw.sum())
        acc.awake_sum += float(ms[aw].sum())
        # Point edges, aligned to whole steps of the file (relative to i0).
        start = i0 - (i0 % step)
        edges = np.maximum(np.arange(start, i1, step), i0) - i0
        k = np.diff(np.append(edges, n))
        red = lambda ufunc, arr: ufunc.reduceat(arr, edges)
        L = len(LANES)
        lanes = np.zeros((L, len(edges)), np.int64)
        lanes[_LANE_AT["awake"]] = red(np.add, aw.astype(np.int32))
        if logic:
            ph = np.frombuffer(run.phase[i0:i1], np.int8).astype(np.int64)
            il = np.frombuffer(run.int_low[i0:i1], np.int8).astype(np.int32)
            rl = np.frombuffer(run.ri_low[i0:i1], np.int8).astype(np.int32)
            present = np.unique(ph)
            cnt = np.bincount(ph, minlength=int(present.max()) + 1)
            sums = np.bincount(ph, weights=ms, minlength=len(cnt))
            first = np.ones(n, bool)
            first[1:] = ph[1:] != ph[:-1]                       # first row of each run of a code
            runs_ = np.bincount(ph[first], minlength=len(cnt))
            per_code = []                                       # (code, counts per point)
            for c in present.tolist():
                m = ph == c
                s = acc.codes.get(c)
                if s is None:
                    s = acc.codes[c] = [0, 0.0, 0.0]
                s[0] += int(cnt[c])
                s[1] += float(sums[c])
                s[2] = max(s[2], float(xs[m].max()))
                entries[c] = entries.get(c, 0) + int(runs_[c])
                pc = red(np.add, m.astype(np.int32))
                per_code.append((c, pc))
                li = _CODE_LANE.get(c)
                if li is not None:
                    lanes[li] += pc
            unl = (ph == 0) & aw
            acc.int_n += int(il.sum())
            acc.ri_n += int(rl.sum())
            acc.unl_n += int(unl.sum())
            lanes[_LANE_AT["nophase"]] = red(np.add, unl.astype(np.int32))
            lanes[_LANE_AT["motion"]] = red(np.add, il)
            lanes[_LANE_AT["modem"]] = k - red(np.add, rl)
            # Dominant code per point; ties go to the lowest code, as in _raw_rows.
            codes_arr = np.array([c for c, _ in per_code])
            dom = codes_arr[np.argmax(np.vstack([pc for _, pc in per_code]), axis=0)].tolist()
        else:
            dom = [0] * len(edges)
        if radio:
            gn = np.frombuffer(run.gnss_on[i0:i1], np.int8).astype(np.int32)
            wn = np.frombuffer(run.wifi_on[i0:i1], np.int8).astype(np.int32)
            acc.gnss_n += int(gn.sum())
            acc.wifi_n += int(wn.sum())
            lanes[_LANE_AT["gnss_on"]] = red(np.add, gn)
            lanes[_LANE_AT["wifi_on"]] = red(np.add, wn)
        # Rounded with Python's round(), so the numbers match the standard-library path exactly.
        starts = (a + np.frombuffer(run.t[i0:i1], np.float64)[edges] - BIN_S).tolist()
        means = (red(np.add, ms) / k).tolist()
        mins, maxs, ks = red(np.minimum, ms).tolist(), red(np.maximum, xs).tolist(), k.tolist()
        fr = lanes.T.tolist()
        for j, kj in enumerate(ks):
            rows.append([round(starts[j], 2), round(kj * BIN_S, 1), round(means[j], 3), round(mins[j], 3),
                         round(maxs[j], 1), kj, dom[j], fi]
                        + [0.0 if x == 0 else 1.0 if x == kj else round(x / kj, 3) for x in fr[j]])

    def wakes(self, t0, t1):
        with self.scan_lock:
            names = self._overlapping(t0, t1)
        runs = self._load(names)
        with self.scan_lock:
            return self._wakes(t0, t1, runs)

    def _wakes(self, t0, t1, runs=None):
        out = []
        for f in self.files():
            if f["end"] < t0 or f["start"] > t1:
                continue
            run = (runs or {}).get(f["name"]) or self.get(f["name"])
            if run is None:             # deleted since the last scan
                continue
            a = run.anchor()
            i0, i1 = run.index_range(t0 - a, t1 - a)
            out += wakes_in(run, a, i0, i1)
        return out

    def runs_list(self):
        with self.scan_lock:
            self.update_live()
            return self._runs_list()

    def _runs_list(self):
        files = self.files()
        ses = self.sessions(files)
        sid = {n: i for i, s in enumerate(ses) for n in s["files"]}
        rows = []
        for f in files:
            acc = Acc()
            for r in f["minutes"]:
                acc.add_minute(r)
            rows.append(dict(acc.summary(f["start"], f["end"]), name=f["name"], label=f["label"],
                             size=f["size"], session=sid[f["name"]], has_logic=f["has_logic"],
                             live=f["name"] == self.live_name))
        for i, s in enumerate(ses):
            acc = Acc()
            for f in files:
                if sid[f["name"]] == i:
                    for r in f["minutes"]:
                        acc.add_minute(r)
            s.update(acc.summary(s["start"], s["end"]), id=i)
        pending = [n for n in self.names() if n not in self.index]
        return {"runs": rows, "sessions": ses, "pending": pending, "now": time.time(),
                "live": self.live_name}


def wakes_in(run, a, i0, i1):
    """Runs of bins above AWAKE_MA, merged across gaps under 2 s."""
    out, cur, gap, gap_sum = [], None, 0.0, 0.0
    t, mean, mx = run.t, run.mean, run.mx
    for i in range(i0, i1):
        m = mean[i]
        if m > AWAKE_MA:
            if cur is None:
                cur = [i, i, 0.0, 0.0]
            cur[1] = i
            cur[2] += m + gap_sum       # a dip inside the wake counts; the quiet after it doesn't
            cur[3] = max(cur[3], mx[i])
            gap, gap_sum = 0.0, 0.0
        elif cur is not None:
            gap += BIN_S
            gap_sum += m
            if gap >= 2:
                out.append(cur)
                cur, gap, gap_sum = None, 0.0, 0.0
    if cur is not None:
        out.append(cur)
    res = []
    for b0, b1, s, peak in out:
        ph = None
        if run.has_logic:
            ph = ", ".join(sorted(phase_name(p) for p in set(run.phase[b0:b1 + 1]) if p))
        res.append({"start": a + t[b0] - BIN_S, "file": run.name, "length_s": (b1 - b0 + 1) * BIN_S,
                    "mah": s * BIN_S / 3600, "peak_ma": peak, "phases": ph})
    return res


def make_handler(store, password, page_path):
    fails, fail_lock = deque(), threading.Lock()

    class Handler(BaseHTTPRequestHandler):
        server_version = "ppk_web"

        def log_message(self, fmt, *args):
            pass

        def _auth_ok(self):
            if not password:
                return True
            # Limit guessing: after AUTH_FAILS wrong passwords in AUTH_WINDOW_S, no password is
            # checked until the window has passed (this locks the owner out too while it lasts).
            now = time.time()
            with fail_lock:
                while fails and now - fails[0] > AUTH_WINDOW_S:
                    fails.popleft()
                locked = len(fails) >= AUTH_FAILS
            if locked:
                self.send_response(HTTPStatus.TOO_MANY_REQUESTS)
                self.send_header("Retry-After", str(AUTH_WINDOW_S))
                self.send_header("Content-Length", "0")
                self.end_headers()
                return False
            h = self.headers.get("Authorization", "")
            if h.startswith("Basic "):
                try:
                    _, _, pw = base64.b64decode(h[6:]).decode().partition(":")
                    if hmac.compare_digest(pw.encode(), password.encode()):
                        return True
                except (ValueError, UnicodeDecodeError):
                    pass
                with fail_lock:             # only a password that was given counts as a guess
                    fails.append(now)
                    n = len(fails)
                print(f"auth: wrong password ({n} in {AUTH_WINDOW_S} s)", flush=True)
            self.send_response(HTTPStatus.UNAUTHORIZED)
            self.send_header("WWW-Authenticate", 'Basic realm="ppk"')
            self.send_header("Content-Length", "0")
            self.end_headers()
            return False

        def _send(self, body, ctype, code=200, extra=None):
            if isinstance(body, str):
                body = body.encode()
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            for k, v in (extra or {}).items():
                self.send_header(k, v)
            self.end_headers()
            self.wfile.write(body)

        def _json(self, obj, code=200):
            self._send(json.dumps(obj, allow_nan=False, default=str, separators=(",", ":")),
                       "application/json", code)

        def do_GET(self):
            if not self._auth_ok():
                return
            u = urlparse(self.path)
            q = {k: v[0] for k, v in parse_qs(u.query).items()}

            def num(key):
                try:
                    v = float(q[key])
                    return v if math.isfinite(v) else None
                except (KeyError, ValueError):
                    return None
            try:
                if u.path in ("/", "/index.html"):
                    with open(page_path, "rb") as fh:
                        return self._send(fh.read(), "text/html; charset=utf-8")
                if u.path == "/api/runs":
                    return self._json(store.runs_list())
                if u.path == "/api/timeline":
                    points = int(min(max(num("points") or 1200, 10), 5000))
                    return self._json(store.timeline(num("t0"), num("t1"), points, q.get("follow"),
                                                     num("since")))
                if u.path == "/api/wakes":
                    t0, t1 = num("t0"), num("t1")
                    if t0 is None or t1 is None or not 0 < t1 - t0 <= WAKES_MAX_S:
                        return self._json({"error": f"give t0 and t1 at most {WAKES_MAX_S // 3600} h apart"}, 400)
                    return self._json({"awake_ma": AWAKE_MA, "wakes": store.wakes(t0, t1)})
                if u.path == "/api/csv":
                    points = int(min(max(num("points") or 1200, 10), 5000))
                    tl = store.timeline(num("t0"), num("t1"), points)
                    buf = io.StringIO()
                    w = csv.writer(buf)
                    w.writerow(["time", "dur_s", "mean_mA", "min_mA", "max_mA", "bins", "phase",
                                "file"] + [l["key"] for l in LANES])
                    for r in tl["rows"]:
                        w.writerow([dt.datetime.fromtimestamp(r[0]).isoformat(timespec="milliseconds"),
                                    r[1], r[2], r[3], r[4], r[5], phase_name(r[6]),
                                    tl["files"][r[7]]["name"]] + r[8:])
                    return self._send(buf.getvalue(), "text/csv", extra={
                        "Content-Disposition": f'attachment; filename="ppk-{len(tl["rows"])}pts.csv"'})
                if u.path == "/api/raw":
                    run = store.get(q.get("name"))
                    if run is None:
                        return self._json({"error": "no such run"}, 404)
                    with open(run.path, "rb") as fh:
                        data = fh.read(run.offset)
                    return self._send(data, "text/csv", extra={
                        "Content-Disposition": f'attachment; filename="{run.name}"'})
                self._send("not found", "text/plain", 404)
            except (BrokenPipeError, ConnectionResetError):
                pass

    return Handler


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--host", default="0.0.0.0")
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--runs", default=os.path.join(HERE, "ppk_runs"), help="folder of run CSVs")
    ap.add_argument("--password", default=os.environ.get("PPK_WEB_PASSWORD", ""),
                    help="require this password (or set PPK_WEB_PASSWORD); any user name")
    ap.add_argument("--list", action="store_true", help="index the files, print the timeline, exit")
    args = ap.parse_args()

    runs_dir = os.path.abspath(os.path.expanduser(args.runs))
    store = Store(runs_dir)
    if args.list:
        store.update(force_write=True)
        files = store.files()
        for i, s in enumerate(store.sessions(files)):
            print(f"session {i}: {dt.datetime.fromtimestamp(s['start']):%Y-%m-%d %H:%M} -> "
                  f"{dt.datetime.fromtimestamp(s['end']):%Y-%m-%d %H:%M}")
            for f in files:
                if f["name"] in s["files"]:
                    print(f"   {f['name']:<44} {dt.datetime.fromtimestamp(f['start']):%m-%d %H:%M:%S} -> "
                          f"{dt.datetime.fromtimestamp(f['end']):%m-%d %H:%M:%S}  "
                          f"{(f['end'] - f['start']) / 3600:6.2f} h")
        return
    page = os.path.join(HERE, "ppk_web.html")
    threading.Thread(target=store.scan_forever, daemon=True).start()
    srv = ThreadingHTTPServer((args.host, args.port), make_handler(store, args.password, page))
    srv.daemon_threads = True
    print(f"ppk_web: numpy {np.__version__ if np else 'not used (standard library only)'}", flush=True)
    print(f"ppk_web: {runs_dir} on http://{args.host}:{args.port}"
          f"{' (password on)' if args.password else ''}", flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
