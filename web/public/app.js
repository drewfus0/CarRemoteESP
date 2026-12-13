// Main page: where the car is, is it OK, what happened, commands, settings.
import {
  ref, query, orderByKey, startAt, endAt, limitToFirst, get, update,
} from "https://www.gstatic.com/firebasejs/10.14.1/firebase-database.js";
import {
  db, carId, carPath, $, ago, setText, isMoving, listen, watchCommands, cmdWaiting,
  sendCommand, renderCmdState, initAuth, onStatus, renderFakeBanner, alertText, newestFirst, swReady,
} from "./common.js";

const DAY_S = 86400;
const HISTORY_DAYS = 7;
const PLAN_MB = 200;           // Lemon plan, per month
const OLD_FIX_S = 2 * 3600;    // a fix older than this is drawn greyed out
const DEFAULT_CELL_MAH = 2000;

let status = null;
let config = null;  // the device's settings, mirrored by firmware 0.12+ (null before)
let ui = {};        // page settings shared by all owners: /cars/<car>/ui
let points = [];    // history rows, last HISTORY_DAYS days, oldest first
let alerts = [];    // [key, alert], newest first

// --- Map -------------------------------------------------------------------
const map = L.map("map", { zoomControl: true }).setView([-25.3, 133.8], 4);
L.tileLayer("https://tile.openstreetmap.org/{z}/{x}/{y}.png", {
  maxZoom: 19,
  attribution: "&copy; OpenStreetMap contributors",
}).addTo(map);
const carIcon = (old) => L.divIcon({
  className: "car-pin" + (old ? " old" : ""),
  iconSize: [30, 30],
  iconAnchor: [15, 15],
  html: `<svg viewBox="0 0 30 30" width="30" height="30"><circle cx="15" cy="15" r="13" fill="#111827" stroke="#fff" stroke-width="2.5"/>` +
    `<path d="M8.5 17.5 L10 13 Q10.6 11.5 12.2 11.5 H17.8 Q19.4 11.5 20 13 L21.5 17.5 V20.5 H19.5 V19 H10.5 V20.5 H8.5 Z" fill="#fff"/></svg>`,
});
// The car: a pin drawn above the trips so a trip's end dot never hides it.
const marker = L.marker([0, 0], { zIndexOffset: 1000, keyboard: false, icon: carIcon(false) }).bindTooltip("");
const tripsLayer = L.layerGroup().addTo(map);
let centred = false;

// --- Trips -------------------------------------------------------------------
// History has a point per report: every minute while moving, every 5-10 min parked.
// A trip is a run of moving points; a gap over TRIP_GAP_S or a parked point ends it.
const TRIP_GAP_S = 15 * 60;
const PARKED_LINK_S = 3 * 3600;  // a parked check-in this recent marks where the trip began
const MOVING = new Set(["moving", "driving", "moved"]);
const TRIP_COLOURS = ["#2563eb", "#db2777", "#059669", "#d97706", "#7c3aed", "#0891b2"];
let trips = [];
let selectedTrip = null;  // index into trips, or null for "last 24 h"

function distM(a, b) {
  const R = 6371000, k = Math.PI / 180;
  const x = (b.lon - a.lon) * k * Math.cos((a.lat + b.lat) * 0.5 * k);
  const y = (b.lat - a.lat) * k;
  return R * Math.sqrt(x * x + y * y);
}

function bearingDeg(a, b) {
  const k = Math.PI / 180;
  const y = Math.sin((b.lon - a.lon) * k) * Math.cos(b.lat * k);
  const x = Math.cos(a.lat * k) * Math.sin(b.lat * k) -
    Math.sin(a.lat * k) * Math.cos(b.lat * k) * Math.cos((b.lon - a.lon) * k);
  return (Math.atan2(y, x) / k + 360) % 360;
}

function splitTrips(rows) {
  const out = [];
  let cur = null;
  // A trip starts where the car was parked, not where the device first noticed it moving
  // (parked check-ins are 5-10+ min apart, so that can be several km down the road).
  let lastPos = null;       // last point with a position
  let lastParked = null;    // the last parked check-in, with or without a position
  const lastT = (trip) => trip.rows[trip.rows.length - 1].t;
  for (const p of rows) {
    if (!MOVING.has(p.mode)) {
      if (cur) { out.push(cur); cur = null; }
      lastParked = p;
      if (p.lat != null) lastPos = p;
      continue;
    }
    if (cur && p.t - lastT(cur) > TRIP_GAP_S) { out.push(cur); cur = null; }
    // Stale (the last fix repeated, GPS lost) or no position: a row in the table, not on the map.
    const located = p.lat != null && !p.stale;
    if (!cur) {
      if (!located) continue;
      cur = { pts: [], rows: [] };
      if (lastPos && lastParked && p.t - lastParked.t <= PARKED_LINK_S) {
        cur.pts.push({ lat: lastPos.lat, lon: lastPos.lon, t: lastParked.t, parked: true });
        cur.rows.push({ ...lastParked, lat: lastPos.lat, lon: lastPos.lon, leadIn: true });
        cur.movingBy = p.t;
      }
    }
    cur.rows.push(p);
    if (!located) continue;
    cur.pts.push(p);
    lastPos = p;
  }
  if (cur) out.push(cur);
  for (const trip of out) {
    // Drop the tail where it sat still before the device noticed, so the end time is when it stopped.
    const pts = trip.pts;
    while (pts.length > 2 && distM(pts[pts.length - 2], pts[pts.length - 1]) < 30) pts.pop();
    trip.km = pts.slice(1).reduce((s, p, i) => s + distM(pts[i], p), 0) / 1000;
    trip.start = pts[0].t;
    trip.end = pts[pts.length - 1].t;
  }
  return out.filter((t) => t.pts.length >= 2 && t.km >= 0.2);
}

