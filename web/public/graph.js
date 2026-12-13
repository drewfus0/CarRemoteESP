// Graph page: any history value over any time range. Range and values live in the URL
// (graph.html?v=battRestMv,cabinC&r=7d, or &from=<s>&to=<s>), so a view can be bookmarked.
import {
  ref, query, orderByKey, startAt, endAt, get,
} from "https://www.gstatic.com/firebasejs/10.14.1/firebase-database.js";
import { db, carId, carPath, $, initAuth, onStatus, listen, alertText } from "./common.js";
import { FIELDS, FIELD, ROW_META, inUnit, fieldFor } from "./fields.js";
import { MOVING, socFromMv, hourlyRestingMv, chargingSpans, drainSeries } from "./battery.js";

const DAY_S = 86400;
const GAP_S = 3 * 3600;        // no rows for longer than this = a gap (line broken, hatched)
const BUCKET_S = 600;          // past BUCKET_AFTER_S, rows are averaged into 10-min buckets
const BUCKET_AFTER_S = 7 * DAY_S;
const RANGES = { "6h": 6 * 3600, "24h": DAY_S, "7d": 7 * DAY_S, "30d": 30 * DAY_S };
const COLOURS = ["#2563eb", "#db2777", "#059669", "#d97706", "#7c3aed", "#0891b2", "#65a30d", "#dc2626"];
const DEFAULT_KEYS = ["battRestMv", "cabinC"];
const nowS = () => Math.floor(Date.now() / 1000);

// --- State, from the URL ---------------------------------------------------------
const params = new URLSearchParams(location.search);
let keys = (params.get("v") || DEFAULT_KEYS.join(",")).split(",").filter(Boolean);
let rel = params.get("r") || (params.get("from") ? null : "24h");  // relative range, or null
let from = Number(params.get("from")) || 0, to = Number(params.get("to")) || 0;
if (rel) setRel(rel, false);
let cellMah = 2000;
let rows = [];        // history rows in [from, to], oldest first
let alerts = [];      // [t, alert] in [from, to]
let plots = [];

function setRel(r, save = true) {
  rel = RANGES[r] ? r : "24h";
  to = nowS();
  from = to - RANGES[rel];
  if (save) saveUrl();
}

function saveUrl() {
  const p = new URLSearchParams();
  p.set("v", keys.join(","));
  if (rel) p.set("r", rel);
  else { p.set("from", from); p.set("to", to); }
  history.replaceState(null, "", `?${p.toString().replace(/%2C/g, ",")}`);
}

// --- Loading: a day at a time; past days are cached in the browser (IndexedDB) ----------
const mem = new Map();  // day start (s) -> rows
let idb = null;
function openIdb() {
  if (idb || !("indexedDB" in window)) return idb;
  idb = new Promise((resolve) => {
    const req = indexedDB.open("crz-graph", 1);
    req.onupgradeneeded = () => req.result.createObjectStore("days");
    req.onsuccess = () => resolve(req.result);
    req.onerror = () => resolve(null);
  });
  return idb;
}
async function idbGet(k) {
  const d = await openIdb();
  if (!d) return undefined;
  return new Promise((res) => {
    const r = d.transaction("days").objectStore("days").get(k);
    r.onsuccess = () => res(r.result);
    r.onerror = () => res(undefined);
  });
}
async function idbPut(k, v) {
  const d = await openIdb();
  if (d) d.transaction("days", "readwrite").objectStore("days").put(v, k);
}

function dayStart(t) { const d = new Date(t * 1000); d.setHours(0, 0, 0, 0); return d / 1000; }
function nextDay(ds) { const d = new Date((ds + 36 * 3600) * 1000); d.setHours(0, 0, 0, 0); return d / 1000; }

function normalise(key, v) {
  const r = { t: parseInt(key, 10), mode: v.mode, stale: !!v.stale };
  for (const [k, x] of Object.entries(v)) {
    if (ROW_META.has(k)) continue;
    const n = Number(x);
    if (!Number.isNaN(n) && typeof x !== "boolean") r[k] = n;
  }
  // The device only sends battRestMv when it differs from battMv.
  if (r.battRestMv == null && r.battMv != null) r.battRestMv = r.battMv;
  return r;
}

