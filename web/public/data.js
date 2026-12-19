// Data explorer: shows every part of the Realtime Database the owner can read, with each field
// labelled and explained. Read-only. Field meanings come from the firmware (main.cpp) and app.js.
import { initializeApp } from "https://www.gstatic.com/firebasejs/10.14.1/firebase-app.js";
import {
  getAuth, GoogleAuthProvider, signInWithPopup, signOut, onAuthStateChanged,
} from "https://www.gstatic.com/firebasejs/10.14.1/firebase-auth.js";
import {
  getDatabase, ref, onValue, query, orderByKey, startAt, endAt, limitToFirst, limitToLast, off,
} from "https://www.gstatic.com/firebasejs/10.14.1/firebase-database.js";
import { firebaseConfig, carId } from "./config.js";
import { FIELDS, fmtField } from "./fields.js";

const app = initializeApp(firebaseConfig);
const auth = getAuth(app);
const db = getDatabase(app);
const $ = (id) => document.getElementById(id);
const carPath = `cars/${carId}`;
let listeners = [];

// --- Small helpers -------------------------------------------------------------
function el(tag, attrs = {}, ...kids) {
  const e = document.createElement(tag);
  for (const [k, v] of Object.entries(attrs)) {
    if (v == null) continue;
    if (k === "class") e.className = v;
    else if (k === "text") e.textContent = v;
    else e.setAttribute(k, v);
  }
  for (const k of kids.flat()) if (k != null) e.append(k instanceof Node ? k : String(k));
  return e;
}

function ago(ms) {
  const s = Math.round((Date.now() - ms) / 1000);
  const fut = s < 0, a = Math.abs(s);
  const txt = a < 90 ? `${a} s` : a < 5400 ? `${Math.round(a / 60)} min` : a < 172800 ? `${Math.round(a / 3600)} h` : `${Math.round(a / 86400)} days`;
  return fut ? `in ${txt}` : `${txt} ago`;
}
const dateTime = (ms) => new Date(ms).toLocaleString([], { dateStyle: "medium", timeStyle: "medium" });
const clock = (ms) => new Date(ms).toLocaleTimeString([], { hour: "2-digit", minute: "2-digit", second: "2-digit" });
const num = (v) => (typeof v === "number" ? v : Number(v));

function duration(s) {
  s = Math.round(num(s));
  if (s < 90) return `${s} s`;
  if (s < 5400) return `${Math.round(s / 60)} min`;
  const h = Math.floor(s / 3600), m = Math.round((s % 3600) / 60);
  return h < 48 ? `${h} h${m ? ` ${m} min` : ""}` : `${(s / 86400).toFixed(1)} days`;
}

function mapLink(lat, lon, text) {
  return el("a", { href: `https://www.openstreetmap.org/?mlat=${lat}&mlon=${lon}#map=17/${lat}/${lon}`, target: "_blank", rel: "noopener" },
    text ?? `${num(lat).toFixed(5)}, ${num(lon).toFixed(5)}`);
}

// --- Value formatters: (value, wholeObject) -> string | Node -------------------
const RESET_REASONS = {
  0: "unknown", 1: "power switched on", 2: "reset pin", 3: "software restart", 4: "crash (panic)",
  5: "interrupt watchdog", 6: "task watchdog", 7: "other watchdog", 8: "woke from deep sleep (normal)",
  9: "brownout (supply voltage dipped)", 10: "SDIO",
};
const MODE_TEXT = {
  moving: "Moving: awake, GPS on, reporting every minute", parked: "Parked: asleep between check-ins",
  shutdown: "Shut down: battery flat, radio off", driving: "Driving (old firmware)", moved: "Moved while parked (old firmware)",
  parked_recent: "Just parked (old firmware)", low_batt: "Low battery (old firmware)",
};
const ALERT_TEXT = {
  moved: "Car moved while parked (motion sensor)", moved_gps: "Car moved while parked (GPS)", lowbatt: "Device battery low",
  shutdown: "Device shut down (battery flat)", hot: "Cabin hot", board_hot: "Device overheating",
  moved_wifi: "Car moved (home Wi-Fi lost)", crashed: "Device crashed and restarted",
  ota_rolled_back: "Firmware update rolled back", badsig: "Command with a bad signature",
};

const f = {
  text: (v) => String(v),
  ms: (v) => (v ? `${dateTime(num(v))} (${ago(num(v))})` : "never"),
  epoch: (v) => (num(v) > 1 ? `${dateTime(num(v) * 1000)} (${ago(num(v) * 1000)})` : "never / not set"),
  dur: (v) => duration(v),
  bool: (v) => (v ? "Yes" : "No"),
  mv: (v) => `${(num(v) / 1000).toFixed(3)} V`,
  pct: (v) => `${Math.round(num(v))} %`,
  c: (v) => `${num(v).toFixed(1)} °C`,
  dbm: (v) => `${v} dBm`,
  kb: (v) => (num(v) >= 1024 ? `${(num(v) / 1024).toFixed(2)} MB` : `${v} KB`),
  bytes: (v) => (num(v) >= 1048576 ? `${(num(v) / 1048576).toFixed(2)} MB` : `${(num(v) / 1024).toFixed(1)} KB`),
  m: (v) => `${v} m`,
  kmh: (v) => `${num(v).toFixed(0)} km/h`,
  reset: (v) => `${RESET_REASONS[v] ?? "unknown"} (${v})`,
  mode: (v) => MODE_TEXT[v] ?? String(v),
  lat: (v, o) => (o.lon != null ? mapLink(v, o.lon) : String(v)),
  csq: (v) => (num(v) === 99 ? "no signal / unknown (99)" : `${v} of 31 (${num(v) >= 20 ? "excellent" : num(v) >= 15 ? "good" : num(v) >= 10 ? "fair" : "poor"})`),
  rssi: (v) => `${v} dBm (${num(v) >= -60 ? "excellent" : num(v) >= -70 ? "good" : num(v) >= -80 ? "fair" : "poor"})`,
  heat: (v) => ({ ok: "OK", hot: "Hot: check-ins slowed down", critical: "Critical: device stays asleep to cool down" }[v] ?? v),
  ignition: (v) => ({ auto: "Auto: follows the ignition wire", on: "Forced on: always treated as driving", off: "Forced off: always treated as parked" }[v] ?? v),
  hotAlert: (v) => (num(v) ? `${v} °C` : "Off"),
  seq: (v) => (num(v) > 1e12 ? `${v} (${dateTime(num(v))})` : String(v)),
  hdop: (v) => `${v} (${num(v) <= 1.5 ? "very accurate" : num(v) <= 3 ? "good" : num(v) <= 6 ? "fair" : "poor"})`,
  sha: (v) => el("code", {}, String(v)),
};