const timeFmt = (t) => new Date(t * 1000).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" });
const dayFmt = (t) => new Date(t * 1000).toLocaleDateString([], { weekday: "short" });
const fullTime = (t) => new Date(t * 1000).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit", second: "2-digit" });
const fmtNum = (v, d = 0) => (v == null || Number.isNaN(v) ? "" : Number(v).toFixed(d));
const nowS = () => Math.floor(Date.now() / 1000);

function dayLabel(t) {
  const d = new Date(t * 1000), today = new Date();
  const days = Math.round((new Date(today.toDateString()) - new Date(d.toDateString())) / 864e5);
  if (days === 0) return "Today";
  if (days === 1) return "Yesterday";
  return d.toLocaleDateString([], { weekday: "long", day: "numeric", month: "short" });
}

function arrowIcon(colour, deg) {
  return L.divIcon({
    className: "trip-arrow",
    iconSize: [20, 20],
    iconAnchor: [10, 10],
    html: `<svg viewBox="0 0 20 20" width="20" height="20" style="transform:rotate(${deg.toFixed(0)}deg)">` +
      `<circle cx="10" cy="10" r="9" fill="${colour}" stroke="#fff" stroke-width="1.5"/>` +
      `<path d="M6 12.5 L10 6 L14 12.5" fill="none" stroke="#fff" stroke-width="2.2" stroke-linecap="round" stroke-linejoin="round"/></svg>`,
  });
}

function drawTrip(trip, colour, faded) {
  const g = L.layerGroup();
  const ll = trip.pts.map((p) => [p.lat, p.lon]);
  const opacity = faded ? 0.6 : 0.95;
  const tip = `${dayFmt(trip.start)} ${timeFmt(trip.start)} → ${timeFmt(trip.end)} · ${trip.km.toFixed(1)} km`;
  if (trip.pts[0].parked) {
    // From the parked spot to the first tracked point the route isn't known: dashed straight line.
    L.polyline(ll.slice(0, 2), { color: colour, weight: 3, opacity, dashArray: "6 6" }).addTo(g)
      .bindTooltip(`${tip} (route unknown until ${timeFmt(trip.movingBy)})`, { sticky: true });
    L.polyline(ll.slice(1), { color: colour, weight: 4, opacity }).addTo(g).bindTooltip(tip, { sticky: true });
  } else {
    L.polyline(ll, { color: colour, weight: 4, opacity }).addTo(g).bindTooltip(tip, { sticky: true });
  }
  // A chevron every ~10 % of the trip (at least 300 m apart), pointing the way it went.
  const spacing = Math.max(300, (trip.km * 1000) / 10);
  let next = spacing / 2, run = 0;
  for (let i = 1; i < trip.pts.length; i++) {
    const a = trip.pts[i - 1], b = trip.pts[i];
    const d = distM(a, b);
    while (d > 0 && run + d >= next) {
      const f = (next - run) / d;
      const at = [a.lat + (b.lat - a.lat) * f, a.lon + (b.lon - a.lon) * f];
      L.marker(at, { icon: arrowIcon(colour, bearingDeg(a, b)), interactive: false, keyboard: false, opacity: faded ? 0.75 : 1 }).addTo(g);
      next += spacing;
    }
    run += d;
  }
  const first = trip.pts[0], last = trip.pts[trip.pts.length - 1];
  L.circleMarker([first.lat, first.lon], { radius: 6, color: colour, weight: 3, fillColor: "#fff", fillOpacity: 1, opacity })
    .bindTooltip(first.parked
      ? `Parked here at ${timeFmt(trip.start)}; moving by ${timeFmt(trip.movingBy)}`
      : `Start ${timeFmt(trip.start)}`).addTo(g);
  L.circleMarker([last.lat, last.lon], { radius: 6, color: "#fff", weight: 2, fillColor: colour, fillOpacity: faded ? 0.7 : 1 })
    .bindTooltip(`End ${timeFmt(trip.end)}`).addTo(g);
  return g;
}

// With nothing selected the map shows the last 24 h of trips (older ones faded); a trip picked in
// the timeline is shown on its own.
function renderMapTrips() {
  tripsLayer.clearLayers();
  const since = nowS() - DAY_S;
  const shown = selectedTrip === null
    ? trips.map((t, i) => i).filter((i) => trips[i].end >= since)
    : [selectedTrip];
  shown.forEach((i, n) => tripsLayer.addLayer(drawTrip(trips[i], trips[i].colour, selectedTrip === null && n < shown.length - 1)));
  $("allTrips").hidden = selectedTrip === null;
}

