import { initializeApp } from "https://www.gstatic.com/firebasejs/10.14.1/firebase-app.js";
import {
  getAuth, GoogleAuthProvider, signInWithPopup, signOut, onAuthStateChanged,
} from "https://www.gstatic.com/firebasejs/10.14.1/firebase-auth.js";
import {
  getDatabase, ref, onValue, set, query, orderByKey, startAt, serverTimestamp, off,
} from "https://www.gstatic.com/firebasejs/10.14.1/firebase-database.js";
import { firebaseConfig, carId } from "./config.js";

const app = initializeApp(firebaseConfig);
const auth = getAuth(app);
const db = getDatabase(app);
const $ = (id) => document.getElementById(id);
const carPath = `cars/${carId}`;

let status = null;
let lastCmd = null;
let lastAck = null;
let config = null;  // the device's settings, mirrored by firmware 0.12+ (null before)
let listeners = [];

// --- Map -------------------------------------------------------------------
const map = L.map("map", { zoomControl: true }).setView([-25.3, 133.8], 4);
L.tileLayer("https://tile.openstreetmap.org/{z}/{x}/{y}.png", {
  maxZoom: 19,
  attribution: "&copy; OpenStreetMap contributors",
}).addTo(map);
// The car: a pin drawn above the trips so a trip's end dot never hides it.
const marker = L.marker([0, 0], {
  zIndexOffset: 1000,
  keyboard: false,
  icon: L.divIcon({
    className: "car-pin",
    iconSize: [30, 30],
    iconAnchor: [15, 15],
    html: `<svg viewBox="0 0 30 30" width="30" height="30"><circle cx="15" cy="15" r="13" fill="#111827" stroke="#fff" stroke-width="2.5"/>` +
      `<path d="M8.5 17.5 L10 13 Q10.6 11.5 12.2 11.5 H17.8 Q19.4 11.5 20 13 L21.5 17.5 V20.5 H19.5 V19 H10.5 V20.5 H8.5 Z" fill="#fff"/></svg>`,
  }),
}).bindTooltip("");
let statusPos = null;   // { ll, src } from the device status
let historyPos = null;  // latest logged position, used if the status has none
const tripsLayer = L.layerGroup().addTo(map);
let centred = false;

// --- Trips -------------------------------------------------------------------
// History has a point per report: every minute while driving/moved, every 5-10 min parked.
// A trip is a run of driving/moved points; a gap over TRIP_GAP_S or a parked point ends it.
const TRIP_GAP_S = 15 * 60;
const PARKED_LINK_S = 3 * 3600;  // a parked check-in this recent marks where the trip began
const MOVING = new Set(["moving", "driving", "moved"]);
const TRIP_COLOURS = ["#2563eb", "#db2777", "#059669", "#d97706", "#7c3aed", "#0891b2"];
let trips = [];
let selectedTrip = null;  // index into trips, or null for all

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