// A field: [key, label, formatter, meaning, options]. options.sub = nested field list.
const STATUS_GROUPS = [
  ["The latest report", [
    ["ts", "Reported at", f.ms, "When this report reached the database (server clock)."],
    ["mode", "State", f.mode, "What the device is doing: moving, parked or shut down."],
    ["reason", "Why", f.text, "Why it's in that state: normal, just parked, low battery, board hot, movement, ignition…"],
    ["ign", "Ignition on", f.bool, "Whether the car's ignition (or the forced setting) says the engine is on."],
    ["intervalS", "Next report due after", f.dur, "How long until the next check-in in the current state."],
    ["awakeS", "Awake for", f.dur, "How long the device had been awake when it sent this report."],
    ["wakes", "Wake-ups since power-on", f.text, "Counts every wake from sleep since the battery was connected."],
    ["histQueued", "History points queued", f.text, "Track points still waiting on the device to upload."],
    ["debugUntil", "Debug mode until", f.epoch, "While on, test tools work and the log is detailed."],
    ["live", "Live (stays awake)", f.bool, "In debug mode on external power and Wi-Fi the device stays awake so commands arrive in seconds."],
    ["liveWhy", "Why not live", f.text, "The reason live mode isn't running."],
    ["fakeWake", "Test wake", f.bool, "This wake was caused by a fake 'moved' test."],
    ["fake", "Test values active", null, "Fake readings set from the Debug tools. They expire on their own.", { sub: [
      ["battMv", "Fake battery", f.mv, "Pretend battery voltage."],
      ["boardC", "Fake board temperature", f.c, "Pretend board temperature."],
      ["until", "Expire at", f.epoch, "When the fake values stop."],
    ] }],
  ]],
  ["Location", [
    ["lat", "Position", f.lat, "Latitude, longitude. Click to open the map."],
    ["lon", "Longitude", f.text, "East–west coordinate (shown with the position above)."],
    ["posSrc", "Position source", (v) => (v === "parked" ? "Saved parked spot (no GPS fix since restart)" : "GPS"), "Where the position came from."],
    ["fixAgeS", "GPS fix age", f.dur, "How old the GPS position was when reported."],
    ["sats", "Satellites", f.text, "Satellites used for the fix. 4 is the minimum, 8+ is good."],
    ["hdop", "Accuracy (HDOP)", f.hdop, "Horizontal dilution of precision: lower is more accurate."],
    ["speedKmh", "Speed", f.kmh, "Speed from GPS."],
    ["moveM", "Distance from parked spot", f.m, "How far the GPS says the car is from where it parked. A large value triggers a 'moved' alert."],
    ["gnssRestarts", "GPS restarts", f.text, "Times the GPS was restarted because it stopped giving fixes."],
    ["lastFix", "Last real position", null, "The last measured position (firmware 0.26+). Only a GPS fix, or being on home Wi-Fi at the parked spot, changes it.", { sub: [
      ["lat", "Position", f.lat, "Latitude, longitude. Click to open the map."],
      ["lon", "Longitude", f.text, "East–west coordinate (shown with the position above)."],
      ["ts", "Measured", f.epoch, "When this position was measured."],
      ["source", "Source", (v) => (v === "home-wifi" ? "On home Wi-Fi (parked spot)" : v === "gnss" ? "GPS fix" : String(v)), "How the position is known."],
      ["sats", "Satellites", f.text, "Satellites used for the fix (GPS only)."],
      ["hdop", "Accuracy (HDOP)", f.hdop, "Lower is more accurate (GPS only)."],
    ] }],
    ["tac", "Cell area code (TAC)", f.text, "LTE tracking area of the serving cell, on cellular check-ins (0.26+). With the cell ID it gives a rough position (~1–5 km)."],
    ["cellId", "Cell ID", f.text, "Serving cell tower ID, on cellular check-ins (0.26+)."],
  ]],
  ["Battery and power", [
    ["battMv", "Device battery", f.mv, "The tracker's own 18650 cell. Full ≈ 4.2 V, low < 3.55 V, shuts down < 3.35 V."],
    ["battPct", "Battery charge", f.pct, "Charge level from the fuel gauge."],
    ["extPower", "External power", f.bool, "Whether the device is plugged in (USB / car supply)."],
    ["crate", "Charge rate", (v) => `${num(v) > 0 ? "+" : ""}${v} %/hour`, "Positive = charging, negative = draining."],
  ]],
  ["Temperature", [
    ["cabinC", "Cabin temperature", f.c, "From the cabin sensor, if one is fitted."],
    ["rh", "Cabin humidity", f.pct, "Relative humidity from the cabin sensor."],
    ["boardC", "Board temperature", f.c, "The processor's own temperature. Hot ≥ 60 °C, critical ≥ 70 °C."],
    ["heat", "Heat state", f.heat, "Whether the device is protecting itself from heat."],
  ]],
  ["Connection", [
    ["net", "Connected by", (v) => (v === "wifi" ? "Wi-Fi" : "Mobile network (4G)"), "Which link sent this report."],
    ["wifiSsid", "Wi-Fi network", f.text, "Name of the Wi-Fi network used."],
    ["wifiRssi", "Wi-Fi signal", f.rssi, "Wi-Fi signal strength."],
    ["csq", "Mobile signal", f.csq, "Signal quality reported by the modem (0–31)."],
    ["rsrp", "Mobile signal power", f.dbm, "Received 4G signal power. Above −90 dBm is good, below −110 dBm is weak."],
    ["plmn", "Mobile network", f.text, "The operator code (country + network)."],
    ["band", "4G band", f.text, "The frequency band in use."],
    ["modemRadio", "Modem radio", f.text, "on, off (radio off while on Wi-Fi) or power off (modem unpowered to save battery)."],
    ["modemPwr", "Modem power control", (v) => ({ gpio: "On demand (GPIO21)", dip: "Always on (4G DIP switch)" }[v] ?? v), "How the modem gets power."],
    ["wakeModem", "Modem state at wake", f.text, "Modem settings found when the device woke (for battery-drain debugging)."],
    ["stream", "Live command link", f.bool, "While moving, a held-open connection lets commands arrive within seconds."],
    ["tlsOpens", "Secure connections opened", f.text, "Each costs a few KB of data; counts since the data counter was reset."],
    ["dataKB", "Mobile data used (est.)", f.kb, "Estimated mobile data since the counter was reset."],
    ["wifiKB", "Wi-Fi data used", f.kb, "Data sent over Wi-Fi (free) in the same period."],
    ["dataSince", "Data counted since", f.epoch, "When the data counter was last reset."],
  ]],
  ["Device", [
    ["fw", "Firmware version", f.text, "The software running on the device."],
    ["fwSlot", "Firmware slot", f.text, "Which of the two flash slots is running (updates go to the other one)."],
    ["otaState", "Update state", f.text, "Progress of a firmware update, if any."],
    ["logLevel", "Log detail", f.text, "info (normal) or debug (detailed)."],
    ["reset", "Last restart cause", f.reset, "Why the processor last started. 'Woke from deep sleep' is normal."],
    ["heap", "Free memory", f.bytes, "Free RAM. Only sent in debug/live mode."],
    ["motionSensor", "Motion sensor fitted", f.bool, "Detects the car being moved or bumped while parked."],
    ["cabinSensor", "Cabin sensor", (v) => (v ? String(v) : "None"), "Type of cabin temperature sensor, if any."],
    ["override", "Mode override (old firmware)", f.text, "Before firmware 0.12 the ignition setting was reported here."],
    ["parkedIntervalS", "Parked interval (old firmware)", f.dur, "Before 0.12 the check-in setting was reported here."],
    ["hotAlertC", "Heat alert (old firmware)", f.hotAlert, "Before 0.12 the heat alert setting was reported here."],
  ]],
];

