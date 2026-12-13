// Debug page: debug mode, diagnostics, test tools, log, Wi-Fi scan, firmware update.
import { ref } from "https://www.gstatic.com/firebasejs/10.14.1/firebase-database.js";
import {
  db, carId, carPath, $, ago, listen, watchCommands, sendCommand, renderCmdState,
  initAuth, onStatus, renderFakeBanner,
} from "./common.js";

let status = null;
let otaManifest = null;
let otaStatus = null;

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

function showBlock(prefix, meta, text) {
  $(`${prefix}Out`).hidden = text == null;
  $(`${prefix}Meta`).textContent = meta;
  if (text != null) {
    $(`${prefix}Out`).textContent = text;
    $(`${prefix}Out`).scrollTop = $(`${prefix}Out`).scrollHeight;
  }
}

function start() {
  onStatus((s) => {
    status = s;
    renderFakeBanner(s);
    renderDebug();
    renderOta();
    renderCmdState(s);
    if (s?.logLevel) $("logLevel").value = s.logLevel;
  });
  watchCommands(() => renderCmdState(status));
  listen(ref(db, `${carPath}/log`), (snap) => {
    const l = snap.val();
    showBlock("log", l?.ts ? `Log from ${new Date(l.ts).toLocaleString()} (${l.reason}, ${l.fw}, level ${l.level}):` : "",
      l ? l.text || "(empty)" : null);
  });
  listen(ref(db, `${carPath}/wifiscan`), (snap) => {
    const w = snap.val();
    showBlock("wifi", w?.ts ? `Scan from ${new Date(w.ts).toLocaleString()}:` : "", w
      ? (w.nets || []).map((n) => `${String(n.rssi).padStart(4)} dBm  ch ${String(n.ch).padStart(2)}  ${n.known ? "★ " : "  "}${n.ssid}`).join("\n") || "(no networks)"
      : null);
  });
  listen(ref(db, `${carPath}/diag`), (snap) => {
    const d = snap.val();
    showBlock("diag", d?.ts ? `Diagnostics from ${new Date(d.ts).toLocaleString()}:` : "", d ? JSON.stringify(d, null, 2) : null);
  });
  listen(ref(db, `${carPath}/otaStatus`), (snap) => { otaStatus = snap.val(); renderOta(); });
  listen(ref(db, `ota/${carId}/manifest`), (snap) => { otaManifest = snap.val(); renderOta(); }, () => {});
}

$("diagBtn").onclick = () => sendCommand("diag");
$("rebootBtn").onclick = () => confirm("Reboot the device at its next check-in?") && sendCommand("reboot");
$("resetDataBtn").onclick = () => confirm("Reset the data-used counter to zero?") && sendCommand("resetdata");
$("fakeMoveBtn").onclick = () => sendCommand("fakemove");
$("setFakeBatt").onclick = () => sendCommand("fakebatt", { value: Number($("fakeBatt").value) });
$("setFakeBoard").onclick = () => sendCommand("fakeboard", { value: Number($("fakeBoard").value) });
$("logBtn").onclick = () => sendCommand("log");
$("setLogLevel").onclick = () => sendCommand("loglevel", { value: $("logLevel").value });
$("crashBtn").onclick = () => confirm("Crash the device on purpose?") && sendCommand("crash");
$("debugOn").onclick = () => sendCommand("debug", { value: "on" });
$("debugOff").onclick = () => sendCommand("debug", { value: "off" });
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

setInterval(renderDebug, 30000);
initAuth(start);
