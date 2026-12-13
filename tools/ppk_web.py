"""Small read-only web viewer for the PPK2 logs that tools/ppk_log.py writes (tables and graphs).

Runs on the Raspberry Pi trip logger next to the `ppk-trip` service, or on the PC.
Standard library only, so the Pi needs nothing installed.

  python3 ppk_web.py                           # http://<host>:8080, reads ./ppk_runs
  python3 ppk_web.py --port 8080 --runs ~/ppk/ppk_runs
  PPK_WEB_PASSWORD=secret python3 ppk_web.py   # ask for a password (any user name)

The newest CSV can still be growing: it is re-read from where it left off on each request, so
the page follows a live run. Big runs (35 h = 1.3 M rows) are reduced on the server to about
one point per screen pixel; zooming in fetches finer data.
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
from collections import OrderedDict
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

BIN_S = 0.1
PHASES = ["Off", "Boot", "Wifi", "Lte", "Gnss", "Send", "Ota", "Live", "Ok", "OkCell", "Queued",
          "Fail", "LowBatt"]
HERE = os.path.dirname(os.path.abspath(__file__))
NAME_RE = re.compile(r"^[\w.-]+\.csv$")
STAMP_RE = re.compile(r"^(\d{8})-(\d{6})-?(.*)\.csv$")
CACHE_RUNS = 2           # parsed runs kept in memory (a 35 h run is ~35 MB; the Pi 3B+ has 1 GB)
SCAN_S = 60              # background summary refresh


def phase_name(code):
    return PHASES[code] if 0 <= code < len(PHASES) else f"code{code}"


def wall_secs(s):
    """'HH:MM:SS.f' -> seconds of the day."""
    try:
        h, m, sec = s.split(":")
        return int(h) * 3600 + int(m) * 60 + float(sec)
    except ValueError:
        return float("nan")


class Run:
    """One CSV in memory as flat arrays, read incrementally as the logger appends to it."""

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
        self.t = array("d")
        self.wall = array("d")       # seconds since midnight of the file's date, rolls past 86400
        self.mean = array("f")
        self.mx = array("f")
        self.phase = array("b")
        self.int_low = array("b")
        self.ri_low = array("b")
        self._day = 0.0
        self._last_wall = None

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
        has_logic = self.has_logic
        t, wall, mean, mx = self.t.append, self.wall.append, self.mean.append, self.mx.append
        ph, il, rl = self.phase.append, self.int_low.append, self.ri_low.append
        for line in it:
            p = line.split(",")
            if len(p) < 4:
                continue
            try:
                tv, mv, xv = float(p[0]), float(p[2]), float(p[3])
            except ValueError:
                continue
            w = wall_secs(p[1])
            if math.isnan(w):
                w = self._last_wall if self._last_wall is not None else 0.0
            if self._last_wall is not None and w < self._last_wall - 43200:
                self._day += 86400                # passed midnight
            self._last_wall = w
            t(tv); wall(w + self._day); mean(mv); mx(xv)
            if has_logic and len(p) >= 8:
                try:
                    ph(int(p[4])); il(int(p[6])); rl(int(p[7]))
                except ValueError:
                    ph(0); il(0); rl(0)
            elif has_logic:
                ph(0); il(0); rl(0)

    def index_range(self, t0, t1):
        n = len(self.t)
        i0 = 0 if t0 is None else bisect.bisect_left(self.t, t0)
        i1 = n if t1 is None else bisect.bisect_right(self.t, t1)
        return max(0, min(i0, n)), max(0, min(i1, n))

    def wall_iso(self, w):
        if self.date is None or math.isnan(w):
            return None
        base = dt.datetime.combine(self.date, dt.time())
        return (base + dt.timedelta(seconds=w)).isoformat(timespec="seconds")

    def summary(self, i0=0, i1=None):
        i1 = len(self.t) if i1 is None else i1
        n = i1 - i0
        out = {"name": self.name, "label": self.label, "rows": n, "size": self.size,
               "mtime": self.mtime, "has_logic": self.has_logic}
        if n <= 0:
            return out
        means = self.mean[i0:i1]
        total = sum(means)
        srt = sorted(means)
        floor = srt[n // 10]
        thresh = floor * 1.5 + 10
        quiet = [m for m in means if m <= thresh]
        out.update({
            "t0": self.t[i0], "t1": self.t[i1 - 1],
            "start": self.wall_iso(self.wall[i0]), "end": self.wall_iso(self.wall[i1 - 1]),
            "duration_s": n * BIN_S,
            "mah": total * BIN_S / 3600,
            "avg_ma": total / n,
            "median_ma": srt[n // 2],
            "floor_ma": floor,
            "quiet_ma": sum(quiet) / len(quiet) if quiet else None,
            "wake_thresh_ma": thresh,
            "peak_ma": max(self.mx[i0:i1]),
        })
        out["days_3000"] = 3000 / out["avg_ma"] / 24 if out["avg_ma"] > 0 else None
        return out

    def series(self, i0, i1, points):
        """About `points` buckets: first t and wall, mean of means, min of means, max of max,
        the phase held longest, and whether INT / RI went low."""
        n = i1 - i0
        step = max(1, math.ceil(n / max(points, 1)))
        rows = []
        for a in range(i0, i1, step):
            b = min(a + step, i1)
            sl = self.mean[a:b]
            row = [round(self.t[a], 1), round(self.wall[a], 1), round(sum(sl) / len(sl), 3),
                   round(min(sl), 3), round(max(self.mx[a:b]), 1), b - a]
            if self.has_logic:
                ps = self.phase[a:b]
                row.append(max(set(ps), key=ps.count))
                row.append(int(1 in self.int_low[a:b]))
                row.append(int(1 in self.ri_low[a:b]))
            rows.append(row)
        return step, rows

    def wakes(self, i0, i1, thresh):
        out, cur, gap = [], None, 0.0
        t, mean, mx = self.t, self.mean, self.mx
        for i in range(i0, i1):
            m = mean[i]
            if m > thresh:
                if cur is None:
                    cur = [i, i, 0.0, 0.0]
                cur[1] = i
                cur[2] += m
                cur[3] = max(cur[3], mx[i])
                gap = 0.0
            elif cur is not None:
                gap += BIN_S
                cur[2] += m
                if gap >= 2:
                    out.append(cur)
                    cur, gap = None, 0.0
        if cur is not None:
            out.append(cur)
        res = []
        for a, b, s, peak in out:
            res.append({"t": t[a], "start": self.wall_iso(self.wall[a]),
                        "length_s": (b - a + 1) * BIN_S, "mah": s * BIN_S / 3600,
                        "peak_ma": peak,
                        "phases": self._phases_in(a, b + 1) if self.has_logic else None})
        return res

    def _phases_in(self, a, b):
        seen = []
        for p in set(self.phase[a:b]):
            if p:
                seen.append(phase_name(p))
        return ", ".join(sorted(seen))

    def phases(self, i0, i1):
        if not self.has_logic:
            return None
        per = {}
        prev = None
        ph, mean, mx = self.phase, self.mean, self.mx
        for i in range(i0, i1):
            p = ph[i]
            s = per.get(p)
            if s is None:
                s = per[p] = [0, 0.0, 0.0, 0]
            s[0] += 1
            s[1] += mean[i]
            if mx[i] > s[2]:
                s[2] = mx[i]
            if p != prev:
                s[3] += 1
                prev = p
        total = sum(s[1] for s in per.values()) or 1
        rows = [{"phase": phase_name(p), "code": p, "time_s": s[0] * BIN_S,
                 "mah": s[1] * BIN_S / 3600, "share": s[1] / total * 100, "peak_ma": s[2],
                 "times": s[3]} for p, s in per.items()]
        rows.sort(key=lambda r: -r["mah"])
        edges = {}
        for key, arr in (("int_pulses", self.int_low), ("ri_pulses", self.ri_low)):
            sl = arr[i0:i1]
            edges[key] = None if (len(sl) and all(sl)) else sum(
                1 for x, y in zip(sl, sl[1:]) if y and not x)
        return {"rows": rows, **edges}


class Store:
    def __init__(self, runs_dir):
        self.dir = runs_dir
        self.runs = OrderedDict()
        self.lock = threading.Lock()
        self.cache_path = os.path.join(runs_dir, ".ppk_web_summaries.json")
        self.summaries = {}
        try:
            with open(self.cache_path) as fh:
                self.summaries = json.load(fh)
        except (OSError, ValueError):
            pass

    def names(self):
        try:
            names = [n for n in os.listdir(self.dir) if NAME_RE.match(n)]
        except OSError:
            return []
        return sorted(names, reverse=True)

    def get(self, name):
        if not NAME_RE.match(name or "") or name not in self.names():
            return None
        with self.lock:
            run = self.runs.pop(name, None)
            if run is None:
                run = Run(os.path.join(self.dir, name))
            self.runs[name] = run
            while len(self.runs) > CACHE_RUNS:
                self.runs.popitem(last=False)
        return run.refresh()

    def list(self):
        out = []
        newest = None
        for name in self.names():
            path = os.path.join(self.dir, name)
            try:
                st = os.stat(path)
            except OSError:
                continue
            if newest is None or st.st_mtime > newest[1]:
                newest = (name, st.st_mtime)
            s = self.summaries.get(name)
            fresh = s and s.get("size") == st.st_size and s.get("mtime") == st.st_mtime
            with self.lock:
                loaded = self.runs.get(name)
            if loaded is not None and loaded.size == st.st_size:
                s, fresh = loaded.summary(), True
            out.append(s if s else {"name": name, "size": st.st_size, "mtime": st.st_mtime})
            out[-1]["pending"] = not fresh
        now = time.time()
        for s in out:
            s["live"] = bool(newest and s["name"] == newest[0] and now - newest[1] < 30)
        return out

    def scan(self):
        """Fill in summaries for files that are new or have grown (in the background)."""
        changed = False
        names = self.names()
        def mtime(n):
            try:
                return os.path.getmtime(os.path.join(self.dir, n))
            except OSError:
                return 0
        newest = max(names, key=mtime, default=None)
        for name in names:
            path = os.path.join(self.dir, name)
            try:
                st = os.stat(path)
            except OSError:
                continue
            s = self.summaries.get(name)
            if s and s.get("size") == st.st_size and s.get("mtime") == st.st_mtime:
                continue
            if name == newest:
                run = self.get(name)      # kept in the cache: a growing file is read on from its end
            else:
                with self.lock:
                    run = self.runs.get(name)
                run = (run or Run(path)).refresh()
            self.summaries[name] = run.summary()
            changed = True
        for name in list(self.summaries):
            if not os.path.exists(os.path.join(self.dir, name)):
                del self.summaries[name]
                changed = True
        if changed:
            try:
                tmp = self.cache_path + ".tmp"
                with open(tmp, "w") as fh:
                    json.dump(self.summaries, fh)
                os.replace(tmp, self.cache_path)
            except OSError:
                pass

    def scan_forever(self):
        while True:
            try:
                self.scan()
            except Exception as e:      # keep the viewer up whatever one file does
                print(f"scan: {e}", flush=True)
            time.sleep(SCAN_S)


def make_handler(store, password, page_path):
    class Handler(BaseHTTPRequestHandler):
        server_version = "ppk_web"

        def log_message(self, fmt, *args):
            pass

        def _auth_ok(self):
            if not password:
                return True
            h = self.headers.get("Authorization", "")
            if h.startswith("Basic "):
                try:
                    _, _, pw = base64.b64decode(h[6:]).decode().partition(":")
                    if hmac.compare_digest(pw.encode(), password.encode()):
                        return True
                except (ValueError, UnicodeDecodeError):
                    pass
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
            self._send(json.dumps(obj, allow_nan=False, default=str), "application/json", code)

        def do_GET(self):
            if not self._auth_ok():
                return
            u = urlparse(self.path)
            q = {k: v[0] for k, v in parse_qs(u.query).items()}
            try:
                if u.path in ("/", "/index.html"):
                    with open(page_path, "rb") as fh:
                        return self._send(fh.read(), "text/html; charset=utf-8")
                if u.path == "/api/runs":
                    return self._json({"runs": store.list(), "now": time.time()})
                if u.path.startswith("/api/"):
                    return self._run_api(u.path, q)
                self._send("not found", "text/plain", 404)
            except (BrokenPipeError, ConnectionResetError):
                pass

        def _run_api(self, path, q):
            run = store.get(q.get("name"))
            if run is None:
                return self._json({"error": "no such run"}, 404)

            def num(key):
                try:
                    v = float(q[key])
                    return v if math.isfinite(v) else None
                except (KeyError, ValueError):
                    return None
            i0, i1 = run.index_range(num("t0"), num("t1"))
            if path == "/api/raw":
                with open(run.path, "rb") as fh:
                    data = fh.read(run.offset)
                return self._send(data, "text/csv", extra={
                    "Content-Disposition": f'attachment; filename="{run.name}"'})
            if path == "/api/series":
                points = int(min(max(num("points") or 1200, 10), 5000))
                step, rows = run.series(i0, i1, points)
                return self._json({
                    "summary": run.summary(i0, i1), "full": run.summary() if q.get("full") else None,
                    "step": step, "bin_s": BIN_S, "has_logic": run.has_logic,
                    "date": run.date.isoformat() if run.date else None, "phases": PHASES,
                    "cols": ["t_s", "wall_s", "mean_mA", "min_mA", "max_mA", "bins"]
                            + (["phase", "int_low", "ri_low"] if run.has_logic else []),
                    "rows": rows})
            if path == "/api/details":
                s = run.summary(i0, i1)
                thresh = num("wake_ma") or s.get("wake_thresh_ma") or 10
                return self._json({"summary": s, "wake_thresh_ma": thresh,
                                   "wakes": run.wakes(i0, i1, thresh),
                                   "phases": run.phases(i0, i1)})
            if path == "/api/csv":
                points = int(min(max(num("points") or 1200, 10), 200000))
                _, rows = run.series(i0, i1, points)
                buf = io.StringIO()
                w = csv.writer(buf)
                w.writerow(["t_s", "wall", "mean_mA", "min_mA", "max_mA", "bins"]
                           + (["phase", "phase_name", "int_low", "ri_low"] if run.has_logic else []))
                for r in rows:
                    out = [r[0], run.wall_iso(r[1]) or r[1], *r[2:6]]
                    if run.has_logic:
                        out += [r[6], phase_name(r[6]), r[7], r[8]]
                    w.writerow(out)
                return self._send(buf.getvalue(), "text/csv", extra={
                    "Content-Disposition": f'attachment; filename="{run.name[:-4]}-{len(rows)}pts.csv"'})
            self._json({"error": "unknown"}, 404)

    return Handler


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--host", default="0.0.0.0")
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--runs", default=os.path.join(HERE, "ppk_runs"), help="folder of run CSVs")
    ap.add_argument("--password", default=os.environ.get("PPK_WEB_PASSWORD", ""),
                    help="require this password (or set PPK_WEB_PASSWORD); any user name")
    args = ap.parse_args()

    runs_dir = os.path.abspath(os.path.expanduser(args.runs))
    page = os.path.join(HERE, "ppk_web.html")
    store = Store(runs_dir)
    threading.Thread(target=store.scan_forever, daemon=True).start()
    srv = ThreadingHTTPServer((args.host, args.port), make_handler(store, args.password, page))
    srv.daemon_threads = True
    print(f"ppk_web: {runs_dir} on http://{args.host}:{args.port}"
          f"{' (password on)' if args.password else ''}", flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