// --- Trip table: every history row of the selected trip ---------------------------------
function tripRows(trip) {
  // Distance and speed only between fresh positions; stale rows repeat the last fix.
  let prev = null, total = 0;
  return trip.rows.map((p) => {
    const fresh = p.lat != null && !p.stale;
    let step = null, calcKmh = null;
    if (fresh && prev) {
      step = distM(prev, p) / 1000;
      total += step;
      if (p.t > prev.t) calcKmh = (step * 3600) / (p.t - prev.t);
    }
    if (fresh) prev = p;
    const note = p.leadIn ? "parked (trip start)" : p.stale ? "GPS lost: last fix repeated"
      : p.est ? "saved parked spot" : p.lat == null ? "no position" : "";
    return {
      t: p.t, mode: p.leadIn ? "parked" : p.mode, lat: p.lat, lon: p.lon, step, total: fresh ? total : null,
      kmh: p.kmh ?? (calcKmh != null ? Math.round(calcKmh) : null), kmhCalc: p.kmh == null && calcKmh != null,
      battMv: p.battMv, battRestMv: p.battRestMv ?? p.battMv, battPct: p.battPct, cabinC: p.cabinC, awakeS: p.awakeS, note,
    };
  });
}

function renderTripTable() {
  const card = $("tripDetail");
  const trip = selectedTrip === null ? null : trips[selectedTrip];
  card.hidden = !trip;
  if (!trip) return;
  const rows = tripRows(trip);
  const stale = rows.filter((r) => r.note.startsWith("GPS lost")).length;
  $("tripDetailTitle").textContent = `${dayFmt(trip.start)} ${timeFmt(trip.start)} → ${timeFmt(trip.end)}`;
  $("tripDetailSummary").textContent = `${rows.length} points · ${trip.km.toFixed(1)} km` +
    (stale ? ` · ${stale} with GPS lost (shown, not drawn)` : "");
  const body = $("tripTable").querySelector("tbody");
  body.replaceChildren();
  for (const r of rows) {
    const tr = document.createElement("tr");
    if (r.note) tr.className = r.note.startsWith("GPS lost") ? "warn" : "muted";
    const pos = r.lat == null ? "" : `${r.lat.toFixed(5)}, ${r.lon.toFixed(5)}`;
    const cells = [
      fullTime(r.t), r.mode, pos, fmtNum(r.step, 2), fmtNum(r.total, 1),
      r.kmh == null ? "" : `${r.kmh}${r.kmhCalc ? "*" : ""}`,
      fmtNum(r.battMv), fmtNum(r.battPct), fmtNum(r.cabinC, 1), fmtNum(r.awakeS), r.note,
    ];
    for (const c of cells) {
      const td = document.createElement("td");
      td.textContent = c;
      tr.append(td);
    }
    if (r.lat != null) {
      tr.classList.add("clickable");
      tr.title = "Show on the map";
      tr.onclick = () => {
        map.setView([r.lat, r.lon], Math.max(map.getZoom(), 15));
        L.popup().setLatLng([r.lat, r.lon]).setContent(`${fullTime(r.t)} · ${r.mode}${r.note ? ` · ${r.note}` : ""}`).openOn(map);
        $("map").scrollIntoView({ behavior: "smooth", block: "center" });
      };
    }
    body.append(tr);
  }
}

function downloadTripCsv() {
  const trip = selectedTrip === null ? null : trips[selectedTrip];
  if (!trip) return;
  const head = ["time", "mode", "lat", "lon", "step_km", "total_km", "kmh", "kmh_calculated", "batt_mv", "batt_rest_mv", "batt_pct", "cabin_c", "awake_s", "note"];
  const lines = [head.join(",")];
  for (const r of tripRows(trip)) {
    lines.push([new Date(r.t * 1000).toISOString(), r.mode, r.lat ?? "", r.lon ?? "", fmtNum(r.step, 3), fmtNum(r.total, 3),
      r.kmh ?? "", r.kmhCalc ? 1 : 0, r.battMv ?? "", r.battRestMv ?? "", r.battPct ?? "", r.cabinC ?? "", r.awakeS ?? "", `"${r.note}"`].join(","));
  }
  const url = URL.createObjectURL(new Blob([lines.join("\n") + "\n"], { type: "text/csv" }));
  const a = document.createElement("a");
  a.href = url;
  a.download = `trip-${new Date(trip.start * 1000).toISOString().slice(0, 16).replace(/[:T]/g, "")}.csv`;
  a.click();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}

function selectTrip(i) {
  selectedTrip = i;
  renderMapTrips();
  renderTripTable();
  renderTimeline();
  const since = nowS() - DAY_S;
  const pts = (i === null ? trips.filter((t) => t.end >= since).flatMap((t) => t.pts) : trips[i].pts).map((p) => [p.lat, p.lon]);
  const c = carPos();
  if (i === null && c) pts.push(c.ll);
  if (pts.length) map.fitBounds(L.latLngBounds(pts), { padding: [30, 30], maxZoom: 16 });
  if (i !== null) $("where").scrollIntoView({ behavior: "smooth" });
}

// --- Where -------------------------------------------------------------------
// Fix time from the status: the device reports how old its fix was when it sent the status.
function fixTimeMs(s) {
  return s?.fixAgeS != null && s.ts ? s.ts - s.fixAgeS * 1000 : null;
}

function carPos() {
  if (status?.lat != null) {
    const src = status.posSrc === "parked" ? "parked" : "gps";
    const fixMs = fixTimeMs(status);
    return { ll: [status.lat, status.lon], src, old: src === "gps" && fixMs != null && Date.now() - fixMs > OLD_FIX_S * 1000 };
  }
  const last = [...points].reverse().find((p) => p.lat != null && !p.stale);
  return last ? { ll: [last.lat, last.lon], src: "history", old: nowS() - last.t > OLD_FIX_S } : null;
}