function splitTrips(points) {
  const out = [];
  let cur = null;
  // A trip starts where the car was parked, not where the device first noticed it moving
  // (parked check-ins are 5-10+ min apart, so that can be several km down the road).
  let lastPos = null;       // last point with a position
  let lastParked = null;    // the last parked check-in, with or without a position
  // Every history row of the trip (for the table), including ones with no fresh position.
  const lastT = (trip) => trip.rows[trip.rows.length - 1].t;
  for (const p of points) {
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
        // Left somewhere between the last parked check-in and this point.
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
    // Drop the tail where it sat still before the device noticed (e.g. moved -> parked_recent
    // waits several minutes), so the end time is when it actually stopped.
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

function arrowIcon(colour, deg) {
  return L.divIcon({
    className: "trip-arrow",
    iconSize: [20, 20],
    iconAnchor: [10, 10],
    // A disc in the trip's colour with a white chevron, so it stands out on the line.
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
  {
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

function renderTrips() {
  tripsLayer.clearLayers();
  trips.forEach((trip, i) => {
    const show = selectedTrip === null || selectedTrip === i;
    if (!show) return;
    // With all trips shown, older ones are faded so the latest stands out.
    const faded = selectedTrip === null && i < trips.length - 1;
    tripsLayer.addLayer(drawTrip(trip, trip.colour, faded));
  });
  // The latest trip is drawn last, so it sits on top.
  const list = $("tripList");
  list.replaceChildren();
  $("tripsCard").hidden = trips.length === 0;
  [...trips].reverse().forEach((trip) => {
    const i = trips.indexOf(trip);
    const li = document.createElement("li");
    const btn = document.createElement("button");
    btn.className = "trip" + (selectedTrip === i ? " selected" : "");
    const mins = Math.max(1, Math.round((trip.end - trip.start) / 60));
    btn.innerHTML = `<span class="swatch" style="background:${trip.colour}"></span>` +
      `<span class="when">${dayFmt(trip.start)} ${timeFmt(trip.start)} → ${timeFmt(trip.end)}</span>` +
      `<span class="muted">${trip.km.toFixed(1)} km · ${mins} min</span>`;
    btn.onclick = () => selectTrip(selectedTrip === i ? null : i);
    li.append(btn);
    list.append(li);
  });
  renderTripTable();
}

// --- Trip table: every history row of the selected trip ---------------------------------
const fmtNum = (v, d = 0) => (v == null || Number.isNaN(v) ? "" : Number(v).toFixed(d));
const fullTime = (t) => new Date(t * 1000).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit", second: "2-digit" });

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
  const d = new Date(trip.start * 1000);
  a.href = url;
  a.download = `trip-${d.toISOString().slice(0, 16).replace(/[:T]/g, "")}.csv`;
  a.click();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}

function selectTrip(i) {
  selectedTrip = i;
  renderTrips();
  const pts = (i === null ? trips.flatMap((t) => t.pts) : trips[i].pts).map((p) => [p.lat, p.lon]);
  if (i === null && carPos()) pts.push(carPos().ll);
  if (pts.length) map.fitBounds(L.latLngBounds(pts), { padding: [30, 30], maxZoom: 16 });
}

function carPos() {
  if (statusPos) return statusPos;
  if (historyPos) return { ll: historyPos, src: "history" };
  return null;
}

const CAR_TIPS = { gps: "Car (GPS)", parked: "Car (saved parked spot, no fix since restart)", history: "Car (last logged position)" };
function updateCar() {
  const c = carPos();
  if (!c) { marker.remove(); return; }
  marker.setLatLng(c.ll).setTooltipContent(CAR_TIPS[c.src] || "Car").addTo(map);
  if (!centred) { map.setView(c.ll, 15); centred = true; }
}

function setHistory(points) {
  const withPos = points.filter((p) => p.lat != null);
  historyPos = withPos.length ? [withPos[withPos.length - 1].lat, withPos[withPos.length - 1].lon] : null;
  updateCar();
  trips = splitTrips(points);
  trips.forEach((t, i) => { t.colour = TRIP_COLOURS[i % TRIP_COLOURS.length]; });
  if (selectedTrip !== null && selectedTrip >= trips.length) selectedTrip = null;
  renderTrips();
}

// --- Rendering ---------------------------------------------------------------
function ago(ms) {
  const s = Math.max(0, Math.round((Date.now() - ms) / 1000));
  if (s < 90) return `${s} s ago`;
  if (s < 5400) return `${Math.round(s / 60)} min ago`;
  if (s < 172800) return `${Math.round(s / 3600)} h ago`;
  return `${Math.round(s / 86400)} days ago`;
}

function setText(id, text, cls) {
  const el = $(id);
  el.textContent = text;
  el.className = el.className.replace(/\b(ok|warn|bad)\b/g, "").trim();
  if (cls) el.classList.add(cls);
}

// Firmware 0.11+ has three states (moving, parked, shutdown) plus a reason; older firmware sent
// the six old mode names, still handled here and in the history.
const MODE_LABELS = {
  moving: "Moving", parked: "Parked", shutdown: "Shut down",
  driving: "Driving", moved: "Moved!", parked_recent: "Just parked", low_batt: "Low battery",
};
const isMoving = (m) => m === "moving" || m === "driving" || m === "moved";
function modeLabel(s) {
  if (s.mode === "moving") return s.reason === "movement" ? "Moved!" : "Driving";
  return MODE_LABELS[s.mode] || s.mode || "–";
}
function modeWarn(s) {
  return s.mode === "shutdown" || s.mode === "moved" || s.mode === "low_batt" ||
    (s.mode === "moving" && s.reason === "movement") || s.reason === "low battery";
}

function renderLastSeen() {
  if (!status?.ts) return;
  const ageS = (Date.now() - status.ts) / 1000;
  const interval = status.intervalS || 600;
  const cls = status.mode === "shutdown" ? "bad"
    : ageS < interval * 1.5 + 90 ? "ok" : ageS < interval * 3 + 90 ? "warn" : "bad";
  setText("lastSeen", ago(status.ts), cls);
  const next = status.ts + interval * 1000;
  $("lastSeenSub").textContent = status.mode === "shutdown" ? "off until ignition"
    : next > Date.now() ? `next check-in ~${Math.max(1, Math.round((next - Date.now()) / 60000))} min`
    : "check-in due";
}

const HEAT_CLS = { hot: "warn", critical: "bad" };
function boardText(s) {
  if (s.boardC == null) return "";
  const t = `board ${Number(s.boardC).toFixed(0)} °C`;
  return s.heat && s.heat !== "ok" ? `${t} (${s.heat})` : t;
}

function renderStatus() {
  const s = status;
  if (!s) return;
  renderLastSeen();
  setText("mode", modeLabel(s), modeWarn(s) ? "warn" : null);
  $("modeSub").textContent = [
    s.reason && s.mode === "parked" && s.reason !== "normal" ? s.reason : "",
    ignitionSetting() === "on" ? "ignition forced on" : ignitionSetting() === "off" ? "ignition forced off" : "",
    s.ign ? "ignition on" : "",
    isMoving(s.mode) ? (s.stream ? "live commands" : "no live link") : "",
  ].filter(Boolean).join(" · ");
  renderDebug();
  const fake = s.fake;
  $("fakeBanner").hidden = !fake;
  if (fake) {
    const parts = [];
    if (fake.battMv != null) parts.push(`battery ${fake.battMv} mV`);
    if (fake.boardC != null) parts.push(`board ${fake.boardC} °C`);
    $("fakeBanner").textContent = `TEST VALUES ACTIVE: ${parts.join(", ")}` +
      (fake.until ? ` (until ${new Date(fake.until * 1000).toLocaleTimeString()})` : "");
  }
  if (s.cabinC != null) {
    $("tempLabel").textContent = "Cabin";
    const c = Number(s.cabinC);
    setText("temp", `${c.toFixed(0)} °C`, c >= 50 ? "bad" : c >= 40 ? "warn" : null);
    $("tempSub").textContent = [s.rh != null ? `${s.rh} % RH` : "", boardText(s)].filter(Boolean).join(" · ");
  } else {
    $("tempLabel").textContent = "Board temp";
    setText("temp", s.boardC != null ? `${Number(s.boardC).toFixed(0)} °C` : "–", HEAT_CLS[s.heat]);
    $("tempSub").textContent = "no cabin sensor fitted" + (s.heat && s.heat !== "ok" ? ` · board ${s.heat}` : "");
  }
  if (s.battMv != null) {
    const v = s.battMv / 1000;
    setText("batt", `${v.toFixed(2)} V`, v > 3.7 ? "ok" : v > 3.5 ? "warn" : "bad");
    const crate = s.crate != null ? Number(s.crate) : null;
    $("battSub").textContent = [
      s.battPct != null ? `${Math.round(s.battPct)} %` : "",
      s.extPower ? (crate > 0.5 ? `charging +${crate.toFixed(1)} %/h` : "on external power") : crate != null && crate < -0.5 ? `${crate.toFixed(1)} %/h` : "",
    ].filter(Boolean).join(" · ");
  }
  if (s.net === "wifi") {
    const r = s.wifiRssi ?? -100;
    setText("signal", "Wi-Fi", r >= -70 ? "ok" : r >= -80 ? "warn" : "bad");
    $("signalSub").textContent = [s.wifiSsid, `${r} dBm`, `modem radio ${s.modemRadio || "?"}`].filter(Boolean).join(" · ");
  } else {
    const csq = s.csq ?? 99;
    setText("signal", csq === 99 ? "none" : `${csq}/31`, csq >= 15 && csq !== 99 ? "ok" : csq >= 8 && csq !== 99 ? "warn" : "bad");
    $("signalSub").textContent = [s.plmn, (s.band || "").replace("EUTRAN-", ""), s.rsrp ? `${s.rsrp} dBm` : ""].filter(Boolean).join(" · ");
  }
  statusPos = s.lat != null ? { ll: [s.lat, s.lon], src: s.posSrc === "parked" ? "parked" : "gps" } : null;
  if (s.lat != null && s.posSrc !== "parked") {
    const fresh = (s.fixAgeS ?? 9999) < 600;
    setText("gps", fresh ? "fix" : "stale", fresh ? "ok" : "warn");
    $("gpsSub").textContent = `${s.sats ?? "?"} sats · HDOP ${s.hdop ?? "?"} · fix ${s.fixAgeS ?? "?"} s old`;
  } else {
    setText("gps", "no fix", "warn");
    $("gpsSub").textContent = s.lat != null ? "map shows the saved parked spot" : "";
  }
  updateCar();
  if (s.dataKB != null) {
    $("data").textContent = s.dataKB >= 1024 ? `${(s.dataKB / 1024).toFixed(1)} MB` : `${s.dataKB} KB`;
  }
  $("dataSub").textContent = (s.wifiKB ? `+ ${s.wifiKB >= 1024 ? (s.wifiKB / 1024).toFixed(1) + " MB" : s.wifiKB + " KB"} on Wi-Fi · ` : "") +
    (s.dataSince ? `since ${new Date(s.dataSince * 1000).toLocaleDateString()}` : "since power-on");
  if (s.logLevel) $("logLevel").value = s.logLevel;
  renderSettings();
  renderOta();
}

// --- Settings ------------------------------------------------------------------
// Firmware 0.12+ keeps its settings in /config (it's the source of truth) and takes changes in a
// "config" command. Older firmware reported them in status and took one command per setting.
const IGN_FROM_OLD = { auto: "auto", driving: "on", parked: "off" };

function ignitionSetting() {
  return config?.ignition ?? IGN_FROM_OLD[status?.override] ?? "auto";
}

function cmdWaiting() {
  return lastCmd && !(lastAck && lastAck.seq === lastCmd.seq) ? lastCmd : null;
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
    : config ? `Settings revision ${config.rev}${config.ts ? `, confirmed ${ago(config.ts)}` : ""}.` : "";
}

function sendSetting(key, value) {
  if (!config) {  // firmware before 0.12
    const old = { intervalS: ["interval", value], ignition: ["mode", { on: "driving", off: "parked" }[value] ?? value], hotAlertC: ["hotalert", value] }[key];
    return sendCommand(old[0], { value: old[1] });
  }
  // Settings still waiting are merged in, so changing two before the next check-in sends both.
  sendCommand("config", { cfgRev: config.rev ?? 0, config: { ...pendingSettings(), [key]: value } });
}

function renderCmd() {
  renderSettings();
  if (!lastCmd) { $("cmdState").textContent = ""; return; }
  if (lastAck && lastAck.seq === lastCmd.seq) {
    $("cmdState").innerHTML = "";
    const span = document.createElement("span");
    span.className = lastAck.result.startsWith("refused") ? "warn" : "ok";
    span.textContent = `“${lastCmd.action}” → ${lastAck.result}`;
    const took = lastCmd.issuedAt && lastAck.ts ? `, took ${Math.max(0, Math.round((lastAck.ts - lastCmd.issuedAt) / 1000))} s` : "";
    $("cmdState").append(span, document.createTextNode(` (${ago(lastAck.ts)}${took}${lastAck.via ? ` via ${lastAck.via}` : ""})`));
  } else {
    $("cmdState").textContent = (isMoving(status?.mode) && status?.stream) || status?.live
      ? `“${lastCmd.action}” sent; waiting for the device…`
      : `“${lastCmd.action}” queued; the device picks it up at its next check-in.`;
  }
}

const ALERT_LABELS = {
  moved: "Car moved while parked", moved_gps: "Car moved (GPS)", lowbatt: "Device battery low",
  shutdown: "Device shut down (battery flat)", hot: "Cabin hot", board_hot: "Device overheating",
  moved_wifi: "Car moved (home Wi-Fi lost)", crashed: "Device crashed and restarted",
  ota_rolled_back: "Firmware update rolled back",
};

let otaManifest = null;
let otaStatus = null;
function renderOta() {
  const m = otaManifest;
  const running = status?.fw;
  const runLine = document.createElement("strong");
  runLine.textContent = `Running: ${running || "?"}${status?.fwSlot ? ` (${status.fwSlot})` : ""}`
    + (m && running ? (m.version === running ? ", up to date" : ", update available") : "");
  $("otaInfo").replaceChildren(runLine, document.createElement("br"), m
    ? `Published: ${m.version} (${Math.round(m.size / 1024)} KB${m.notes ? `, ${m.notes}` : ""})`
    : "Nothing published. Publish with firmware/tools/ota_publish.py.");
  $("otaBtn").disabled = !m || m.version === running;
  $("otaBtn").textContent = m && m.version !== running ? `Update to ${m.version}` : "Update firmware";
  const st = otaStatus?.state || status?.otaState;
  $("otaState").textContent = st && st !== "idle"
    ? `Update: ${st}${otaStatus?.ts ? ` (${ago(otaStatus.ts)})` : ""}` : "";
}

// Alert keys: "<epoch s>" or "<epoch s>_<n>". Newest first; same-second ones in order of n, last first.
function newestFirst([a], [b]) {
  const [as, an = "0"] = a.split("_"), [bs, bn = "0"] = b.split("_");
  return +bs - +as || +bn - +an;
}

function renderAlerts(items) {
  const ul = $("alerts");
  ul.replaceChildren();
  if (!items.length) {
    const li = document.createElement("li");
    li.className = "muted";
    li.textContent = "None in the last 7 days.";
    ul.append(li);
    return;
  }
  for (const [key, a] of items) {
    const li = document.createElement("li");
    const RESETS = { 4: "panic", 5: "interrupt watchdog", 6: "task watchdog", 7: "watchdog", 9: "brownout" };
    const detail = a.c == null ? ""
      : a.type === "crashed" ? `: ${RESETS[Math.round(a.c)] || `reset ${a.c}`}`
      : `: ${a.c} °C`;
    const label = (ALERT_LABELS[a.type] || a.type) + detail;
    li.textContent = `${label}, ${new Date(parseInt(key, 10) * 1000).toLocaleString()}`;
    if (a.lat != null) {
      const link = document.createElement("a");
      link.href = `https://www.openstreetmap.org/?mlat=${a.lat}&mlon=${a.lon}#map=17/${a.lat}/${a.lon}`;
      link.target = "_blank";
      link.rel = "noopener";
      link.textContent = " (map)";
      li.append(link);
    }
    ul.append(li);
  }
}

setInterval(renderLastSeen, 5000);

// --- Data --------------------------------------------------------------------
function listen(r, cb, onErr) {
  onValue(r, cb, onErr);
  listeners.push(r);
}

function startListening() {
  const denied = () => {
    $("app").hidden = true;
    $("noAccess").hidden = false;
  };
  listen(ref(db, `${carPath}/status`), (snap) => {
    $("noAccess").hidden = true;
    if ($("app").hidden) {
      $("app").hidden = false;
      map.invalidateSize();  // the map was laid out while hidden
    }
    status = snap.val();
    renderStatus();
  }, denied);
  listen(ref(db, `${carPath}/cmd`), (snap) => { lastCmd = snap.val(); renderCmd(); });
  listen(ref(db, `${carPath}/ack`), (snap) => { lastAck = snap.val(); renderCmd(); });
  listen(ref(db, `${carPath}/config`), (snap) => { config = snap.val(); renderStatus(); });
  listen(ref(db, `${carPath}/log`), (snap) => {
    const l = snap.val();
    $("logOut").hidden = !l;
    $("logMeta").textContent = l?.ts ? `Log from ${new Date(l.ts).toLocaleString()} (${l.reason}, ${l.fw}, level ${l.level}):` : "";
    if (l) {
      $("logOut").textContent = l.text || "(empty)";
      $("logOut").scrollTop = $("logOut").scrollHeight;
    }
  });
  listen(ref(db, `${carPath}/wifiscan`), (snap) => {
    const w = snap.val();
    $("wifiOut").hidden = !w;
    $("wifiMeta").textContent = w?.ts ? `Scan from ${new Date(w.ts).toLocaleString()}:` : "";
    if (w) {
      $("wifiOut").textContent = (w.nets || []).map((n) =>
        `${String(n.rssi).padStart(4)} dBm  ch ${String(n.ch).padStart(2)}  ${n.known ? "★ " : "  "}${n.ssid}`).join("\n") || "(no networks)";
    }
  });
  listen(ref(db, `${carPath}/otaStatus`), (snap) => { otaStatus = snap.val(); renderOta(); });
  listen(ref(db, `ota/${carId}/manifest`), (snap) => { otaManifest = snap.val(); renderOta(); }, () => {});
  listen(ref(db, `${carPath}/diag`), (snap) => {
    const d = snap.val();
    $("diagOut").hidden = !d;
    $("diagMeta").textContent = d?.ts ? `Diagnostics from ${new Date(d.ts).toLocaleString()}:` : "";
    if (d) $("diagOut").textContent = JSON.stringify(d, null, 2);
  });

  const since = String(Math.floor(Date.now() / 1000) - 24 * 3600);
  listen(query(ref(db, `${carPath}/history`), orderByKey(), startAt(since)), (snap) => {
    const pts = [];
    snap.forEach((c) => {
      const v = c.val();
      pts.push({
        t: parseInt(c.key, 10), lat: v.lat ?? null, lon: v.lon ?? null, mode: v.mode,
        battMv: v.battMv ?? null, battRestMv: v.battRestMv ?? null, battPct: v.battPct ?? null, cabinC: v.cabinC ?? null,
        kmh: v.kmh ?? null, awakeS: v.awakeS ?? null, est: !!v.est, stale: !!v.stale,
      });
    });
    setHistory(pts);
  });

  const weekAgo = String(Math.floor(Date.now() / 1000) - 7 * 24 * 3600);
  listen(query(ref(db, `${carPath}/alerts`), orderByKey(), startAt(weekAgo)), (snap) => {
    const items = [];
    snap.forEach((c) => { items.push([c.key, c.val()]); });
    // Keys are epoch seconds, with "_1" etc. added when two alerts share a second. Firebase sorts
    // those text keys after every number (and past startAt), so sort and filter by the number.
    const since = +weekAgo;
    renderAlerts(items.filter(([k]) => parseInt(k, 10) >= since).sort(newestFirst));
  });
}

function stopListening() {
  listeners.forEach((r) => off(r));
  listeners = [];
}

// The device runs one command per check-in while parked; a new one replaces any still waiting.
// (Settings merge instead; see sendSetting.)
async function sendCommand(action, extra = {}) {
  const w = cmdWaiting();
  if (w && !(w.action === "config" && action === "config") &&
      !confirm(`“${w.action}” hasn't reached the device yet. Replace it with “${action}”?`)) return;
  // seq must keep rising even if this phone's clock is behind the device's last command.
  const seq = Math.max(Date.now(), (lastCmd?.seq ?? 0) + 1, (lastAck?.seq ?? 0) + 1);
  const cmd = { seq, action, issuedAt: serverTimestamp(), ...extra };
  try {
    await set(ref(db, `${carPath}/cmd`), cmd);
  } catch (e) {
    $("cmdState").textContent = `Couldn't queue command: ${e.message}`;
  }
}

$("allTrips").onclick = () => selectTrip(null);
$("tripCsv").onclick = downloadTripCsv;
$("ping").onclick = () => sendCommand("ping");
$("locate").onclick = () => sendCommand("locate");
$("setInterval").onclick = () => sendSetting("intervalS", Number($("interval").value));
$("setMode").onclick = () => sendSetting("ignition", $("modeSel").value);
$("setHotAlert").onclick = () => sendSetting("hotAlertC", Number($("hotAlert").value));
$("diagBtn").onclick = () => sendCommand("diag");
$("rebootBtn").onclick = () => confirm("Reboot the device at its next check-in?") && sendCommand("reboot");
$("fakeMoveBtn").onclick = () => sendCommand("fakemove");
$("resetDataBtn").onclick = () => confirm("Reset the data-used counter to zero?") && sendCommand("resetdata");
$("setFakeBatt").onclick = () => sendCommand("fakebatt", { value: Number($("fakeBatt").value) });
$("setFakeBoard").onclick = () => sendCommand("fakeboard", { value: Number($("fakeBoard").value) });
$("logBtn").onclick = () => sendCommand("log");
$("setLogLevel").onclick = () => sendCommand("loglevel", { value: $("logLevel").value });
$("crashBtn").onclick = () => confirm("Crash the device on purpose?") && sendCommand("crash");
$("debugOn").onclick = () => sendCommand("debug", { value: "on" });
$("debugOff").onclick = () => sendCommand("debug", { value: "off" });

// Debug mode (firmware 0.11+): the test tools only work while it's on; it ends by itself after 60 min.
function renderDebug() {
  const until = status?.debugUntil ? status.debugUntil * 1000 : 0;
  const on = until > Date.now();
  $("debugState").textContent = on
    ? `Debug mode on until ${new Date(until).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit" })}. Test tools are enabled and the log is detailed.`
    : "Debug mode is off. Turn it on to use the test tools; it switches itself off after 60 minutes.";
  if (on && status?.live) {
    $("debugState").textContent += " Live: the device stays awake on Wi-Fi between check-ins, so commands arrive within seconds.";
  } else if (on && status?.liveWhy) {
    $("debugState").textContent += ` Not live (${status.liveWhy})` +
      (status.extPower ? "; check-ins are faster while on external power." : ". Live needs external power, battery over 90 % and Wi-Fi.");
  }
  $("debugState").className = on ? "warn" : "muted";
  $("debugOn").hidden = on;
  $("debugOff").hidden = !on;
  for (const id of ["fakeMoveBtn", "setFakeBatt", "setFakeBoard", "crashBtn"]) $(id).disabled = !on;
}
$("wifiScanBtn").onclick = () => sendCommand("wifiscan");
$("otaBtn").onclick = () => {
  const m = otaManifest;
  if (!m) return;
  const cell = $("otaCell").checked;
  const cost = Math.round(m.size * 4 / 3 / 1024) + 20;
  const msg = cell
    ? `Update to ${m.version}? If the device isn't on Wi-Fi this uses about ${cost} KB of mobile data.`
    : `Update to ${m.version}? The device installs it at its next check-in on Wi-Fi.`;
  if (confirm(msg)) sendCommand("ota", { value: m.version, cell });
};

// --- Auth --------------------------------------------------------------------
$("signIn").onclick = () => signInWithPopup(auth, new GoogleAuthProvider()).catch((e) => alert(e.message));
$("signOut").onclick = () => signOut(auth);
document.querySelectorAll(".carId").forEach((el) => (el.textContent = carId));
$("carName").textContent = carId;

onAuthStateChanged(auth, (user) => {
  stopListening();
  $("signedOut").hidden = !!user;
  $("signOut").hidden = !user;
  $("who").textContent = user ? user.email : "";
  $("app").hidden = true;
  $("noAccess").hidden = true;
  if (user) {
    $("myUid").textContent = user.uid;
    startListening();
  }
});