// The cache keeps the rows as the database sent them, so a change to normalise() applies to
// cached days too. Bump CACHE_VER if the stored shape changes.
const CACHE_VER = 1;
async function loadDay(ds) {
  if (mem.has(ds)) return mem.get(ds);
  const de = nextDay(ds);
  const past = de < nowS() - 3600;  // finished days don't change (unless pruned)
  const cacheKey = `${carId}:v${CACHE_VER}:${ds}`;
  let raw = past ? await idbGet(cacheKey) : undefined;
  if (!raw) {
    const snap = await get(query(ref(db, `${carPath}/history`), orderByKey(), startAt(String(ds)), endAt(String(de - 1))));
    raw = [];
    snap.forEach((c) => { raw.push([c.key, c.val()]); });
    if (past) idbPut(cacheKey, raw);
  }
  const out = raw.map(([k, v]) => normalise(k, v));
  if (past) mem.set(ds, out);
  return out;
}

async function load() {
  $("dataNote").textContent = "Loading…";
  const days = [];
  for (let ds = dayStart(from); ds < to; ds = nextDay(ds)) days.push(ds);
  const [dayRows, alertSnap] = await Promise.all([
    Promise.all(days.map(loadDay)),
    get(query(ref(db, `${carPath}/alerts`), orderByKey(), startAt(String(from)))).catch(() => null),
  ]);
  rows = dayRows.flat().filter((r) => r.t >= from && r.t <= to).sort((a, b) => a.t - b.t);
  alerts = [];
  alertSnap?.forEach((c) => {
    const t = parseInt(c.key, 10);
    if (t >= from && t <= to) alerts.push([t, c.val()]);
  });
  alerts.sort((a, b) => a[0] - b[0]);
  render();
}

// --- Series ----------------------------------------------------------------------
// x = row times (or 10-min buckets for long ranges) plus a null point inside each gap, so lines
// break there. Derived values sit at their own hourly times; other x get undefined, which uPlot
// joins over (only null breaks a line).
function buildData() {
  const hourly = hourlyRestingMv(rows);
  const derived = {
    socPct: new Map(hourly.map((h) => [h.t, socFromMv(h.mv)])),
    drainMa: drainSeries(hourly, cellMah),
  };
  let pts = rows;
  if (to - from > BUCKET_AFTER_S) {
    const buckets = new Map();
    for (const r of rows) {
      const b = Math.floor(r.t / BUCKET_S) * BUCKET_S;
      let o = buckets.get(b);
      if (!o) buckets.set(b, (o = { t: b + BUCKET_S / 2, mode: r.mode, sums: {}, n: {} }));
      if (MOVING.has(r.mode)) o.mode = r.mode;
      for (const k of keys) if (r[k] != null) { o.sums[k] = (o.sums[k] ?? 0) + r[k]; o.n[k] = (o.n[k] ?? 0) + 1; }
    }
    pts = [...buckets.values()].map((o) => {
      const p = { t: o.t, mode: o.mode };
      for (const k in o.sums) p[k] = o.sums[k] / o.n[k];
      return p;
    });
  }
  const xsSet = new Set(pts.map((p) => p.t));
  for (const k of keys) if (derived[k]) for (const t of derived[k].keys()) xsSet.add(t);
  const gaps = [];
  for (let i = 1; i < rows.length; i++) if (rows[i].t - rows[i - 1].t > GAP_S) gaps.push({ from: rows[i - 1].t, to: rows[i].t });
  for (const g of gaps) xsSet.add(g.from + 1);
  const xs = [...xsSet].sort((a, b) => a - b);
  const byT = new Map(pts.map((p) => [p.t, p]));
  const gapT = new Set(gaps.map((g) => g.from + 1));
  const series = keys.map((k) => {
    const f = fieldFor(k);
    return xs.map((t) => {
      if (gapT.has(t)) return null;
      if (derived[k]) return derived[k].has(t) ? derived[k].get(t) : undefined;
      const p = byT.get(t);
      if (!p || p[k] == null) return undefined;
      return inUnit(f, p[k]);
    });
  });
  const bands = {
    moving: spans(rows, (r) => MOVING.has(r.mode)),
    charging: chargingSpans(hourly),
    low: spans(rows, (r) => r.mode === "shutdown" || (r.battRestMv ?? r.battMv) < 3550),
    gap: gaps,
  };
  return { xs, series, bands, modeAt: byT, derived };
}