function updateCar() {
  const c = carPos();
  if (!c) { marker.remove(); return; }
  const tips = { gps: "Car (GPS fix)", parked: "Car (saved parked spot)", history: "Car (last logged position)" };
  marker.setLatLng(c.ll).setIcon(carIcon(c.old)).setTooltipContent(tips[c.src] + (c.old ? ", old" : "")).addTo(map);
  if (!centred) { map.setView(c.ll, 15); centred = true; }
}

function renderWhere() {
  const s = status;
  if (!s) return;
  let line, sub = [];
  if (isMoving(s.mode)) {
    const recent = [...points].reverse().find((p) => p.kmh != null && nowS() - p.t < 180);
    const how = s.mode === "moving" && s.reason === "movement" ? "Moving (no ignition signal)" : "Driving";
    line = recent ? `${how}, ${recent.kmh} km/h` : how;
    sub.push(`updated ${ago(s.ts)}`, s.stream ? "live commands" : "no live link");
  } else if (s.mode === "shutdown") {
    line = "Device shut down: battery flat";
    sub.push(`since ${ago(s.ts)}`, "wakes on ignition or every 6 h");
  } else {
    // Since the end of the last real trip (a motion wake that went nowhere isn't one).
    const lt = trips[trips.length - 1];
    line = lt ? `Parked since ${dayLabel(lt.end) === "Today" ? "" : `${dayFmt(lt.end)} `}${timeFmt(lt.end)}` : `Parked, no trips in ${HISTORY_DAYS} days`;
    if (s.reason && s.reason !== "normal") sub.push(s.reason);
  }
  if (s.posSrc === "parked") sub.push("position: saved parked spot (no fresh GPS fix)");
  else if (s.lat != null) {
    const fixMs = fixTimeMs(s);
    sub.push(`GPS fix ${fixMs ? ago(fixMs) : "?"}, ${s.sats ?? "?"} sats, HDOP ${s.hdop ?? "?"}`);
  } else sub.push("no position yet");
  if (ignitionSetting() !== "auto") sub.push(`ignition forced ${ignitionSetting()}`);
  $("whereLine").textContent = line;
  $("whereSub").textContent = sub.join(" · ");
  updateCar();
}

// --- Is it OK: tiles ------------------------------------------------------------
const MODE_SHUT = (s) => s.mode === "shutdown";

function renderLastSeen() {
  if (!status?.ts) return;
  const ageS = (Date.now() - status.ts) / 1000;
  const interval = status.intervalS || 600;
  const cls = MODE_SHUT(status) ? "bad"
    : ageS < interval * 1.5 + 90 ? "ok" : ageS < interval * 3 + 90 ? "warn" : "bad";
  setText("lastSeen", ago(status.ts), cls);
  const next = status.ts + interval * 1000;
  $("lastSeenSub").textContent = MODE_SHUT(status) ? "off until ignition"
    : next > Date.now() ? `next ~${Math.max(1, Math.round((next - Date.now()) / 60000))} min`
    : "check-in due";
  sortTiles();
}

// State of charge from resting voltage: a typical Li-ion (NMC) curve at light load, down to the
// firmware's shutdown at 3.35 V = 0 %. The fuel gauge's own % isn't used: after a drive it climbs
// back by 10-15 % at rest (seen 2026-12-12/13), which a drain fit reads as charging.
const SOC_CURVE = [[3350, 0], [3600, 5], [3680, 10], [3740, 20], [3770, 30], [3790, 40], [3820, 50],
  [3870, 60], [3920, 70], [4000, 80], [4100, 90], [4200, 100]];
function socFromMv(mv) {
  if (mv <= SOC_CURVE[0][0]) return 0;
  for (let i = 1; i < SOC_CURVE.length; i++) {
    const [v1, p1] = SOC_CURVE[i], [v0, p0] = SOC_CURVE[i - 1];
    if (mv <= v1) return p0 + ((mv - v0) / (v1 - v0)) * (p1 - p0);
  }
  return 100;
}

// One reading per hour: the highest (resting) one. Check-ins that sag under radio load read
// 50-100 mV low and would otherwise look like drain followed by charging.
function hourlyRestingMv(rows) {
  const hours = new Map();
  for (const p of rows) {
    if (p.battMv == null) continue;
    const mv = p.battRestMv ?? p.battMv, h = Math.floor(p.t / 3600);
    const cur = hours.get(h);
    if (!cur || mv > cur.mv) hours.set(h, { t: p.t, mv, moving: (cur?.moving ?? false) || MOVING.has(p.mode) });
    else if (MOVING.has(p.mode)) cur.moving = true;
  }
  return [...hours.values()].sort((a, b) => a.t - b.t);
}

// Drain: a straight-line fit of state of charge over the latest stretch of parked check-ins in the
// last 24 h, one reading per hour (hourlyRestingMv). The stretch ends where the voltage rose (it charged) or the data has a gap over 3 h.
function batteryEstimate() {
  const since = nowS() - DAY_S;
  const pts = hourlyRestingMv(points.filter((p) => p.t >= since && !MOVING.has(p.mode) && p.mode !== "shutdown"));
  if (pts.length < 3) return null;
  const seg = [pts[pts.length - 1]];
  for (let i = pts.length - 2; i >= 0; i--) {
    if (seg[0].t - pts[i].t > 3 * 3600 || pts[i].mv < seg[0].mv - 20) break;
    seg.unshift(pts[i]);
  }
  const spanH = (seg[seg.length - 1].t - seg[0].t) / 3600;
  if (seg.length < 3 || spanH < 3) return null;
  const n = seg.length;
  const xs = seg.map((p) => p.t), ys = seg.map((p) => socFromMv(p.mv));
  const mx = xs.reduce((a, v) => a + v, 0) / n, my = ys.reduce((a, v) => a + v, 0) / n;
  let sxy = 0, sxx = 0;
  for (let i = 0; i < n; i++) { sxy += (xs[i] - mx) * (ys[i] - my); sxx += (xs[i] - mx) ** 2; }
  const slopeH = (sxy / sxx) * 3600;  // % per hour
  const nowPct = Math.max(0, my + (sxy / sxx) * (xs[n - 1] - mx));
  if (slopeH > -0.05) return { flat: true, spanH, soc: nowPct };
  const drain = -slopeH;
  const mah = Number(ui.cellMah) || DEFAULT_CELL_MAH;
  return { drainPctH: drain, mA: (drain / 100) * mah, days: nowPct / drain / 24, spanH, soc: nowPct };
}