const CONFIG_FIELDS = [
  ["intervalS", "Parked check-in every", f.dur, "How often the device wakes to report while parked."],
  ["ignition", "Ignition", f.ignition, "Whether to follow the ignition wire or force driving/parked."],
  ["hotAlertC", "Cabin heat alert at", f.hotAlert, "Send an alert when the cabin gets this hot. 0 = off."],
  ["rev", "Settings revision", f.text, "Goes up by one each time the settings change."],
  ["fw", "Confirmed by firmware", f.text, "Firmware version that wrote these settings."],
  ["ts", "Confirmed at", f.ms, "When the device last confirmed its settings."],
];

const CMD_FIELDS = [
  ["action", "Command", f.text, "What was asked: ping, locate, config, diag, log, reboot, ota, debug…"],
  ["issuedAt", "Sent at", f.ms, "When the website queued it."],
  ["by", "Sent by", f.text, "UID of the owner account that sent it."],
  ["seq", "Sequence number", f.seq, "Always increases; the device ignores a command it has already run."],
  ["value", "Value", f.text, "The command's setting, if it has one."],
  ["cell", "Allow mobile data", f.bool, "For firmware updates: allowed to download over 4G."],
  ["cfgRev", "Based on settings revision", f.text, "The settings revision the website saw when it sent this."],
  ["config", "Settings to change", null, "Only the settings being changed.", { sub: CONFIG_FIELDS }],
  ["exp", "Expires", f.epoch, "Signed commands (Phase 4) stop working after this."],
  ["sig", "Signature", f.sha, "Signed commands (Phase 4)."],
];

const UI_FIELDS = [
  ["cellName", "Cell", f.text, "Name of the fitted 18650, for reference."],
  ["cellMah", "Cell capacity", (v) => `${v} mAh`, "Used to turn the battery drain from %/h into mA."],
  ["keepDays", "Keep history", (v) => (Number(v) ? `${v} days` : "forever"), "History older than this is deleted when the main page opens. 0 = keep forever."],
];

const ACK_FIELDS = [
  ["action", "Command", f.text, "The command the device ran."],
  ["result", "Result", f.text, "What the device said back."],
  ["ts", "Answered at", f.ms, "When the device reported the result."],
  ["via", "Received by", (v) => (v === "stream" ? "Live link (within seconds)" : "Check-in (polled)"), "How the command reached the device."],
  ["seq", "Sequence number", f.seq, "Matches the command it answers."],
];