// Runs of rows matching pred, each lasting until the next row (at most 15 min on).
function spans(list, pred) {
  const out = [];
  for (let i = 0; i < list.length; i++) {
    if (!pred(list[i])) continue;
    const end = i + 1 < list.length ? Math.min(list[i + 1].t, list[i].t + 900) : list[i].t + 60;
    const last = out[out.length - 1];
    if (last && last.to >= list[i].t) last.to = Math.max(last.to, end);
    else out.push({ from: list[i].t, to: end });
  }
  return out;
}

// --- Plots -----------------------------------------------------------------------
const css = (name) => getComputedStyle(document.documentElement).getPropertyValue(name).trim();
let hatch = null;

function drawBands(u, bands) {
  const ctx = u.ctx, { top, height } = u.bbox;
  const fill = (list, style) => {
    ctx.fillStyle = style;
    for (const s of list) {
      const x0 = u.valToPos(s.from, "x", true), x1 = u.valToPos(s.to, "x", true);
      if (x1 < u.bbox.left || x0 > u.bbox.left + u.bbox.width) continue;
      ctx.fillRect(x0, top, Math.max(1, x1 - x0), height);
    }
  };
  ctx.save();
  if (!hatch) {
    const c = document.createElement("canvas");
    c.width = c.height = 8;
    const g = c.getContext("2d");
    g.strokeStyle = "rgba(136,136,136,.45)";
    g.beginPath(); g.moveTo(0, 8); g.lineTo(8, 0); g.stroke();
    hatch = ctx.createPattern(c, "repeat");
  }
  fill(bands.gap, hatch);
  fill(bands.low, "rgba(185,28,28,.12)");
  fill(bands.charging, "rgba(21,128,61,.14)");
  fill(bands.moving, "rgba(37,99,235,.14)");
  ctx.restore();
}

function drawAlerts(u) {
  const ctx = u.ctx, top = u.bbox.top;
  ctx.save();
  ctx.fillStyle = "#dc2626";
  for (const [t] of alerts) {
    const x = u.valToPos(t, "x", true);
    if (x < u.bbox.left || x > u.bbox.left + u.bbox.width) continue;
    ctx.beginPath();
    ctx.moveTo(x - 5, top); ctx.lineTo(x + 5, top); ctx.lineTo(x, top + 8);
    ctx.fill();
  }
  ctx.restore();
}

// Selected keys grouped by unit; two units per graph (left and right axes), more stack below.
function groupPlots() {
  const units = [];
  for (const k of keys) { const u = fieldFor(k).unit; if (!units.includes(u)) units.push(u); }
  const out = [];
  for (let i = 0; i < units.length; i += 2) out.push(units.slice(i, i + 2));
  return out;
}

