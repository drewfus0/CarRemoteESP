// Shared by index.html and debug.html: Firebase, sign-in, listeners and commands.
import { initializeApp } from "https://www.gstatic.com/firebasejs/10.14.1/firebase-app.js";
import {
  getAuth, GoogleAuthProvider, signInWithPopup, signOut, onAuthStateChanged,
} from "https://www.gstatic.com/firebasejs/10.14.1/firebase-auth.js";
import {
  getDatabase, ref, onValue, set, serverTimestamp, off,
} from "https://www.gstatic.com/firebasejs/10.14.1/firebase-database.js";
import { firebaseConfig, carId } from "./config.js";

export const app = initializeApp(firebaseConfig);
export const auth = getAuth(app);
export const db = getDatabase(app);
export { carId };
export const carPath = `cars/${carId}`;
export const $ = (id) => document.getElementById(id);

export function ago(ms) {
  const s = Math.max(0, Math.round((Date.now() - ms) / 1000));
  if (s < 90) return `${s} s ago`;
  if (s < 5400) return `${Math.round(s / 60)} min ago`;
  if (s < 172800) return `${Math.round(s / 3600)} h ago`;
  return `${Math.round(s / 86400)} days ago`;
}

export function setText(id, text, cls) {
  const el = $(id);
  el.textContent = text;
  el.className = el.className.replace(/\b(ok|warn|bad)\b/g, "").trim();
  if (cls) el.classList.add(cls);
}

export const isMoving = (m) => m === "moving" || m === "driving" || m === "moved";

// --- Listeners ----------------------------------------------------------------
let listeners = [];
export function listen(r, cb, onErr) {
  onValue(r, cb, onErr);
  listeners.push(r);
}
export function stopListening() {
  listeners.forEach((r) => off(r));
  listeners = [];
}

// --- Commands -----------------------------------------------------------------
// One command slot (/cmd); the device answers in /ack with the same seq.
export const cmds = { last: null, ack: null };

export function watchCommands(onChange) {
  listen(ref(db, `${carPath}/cmd`), (snap) => { cmds.last = snap.val(); onChange(); });
  listen(ref(db, `${carPath}/ack`), (snap) => { cmds.ack = snap.val(); onChange(); });
}

export function cmdWaiting() {
  const { last, ack } = cmds;
  return last && !(ack && ack.seq === last.seq) ? last : null;
}

// The device runs one command per check-in while parked; a new one replaces any still waiting
// (settings merge instead, in app.js).
export async function sendCommand(action, extra = {}) {
  const w = cmdWaiting();
  if (w && !(w.action === "config" && action === "config") &&
      !confirm(`“${w.action}” hasn't reached the device yet. Replace it with “${action}”?`)) return;
  // seq must keep rising even if this phone's clock is behind, and across owner accounts:
  // every page reads the last cmd/ack before writing.
  const seq = Math.max(Date.now(), (cmds.last?.seq ?? 0) + 1, (cmds.ack?.seq ?? 0) + 1);
  const cmd = { seq, action, issuedAt: serverTimestamp(), by: auth.currentUser?.uid ?? null, ...extra };
  try {
    await set(ref(db, `${carPath}/cmd`), cmd);
  } catch (e) {
    const el = $("cmdState");
    if (el) el.textContent = `Couldn't queue command: ${e.message}`;
  }
}

// "ping → pong (2 min ago, took 8 s via stream)" or "queued…", into #cmdState.
export function renderCmdState(status) {
  const out = $("cmdState");
  if (!out) return;
  const { last, ack } = cmds;
  if (!last) { out.textContent = ""; return; }
  if (ack && ack.seq === last.seq) {
    out.replaceChildren();
    const span = document.createElement("span");
    span.className = String(ack.result).startsWith("refused") ? "warn" : "ok";
    span.textContent = `“${last.action}” → ${ack.result}`;
    const took = last.issuedAt && ack.ts ? `, took ${Math.max(0, Math.round((ack.ts - last.issuedAt) / 1000))} s` : "";
    out.append(span, document.createTextNode(` (${ago(ack.ts)}${took}${ack.via ? ` via ${ack.via}` : ""})`));
  } else {
    out.textContent = (isMoving(status?.mode) && status?.stream) || status?.live
      ? `“${last.action}” sent; waiting for the device…`
      : `“${last.action}” queued; the device picks it up at its next check-in.`;
  }
}

// --- Sign-in ------------------------------------------------------------------
// Expects #signIn, #signOut, #who, #signedOut, #noAccess, #app, #myUid (and optional .carId).
export function initAuth(onUser) {
  $("signIn").onclick = () => signInWithPopup(auth, new GoogleAuthProvider()).catch((e) => alert(e.message));
  $("signOut").onclick = () => signOut(auth);
  document.querySelectorAll(".carId").forEach((el) => (el.textContent = carId));
  onAuthStateChanged(auth, (user) => {
    stopListening();
    $("signedOut").hidden = !!user;
    $("signOut").hidden = !user;
    $("who").textContent = user ? user.email : "";
    $("app").hidden = true;
    $("noAccess").hidden = true;
    if (user) {
      $("myUid").textContent = user.uid;
      onUser(user);
    }
  });
}

// Shows the page once status is readable, or the "no access" card if the rules refuse.
export function onStatus(cb, onShown) {
  listen(ref(db, `${carPath}/status`), (snap) => {
    $("noAccess").hidden = true;
    if ($("app").hidden) {
      $("app").hidden = false;
      onShown?.();
    }
    cb(snap.val());
  }, () => {
    $("app").hidden = true;
    $("noAccess").hidden = false;
  });
}

// Red banner while the device runs with fake test values.
export function renderFakeBanner(s) {
  const fake = s?.fake;
  const el = $("fakeBanner");
  if (!el) return;
  el.hidden = !fake;
  if (!fake) return;
  const parts = [];
  if (fake.battMv != null) parts.push(`battery ${fake.battMv} mV`);
  if (fake.boardC != null) parts.push(`board ${fake.boardC} °C`);
  el.textContent = `TEST VALUES ACTIVE: ${parts.join(", ")}` +
    (fake.until ? ` (until ${new Date(fake.until * 1000).toLocaleTimeString()})` : "");
}

export const ALERT_LABELS = {
  moved: "Car moved while parked", moved_gps: "Car moved (GPS)", lowbatt: "Device battery low",
  shutdown: "Device shut down (battery flat)", hot: "Cabin hot", board_hot: "Device overheating",
  moved_wifi: "Car moved (home Wi-Fi lost)", crashed: "Device crashed and restarted",
  ota_rolled_back: "Firmware update rolled back", badsig: "Command with a bad signature",
};
const RESETS = { 4: "panic", 5: "interrupt watchdog", 6: "task watchdog", 7: "watchdog", 9: "brownout" };
export function alertText(a) {
  const detail = a.c == null ? ""
    : a.type === "crashed" ? `: ${RESETS[Math.round(a.c)] || `reset ${a.c}`}`
    : `: ${a.c} °C`;
  return (ALERT_LABELS[a.type] || a.type) + detail;
}

// Alert keys: "<epoch s>" or "<epoch s>_<n>". Newest first; same-second ones in order of n, last first.
export function newestFirst([a], [b]) {
  const [as, an = "0"] = a.split("_"), [bs, bn = "0"] = b.split("_");
  return +bs - +as || +bn - +an;
}

// Installable page: register the service worker (also used to show notifications on Android).
export const swReady = "serviceWorker" in navigator
  ? navigator.serviceWorker.register("sw.js").then(() => navigator.serviceWorker.ready).catch(() => null)
  : Promise.resolve(null);