const DIAG_FIELDS = [
  ["ts", "Taken at", f.ms, "When the diagnostics were uploaded."],
  ["fw", "Firmware", f.text, ""],
  ["built", "Built", f.text, "When the firmware was compiled."],
  ["reset", "Last restart cause", f.reset, ""],
  ["uptimeS", "Awake for", f.dur, "Time since this wake."],
  ["wakes", "Wake-ups since power-on", f.text, ""],
  ["heap", "Free memory", f.bytes, ""],
  ["psram", "Free PSRAM", f.bytes, "Extra external RAM."],
  ["mode", "State", f.mode, ""],
  ["override", "Ignition override", f.text, "auto, driving or parked."],
  ["parkedIntervalS", "Parked check-in every", f.dur, ""],
  ["hotAlertC", "Cabin heat alert at", f.hotAlert, ""],
  ["cfgRev", "Settings revision", f.text, ""],
  ["heat", "Heat state", f.heat, ""],
  ["wakeBoardC", "Board temp at wake", f.c, ""],
  ["liveBoardC", "Board temp now", f.c, "Higher than at wake because the radio has been working."],
  ["cmdseq", "Last command run", f.seq, ""],
  ["net", "Connected by", (v) => (v === "wifi" ? "Wi-Fi" : "Mobile network"), ""],
  ["wifiConfigured", "Wi-Fi set up", f.bool, "Whether any Wi-Fi networks are configured."],
  ["wifiSsid", "Wi-Fi network", f.text, ""],
  ["wifiRssi", "Wi-Fi signal", f.rssi, ""],
  ["wifiLastHome", "Last check-in was at home", f.bool, "Losing home Wi-Fi while parked can mean the car was moved."],
  ["modemPwr", "Modem power control", (v) => ({ gpio: "On demand (GPIO21)", dip: "Always on (DIP switch)" }[v] ?? v), ""],
  ["modemRadio", "Modem radio", f.text, ""],
  ["modem", "Modem", f.text, "Present only if the modem didn't answer."],
  ["modemRev", "Modem firmware", f.text, "AT+CGMR"],
  ["iccid", "SIM card number (ICCID)", f.text, "AT+CICCID"],
  ["cpsi", "Cell details", f.text, "AT+CPSI?: system, operator, cell ID, band, signal values."],
  ["pdp", "Data connection (APN)", f.text, "AT+CGDCONT?"],
  ["ip", "IP address", f.text, "AT+CGPADDR"],
  ["cereg", "Network registration", f.text, "AT+CEREG?: 1 = home network, 5 = roaming."],
  ["psm", "Power-saving mode", f.text, "AT+CPSMS?"],
  ["cfun", "Radio function", f.text, "AT+CFUN?: 1 = full, 0/4 = radio off."],
  ["csclk", "Modem sleep allowed", f.text, "AT+CSCLK?"],
  ["gnssPwr", "GPS power", f.text, "AT+CGNSSPWR?"],
  ["wakeModem", "Modem state at wake", f.text, ""],
  ["csq", "Mobile signal", f.csq, ""],
  ["rsrp", "Mobile signal power", f.dbm, ""],
  ["fwSlot", "Firmware slot", f.text, ""],
  ["otaState", "Update state", f.text, ""],
  ["otaPendingVerify", "Update awaiting confirmation", f.bool, "A new firmware rolls back unless it confirms it works."],
  ["logBytes", "Log size", f.bytes, ""],
  ["logLevel", "Log detail", f.text, ""],
  ["sensors", "Sensors", null, "What the device found fitted.", { sub: [
    ["gauge", "Battery fuel gauge", f.bool, ""],
    ["cabin", "Cabin sensor", (v) => (v ? String(v) : "None"), ""],
    ["motion", "Motion sensor", f.bool, ""],
    ["battMv", "Battery", f.mv, ""],
    ["battPct", "Battery charge", f.pct, ""],
  ] }],
  ["trip", "Trip memory", null, "State kept through sleep and power cuts.", { sub: [
    ["anchorSet", "Parked spot saved", f.bool, "Where the car was parked, to detect it being moved."],
    ["anchorLat", "Parked spot", f.lat, "", { lonKey: "anchorLon" }],
    ["anchorLon", "Parked longitude", f.text, ""],
    ["moveM", "Distance from parked spot", f.m, ""],
    ["movedUntil", "Moved state until", f.epoch, ""],
    ["lastMovedAlert", "Last 'moved' alert", f.epoch, ""],
    ["ignOff", "Ignition switched off", f.epoch, ""],
    ["cabinHot", "Cabin-hot alert sent", f.bool, ""],
    ["saved", "Saved to flash", f.epoch, ""],
  ] }],
  ["counters", "Data counters", null, "", { sub: [
    ["dataKB", "Mobile data (est.)", f.kb, ""],
    ["wifiKB", "Wi-Fi data", f.kb, ""],
    ["since", "Counting since", f.epoch, ""],
    ["savedAt", "Saved to flash", f.epoch, ""],
  ] }],
];

const LOG_FIELDS = [
  ["ts", "Uploaded at", f.ms, ""],
  ["reason", "Why it was sent", f.text, "e.g. requested from the website, or after a crash."],
  ["fw", "Firmware", f.text, ""],
  ["level", "Detail", f.text, "info or debug."],
  ["wakes", "Wake-ups since power-on", f.text, ""],
  ["reset", "Last restart cause", f.reset, ""],
  ["text", "Log text", null, "Shown below."],
];

const OTA_STATUS_FIELDS = [
  ["state", "Update state", f.text, "idle, downloading, verifying, installed, rolled back…"],
  ["fw", "Running firmware", f.text, ""],
  ["slot", "Firmware slot", f.text, ""],
  ["ts", "Reported at", f.ms, ""],
];