function renderBatteryTile() {
  const s = status;
  if (s?.battMv == null) return;
  const mv = s.battRestMv ?? s.battMv, v = mv / 1000;
  const est = batteryEstimate();
  const pct = `~${Math.round(est?.soc ?? socFromMv(mv))} %`;
  const crate = s.crate != null ? Number(s.crate) : null;
  if (s.extPower) {
    setText("batt", crate > 0.5 ? "Charging" : "On power", "ok");
    $("battSub").textContent = [`${v.toFixed(2)} V`, pct].join(" · ");
  } else if (est && !est.flat) {
    const d = est.days;
    setText("batt", d >= 10 ? `${Math.round(d)} days` : `${d.toFixed(1)} days`, d > 3 ? "ok" : d > 1 ? "warn" : "bad");
    $("battSub").textContent = [`${v.toFixed(2)} V`, pct, `~${est.mA.toFixed(1)} mA`].join(" · ");
  } else {
    setText("batt", `${v.toFixed(2)} V`, v > 3.7 ? "ok" : v > 3.55 ? "warn" : "bad");
    $("battSub").textContent = [pct, est?.flat ? "not draining" : "days left after 3 h parked"].join(" · ");
  }
  const cell = [ui.cellName, `${Number(ui.cellMah) || DEFAULT_CELL_MAH} mAh`].filter(Boolean).join(", ");
  $("battNote").textContent = est && !est.flat
    ? `Days left: from the last ${est.spanH.toFixed(0)} h parked, ${est.drainPctH.toFixed(2)} %/h on a ${cell} cell, ` +
      "using resting voltage and a typical Li-ion curve. A rough guide; it assumes the car stays parked."
    : `Cell: ${cell} (change in Settings).`;
}

function renderTiles() {
  const s = status;
  if (!s) return;
  renderLastSeen();
  renderBatteryTile();
  if (s.cabinC != null) {
    $("tempLabel").textContent = "Cabin";
    const c = Number(s.cabinC);
    setText("temp", `${c.toFixed(0)} °C`, c >= 50 ? "bad" : c >= 40 ? "warn" : "ok");
    $("tempSub").textContent = [s.rh != null ? `${s.rh} % RH` : "", s.boardC != null ? `board ${Number(s.boardC).toFixed(0)} °C${s.heat && s.heat !== "ok" ? ` (${s.heat})` : ""}` : ""].filter(Boolean).join(" · ");
  } else {
    $("tempLabel").textContent = "Board temp";
    setText("temp", s.boardC != null ? `${Number(s.boardC).toFixed(0)} °C` : "–", { hot: "warn", critical: "bad" }[s.heat] || "ok");
    $("tempSub").textContent = "no cabin sensor fitted";
  }
  if (s.net === "wifi") {
    const r = s.wifiRssi ?? -100;
    setText("signal", "Wi-Fi", r >= -70 ? "ok" : r >= -80 ? "warn" : "bad");
    $("signalSub").textContent = [s.wifiSsid, `${r} dBm`].filter(Boolean).join(" · ");
  } else {
    const csq = s.csq ?? 99;
    setText("signal", csq === 99 ? "none" : `${csq}/31`, csq >= 15 && csq !== 99 ? "ok" : csq >= 8 && csq !== 99 ? "warn" : "bad");
    $("signalSub").textContent = [s.plmn, (s.band || "").replace("EUTRAN-", ""), s.rsrp ? `${s.rsrp} dBm` : ""].filter(Boolean).join(" · ");
  }
  if (s.lat != null && s.posSrc !== "parked") {
    const fixMs = fixTimeMs(s);
    const ageS = fixMs ? (Date.now() - fixMs) / 1000 : 1e9;
    setText("gps", ageS < 600 ? "Fix" : ageS < OLD_FIX_S ? "Recent" : "Old fix", ageS < OLD_FIX_S ? "ok" : "warn");
    $("gpsSub").textContent = `${fixMs ? ago(fixMs) : "?"} · ${s.sats ?? "?"} sats`;
  } else {
    // Parked with a saved spot is normal (no fix needed while it hasn't moved).
    setText("gps", s.posSrc === "parked" ? "Parked spot" : "No fix", s.posSrc === "parked" ? "ok" : "warn");
    $("gpsSub").textContent = s.posSrc === "parked" ? "no fix needed while still" : "";
  }
  if (s.dataKB != null) {
    const mb = s.dataKB / 1024;
    setText("data", mb >= 1 ? `${mb.toFixed(1)} MB` : `${s.dataKB} KB`, mb > PLAN_MB * 0.9 ? "bad" : mb > PLAN_MB * 0.7 ? "warn" : "ok");
  }
  $("dataSub").textContent = (s.dataSince ? `since ${new Date(s.dataSince * 1000).toLocaleDateString()}` : "since power-on") +
    ` · plan ${PLAN_MB} MB/month`;
  sortTiles();
}