function render() {
  plots.forEach((p) => p.destroy());
  plots = [];
  const box = $("plots");
  box.replaceChildren();
  renderPicker();
  renderRangeUi();
  renderAlerts();
  if (!keys.length) { $("dataNote").textContent = "Pick a value below."; return; }
  const d = buildData();
  const missing = keys.filter((k, i) => !d.series[i].some((v) => v != null));
  $("dataNote").textContent = `${rows.length} rows` + (to - from > BUCKET_AFTER_S ? ", averaged per 10 min" : "") +
    (missing.length ? `. No values in this range: ${missing.map((k) => fieldFor(k).label + (FIELD[k]?.since ? ` (firmware ${FIELD[k].since}+)` : "")).join(", ")}` : "");
  const text = css("--text") || "#1d2330", muted = css("--muted") || "#667085", grid = css("--border") || "#e3e6ea";
  const width = Math.max(280, box.clientWidth || 600);
  const groups = groupPlots();
  groups.forEach((units, gi) => {
    const div = document.createElement("div");
    div.className = "plot";
    box.append(div);
    const idx = keys.map((k, i) => i).filter((i) => units.includes(fieldFor(keys[i]).unit));
    const opts = {
      width,
      height: groups.length > 1 ? 200 : 280,
      cursor: { sync: { key: "crz" }, drag: { x: true, y: false, setScale: false } },
      scales: { x: { time: true, min: from, max: to } },
      axes: [
        { stroke: muted, grid: { stroke: grid, width: 1 }, ticks: { stroke: grid }, show: gi === groups.length - 1 || groups.length === 1 },
        ...units.map((u, i) => ({
          scale: u, side: i === 0 ? 3 : 1, label: u, stroke: muted, labelSize: 18, size: 48,
          grid: { show: i === 0, stroke: grid, width: 1 }, ticks: { stroke: grid },
        })),
      ],
      series: [
        { value: (u, v) => (v == null ? "–" : new Date(v * 1000).toLocaleString([], { weekday: "short", hour: "2-digit", minute: "2-digit" })) },
        ...idx.map((i) => {
          const f = fieldFor(keys[i]);
          return {
            label: f.label, scale: f.unit, stroke: COLOURS[i % COLOURS.length], width: 1.6, spanGaps: false,
            points: { show: (u, si, i0, i1) => (i1 - i0) < 80 },
            value: (u, v) => (v == null ? "–" : `${v.toFixed(f.digits)} ${f.unit}`),
          };
        }),
      ],
      legend: { live: true },
      hooks: {
        drawClear: [(u) => drawBands(u, d.bands)],
        draw: [drawAlerts],
        setSelect: [(u) => {
          if (u.select.width < 5) return;
          const a = Math.floor(u.posToVal(u.select.left, "x")), b = Math.ceil(u.posToVal(u.select.left + u.select.width, "x"));
          u.setSelect({ width: 0, height: 0 }, false);
          setAbs(a, b);
        }],
        setCursor: [(u) => {
          if (gi !== 0) return;
          const i0 = u.cursor.idx;
          if (i0 == null) { $("hover").textContent = ""; return; }
          const t = d.xs[i0];
          const near = rows.reduce((best, r) => (Math.abs(r.t - t) < Math.abs((best?.t ?? -1e12) - t) ? r : best), null);
          $("hover").textContent = `${new Date(t * 1000).toLocaleString([], { dateStyle: "medium", timeStyle: "short" })}` +
            (near ? ` · ${near.mode ?? "?"}` : "");
        }],
      },
    };
    const data = [d.xs, ...idx.map((i) => d.series[i])];
    plots.push(new uPlot(opts, data, div));
  });
  // The legend text uses the page colours.
  box.querySelectorAll(".u-legend").forEach((l) => { l.style.color = text; });
}

window.addEventListener("resize", () => {
  const w = Math.max(280, $("plots").clientWidth);
  plots.forEach((p) => p.setSize({ width: w, height: p.height }));
});

// --- Controls --------------------------------------------------------------------
function setAbs(a, b) {
  rel = null;
  from = Math.floor(Math.min(a, b));
  to = Math.ceil(Math.max(a, b, from + 600));
  saveUrl();
  load();
}

const toLocalInput = (t) => {
  const d = new Date(t * 1000);
  d.setMinutes(d.getMinutes() - d.getTimezoneOffset());
  return d.toISOString().slice(0, 16);
};

function renderRangeUi() {
  document.querySelectorAll("#ranges button[data-r]").forEach((b) => b.classList.toggle("on", b.dataset.r === rel));
  if (document.activeElement !== $("fromIn")) $("fromIn").value = toLocalInput(from);
  if (document.activeElement !== $("toIn")) $("toIn").value = toLocalInput(to);
  $("fwd").disabled = to >= nowS() - 60;
}