const MANIFEST_FIELDS = [
  ["version", "Version", f.text, "The firmware offered for update."],
  ["notes", "Notes", f.text, "What changed."],
  ["publishedAt", "Published", f.ms, "When ota_publish.py uploaded it."],
  ["size", "Size", f.bytes, "Size of the firmware image."],
  ["chunks", "Pieces", f.text, "The image is stored as this many base64 pieces under ota/…/chunks."],
  ["chunkSize", "Piece size", f.bytes, ""],
  ["sha256", "Checksum (SHA-256)", f.sha, "The device checks the download against this before installing."],
];

// --- Field-table renderer -------------------------------------------------------
function fieldTable(obj, fields, skip = new Set()) {
  const body = el("tbody");
  const known = new Set();
  for (const [key, label, fmt, help, opts = {}] of fields) {
    known.add(key);
    if (skip.has(key) || !(key in obj)) continue;
    // Longitude is shown as part of the position link.
    if (key === "lon" && fmt === f.text && "lat" in obj) continue;
    if (key === "anchorLon" && "anchorLat" in obj) continue;
    const v = obj[key];
    let shown;
    if (opts.sub && v && typeof v === "object") shown = fieldTable(v, opts.sub);
    else if (opts.lonKey) shown = mapLink(v, obj[opts.lonKey]);
    else if (v === null) shown = "(empty)";
    else if (fmt) shown = fmt(v, obj);
    else shown = typeof v === "object" ? el("code", {}, JSON.stringify(v)) : String(v);
    body.append(row(label, key, shown, help));
  }
  // Anything the firmware writes that this page doesn't know about yet.
  for (const [key, v] of Object.entries(obj)) {
    if (known.has(key) || skip.has(key)) continue;
    const tr = row(key, key, typeof v === "object" ? el("code", {}, JSON.stringify(v)) : String(v), "Not described on this page yet.");
    tr.className = "unknown";
    body.append(tr);
  }
  return el("table", { class: "fields" }, body);
}

function row(label, key, value, help) {
  return el("tr", {},
    el("td", { class: "k" }, label, label !== key ? el("code", {}, key) : null),
    el("td", { class: "v" }, value),
    el("td", { class: "h" }, help || ""));
}

function raw(val) {
  return el("details", { class: "raw" }, el("summary", {}, "Raw data (JSON)"), el("pre", {}, JSON.stringify(val, null, 2)));
}

const empty = (msg) => el("p", { class: "empty" }, msg);

// --- Sections ---------------------------------------------------------------------
// Each: id, title, path, intro, render(val) -> Node, summary(val) -> string for the overview.
const SECTIONS = [
  {
    id: "status", title: "Current status", path: `${carPath}/status`,
    intro: "The device's latest report, overwritten at every check-in. The main page's tiles come from here.",
    render(v) {
      if (!v) return empty("The device hasn't reported yet.");
      const known = new Set(STATUS_GROUPS.flatMap(([, fs]) => fs.map((x) => x[0])));
      const frag = el("div");
      for (const [title, fields] of STATUS_GROUPS) {
        if (!fields.some(([k]) => k in v)) continue;
        frag.append(el("h3", {}, title), fieldTable(Object.fromEntries(fields.filter(([k]) => k in v).map(([k]) => [k, v[k]])), fields));
      }
      const extra = Object.fromEntries(Object.entries(v).filter(([k]) => !known.has(k)));
      if (Object.keys(extra).length) frag.append(el("h3", {}, "Other"), fieldTable(extra, []));
      return frag;
    },
    summary: (v) => (v?.ts ? `Last report ${ago(v.ts)}, ${v.mode ?? "?"}` : "No report yet"),
  },
  {
    id: "config", title: "Settings", path: `${carPath}/config`,
    intro: "The device's settings, as it confirmed them. Change them on the main page; the device writes this back once it has applied them.",
    render: (v) => (v ? fieldTable(v, CONFIG_FIELDS) : empty("Not written yet (firmware before 0.12).")),
    summary: (v) => (v ? `Revision ${v.rev}, check-in every ${duration(v.intervalS ?? 0)}` : "Not written yet"),
  },
  {
    id: "ui", title: "Page settings", path: `${carPath}/ui`,
    intro: "Settings for the website, shared by all owner accounts. The device doesn't read them. Change them on the main page under Settings.",
    render: (v) => (v ? fieldTable(v, UI_FIELDS) : empty("Not set yet: the page uses a 2000 mAh cell and keeps history forever.")),
    summary: (v) => (v ? `${v.cellMah ?? 2000} mAh cell, keep history ${Number(v.keepDays) ? `${v.keepDays} days` : "forever"}` : "Defaults"),
  },
  {
    id: "cmd", title: "Last command sent", path: `${carPath}/cmd`,
    intro: "The most recent command from the website. Only one is kept; a new command replaces it.",
    render: (v) => (v ? fieldTable(v, CMD_FIELDS) : empty("No command has been sent.")),
    summary: (v) => (v ? `“${v.action}”${v.issuedAt ? ` ${ago(v.issuedAt)}` : ""}` : "None"),
  },
  {
    id: "ack", title: "Last command result", path: `${carPath}/ack`,
    intro: "The device's answer to the last command it ran. If its sequence number matches the command above, the command has been done.",
    render: (v) => (v ? fieldTable(v, ACK_FIELDS) : empty("The device hasn't answered a command yet.")),
    summary: (v) => (v ? `“${v.action ?? "?"}” → ${v.result}` : "None"),
  },
  { id: "history", title: "Track history", path: `${carPath}/history`, custom: true },
  { id: "alerts", title: "Alerts", path: `${carPath}/alerts`, custom: true },
  {
    id: "diag", title: "Diagnostics", path: `${carPath}/diag`,
    intro: "A detailed snapshot the device uploads when you press Diagnostics (main page → Debug). Mostly for troubleshooting the modem and battery.",
    render: (v) => (v ? fieldTable(v, DIAG_FIELDS) : empty("No diagnostics requested yet.")),
    summary: (v) => (v?.ts ? `Taken ${ago(v.ts)}` : "None"),
  },
  {
    id: "log", title: "Device log", path: `${carPath}/log`,
    intro: "The device's recent log messages, uploaded on request (main page → Debug → Get log) or after a crash. Each upload replaces the previous one.",
    render(v) {
      if (!v) return empty("No log uploaded yet.");
      return el("div", {}, fieldTable(v, LOG_FIELDS, new Set(["text"])), el("pre", {}, v.text || "(empty)"));
    },
    summary: (v) => (v?.ts ? `Uploaded ${ago(v.ts)} (${v.reason ?? "?"})` : "None"),
  },
  {
    id: "wifiscan", title: "Wi-Fi scan", path: `${carPath}/wifiscan`,
    intro: "Wi-Fi networks the device could see at its last scan (main page → Debug → Scan Wi-Fi). ★ = a network it knows the password for.",
    render(v) {
      if (!v) return empty("No scan yet.");
      const nets = Array.isArray(v.nets) ? v.nets : Object.values(v.nets || {});
      const body = el("tbody");
      for (const n of nets) {
        body.append(el("tr", {},
          el("td", {}, `${n.known ? "★ " : ""}${n.ssid}`), el("td", {}, f.rssi(n.rssi)), el("td", {}, String(n.ch))));
      }
      return el("div", {}, el("p", { class: "muted" }, `Scanned ${f.ms(v.ts)}: ${nets.length} networks.`),
        nets.length ? el("div", { class: "grid-wrap" }, el("table", { class: "grid" },
          el("thead", {}, el("tr", {}, el("th", {}, "Network"), el("th", {}, "Signal"), el("th", {}, "Channel"))), body)) : null);
    },
    summary: (v) => (v?.ts ? `${(v.nets || []).length} networks, ${ago(v.ts)}` : "None"),
  },
  {
    id: "otaStatus", title: "Firmware update progress", path: `${carPath}/otaStatus`,
    intro: "The device's progress through its last firmware update.",
    render: (v) => (v ? fieldTable(v, OTA_STATUS_FIELDS) : empty("No update has run.")),
    summary: (v) => (v ? `${v.state} (${v.fw})` : "None"),
  },
  {
    id: "ota", title: "Published firmware", path: `ota/${carId}/manifest`,
    intro: "The firmware waiting for the device to download, put there by firmware/tools/ota_publish.py. The image itself sits next to it as base64 pieces (ota/…/chunks), which aren't shown here.",
    render: (v) => (v ? fieldTable(v, MANIFEST_FIELDS) : empty("Nothing published.")),
    summary: (v) => (v ? `${v.version}, ${f.bytes(v.size)}` : "Nothing published"),
  },
];