// Tiles that aren't green go first (red, then amber), otherwise in their usual order.
function sortTiles() {
  const box = $("tiles");
  const rank = (t) => {
    const v = t.querySelector(".value");
    return v.classList.contains("bad") ? 0 : v.classList.contains("warn") ? 1 : 2;
  };
  const tiles = [...box.children];
  for (const t of tiles) {
    const r = rank(t);
    t.classList.toggle("s-bad", r === 0);
    t.classList.toggle("s-warn", r === 1);
    t.classList.toggle("s-ok", r === 2 && t.querySelector(".value").classList.contains("ok"));
  }
  const sorted = [...tiles].sort((a, b) => rank(a) - rank(b) || a.dataset.i - b.dataset.i);
  if (sorted.some((t, i) => t !== tiles[i])) box.replaceChildren(...sorted);
}

// --- Battery chart, last 7 days ----------------------------------------------------
const SVG = "http://www.w3.org/2000/svg";
function svgEl(tag, attrs, text) {
  const e = document.createElementNS(SVG, tag);
  for (const [k, v] of Object.entries(attrs)) e.setAttribute(k, v);
  if (text != null) e.textContent = text;
  return e;
}

function renderBatteryChart() {
  const svg = $("battChart");
  svg.replaceChildren();
  const W = 640, H = 170, L0 = 40, R0 = 8, T0 = 12, B0 = 22;
  const t1 = nowS(), t0 = t1 - HISTORY_DAYS * DAY_S;
  const all = points.filter((p) => p.battMv != null && p.t >= t0);
  const rows = hourlyRestingMv(all);
  if (rows.length < 2) {
    svg.append(svgEl("text", { x: W / 2, y: H / 2, "text-anchor": "middle" }, "Not enough history yet"));
    return;
  }
  const val = (p) => p.mv;
  let lo = Math.min(...rows.map(val)), hi = Math.max(...rows.map(val));
  lo = Math.max(3200, Math.floor((lo - 30) / 50) * 50);
  hi = Math.min(4350, Math.ceil((hi + 30) / 50) * 50);
  if (hi - lo < 200) hi = lo + 200;
  const x = (t) => L0 + ((t - t0) / (t1 - t0)) * (W - L0 - R0);
  const y = (mv) => T0 + (1 - (mv - lo) / (hi - lo)) * (H - T0 - B0);

  // Grid: days and every 100-200 mV.
  const step = hi - lo > 600 ? 200 : 100;
  for (let mv = Math.ceil(lo / step) * step; mv <= hi; mv += step) {
    svg.append(svgEl("line", { x1: L0, x2: W - R0, y1: y(mv), y2: y(mv), class: "grid" }));
    svg.append(svgEl("text", { x: L0 - 4, y: y(mv) + 4, "text-anchor": "end" }, (mv / 1000).toFixed(1)));
  }
  const midnight = new Date(t0 * 1000);
  midnight.setHours(24, 0, 0, 0);
  for (let t = midnight / 1000; t < t1; t += DAY_S) {
    svg.append(svgEl("line", { x1: x(t), x2: x(t), y1: T0, y2: H - B0, class: "grid" }));
    svg.append(svgEl("text", { x: x(t + DAY_S / 2), y: H - 6, "text-anchor": "middle" }, dayFmt(t + 3600)));
  }

  // Charging (estimated): the resting voltage rose by more than 25 mV in an hour or two, or it's
  // held at full on power.
  for (let i = 1; i < rows.length; i++) {
    const a = rows[i - 1], b = rows[i];
    if (b.t - a.t > 3 * 3600) continue;
    if (val(b) - val(a) > 25 || (val(a) >= 4200 && val(b) >= 4200)) {
      svg.append(svgEl("rect", { x: x(a.t), y: T0, width: Math.max(1, x(b.t) - x(a.t)), height: H - T0 - B0, class: "charging" }));
    }
  }
  // Moving: ticks along the top.
  for (const p of all) {
    if (MOVING.has(p.mode)) svg.append(svgEl("rect", { x: x(p.t) - 1, y: T0 - 10, width: 2, height: 7, class: "moving" }));
  }
  // Voltage line, broken where there's no data for over 3 h.
  let d = "";
  rows.forEach((p, i) => {
    const gap = i === 0 || p.t - rows[i - 1].t > 3 * 3600;
    d += `${gap ? "M" : "L"}${x(p.t).toFixed(1)},${y(val(p)).toFixed(1)} `;
  });
  svg.append(svgEl("path", { d, class: "line" }));
}