document.querySelectorAll("#ranges button[data-r]").forEach((b) => { b.onclick = () => { setRel(b.dataset.r); load(); }; });
$("back").onclick = () => { const w = to - from; setAbs(from - w / 2, to - w / 2); };
$("fwd").onclick = () => {
  const w = to - from;
  const t = Math.min(nowS(), to + w / 2);
  setAbs(t - w, t);
};
$("applyRange").onclick = () => {
  const a = new Date($("fromIn").value) / 1000, b = new Date($("toIn").value) / 1000;
  if (a && b && b > a) setAbs(Math.floor(a), Math.floor(b));
};

function renderPicker() {
  const box = $("picker");
  const present = new Set(rows.flatMap((r) => Object.keys(r)));
  const others = [...present].filter((k) => k !== "t" && k !== "mode" && k !== "stale" && !FIELD[k]).sort();
  const all = [...FIELDS, ...others.map(fieldFor)];
  box.replaceChildren();
  let grp = null;
  for (const f of all) {
    if (f.group !== grp) {
      grp = f.group;
      const h = document.createElement("div");
      h.className = "grp";
      h.textContent = grp;
      box.append(h);
    }
    const lab = document.createElement("label");
    lab.title = f.desc || "";
    const cb = document.createElement("input");
    cb.type = "checkbox";
    cb.checked = keys.includes(f.key);
    cb.onchange = () => {
      keys = cb.checked ? [...keys, f.key] : keys.filter((k) => k !== f.key);
      saveUrl();
      render();
    };
    lab.append(cb, `${f.label} (${f.unit})`);
    if (f.since) {
      const s = document.createElement("span");
      s.className = "since";
      s.textContent = `${f.since}+`;
      lab.append(s);
    }
    box.append(lab);
  }
}

function renderAlerts() {
  const ul = $("alertList");
  ul.replaceChildren();
  if (!alerts.length) { ul.innerHTML = `<li class="muted">None.</li>`; return; }
  for (const [t, a] of [...alerts].reverse()) {
    const li = document.createElement("li");
    li.textContent = `${new Date(t * 1000).toLocaleString([], { dateStyle: "medium", timeStyle: "short" })}: ${alertText(a)}`;
    ul.append(li);
  }
}

// CSV of the rows in view (not bucketed), with the selected values in their units.
$("csv").onclick = () => {
  const d = buildData();
  const fs = keys.map(fieldFor);
  const lines = [["time", "mode", ...fs.map((f) => `${f.csv}${f.unit ? `_${f.unit.replace(/[^a-z0-9%]+/gi, "").toLowerCase()}` : ""}`)].join(",")];
  const ts = [...new Set([...rows.map((r) => r.t), ...keys.flatMap((k) => (d.derived[k] ? [...d.derived[k].keys()] : []))])].sort((a, b) => a - b);
  const byT = new Map(rows.map((r) => [r.t, r]));
  for (const t of ts) {
    const r = byT.get(t);
    lines.push([new Date(t * 1000).toISOString(), r?.mode ?? "", ...fs.map((f) => {
      const v = d.derived[f.key] ? d.derived[f.key].get(t) : inUnit(f, r?.[f.key]);
      return v == null ? "" : Number(v.toFixed(f.digits + 1));
    })].join(","));
  }
  const url = URL.createObjectURL(new Blob([lines.join("\n") + "\n"], { type: "text/csv" }));
  const a = document.createElement("a");
  a.href = url;
  a.download = `crz-${new Date(from * 1000).toISOString().slice(0, 16).replace(/[:T]/g, "")}-${keys.join("-")}.csv`;
  a.click();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
};

// --- Start -----------------------------------------------------------------------
function start() {
  let first = true;
  onStatus(() => {
    if (!first) return;
    first = false;
    load();
  });
  listen(ref(db, `${carPath}/ui`), (snap) => {
    const v = Number(snap.val()?.cellMah);
    if (v && v !== cellMah) { cellMah = v; if (rows.length) render(); }
  });
}
initAuth(start);