// --- History -------------------------------------------------------------------------
// One point per report: every minute while moving, every check-in while parked. Keys are Unix
// seconds, so a day is a key range. Loaded a day at a time to keep it light on mobile data.
const HIST_COLS = [
  ["mode", "State", (v) => el("span", { class: `pill ${v === "moving" || v === "driving" || v === "moved" ? "moving" : v === "shutdown" ? "shutdown" : ""}` }, v)],
  ["lat", "Position", (v, o) => mapLink(v, o.lon)],
  // Numeric values: labels and formats from fields.js (shared with the graph page).
  ...FIELDS.filter((x) => !x.derived).map((x) => [x.key, x.short, (v) => fmtField(x.key, v)]),
];
const HIST_KNOWN = new Set(["mode", "lat", "lon", "est", "stale", "fix", ...FIELDS.map((x) => x.key)]);
let histDay = startOfDay(new Date());
let histRef = null;
const histRange = { first: null, last: null };

function startOfDay(d) { const x = new Date(d); x.setHours(0, 0, 0, 0); return x; }
const dayKey = (d) => `${d.getFullYear()}-${String(d.getMonth() + 1).padStart(2, "0")}-${String(d.getDate()).padStart(2, "0")}`;

function buildHistorySection(card) {
  const picker = el("input", { type: "date", id: "histDate" });
  const prev = el("button", {}, "◀ Day before");
  const next = el("button", {}, "Day after ▶");
  const today = el("button", {}, "Today");
  card.append(
    el("p", { class: "intro" }, "Every report the device has logged: one point a minute while moving, one per check-in while parked. " +
      "Kept until the main page deletes it (Settings, Keep history; forever unless set). The main page's trips are built from these points. Pick a day to see its points."),
    el("p", { class: "muted", id: "histRange" }, ""),
    el("div", { class: "row" }, prev, picker, next, today),
    el("div", { class: "chips", id: "histSummary" }),
    el("div", { id: "histTable" }),
    el("p", { class: "muted", style: "margin:8px 0 0;font-size:13px" },
      "Notes: “saved parked spot” = no fresh GPS fix, the position is where it parked. “GPS lost” = the last fix repeated; the car may have moved since. " +
      "Battery is the tracker's own cell, not the car's battery."));
  prev.onclick = () => setHistDay(new Date(histDay.getTime() - 86400000));
  next.onclick = () => setHistDay(new Date(histDay.getTime() + 86400000));
  today.onclick = () => setHistDay(new Date());
  picker.onchange = () => picker.value && setHistDay(new Date(`${picker.value}T00:00`));

  const h = ref(db, `${carPath}/history`);
  listen(query(h, orderByKey(), limitToFirst(1)), (s) => { s.forEach((c) => { histRange.first = +c.key; }); renderHistRange(); });
  listen(query(h, orderByKey(), limitToLast(1)), (s) => { s.forEach((c) => { histRange.last = +c.key; }); renderHistRange(); overviewSet("history", histRange.last ? `Latest point ${ago(histRange.last * 1000)}` : "Empty"); });
  setHistDay(histDay);
}