// --- What happened: trips and alerts by day ------------------------------------------
function renderTimeline() {
  const items = [
    ...trips.map((trip, i) => ({ t: trip.start, kind: "trip", i })),
    ...alerts.map(([key, a]) => ({ t: parseInt(key, 10), kind: "alert", a })),
  ].sort((a, b) => b.t - a.t);
  const box = $("timeline");
  box.replaceChildren();
  if (!items.length) {
    box.innerHTML = `<p class="muted" style="margin:0">No trips or alerts in the last ${HISTORY_DAYS} days.</p>`;
    return;
  }
  let day = null, ul = null;
  for (const it of items) {
    const dl = dayLabel(it.t);
    if (dl !== day) {
      day = dl;
      const h = document.createElement("div");
      h.className = "day";
      h.textContent = dl;
      ul = document.createElement("ul");
      ul.className = "events";
      box.append(h, ul);
    }
    const li = document.createElement("li");
    const t = document.createElement("span");
    t.className = "t";
    t.textContent = timeFmt(it.t);
    const what = document.createElement("span");
    what.className = "what";
    if (it.kind === "trip") {
      const trip = trips[it.i];
      li.className = "event trip" + (selectedTrip === it.i ? " selected" : "");
      const mins = Math.max(1, Math.round((trip.end - trip.start) / 60));
      what.innerHTML = `<span class="swatch" style="background:${trip.colour}"></span>`;
      what.append(`Trip ${trip.km.toFixed(1)} km, ${mins} min`);
      const end = document.createElement("span");
      end.className = "muted";
      end.textContent = ` · until ${timeFmt(trip.end)}`;
      what.append(end);
      li.onclick = () => selectTrip(selectedTrip === it.i ? null : it.i);
      li.title = "Show this trip on the map";
    } else {
      li.className = "event alert";
      what.textContent = alertText(it.a);
      if (it.a.lat != null) {
        const link = document.createElement("a");
        link.href = `https://www.openstreetmap.org/?mlat=${it.a.lat}&mlon=${it.a.lon}#map=17/${it.a.lat}/${it.a.lon}`;
        link.target = "_blank";
        link.rel = "noopener";
        link.textContent = " map";
        what.append(link);
      }
    }
    li.append(t, what);
    ul.append(li);
  }
}

// --- Settings ------------------------------------------------------------------
// Firmware 0.12+ keeps its settings in /config (it's the source of truth) and takes changes in a
// "config" command. Older firmware reported them in status and took one command per setting.
const IGN_FROM_OLD = { auto: "auto", driving: "on", parked: "off" };

function ignitionSetting() {
  return config?.ignition ?? IGN_FROM_OLD[status?.override] ?? "auto";
}

// Settings sent but not yet applied by the device.
function pendingSettings() {
  const c = cmdWaiting();
  return c?.action === "config" ? c.config || {} : {};
}

function renderSettings() {
  const cur = {
    intervalS: config?.intervalS ?? status?.parkedIntervalS,
    ignition: ignitionSetting(),
    hotAlertC: config?.hotAlertC ?? status?.hotAlertC,
  };
  const pend = pendingSettings();
  const show = { ...cur, ...pend };
  if (show.intervalS != null && document.activeElement !== $("interval")) $("interval").value = String(show.intervalS);
  if (document.activeElement !== $("modeSel")) $("modeSel").value = show.ignition;
  if (show.hotAlertC != null && document.activeElement !== $("hotAlert")) $("hotAlert").value = show.hotAlertC;
  const fmt = { intervalS: (v) => `check-in ${v / 60} min`, ignition: (v) => `ignition ${v}`, hotAlertC: (v) => (v ? `heat alert ${v} °C` : "heat alert off") };
  const waiting = Object.keys(pend).filter((k) => fmt[k]).map((k) => fmt[k](pend[k]));
  $("settingsState").textContent = waiting.length
    ? `Waiting for the device: ${waiting.join(", ")}.`
    : config ? `Device settings revision ${config.rev}${config.ts ? `, confirmed ${ago(config.ts)}` : ""}.` : "";
}

function sendSetting(key, value) {
  if (!config) {  // firmware before 0.12
    const old = { intervalS: ["interval", value], ignition: ["mode", { on: "driving", off: "parked" }[value] ?? value], hotAlertC: ["hotalert", value] }[key];
    return sendCommand(old[0], { value: old[1] });
  }
  // Settings still waiting are merged in, so changing two before the next check-in sends both.
  sendCommand("config", { cfgRev: config.rev ?? 0, config: { ...pendingSettings(), [key]: value } });
}

function renderUi() {
  if (document.activeElement !== $("cellName")) $("cellName").value = ui.cellName ?? "";
  if (document.activeElement !== $("cellMah")) $("cellMah").value = ui.cellMah ?? DEFAULT_CELL_MAH;
  if (document.activeElement !== $("keepDays")) $("keepDays").value = String(ui.keepDays ?? 0);
  if (!$("pruneState").dataset.busy) {
    $("pruneState").textContent = ui.keepDays ? `History older than ${ui.keepDays} days is deleted when the page opens.` : "History is kept forever.";
  }
}

async function saveUi(patch) {
  try {
    await update(ref(db, `${carPath}/ui`), patch);
  } catch (e) {
    alert(`Couldn't save: ${e.message}`);
  }
}

// Deletes history rows older than keepDays, a batch at a time. Runs once per page load.
let pruned = false;
async function pruneHistory(keepDays) {
  if (pruned || !keepDays) return;
  pruned = true;
  const el = $("pruneState");
  const cutoff = String(nowS() - keepDays * DAY_S);
  let total = 0;
  try {
    for (let batch = 0; batch < 20; batch++) {
      const snap = await get(query(ref(db, `${carPath}/history`), orderByKey(), endAt(cutoff), limitToFirst(500)));
      if (!snap.exists()) break;
      const del = {};
      snap.forEach((c) => { del[c.key] = null; });
      const n = Object.keys(del).length;
      el.dataset.busy = "1";
      el.textContent = `Deleting history older than ${keepDays} days… ${total + n} rows`;
      await update(ref(db, `${carPath}/history`), del);
      total += n;
      if (n < 500) break;
    }
    delete el.dataset.busy;
    el.textContent = `History older than ${keepDays} days is deleted when the page opens` +
      (total ? ` (removed ${total} rows just now).` : ".");
  } catch (e) {
    delete el.dataset.busy;
    el.textContent = `Couldn't delete old history: ${e.message}`;
  }
}