function renderHistRange() {
  const { first, last } = histRange;
  $("histRange").textContent = first && last
    ? `Points from ${new Date(first * 1000).toLocaleDateString([], { dateStyle: "medium" })} to ${dateTime(last * 1000)}.`
    : "No points stored yet.";
}

function setHistDay(d) {
  histDay = startOfDay(d);
  $("histDate").value = dayKey(histDay);
  if (histRef) { off(histRef); listeners = listeners.filter((r) => r !== histRef); }
  const from = Math.floor(histDay.getTime() / 1000);
  const to = Math.floor(new Date(histDay.getTime() + 86400000 * 1.5).setHours(0, 0, 0, 0) / 1000) - 1;  // DST-safe end of day
  histRef = query(ref(db, `${carPath}/history`), orderByKey(), startAt(String(from)), endAt(String(to)));
  $("histTable").replaceChildren(empty("Loading…"));
  listen(histRef, (snap) => {
    const pts = [];
    snap.forEach((c) => { pts.push([+c.key, c.val()]); });
    renderHistDay(pts);
  });
}

function renderHistDay(pts) {
  const sum = $("histSummary");
  sum.replaceChildren();
  if (!pts.length) { $("histTable").replaceChildren(empty("No points on this day.")); return; }
  const modes = {};
  pts.forEach(([, v]) => { modes[v.mode] = (modes[v.mode] || 0) + 1; });
  const batt = pts.map(([, v]) => v.battMv).filter((x) => x != null);
  const cabin = pts.map(([, v]) => v.cabinC).filter((x) => x != null).map(Number);
  const top = pts.map(([, v]) => v.kmh).filter((x) => x != null);
  sum.append(...[el("span", { class: "chip" }, `${pts.length} points`),
    ...Object.entries(modes).map(([m, n]) => el("span", { class: "chip" }, `${m}: ${n}`)),
    batt.length ? el("span", { class: "chip" }, `Battery ${f.mv(Math.max(...batt))} → ${f.mv(batt[batt.length - 1])}`) : null,
    cabin.length ? el("span", { class: "chip" }, `Cabin ${Math.min(...cabin).toFixed(0)}–${Math.max(...cabin).toFixed(0)} °C`) : null,
    top.length ? el("span", { class: "chip" }, `Top speed ${Math.max(...top)} km/h`) : null].filter(Boolean));

  const extraKeys = [...new Set(pts.flatMap(([, v]) => Object.keys(v)).filter((k) => !HIST_KNOWN.has(k)))];
  const head = el("tr", {}, el("th", {}, "Date"), el("th", {}, "Time"), ...HIST_COLS.map(([k, l]) => el("th", {}, l)), el("th", {}, "Note"),
    ...extraKeys.map((k) => el("th", {}, k, el("small", {}, "not described"))));
  const body = el("tbody");
  for (const [t, v] of [...pts].reverse()) {
    const note = v.stale ? "GPS lost: last fix repeated" : v.est ? "saved parked spot"
      : v.fix === "failed" ? "GPS tried, no fix" : v.fix === "skipped" ? "no GPS this check-in" : v.lat == null ? "no position" : "";
    body.append(el("tr", {}, el("td", {}, new Date(t * 1000).toLocaleDateString([], { dateStyle: "medium" })), el("td", {}, clock(t * 1000)),
      ...HIST_COLS.map(([k, , fmt]) => el("td", {}, v[k] == null ? "" : fmt(v[k], v))),
      el("td", { class: v.stale ? "warn" : "muted" }, note),
      ...extraKeys.map((k) => el("td", {}, v[k] == null ? "" : JSON.stringify(v[k])))));
  }
  $("histTable").replaceChildren(
    el("p", { class: "muted", style: "margin:8px 0 0" }, "Newest first."),
    el("div", { class: "grid-wrap" }, el("table", { class: "grid" }, el("thead", {}, head), body)));
}

// --- Alerts ------------------------------------------------------------------------------
const RESET_SHORT = { 4: "panic", 5: "interrupt watchdog", 6: "task watchdog", 7: "watchdog", 9: "brownout" };
function renderAlerts(card, snapVal) {
  const box = card.querySelector(".body");
  // Keys are "<epoch s>", or "<epoch s>_<n>" when two alerts share a second: sort by the number.
  const secs = (k) => parseInt(k, 10), nth = (k) => +(k.split("_")[1] || 0);
  const items = Object.entries(snapVal || {}).sort(([a], [b]) => secs(b) - secs(a) || nth(b) - nth(a));
  overviewSet("alerts", items.length ? `${items.length} stored, latest ${ago(secs(items[0][0]) * 1000)}` : "None");
  if (!items.length) { box.replaceChildren(empty("No alerts stored.")); return; }
  const counts = {};
  items.forEach(([, a]) => { counts[a.type] = (counts[a.type] || 0) + 1; });
  const body = el("tbody");
  for (const [k, a] of items) {
    const detail = a.c == null ? "" : a.type === "crashed" ? (RESET_SHORT[Math.round(a.c)] || `reset ${a.c}`) : `${a.c} °C`;
    body.append(el("tr", {},
      el("td", {}, dateTime(secs(k) * 1000)),
      el("td", {}, ALERT_TEXT[a.type] || a.type),
      el("td", {}, detail),
      el("td", {}, a.lat != null ? mapLink(a.lat, a.lon, "map") : ""),
      el("td", {}, Object.keys(a).filter((x) => !["type", "c", "lat", "lon"].includes(x)).map((x) => `${x}: ${JSON.stringify(a[x])}`).join(", "))));
  }
  box.replaceChildren(
    el("div", { class: "chips" }, ...Object.entries(counts).map(([t, n]) => el("span", { class: "chip" }, `${ALERT_TEXT[t] || t}: ${n}`))),
    el("div", { class: "grid-wrap" }, el("table", { class: "grid" },
      el("thead", {}, el("tr", {}, el("th", {}, "When"), el("th", {}, "What happened"), el("th", {}, "Detail"), el("th", {}, "Where"), el("th", {}, "Other"))),
      body)));
}

// --- Page --------------------------------------------------------------------------------
function listen(r, cb, onErr) {
  onValue(r, cb, onErr);
  listeners.push(r);
}

function overviewSet(id, text) {
  const cell = document.querySelector(`#overview tr[data-id="${id}"] td.v`);
  if (cell) cell.textContent = text;
}

const SECTION_HELP = {
  history: "Every position/battery report, kept as set in the main page's Settings.",
  alerts: "Things the device warned about: moved, low battery, heat, crashes.",
};

function build() {
  const sections = $("sections");
  const toc = $("toc");
  const ov = $("overview").querySelector("tbody");
  sections.replaceChildren(); toc.replaceChildren(); ov.replaceChildren();
  toc.append(el("div", { class: "toc-title" }, "Sections"), el("a", { href: "#top", "data-id": "top" }, "Overview"));
  for (const s of SECTIONS) {
    toc.append(el("a", { href: `#${s.id}`, "data-id": s.id }, s.title));
    const tr = el("tr", { "data-id": s.id },
      el("td", { class: "k" }, el("a", { href: `#${s.id}` }, s.title), el("code", {}, s.path)),
      el("td", { class: "v" }, "Loading…"),
      el("td", { class: "h" }, SECTION_HELP[s.id] || s.intro.split(". ")[0] + "."));
    ov.append(tr);
    const card = el("section", { class: "card", id: s.id },
      el("div", { class: "head" }, el("h2", {}, s.title), el("span", { class: "path" }, s.path)));
    sections.append(card);
    if (s.id === "history") { buildHistorySection(card); continue; }
    const body = el("div", { class: "body" }, empty("Loading…"));
    if (s.id === "alerts") {
      card.append(el("p", { class: "intro" }, "Every alert the device has raised, newest first. The main page lists only the last 7 days."), body);
      listen(ref(db, s.path), (snap) => renderAlerts(card, snap.val()), (e) => body.replaceChildren(empty(`Can't read: ${e.message}`)));
      continue;
    }
    card.append(el("p", { class: "intro" }, s.intro), body);
    listen(ref(db, s.path), (snap) => {
      const v = snap.val();
      body.replaceChildren(s.render(v), v ? raw(v) : "");
      overviewSet(s.id, s.summary(v));
      if (s.id === "status") { $("noAccess").hidden = true; $("app").hidden = false; }
    }, (e) => {
      if (s.id === "status") { $("app").hidden = true; $("noAccess").hidden = false; }
      body.replaceChildren(empty(`Can't read: ${e.message}`));
    });
  }
}

// --- Sidebar: highlight the section being read -----------------------------------------
// The current section is the last one whose top has scrolled past a line near the top of the
// window (below the sticky strip on phones). At the very bottom, the last section wins.
function updateToc() {
  const links = [...document.querySelectorAll("#toc a[data-id]")];
  if (!links.length || $("app").hidden) return;
  const line = window.innerWidth <= 860 ? 90 : 40;
  let cur = links[0].dataset.id;
  for (const a of links) {
    const sec = document.getElementById(a.dataset.id);
    if (sec && sec.getBoundingClientRect().top <= line) cur = a.dataset.id;
  }
  if (window.innerHeight + window.scrollY >= document.documentElement.scrollHeight - 2) cur = links[links.length - 1].dataset.id;
  for (const a of links) {
    const on = a.dataset.id === cur;
    if (on === a.classList.contains("active")) continue;
    a.classList.toggle("active", on);
    if (on) {
      // Keep the highlighted link visible inside the sidebar / strip without moving the page.
      const toc = $("toc");
      const r = a.getBoundingClientRect(), t = toc.getBoundingClientRect();
      if (r.left < t.left || r.right > t.right) toc.scrollLeft += r.left - t.left - 24;
      if (r.top < t.top || r.bottom > t.bottom) toc.scrollTop += r.top - t.top - 24;
    }
  }
}
let tocQueued = false;
const queueToc = () => { if (!tocQueued) { tocQueued = true; requestAnimationFrame(() => { tocQueued = false; updateToc(); }); } };
window.addEventListener("scroll", queueToc, { passive: true });
window.addEventListener("resize", queueToc);
// Sections change height as data arrives, which moves the boundaries without a scroll.
new ResizeObserver(queueToc).observe(document.body);

function stopListening() {
  listeners.forEach((r) => off(r));
  listeners = [];
  histRef = null;
}

$("signIn").onclick = () => signInWithPopup(auth, new GoogleAuthProvider()).catch((e) => alert(e.message));
$("signOut").onclick = () => signOut(auth);

onAuthStateChanged(auth, (user) => {
  stopListening();
  $("signedOut").hidden = !!user;
  $("signOut").hidden = !user;
  $("who").textContent = user ? user.email : "";
  $("app").hidden = true;
  $("noAccess").hidden = true;
  if (user) {
    $("myUid").textContent = user.uid;
    build();
  }
});