// --- Notifications while the page is open --------------------------------------------
const NOTIFY_KEY = `notify-${carId}`;
const openedS = nowS();
const notified = new Set();

function notifySupported() { return "Notification" in window; }
function notifyOn() { return notifySupported() && localStorage.getItem(NOTIFY_KEY) === "1" && Notification.permission === "granted"; }

function renderNotify() {
  const el = $("notifyState");
  $("notify").checked = notifyOn();
  if (!notifySupported()) { $("notify").disabled = true; el.textContent = "This browser can't show notifications."; return; }
  if (Notification.permission === "denied") { el.textContent = "Notifications are blocked for this site in the browser settings."; return; }
  el.textContent = "Only while this page is open (or installed and running). Push alerts with the page closed come later.";
}

async function notifyNewAlerts() {
  if (!notifyOn()) return;
  const reg = await swReady;
  for (const [key, a] of alerts) {
    if (parseInt(key, 10) < openedS || notified.has(key)) continue;
    notified.add(key);
    const title = alertText(a);
    const body = new Date(parseInt(key, 10) * 1000).toLocaleString();
    if (reg) reg.showNotification(title, { body, tag: key, icon: "icon-192.png" });
    else new Notification(title, { body, tag: key });
  }
}

$("notify").onchange = async () => {
  if ($("notify").checked) {
    const p = await Notification.requestPermission();
    localStorage.setItem(NOTIFY_KEY, p === "granted" ? "1" : "0");
    // Don't replay alerts that came in before notifications were switched on.
    for (const [key] of alerts) notified.add(key);
  } else {
    localStorage.setItem(NOTIFY_KEY, "0");
  }
  renderNotify();
};

// --- Data --------------------------------------------------------------------
function setHistory(rows) {
  points = rows;
  trips = splitTrips(rows);
  trips.forEach((t, i) => { t.colour = TRIP_COLOURS[i % TRIP_COLOURS.length]; });
  if (selectedTrip !== null && selectedTrip >= trips.length) selectedTrip = null;
  renderMapTrips();
  renderTripTable();
  renderTimeline();
  renderWhere();
  renderTiles();
  renderBatteryChart();
}

function renderAll() {
  renderFakeBanner(status);
  renderWhere();
  renderTiles();
  renderSettings();
  renderCmdState(status);
}

function start() {
  onStatus((s) => { status = s; renderAll(); }, () => map.invalidateSize());
  watchCommands(() => { renderSettings(); renderCmdState(status); });
  listen(ref(db, `${carPath}/config`), (snap) => { config = snap.val(); renderAll(); });
  listen(ref(db, `${carPath}/ui`), (snap) => {
    ui = snap.val() || {};
    renderUi();
    renderTiles();
    pruneHistory(Number(ui.keepDays) || 0);
  });

  const since = String(nowS() - HISTORY_DAYS * DAY_S);
  listen(query(ref(db, `${carPath}/history`), orderByKey(), startAt(since)), (snap) => {
    const rows = [];
    snap.forEach((c) => {
      const v = c.val();
      rows.push({
        t: parseInt(c.key, 10), lat: v.lat ?? null, lon: v.lon ?? null, mode: v.mode,
        battMv: v.battMv ?? null, battRestMv: v.battRestMv ?? null, battPct: v.battPct ?? null, cabinC: v.cabinC ?? null,
        kmh: v.kmh ?? null, awakeS: v.awakeS ?? null, est: !!v.est, stale: !!v.stale,
      });
    });
    setHistory(rows);
  });

  listen(query(ref(db, `${carPath}/alerts`), orderByKey(), startAt(since)), (snap) => {
    const items = [];
    snap.forEach((c) => { items.push([c.key, c.val()]); });
    // Keys are epoch seconds, with "_1" etc. added when two alerts share a second. Firebase sorts
    // those text keys after every number (and past startAt), so sort and filter by the number.
    alerts = items.filter(([k]) => parseInt(k, 10) >= +since).sort(newestFirst);
    renderTimeline();
    notifyNewAlerts();
  });
}

$("allTrips").onclick = () => selectTrip(null);
$("tripCsv").onclick = downloadTripCsv;
$("ping").onclick = () => sendCommand("ping");
$("locate").onclick = () => sendCommand("locate");
$("setInterval").onclick = () => sendSetting("intervalS", Number($("interval").value));
$("setMode").onclick = () => sendSetting("ignition", $("modeSel").value);
$("setHotAlert").onclick = () => sendSetting("hotAlertC", Number($("hotAlert").value));
$("setCell").onclick = () => {
  const mah = Math.round(Number($("cellMah").value));
  if (!(mah >= 100 && mah <= 10000)) { alert("Capacity: 100 to 10000 mAh."); return; }
  saveUi({ cellMah: mah, cellName: $("cellName").value.trim().slice(0, 40) });
};
$("setKeepDays").onclick = () => {
  const days = Number($("keepDays").value);
  if (days && !confirm(`Delete history older than ${days} days, now and whenever the page opens? Deleted history can't be recovered.`)) return;
  pruned = false;
  saveUi({ keepDays: days });
};

setInterval(() => { renderLastSeen(); renderWhere(); }, 15000);
renderNotify();
initAuth(start);
