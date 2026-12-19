// Phase 2.5 firmware: power modes with deep sleep, cabin/motion sensors, a command stream while
// driving or moving, heat protection, state kept through power loss, and debug commands.
// Lock/unlock are refused until Phase 4 (signed commands).
//
// Life cycle: every wake from deep sleep runs setup() from the top. Parked modes do one check-in
// (report + command poll) and go back to sleep. Awake modes (DRIVING, MOVED) continue in loop().

#include <Arduino.h>
#include <ArduinoJson.h>
#include <Board.h>
#include <Modem.h>
#include <Preferences.h>
#include <TlsClient.h>
#include <driver/rtc_io.h>
#include <esp_sleep.h>
#include <esp_task_wdt.h>
#include <sys/time.h>

#include "config.h"
#include "firebase.h"
#include "log.h"
#include "ota.h"
#include "sensors.h"
#include "status_led.h"
#include "stream.h"
#include "wifi_link.h"

static AtPort at;
static Modem modem(at);
static TlsClient tls(at, 0);        // requests over cellular
static TlsClient streamTls(at, 1);  // command stream (cellular only)
static WifiHttps wifiHttps;         // requests over Wi-Fi (parked check-ins, OTA)
static Preferences prefs;
static FirebaseClient fb(tls, prefs);
static CellStreamLink cellStreamLink(streamTls);
static WifiStreamLink wifiStreamLink(wifiHttps);
static CommandStream stream(cellStreamLink, fb);
static Sensors sensors;

static const String CAR_PATH = String("/cars/") + CAR_ID;

// Three states. Moving: awake, GPS on, reporting every minute (ignition on, or the car moved
// without it). Parked: deep sleep between check-ins; the interval depends on the reason (just
// parked, low battery, hot board). Shutdown: battery flat, radio off.
enum class Mode : uint8_t { Moving, Parked, Shutdown };
// The page's mode setting overrides the ignition input: Driving = treat as on, Parked = as off.
enum class Override : uint8_t { Auto, Driving, Parked };
enum class Heat : uint8_t { Ok, Hot, Critical };

static const char* modeName(Mode m) {
  static const char* names[] = {"moving", "parked", "shutdown"};
  return names[(int)m];
}
static const char* overrideName(Override o) {
  static const char* names[] = {"auto", "driving", "parked"};
  return names[(int)o];
}
static const char* heatName(Heat h) {
  static const char* names[] = {"ok", "hot", "critical"};
  return names[(int)h];
}
static bool isAwakeMode(Mode m) { return m == Mode::Moving; }

// Trip state that must survive power loss (A2). Mirrored to flash only when it changes.
struct Trip {
  uint32_t savedEpoch;
  uint32_t movedUntilEpoch;
  uint32_t lastMovedAlertEpoch;
  uint32_t ignOffEpoch;
  double anchorLat, anchorLon;
  bool anchorSet;
  bool cabinHot;  // cabin heat alert sent; re-arms when it cools
};
// Data counters, saved to flash at most hourly.
struct Counters {
  uint32_t bytes;       // cellular HTTP payload bytes from previous wakes
  uint32_t opens;       // cellular TLS handshakes from previous wakes
  uint32_t sinceEpoch;  // when counting started (0 = unknown)
  uint32_t wifiBytes;   // Wi-Fi payload bytes (not charged)
};

// State kept through deep sleep (cleared on power loss). Plain data only: RTC variables with
// constructors would be re-initialised on every wake.
// One history point, kept while reports fail so a weak-signal stretch doesn't leave a gap in
// the trip. 24 bytes, so the buffer fits easily in RTC memory (survives deep sleep).
struct HistPoint {
  uint32_t t;
  int32_t latE6, lonE6;
  uint16_t battMv;    // 0 = none
  int16_t cabinC10;   // cabin temperature x10; only with HP_CABIN
  uint8_t mode;
  uint8_t flags;
  uint8_t battPct;    // fuel gauge %, 255 = none
  uint8_t speedKmh;   // GPS speed of a fresh fix (capped at 254)
  uint16_t awakeS;    // seconds awake this run when the point was taken
  uint16_t battRestMv;  // battery voltage used for mode decisions (see decisionMv), 0 = none
};
// HP_POS: a new fix was taken for this point (0.26: never a repeated or estimated position).
// HP_GPSFAIL: no new fix, but GPS was on this run (else the row says the fix was skipped).
// HP_FAILED: taken on a check-in that couldn't reach the server (0.20), sent later.
enum : uint8_t { HP_POS = 1, HP_GPSFAIL = 2, HP_CABIN = 4, HP_FAILED = 16 };

// The last real position (0.26, P1), kept in flash too so a power-on still knows it.
struct LastFix {
  int32_t latE6, lonE6;
  uint32_t ts;     // epoch; 0 = none
  uint16_t hdop10; // GPS only
  uint8_t sats;    // GPS only
  uint8_t source;  // LF_*
};
enum : uint8_t { LF_NONE, LF_GNSS, LF_HOME };

struct RtcState {
  uint32_t magic;
  uint32_t wakes;
  uint32_t lastFixEpoch;  // 0 = no fix yet, 1 = fix taken before the clock was set
  double lat, lon;
  float hdop, speedKmh;
  int32_t sats;
  float moveM;  // distance of the latest good fix from the anchor
  uint8_t lastMode;
  uint8_t heat;
  bool lowBattAlerted;
  bool battLow;        // below LOW_BATT_MV (with hysteresis): parked check-ins hourly
  uint32_t debugUntil; // debug mode (test commands, debug log) active until this epoch
  bool fixRequested;
  bool restoredUnchecked;  // trip restored from flash; check its age once the clock is known
  Trip trip, tripSaved;
  Counters counters;
  uint32_t countersSavedEpoch;
  // Debug fake values (A5): active while now < *Until.
  int32_t fakeBattMv;
  uint32_t fakeBattUntil;
  float fakeBoardC;
  uint32_t fakeBoardUntil;
  bool modemRadioOff;  // CFUN=0 (on Wi-Fi, critical heat or shutdown)
  uint8_t modemPwr;    // how the modem is powered (MP_*), found once per cold boot
  uint32_t sleepUntilEpoch;  // when the current deep sleep was due to end (0 = unknown)
  uint8_t failStreak;  // parked check-ins failed in a row
  bool anchorFixTried; // one GPS attempt at home to learn the parked spot after a restart
  HistPoint hist[HIST_BUF];  // unsent history points, oldest at histHead
  uint8_t histHead, histCount;
  uint8_t fakeWake;  // set before a live (fake sleep) restart: why it "woke" (FakeWake)
  bool cfgUnsent;  // /config in the database is out of date: send it with the next write
  // Ack of the latest command, not yet written (goes out with the next report or ack write).
  struct {
    bool pending;
    bool viaStream;
    uint64_t seq;
    char action[16];
    char result[96];
  } ack;
  // 0.25: kept through a brownout reset, which keeps RTC memory but loses the clock.
  uint32_t clockEpoch;   // the clock at this run's start and at modem power-on
  uint8_t movedPending;  // a moved alert queued but not sent yet (MOVED_* below)
  // 0.26: position model (P1-P3)
  LastFix lastFix, lastFixSaved;
  uint32_t histFixEpoch;  // the fix last put on a history row (each fix goes on one row only)
  uint32_t nextGpsEpoch;  // parked: next GPS attempt due (0 = now)
  uint8_t gpsFails;       // parked GPS attempts failed in a row (log and diag only)
};
static_assert(HIST_BUF <= 255, "histHead/histCount are uint8_t");
// NOINIT: kept through software restarts too (live mode, reboot, OTA), not only deep sleep.
// RTC_DATA_ATTR would be reloaded from the image on every restart. Power-on: garbage, caught by
// the magic check. After a crash it is reset anyway (setup), in case it caused the crash.
RTC_NOINIT_ATTR static RtcState rtc;
static constexpr uint32_t RTC_MAGIC = 0xCA7C0DF0;  // bump when RtcState changes (0.26)
static constexpr uint32_t TRIP_VERSION = 1;

static Mode mode = Mode::Parked;
static Override override_ = Override::Auto;
static uint32_t parkedIntervalS = DEFAULT_PARKED_INTERVAL_S;
static float hotAlertC = HOT_ALERT_DEFAULT_C;
static uint32_t lastReportMs = 0;
static uint32_t consecutiveFailures = 0;
static uint32_t fixMs = 0;  // millis() of a fix taken before the clock was set
static float wakeBoardC = NAN;  // chip temperature at wake, before the modem warms it
static bool networkUp = false;
static bool gnssOn = false;
// Every change of gnssOn goes through here, so the PPK2 GNSS marker (D6) follows it.
static void setGnssFlag(bool on) {
  gnssOn = on;
  statusled::mark(statusled::Mark::Gnss, on);
}
static uint32_t gnssOnMs = 0;     // millis() when GNSS was last switched on
static uint32_t lastFixMs = 0;    // millis() of the latest fresh fix (this run)
static uint16_t gnssRestarts = 0; // GPS watchdog restarts this run
static uint16_t modemReboots = 0; // modem restarts we didn't ask for, this run
static uint32_t gnssFirstOnMs = 0;  // millis() when GNSS was first switched on this run
static uint16_t ttffS = 0;          // time to this run's first fix, from gnssFirstOnMs (0 = none yet)
static uint16_t agpsAtS = 0;        // A-GPS answered this long after GPS first came on (0.24)
static uint8_t agpsState = 0;       // A-GPS this run: 0 not tried, 1 ok, 2 failed
static bool agpsUnsupported = false;  // the modem answered ERROR: don't ask again this boot
static uint32_t agpsSinceMs = 0;    // a fix after this makes A-GPS unnecessary (last modem restart)
static uint32_t modemOnMs = 0;    // millis() when GPIO21 last powered the modem
static int restMv = 0;            // battery mV for mode decisions (see decisionMv)
static bool modemReady = false;  // UART open and modem answering
static String wakeModemState;     // modem CFUN/GNSS/CSCLK as found at wake (power hunt)
static uint32_t cfgRev = 0;        // settings revision; 0 = none saved on this device yet
static bool cfgChecked = false;   // looked in /config for settings to restore (this boot)
static bool rebootPending = false;
static bool crashPending = false;
static bool diagPending = false;
static bool logPending = false;       // upload the log after the current command/report
static const char* logReason = "request";
static bool wifiScanPending = false;
static bool onWifi = false;           // fb is using Wi-Fi for this check-in
static bool fakeWoke = false;         // this run started from a live (fake sleep) restart
static bool onHomeWifiNow = false;    // parked check-in connected to home Wi-Fi (0.26)

// Alerts waiting to be sent with the next report.
struct Alert {
  const char* type;
  float value;
};
static Alert alerts[4];
static int alertCount = 0;

static void addAlert(const char* type, float value = NAN) {
  for (int i = 0; i < alertCount; i++)
    if (!strcmp(alerts[i].type, type)) return;
  if (alertCount < 4) alerts[alertCount++] = {type, value};
}
static bool alertQueued(const char* type) {
  for (int i = 0; i < alertCount; i++)
    if (!strcmp(alerts[i].type, type)) return true;
  return false;
}

static void led(Led state) { statusled::set(state); }

static bool ignitionOn() { return digitalRead(PIN_IGN_SENSE) == LOW; }
// Ignition as the mode logic sees it, after the page's override.
static bool ignitionEffective() {
  return override_ == Override::Driving || (override_ == Override::Auto && ignitionOn());
}

// ---------------------------------------------------------------------------
// Debug mode and fake values (A5)

static bool debugActive() {
  uint32_t now = nowEpoch();
  return rtc.debugUntil && now && now < rtc.debugUntil;
}
static bool fakeBattActive() { return rtc.fakeBattUntil && nowEpoch() < rtc.fakeBattUntil; }
static bool fakeBoardActive() { return rtc.fakeBoardUntil && nowEpoch() < rtc.fakeBoardUntil; }

static void endDebug() {
  rtc.debugUntil = 0;
  rtc.fakeBattUntil = 0;
  rtc.fakeBoardUntil = 0;
  logSetDebug(false);
}

static void expireFakes() {
  uint32_t now = nowEpoch();
  if (rtc.fakeBattUntil && now >= rtc.fakeBattUntil) rtc.fakeBattUntil = 0;
  if (rtc.fakeBoardUntil && now >= rtc.fakeBoardUntil) rtc.fakeBoardUntil = 0;
  if (rtc.debugUntil && now >= rtc.debugUntil) {
    LOG("[debug] debug mode timed out\n");
    endDebug();
  }
}

static bool readBattery(int& mv, float& pct) {
  bool ok = sensors.readBattery(mv, pct);
  if (fakeBattActive()) {
    mv = rtc.fakeBattMv;
    pct = constrain((mv - 3300) / 9.0f, 0.0f, 100.0f);  // rough, for display only
    return true;
  }
  return ok;
}

static int batteryMv() {
  int mv;
  float pct;
  return readBattery(mv, pct) ? mv : 0;
}

static float boardC(bool live) {
  if (fakeBoardActive()) return rtc.fakeBoardC;
  return live || isnan(wakeBoardC) ? temperatureRead() : wakeBoardC;
}

// ---------------------------------------------------------------------------
// External power (USB on the bench, or the car's 5 V). The USB-C port goes through the CH343
// serial chip, so the ESP32 can't see it; read it from the battery instead: charging, or held
// full and not discharging. Real gauge values (fakes don't count). Re-read at most every 10 s.

struct PowerState {
  bool ext;
  bool hasCrate;
  float crate;  // %/h, + charging
  float soc;    // %
  int mv;
};

static PowerState power() {
  static PowerState p{};
  static uint32_t readMs = 0;
  static bool read = false;
  if (read && millis() - readMs < 10000) return p;
  read = true;
  readMs = millis();
  p = PowerState{};
  if (!sensors.readBattery(p.mv, p.soc)) return p;
  p.hasCrate = sensors.readCrate(p.crate);
  p.ext = p.hasCrate && (p.crate > CHARGING_CRATE || (p.mv >= EXT_POWER_MV && p.crate > EXT_POWER_CRATE));
  return p;
}

// Live (fake sleep) needs: debug mode, external power, a nearly full cell, Wi-Fi, no heat or
// battery trouble, and parked. Checked again every 10 s while live.
static const char* liveBlocker() {
  if (!debugActive()) return "debug off";
  PowerState p = power();
  if (!p.ext) return "no external power";
  if (p.soc < LIVE_MIN_SOC) return "battery under 90%";
  if (!onWifi || !wifilink::up()) return "not on Wi-Fi";
  if ((Heat)rtc.heat != Heat::Ok) return "board hot";
  if (rtc.battLow || mode != Mode::Parked) return "not parked";
  return nullptr;
}
static bool liveAllowed() { return liveBlocker() == nullptr; }

// ---------------------------------------------------------------------------
// Persistence (A2)

static void saveTrip(bool force = false) {
  Trip& t = rtc.trip;
  Trip& s = rtc.tripSaved;
  // Moved-until creeps forward every minute while moving; only save it if it changed a lot.
  bool changed = t.anchorSet != s.anchorSet || t.anchorLat != s.anchorLat ||
                 t.anchorLon != s.anchorLon || t.lastMovedAlertEpoch != s.lastMovedAlertEpoch ||
                 t.ignOffEpoch != s.ignOffEpoch || t.cabinHot != s.cabinHot ||
                 (t.movedUntilEpoch > s.movedUntilEpoch ? t.movedUntilEpoch - s.movedUntilEpoch
                                                        : s.movedUntilEpoch - t.movedUntilEpoch) > 300;
  if (!changed && !force) return;
  uint32_t now = nowEpoch();
  if (now) t.savedEpoch = now;
  prefs.putUInt("tripver", TRIP_VERSION);
  prefs.putBytes("trip", &t, sizeof(t));
  s = t;
  LOG("[state] trip saved\n");
}

static void saveCounters(bool force = false) {
  uint32_t now = nowEpoch();
  if (!force && now && now - rtc.countersSavedEpoch < COUNTER_SAVE_S) return;
  Counters c = rtc.counters;
  c.bytes += tls.bytesSent + tls.bytesRecv + streamTls.bytesSent + streamTls.bytesRecv;
  c.opens += tls.opens + streamTls.opens;
  c.wifiBytes += wifiHttps.bytesSent + wifiHttps.bytesRecv;
  prefs.putBytes("counters", &c, sizeof(c));
  rtc.countersSavedEpoch = now;
}

// lastFix to flash (0.26) when the position or source changed, or every LASTFIX_SAVE_S when only
// its time moved on (home Wi-Fi check-ins renew it every few minutes).
static void saveLastFix() {
  const LastFix& f = rtc.lastFix;
  const LastFix& s = rtc.lastFixSaved;
  if (!f.ts || !memcmp(&f, &s, sizeof(f))) return;
  bool moved = f.latE6 != s.latE6 || f.lonE6 != s.lonE6 || f.source != s.source;
  if (!moved && f.ts - s.ts < LASTFIX_SAVE_S) return;
  prefs.putBytes("lastfix", &f, sizeof(f));
  rtc.lastFixSaved = f;
}

static void restoreFromFlash() {
  if (prefs.getBytesLength("lastfix") == sizeof(LastFix)) {
    prefs.getBytes("lastfix", &rtc.lastFix, sizeof(LastFix));
    rtc.lastFixSaved = rtc.lastFix;
  }
  if (prefs.getUInt("tripver", 0) == TRIP_VERSION && prefs.getBytesLength("trip") == sizeof(Trip)) {
    prefs.getBytes("trip", &rtc.trip, sizeof(Trip));
    rtc.tripSaved = rtc.trip;
    rtc.restoredUnchecked = true;
    LOG("[state] restored trip from flash (anchor %s, saved %lu)\n",
                  rtc.trip.anchorSet ? "set" : "none", rtc.trip.savedEpoch);
  }
  if (prefs.getBytesLength("counters") == sizeof(Counters)) prefs.getBytes("counters", &rtc.counters, sizeof(Counters));
}

// Once the clock is known after a power-on, drop restored state that is too old to trust.
static void checkRestoredAge() {
  uint32_t now = nowEpoch();
  if (!rtc.restoredUnchecked || !now) return;
  rtc.restoredUnchecked = false;
  if (!rtc.counters.sinceEpoch) rtc.counters.sinceEpoch = now;
  if (rtc.trip.savedEpoch && now - rtc.trip.savedEpoch > STATE_STALE_S) {
    LOG("[state] restored trip is stale; dropping anchor and moved state\n");
    rtc.trip.anchorSet = false;
    rtc.trip.movedUntilEpoch = 0;
    rtc.trip.ignOffEpoch = 0;
    saveTrip(true);
  }
}

// ---------------------------------------------------------------------------
// Settings (config)
//
// The device is the source of truth: it keeps its settings in flash and mirrors the full set to
// /cars/<car>/config, with a revision number, whenever they change (and after every power-on).
// The page changes them with a "config" command carrying only the changed keys plus the
// revision it last saw. After a flash erase (no revision saved) the device restores them from
// /config, once per boot.

struct Settings {
  uint32_t intervalS;
  Override ign;
  float hotAlertC;
};

static const char* ignitionName(Override o) {
  static const char* names[] = {"auto", "on", "off"};
  return names[(int)o];
}

static Settings currentSettings() { return {parkedIntervalS, override_, hotAlertC}; }

static void useSettings(const Settings& s) {
  if (s.hotAlertC != hotAlertC) rtc.trip.cabinHot = false;  // re-arm with the new threshold
  parkedIntervalS = s.intervalS;
  override_ = s.ign;
  hotAlertC = s.hotAlertC;
}

static void saveSettings() {
  prefs.putUInt("pinterval", parkedIntervalS);
  prefs.putUChar("override", (uint8_t)override_);
  prefs.putFloat("hotalert", hotAlertC);
  prefs.putUInt("cfgrev", cfgRev);
  rtc.cfgUnsent = true;
}

// Reads the keys present in c into s (unknown keys are ignored). Returns "" if all are valid,
// else why not; `changes` lists what differs from s as it was.
static String parseSettings(JsonObjectConst c, Settings& s, String& changes) {
  auto note = [&](const String& t) { changes += (changes.length() ? ", " : "") + t; };
  for (JsonPairConst kv : c) {
    String k = kv.key().c_str();
    if (k == "intervalS") {
      uint32_t v = kv.value() | 0;
      if (v < MIN_PARKED_INTERVAL_S || v > MAX_PARKED_INTERVAL_S) return "interval out of range";
      if (v != s.intervalS) note("interval " + String(v) + " s");
      s.intervalS = v;
    } else if (k == "ignition") {
      String v = kv.value() | "";
      Override o;
      if (v == "auto") o = Override::Auto;
      else if (v == "on" || v == "driving") o = Override::Driving;
      else if (v == "off" || v == "parked") o = Override::Parked;
      else return "ignition: use auto, on or off";
      if (o != s.ign) note(String("ignition ") + ignitionName(o));
      s.ign = o;
    } else if (k == "hotAlertC") {
      float v = kv.value() | -1.0f;
      if (v != 0 && (v < 30 || v > 80)) return "heat alert: use 30-80 C, or 0 for off";
      if (v != s.hotAlertC) note(v ? "heat alert " + String(v, 0) + " C" : String("heat alert off"));
      s.hotAlertC = v;
    }
  }
  return "";
}

static void addConfig(JsonDocument& doc) {
  JsonObject c = doc["config"].to<JsonObject>();
  c["rev"] = cfgRev;
  c["intervalS"] = parkedIntervalS;
  c["ignition"] = ignitionName(override_);
  c["hotAlertC"] = hotAlertC;
  c["fw"] = FW_VERSION;
  c["ts"][".sv"] = "timestamp";
}

// Takes the settings from /config (after a flash erase, or when the page has seen a newer
// revision than this device has). With nothing there, keeps the device's own and publishes them.
static bool restoreSettings() {
  String json;
  if (!fb.get(CAR_PATH + "/config", json)) return false;
  cfgChecked = true;
  JsonDocument d;
  Settings s = currentSettings();
  String changes;
  if (json != "null" && !deserializeJson(d, json) && d.is<JsonObject>() &&
      parseSettings(d.as<JsonObjectConst>(), s, changes).isEmpty()) {
    useSettings(s);
    cfgRev = max<uint32_t>(cfgRev, d["rev"] | 0);
    LOG("[config] restored rev %lu from the database (%s)\n", cfgRev, changes.length() ? changes.c_str() : "no change");
  } else {
    LOG("[config] nothing to restore; keeping this device's settings\n");
  }
  if (!cfgRev) cfgRev = 1;
  saveSettings();
  return true;
}

// The "config" command: { config: { intervalS?, ignition?, hotAlertC? }, cfgRev: <rev the page saw> }.
// All or nothing: one bad value refuses the lot.
static String configCommand(JsonDocument& cmd) {
  JsonObjectConst c = cmd["config"];
  if (c.isNull()) return "refused: no settings";
  uint32_t seen = cmd["cfgRev"] | 0;
  if (seen > cfgRev) restoreSettings();  // the database is ahead of this device: catch up first
  Settings s = currentSettings();
  String changes;
  String err = parseSettings(c, s, changes);
  if (err.length()) return "refused: " + err;
  if (changes.isEmpty()) {
    rtc.cfgUnsent = true;  // resend so the page's copy matches
    return "no change";
  }
  uint32_t before = cfgRev;
  useSettings(s);
  cfgRev++;
  saveSettings();
  LOG("[config] rev %lu: %s\n", cfgRev, changes.c_str());
  String r = changes;
  if (seen && seen < before) r += " (settings had changed since your page loaded them)";
  return r;
}

// ---------------------------------------------------------------------------
// Modes and heat

static Heat evalHeat(float c) {
  Heat prev = (Heat)rtc.heat;
  if (c >= BOARD_CRIT_C) return Heat::Critical;
  if (prev == Heat::Critical && c >= BOARD_CRIT_CLEAR_C) return Heat::Critical;
  if (c >= BOARD_HOT_C) return Heat::Hot;
  if (prev != Heat::Ok && c >= BOARD_HOT_CLEAR_C) return Heat::Hot;
  return Heat::Ok;
}

static void updateHeat(bool live) {
  float c = boardC(live);
  Heat next = evalHeat(c);
  Heat prev = (Heat)rtc.heat;
  if (next != prev) {
    LOG("[heat] board %.1f C: %s -> %s\n", c, heatName(prev), heatName(next));
    if (prev == Heat::Ok) addAlert("board_hot", c);
    rtc.heat = (uint8_t)next;
  }
}

// Ignition went off (or movement stopped) less than RECENT_WINDOW_S ago.
static bool justParked() {
  uint32_t now = nowEpoch();
  return now && rtc.trip.ignOffEpoch && now - rtc.trip.ignOffEpoch < RECENT_WINDOW_S;
}

static uint32_t intervalFor(Mode m) {
  if (m == Mode::Moving) return MOVING_REPORT_S;
  if (m == Mode::Shutdown) return 0;
  // Parked: the check-in interval depends on why it's parked.
  uint32_t s = rtc.battLow ? LOW_BATT_INTERVAL_S : justParked() ? RECENT_INTERVAL_S : parkedIntervalS;
  // Debug mode on external power: check in fast, so bench tests don't wait for the interval.
  if (debugActive() && !rtc.battLow && power().ext) {
    s = liveAllowed() ? LIVE_INTERVAL_S : min(s, onWifi ? DEBUG_FAST_INTERVAL_S : DEBUG_FAST_CELL_INTERVAL_S);
  }
  if ((Heat)rtc.heat != Heat::Ok) s = max(s, HOT_MIN_INTERVAL_S);
  return s;
}

// Battery voltage for mode decisions. With the modem powered and its radio on, a weak cell sags
// well below its resting voltage while transmitting (suspected in the trip test 2026-11-18, when
// the car went into low_batt), so a lower loaded reading only counts once it has stayed lower for
// BATT_SAG_CONFIRM_S, and then the highest reading in that window is used. With the modem off
// (or radio off) the reading is taken as it is.
static bool modemLoaded();
static int decisionMv() {
  int mv = batteryMv();
  if (!mv || fakeBattActive()) return mv;
  static uint32_t lowSinceMs = 0;
  static int windowMax = 0;
  // 0.24: Wi-Fi sags the cell too (3.53 V read at a 12-14 motion wake, resting ~3.70 V, gave a
  // false lowbatt that also stopped movement tracking). setup() takes the first reading before
  // any radio is on, so restMv starts from a resting value.
  bool loaded = modemLoaded() || wifilink::up();
  if (!loaded || !restMv || mv >= restMv) {
    restMv = mv;
    lowSinceMs = 0;
    return mv;
  }
  if (!lowSinceMs) {
    lowSinceMs = millis() ? millis() : 1;
    windowMax = mv;
  }
  windowMax = max(windowMax, mv);
  if (millis() - lowSinceMs >= BATT_SAG_CONFIRM_S * 1000UL) {
    LOG("[batt] loaded for %lus: %d -> %d mV\n", (unsigned long)BATT_SAG_CONFIRM_S, restMv, windowMax);
    restMv = windowMax;
    lowSinceMs = 0;
  }
  return restMv;
}

static Mode decideMode() {
  if (ignitionEffective()) return Mode::Moving;
  int mv = decisionMv();
  if (mv) {
    bool wasShutdown = (Mode)rtc.lastMode == Mode::Shutdown;
    if (mv < SHUTDOWN_MV + (wasShutdown ? BATT_HYSTERESIS_MV : 0)) {
      rtc.battLow = true;
      return Mode::Shutdown;
    }
    rtc.battLow = mv < LOW_BATT_MV + (rtc.battLow ? BATT_HYSTERESIS_MV : 0);
  }
  // On a low battery, movement without ignition isn't tracked (hourly check-ins only).
  uint32_t now = nowEpoch();
  if (!rtc.battLow && now && now < rtc.trip.movedUntilEpoch) return Mode::Moving;
  return Mode::Parked;
}

// Why the board is in its current mode, for the page and the log.
static const char* reasonName() {
  switch (mode) {
    case Mode::Moving: return ignitionEffective() ? "ignition" : "movement";
    case Mode::Shutdown: return "battery flat";
    default:
      if (rtc.battLow) return "low battery";
      if ((Heat)rtc.heat != Heat::Ok) return "board hot";
      if (justParked()) return "just parked";
      return "normal";
  }
}

// Stream: always with the ignition on; moving without it, only if the board isn't hot (A6).
static bool wantStream() {
  return mode == Mode::Moving && (ignitionEffective() || (Heat)rtc.heat == Heat::Ok);
}

static uint32_t dataBytesEstimate() {
  uint32_t bytes = rtc.counters.bytes + tls.bytesSent + tls.bytesRecv + streamTls.bytesSent + streamTls.bytesRecv;
  return bytes + (rtc.counters.opens + tls.opens + streamTls.opens) * TLS_HANDSHAKE_BYTES;
}

static uint32_t wifiBytes() { return rtc.counters.wifiBytes + wifiHttps.bytesSent + wifiHttps.bytesRecv; }

// Raise a "moved" alert unless one went out recently.
// Moved alerts kept in RTC until sent, so a brownout before the report doesn't lose one (0.25).
static const char* const MOVED_TYPES[] = {nullptr, "moved", "moved_gps", "moved_wifi"};

static void movedAlert(const char* type) {
  uint32_t now = nowEpoch();
  if (!now || alertQueued("moved") || alertQueued("moved_gps") || alertQueued("moved_wifi")) return;
  if (rtc.trip.lastMovedAlertEpoch && now - rtc.trip.lastMovedAlertEpoch < MOVED_ALERT_QUIET_S) return;
  addAlert(type);
  rtc.trip.lastMovedAlertEpoch = now;
  for (uint8_t i = 1; i < 4; i++)
    if (!strcmp(type, MOVED_TYPES[i])) rtc.movedPending = i;
}

// ---------------------------------------------------------------------------
// Modem power (0.15)
//
// With the 4G DIP switch OFF, GPIO21 switches the modem's supply (HIGH = on; a 100k pull-down
// keeps it off through reset and deep sleep). It's powered only when something needs it:
// cellular, GPS or diagnostics. A Wi-Fi check-in at home never turns it on. Before sleep or a
// restart it gets AT+CPOF and then loses power: ~6 mA saved over CFUN=0 + modem sleep.
// With the DIP switch ON it's always powered, so we keep the old way (radio off, sleep via DTR).
// Which one applies is found once per cold boot: a modem that answers while GPIO21 is low, given
// time to boot, must be powered by the switch.
enum : uint8_t { MP_UNKNOWN, MP_GPIO, MP_DIP };
static bool modemPoweredHere = false;  // GPIO21 driven high in this run
static uint32_t modemFailMs = 0;       // millis() of a failed power-up (retry after a while)

static const char* modemPwrName() {
  return rtc.modemPwr == MP_GPIO ? "gpio" : rtc.modemPwr == MP_DIP ? "dip" : "unknown";
}

static void modemPin(bool high) {
  gpio_hold_dis((gpio_num_t)PIN_MODEM_PWR);
  pinMode(PIN_MODEM_PWR, OUTPUT);
  digitalWrite(PIN_MODEM_PWR, high ? HIGH : LOW);
}

// Settle MP_UNKNOWN (cold boot only). GPIO21 is low, so only a switch-powered modem can answer.
static void probeModemPower() {
  if (rtc.modemPwr != MP_UNKNOWN) return;
  uint32_t up = millis();
  uint32_t wait = up < MODEM_DIP_PROBE_MS ? MODEM_DIP_PROBE_MS - up : 0;
  bool answered = modem.begin(max<uint32_t>(wait, 1500));
  rtc.modemPwr = answered ? MP_DIP : MP_GPIO;
  if (answered) modemReady = true;
  LOG("[modem] power: %s\n", answered ? "4G DIP switch (always on)" : "GPIO21 (on demand)");
}

// Make sure the modem is powered and answering. Cheap when it already is.
static bool modemUp() {
  if (modemReady) return true;
  if (modemFailMs && millis() - modemFailMs < MODEM_RETRY_MS) return false;
  probeModemPower();
  if (modemReady) return true;
  uint32_t t0 = millis();
  if (rtc.modemPwr == MP_GPIO) {
    if (!modemPoweredHere) {
      if (uint32_t n = nowEpoch()) rtc.clockEpoch = n;  // power-on is where brownouts hit (0.25)
      modemPin(true);
      modemPoweredHere = true;
      modemOnMs = millis() ? millis() : 1;
      rtc.modemRadioOff = false;  // a fresh boot starts with the radio on
      setGnssFlag(false);
      networkUp = false;
      LOG("[modem] power on\n");
    }
    modemReady = modem.begin(MODEM_BOOT_TIMEOUT_MS);
  } else {
    modemReady = modem.begin(5000);
  }
  if (modemReady) {
    modemFailMs = 0;
    LOG("[modem] ready in %lums\n", millis() - t0);
  } else {
    modemFailMs = millis() ? millis() : 1;
    LOG("[modem] no response (%s)\n", modemPwrName());
  }
  return modemReady;
}

// For status: "power off" (GPIO mode, unpowered), else the radio state.
static const char* modemRadioName() {
  if (rtc.modemPwr == MP_GPIO && !modemPoweredHere) return "power off";
  return rtc.modemRadioOff ? "off" : "on";
}

// Modem powered with its radio on: battery readings may be sagging under transmit current.
static bool modemLoaded() {
  if (rtc.modemPwr == MP_GPIO) return modemPoweredHere && !rtc.modemRadioOff;
  return modemReady && !rtc.modemRadioOff;
}

// Before deep sleep or a restart (GPIO mode): shut the modem down cleanly, then cut its supply.
static void modemPowerOff() {
  if (rtc.modemPwr != MP_GPIO) return;
  if (modemPoweredHere) {
    if (modemReady) {
      at.cmd("AT+CPOF", nullptr, 5000);
      delay(MODEM_POWEROFF_MS);
    }
    LOG("[modem] power off\n");
  }
  modemPin(false);
  modemPoweredHere = false;
  modemReady = false;
  setGnssFlag(false);
  networkUp = false;
}

// ---------------------------------------------------------------------------
// Network and GNSS

static bool ensureNetwork(uint32_t timeoutMs) {
  if (networkUp && modem.isAttached()) return true;
  led(Led::Lte);  // covers the modem power-up too
  if (!modemUp()) return false;
  networkUp = modem.isAttached() || modem.attach(timeoutMs);  // attach() also turns the radio on
  if (networkUp) {
    rtc.modemRadioOff = false;
    NetInfo n = modem.netInfo();
    LOG("[net] up: %s %s CSQ %d RSRP %d\n", n.plmn.c_str(), n.band.c_str(), n.csq, n.rsrp);
    tls.start();
    // Also mark the stream client started, so its close() really closes session 1 on the modem;
    // otherwise a reopen (or the first open after deep sleep) finds the session still in use.
    streamTls.start();
  } else {
    LOG("[net] attach failed\n");
  }
  return networkUp;
}

// Requests over cellular (awake modes, or when there's no Wi-Fi).
static void useCell() {
  stream.setLink(cellStreamLink);
  if (!onWifi && &fb.transport() == &tls) return;
  wifiHttps.close();
  wifilink::off();
  onWifi = false;
  fb.setTransport(tls);
}

// Parked check-in link (A7): known Wi-Fi if in range, with the modem radio off; else cellular.
static bool ensureParkedLink() {
  if (onWifi && wifilink::up()) return true;
  if (wifilink::configured()) led(Led::Wifi);
  if (wifilink::configured() && wifilink::connect(8000)) {
    onWifi = true;
    fb.setTransport(wifiHttps);
    if (modemReady && !rtc.modemRadioOff) {
      at.cmd("AT+CFUN=0", nullptr, 10000);  // no need to stay registered while on Wi-Fi
      rtc.modemRadioOff = true;
      networkUp = false;
      LOG("[net] on Wi-Fi; modem radio off\n");
    }
    return true;
  }
  useCell();
  return ensureNetwork(60000);
}

// Confirmed motion while parked at home (0.20): if home Wi-Fi still connects, the car hasn't
// gone anywhere (someone leaning on it, a door, the board handled). Wi-Fi is left up for the
// check-in. Skipped Wi-Fi or no home network means "can't tell", so the caller alerts as before.
static uint32_t recheckS = 0;  // >0: this check-in sleeps at most this long (motion at home)
static bool homeWifiNow() {
  if (!wifilink::configured() || !wifilink::lastWasHome()) return false;
  led(Led::Wifi);
  if (!wifilink::connect(8000)) return false;
  if (wifilink::onHome()) {
    int rssi = wifilink::rssi();
    // 0.24: a car driving off still hears home for a minute or two (-84 / -79 dBm on 12-14,
    // parked it reads -60 to -71), so a weak home signal counts as leaving.
    if (rssi && rssi < MOTION_HOME_WEAK_RSSI) {
      LOG("[motion] home Wi-Fi weak (%d dBm): treating as leaving\n", rssi);
      wifilink::off();
      return false;
    }
    return true;
  }
  wifilink::off();  // on some other network: not home, and tracking runs on cellular
  return false;
}

static void setGnss(bool on) {
  if (on == gnssOn) return;
  if (on && !modemUp()) return;  // powers the modem if needed
  if (!on && !modemReady) {      // modem off: so is its GNSS
    setGnssFlag(false);
    return;
  }
  setGnssFlag(modem.gnssPower(on) ? on : gnssOn);
  if (on && gnssOn) {
    gnssOnMs = millis();
    if (!gnssFirstOnMs) gnssFirstOnMs = gnssOnMs ? gnssOnMs : 1;
  }
}

// Seconds GPS has been searching this run without any fix (0 once there's been one).
static uint32_t gpsWaitS() {
  return (gnssFirstOnMs && !lastFixMs) ? (millis() - gnssFirstOnMs) / 1000 : 0;
}

// A-GPS (0.22): assistance data from the network makes a cold start take seconds, not minutes.
// Once per run, only while there's no fix yet. The reply format isn't confirmed on this board,
// so the whole answer goes to the log.
static void tryAgps() {
  if (!GNSS_AGPS || agpsState || agpsUnsupported || !gnssOn || !networkUp) return;
  if (lastFixMs && lastFixMs >= agpsSinceMs) return;  // a fix since the modem last (re)started
  String r;
  bool ok = at.cmd("AT+CAGPS", &r, AGPS_TIMEOUT_S * 1000UL);
  if (ok && r.indexOf("AGPS") < 0) {  // OK first, the result as a separate line later
    String line;
    if (at.waitFor("AGPS", &line, AGPS_TIMEOUT_S * 1000UL)) r += " " + line;
  }
  r.replace("\r", " ");
  r.replace("\n", " ");
  r.trim();
  bool success = ok && r.indexOf("success") >= 0;
  agpsState = success ? 1 : 2;
  agpsAtS = gnssFirstOnMs ? (uint16_t)min<uint32_t>((millis() - gnssFirstOnMs) / 1000, 65535) : 0;
  if (!ok && r.indexOf("ERROR") >= 0 && r.indexOf("CME") < 0) agpsUnsupported = true;
  LOG("[gnss] A-GPS %s after %lus without a fix: %s\n", success ? "ok" : "failed", gpsWaitS(),
      r.length() ? r.c_str() : "(no reply)");
}

// Awake modes: if fixes stop, restart the receiver. A modem reset (e.g. a voltage dip on
// battery) switches GNSS off without us knowing, and every report then repeats the last fix.
// Trip test 2026-11-18: no fix for the whole 2 h drive home, from soon after USB was unplugged.
static void gnssWatchdog() {
  static uint32_t lastTryMs = 0;
  if (!gnssOn || !modemReady) return;
  uint32_t since = max(lastFixMs, gnssOnMs);
  if (millis() - since < GNSS_WATCHDOG_S * 1000UL) return;
  if (lastTryMs && millis() - lastTryMs < GNSS_WATCHDOG_S * 1000UL) return;
  lastTryMs = millis();
  String r;
  at.cmd("AT+CGNSSPWR?", &r, 3000);
  r.replace("\r", " ");
  r.replace("\n", " ");
  r.trim();
  // Still searching for the first fix of a cold start, and the receiver says it's on: let it go
  // on (a restart starts the search again). A modem reset shows here as power 0.
  bool pwrOn = r.indexOf("+CGNSSPWR: 1") >= 0 || r.indexOf("+CGNSSPWR:1") >= 0;
  if (!lastFixMs && pwrOn && millis() - since < GNSS_COLD_WATCHDOG_S * 1000UL) {
    LOG("[gnss] no first fix after %lus, receiver on: still searching\n", gpsWaitS());
    return;
  }
  LOG("[gnss] no fix for %lus (%s): restarting GPS\n", (millis() - since) / 1000, r.c_str());
  modem.gnssPower(false);
  delay(500);
  setGnssFlag(false);
  setGnss(true);
  gnssRestarts++;
}

// Awake modes: GPS should be on. If switching it on failed (modem not answering yet, or the
// watchdog's own restart failed), nothing else would try again, so retry every GNSS_RETRY_S.
static void gnssKeepOn() {
  static uint32_t lastTryMs = 0;
  if (gnssOn) return;
  if (lastTryMs && millis() - lastTryMs < GNSS_RETRY_S * 1000UL) return;
  lastTryMs = millis() ? millis() : 1;
  setGnss(true);
  LOG("[gnss] was off in an awake mode: %s\n", gnssOn ? "switched on" : "still off");
}

// The modem printed its boot banner without us powering it up: it restarted by itself (likely a
// supply dip on battery; trip test 2026-11-18). Its GNSS is off, echo is back on and the data
// context and TLS service are gone, so restore them now instead of waiting for the watchdogs.
static void checkModemReboot() {
  if (!at.rebooted) return;
  at.rebooted = false;
  if (!modemReady) return;
  if (modemOnMs && millis() - modemOnMs < MODEM_BOOT_GRACE_MS) return;  // our own power-on
  modemReboots++;
  int mv = batteryMv();
  LOG("[modem] restarted by itself (battery %d mV): restoring\n", mv);
  at.cmd("ATE0");
  at.cmd("AT+CMEE=2");
  stream.close();
  tls.reset();
  streamTls.reset();
  networkUp = false;
  rtc.modemRadioOff = false;
  setGnssFlag(false);
  // A restart most likely loses the A-GPS data and satellites found so far: ask again once the
  // link is back, even after earlier fixes (0.23). A modem that answered ERROR stays skipped.
  agpsState = 0;
  agpsSinceMs = millis() ? millis() : 1;
  if (isAwakeMode(mode)) setGnss(true);
}

static float distanceM(double lat1, double lon1, double lat2, double lon2) {
  const double R = 6371000.0, k = M_PI / 180.0;
  double x = (lon2 - lon1) * k * cos((lat1 + lat2) * 0.5 * k);
  double y = (lat2 - lat1) * k;
  return (float)(R * sqrt(x * x + y * y));
}

// GPS movement detection. Called for every fresh fix. While driving the anchor is cleared; the
// first good fix after that marks where the car is parked. A later good fix far from it (or a
// confident speed) starts MOVED tracking and re-anchors there, so continued movement keeps
// extending MOVED and a stop lets it expire back to parked.
static void checkGpsMove(const GnssFix& f) {
  Trip& t = rtc.trip;
  if (mode == Mode::Moving && ignitionEffective()) {  // driving: no parked spot
    t.anchorSet = false;
    return;
  }
  if (f.sats < GPS_MIN_SATS || f.hdop <= 0 || f.hdop > GPS_MAX_HDOP) return;
  if (!t.anchorSet) {
    t.anchorSet = true;
    t.anchorLat = f.lat;
    t.anchorLon = f.lon;
    rtc.moveM = 0;
    return;
  }
  rtc.moveM = distanceM(t.anchorLat, t.anchorLon, f.lat, f.lon);
  // On home Wi-Fi the car is home whatever GPS says: the hourly fix (0.26, P3) in a garage can
  // wander 50-100 m and mustn't raise moved_gps.
  if (onHomeWifiNow) return;
  bool fast = f.speedKmh > GPS_MOVE_KMH && f.hdop <= 2.0f;
  if (rtc.moveM < GPS_MOVE_M && !fast) return;

  LOG("[gnss] moved %.0f m, %.0f km/h\n", rtc.moveM, f.speedKmh);
  t.anchorLat = f.lat;
  t.anchorLon = f.lon;
  uint32_t now = nowEpoch();
  if (!now) return;
  if (mode != Mode::Moving) movedAlert("moved_gps");
  t.movedUntilEpoch = now + MOVED_TRACK_S;
}

// The GPS fix in rtc becomes status/lastFix once it has a time (P1). A real fix also counts as
// this hour's parked GPS attempt (P3).
static void setLastFixFromGps() {
  if (rtc.lastFixEpoch < 2) return;  // not dated yet: done again once the clock is set
  rtc.lastFix = {(int32_t)lround(rtc.lat * 1e6), (int32_t)lround(rtc.lon * 1e6), rtc.lastFixEpoch,
                 (uint16_t)constrain(lroundf(rtc.hdop * 10), 0, 65535), (uint8_t)constrain(rtc.sats, 0, 255), LF_GNSS};
  rtc.nextGpsEpoch = rtc.lastFixEpoch + PARKED_GPS_S;
  rtc.gpsFails = 0;
}

// Date a fix that was taken before the clock was set.
static void dateFix(uint32_t now) {
  if (!fixMs || !now) return;
  rtc.lastFixEpoch = now - (millis() - fixMs) / 1000;
  fixMs = 0;
  setLastFixFromGps();
}

static void storeFix(const GnssFix& f) {
  if (!lastFixMs && gnssFirstOnMs) {
    ttffS = (uint16_t)min<uint32_t>((millis() - gnssFirstOnMs) / 1000, 65535);
    LOG("[gnss] first fix %us after GPS on, %d sats (%u restarts, A-GPS %s)\n", ttffS, f.sats,
        gnssRestarts, agpsState == 1 ? "ok" : agpsState == 2 ? "failed" : "not used");
  }
  lastFixMs = millis() ? millis() : 1;
  checkGpsMove(f);
  rtc.lat = f.lat;
  rtc.lon = f.lon;
  rtc.hdop = f.hdop;
  rtc.sats = f.sats;
  rtc.speedKmh = f.speedKmh;
  uint32_t now = nowEpoch();
  rtc.lastFixEpoch = now ? now : 1;
  fixMs = now ? 0 : (millis() ? millis() : 1);
  setLastFixFromGps();
}

static void readGnss() {
  GnssFix f;
  if (gnssOn && modem.gnssRead(f)) storeFix(f);
}

static bool waitForFix(uint32_t timeoutS) {
  setGnss(true);
  led(Led::Gnss);
  if (!gnssOn) {
    LOG("[gnss] no fix: modem not available\n");
    return false;
  }
  uint32_t t0 = millis();
  while (millis() - t0 < timeoutS * 1000) {
    GnssFix f;
    if (modem.gnssRead(f)) {
      storeFix(f);
      LOG("[gnss] fix in %lus, %d sats\n", (millis() - t0) / 1000, f.sats);
      return true;
    }
    esp_task_wdt_reset();
    delay(2000);
  }
  LOG("[gnss] no fix\n");
  return false;
}

// ---------------------------------------------------------------------------
// Diagnostics (A5)

// Text of an AT response without the echo of the prefix and the final OK.
static String atText(const char* command, const char* prefix) {
  String r;
  if (!at.cmd(command, &r, 3000)) return "ERROR";
  int i = prefix ? r.indexOf(prefix) : -1;
  if (i >= 0) r = r.substring(i + strlen(prefix));
  int ok = r.lastIndexOf("OK");
  if (ok >= 0) r = r.substring(0, ok);
  r.replace("\r", "");
  r.replace("\n", " ");
  r.trim();
  return r;
}

static bool writeDiag() {
  bool prev = at.verbose;
  at.verbose = false;
  JsonDocument doc;
  JsonObject d = doc["diag"].to<JsonObject>();
  d["ts"][".sv"] = "timestamp";
  d["fw"] = FW_VERSION;
  d["built"] = __DATE__ " " __TIME__;
  d["modemPwr"] = modemPwrName();
  if (modemUp()) {  // diag powers the modem if it's off (GPIO mode)
  d["modemRev"] = atText("AT+CGMR", "+CGMR:");
  d["iccid"] = atText("AT+CICCID", "+ICCID:");
  d["cpsi"] = atText("AT+CPSI?", "+CPSI:");
  d["pdp"] = atText("AT+CGDCONT?", "+CGDCONT:");
  d["ip"] = atText("AT+CGPADDR=1", "+CGPADDR:");
  d["cereg"] = atText("AT+CEREG?", "+CEREG:");
  d["psm"] = atText("AT+CPSMS?", "+CPSMS:");
  d["cfun"] = atText("AT+CFUN?", "+CFUN:");
  d["csclk"] = atText("AT+CSCLK?", "+CSCLK:");
  d["gnssPwr"] = atText("AT+CGNSSPWR?", "+CGNSSPWR:");
  d["wakeModem"] = wakeModemState;
  NetInfo n = modem.netInfo();
  d["csq"] = n.csq;
  d["rsrp"] = n.rsrp;
  } else {
    d["modem"] = "no response";
  }
  at.verbose = prev;
  d["reset"] = (int)esp_reset_reason();
  d["uptimeS"] = millis() / 1000;
  d["wakes"] = rtc.wakes;
  d["heap"] = ESP.getFreeHeap();
  d["psram"] = ESP.getFreePsram();
  d["mode"] = modeName(mode);
  d["override"] = overrideName(override_);
  d["parkedIntervalS"] = parkedIntervalS;
  d["hotAlertC"] = hotAlertC;
  d["cfgRev"] = cfgRev;
  d["heat"] = heatName((Heat)rtc.heat);
  d["wakeBoardC"] = serialized(String(wakeBoardC, 1));
  d["liveBoardC"] = serialized(String(temperatureRead(), 1));
  d["cmdseq"] = prefs.getULong64("cmdseq", 0);
  d["net"] = onWifi ? "wifi" : "cell";
  d["modemRadio"] = modemRadioName();
  d["wifiConfigured"] = wifilink::configured();
  if (onWifi) {
    d["wifiSsid"] = wifilink::ssid();
    d["wifiRssi"] = wifilink::rssi();
  }
  d["wifiLastHome"] = wifilink::lastWasHome();
  d["fwSlot"] = ota::slot();
  d["otaState"] = ota::state();
  d["otaPendingVerify"] = ota::pendingVerify();
  d["logBytes"] = logBytes();
  d["logLevel"] = logDebug() ? "debug" : "info";
  JsonObject sn = d["sensors"].to<JsonObject>();
  sn["gauge"] = sensors.hasGauge();
  sn["cabin"] = sensors.cabinSensor();
  sn["motion"] = sensors.hasMotion();
  int mv;
  float pct;
  if (sensors.readBattery(mv, pct)) {
    sn["battMv"] = mv;
    sn["battPct"] = serialized(String(pct, 0));
  }
  JsonObject t = d["trip"].to<JsonObject>();
  t["anchorSet"] = rtc.trip.anchorSet;
  if (rtc.trip.anchorSet) {
    t["anchorLat"] = serialized(String(rtc.trip.anchorLat, 6));
    t["anchorLon"] = serialized(String(rtc.trip.anchorLon, 6));
  }
  t["moveM"] = (int)rtc.moveM;
  t["movedUntil"] = rtc.trip.movedUntilEpoch;
  t["lastMovedAlert"] = rtc.trip.lastMovedAlertEpoch;
  t["ignOff"] = rtc.trip.ignOffEpoch;
  t["cabinHot"] = rtc.trip.cabinHot;
  t["saved"] = rtc.trip.savedEpoch;
  t["nextGps"] = rtc.nextGpsEpoch;  // 0.26 (P3)
  t["gpsFails"] = rtc.gpsFails;
  JsonObject c = d["counters"].to<JsonObject>();
  c["dataKB"] = dataBytesEstimate() / 1024;
  c["wifiKB"] = wifiBytes() / 1024;
  c["since"] = rtc.counters.sinceEpoch;
  c["savedAt"] = rtc.countersSavedEpoch;
  String body;
  serializeJson(doc, body);
  bool ok = fb.patch(CAR_PATH, body);
  LOG("[diag] %s (%u bytes)\n", ok ? "written" : "FAILED", body.length());
  return ok;
}

// Uploads the RTC log buffer to /cars/<car>/log (A8).
static bool uploadLog(const char* reason) {
  JsonDocument doc;
  JsonObject l = doc["log"].to<JsonObject>();
  l["ts"][".sv"] = "timestamp";
  l["reason"] = reason;
  l["wakes"] = rtc.wakes;
  l["reset"] = (int)esp_reset_reason();
  l["fw"] = FW_VERSION;
  l["level"] = logDebug() ? "debug" : "info";
  l["text"] = logText();
  String body;
  serializeJson(doc, body);
  bool ok = fb.patch(CAR_PATH, body);
  LOG("[log] upload (%s) %s, %u bytes\n", reason, ok ? "ok" : "FAILED", body.length());
  return ok;
}

static bool writeWifiScan() {
  String nets = wifilink::scanJson();
  JsonDocument doc;
  JsonObject w = doc["wifiscan"].to<JsonObject>();
  w["ts"][".sv"] = "timestamp";
  w["nets"] = serialized(nets);
  String body;
  serializeJson(doc, body);
  return fb.patch(CAR_PATH, body);
}

static void writeOtaStatus() {
  JsonDocument doc;
  JsonObject o = doc["otaStatus"].to<JsonObject>();
  o["ts"][".sv"] = "timestamp";
  o["state"] = ota::state();
  o["fw"] = FW_VERSION;
  o["slot"] = ota::slot();
  String body;
  serializeJson(doc, body);
  if (fb.patch(CAR_PATH, body)) ota::clearDirty();
}

// ---------------------------------------------------------------------------
// Commands

static String runCommand(JsonDocument& cmd) {
  String action = cmd["action"] | "";
  uint32_t now = nowEpoch();
  if (action == "ping") return "pong";
  if (action == "config") return configCommand(cmd);
  if (action == "interval" || action == "mode" || action == "hotalert") {  // pages before 0.12
    JsonDocument c;
    const char* key = action == "interval" ? "intervalS" : action == "mode" ? "ignition" : "hotAlertC";
    c["config"][key] = cmd["value"];
    return configCommand(c);
  }
  if (action == "locate") {
    if (mode == Mode::Shutdown) return "refused: battery too low";
    rtc.fixRequested = true;
    return "fix requested";
  }
  if (action == "diag") {
    diagPending = true;
    return "diagnostics coming";
  }
  if (action == "reboot") {
    rebootPending = true;
    return "rebooting";
  }
  if (action == "log") {
    logPending = true;
    logReason = "request";
    return "log coming";
  }
  if (action == "debug") {
    String v = cmd["value"] | "";
    if (v == "off") {
      endDebug();
      return "debug mode off";
    }
    if (v != "on") return "refused: use on or off";
    if (!now) return "refused: clock not set";
    rtc.debugUntil = now + DEBUG_TTL_S;
    logSetDebug(true);
    return "debug mode on for 60 min";
  }
  // Test commands below work only in debug mode, so they can't be used by mistake in service.
  bool testCmd = action == "crash" || action == "fakebatt" || action == "fakeboard" || action == "fakemove";
  if (testCmd && !debugActive()) return "refused: turn on debug mode first";
  if (action == "loglevel") {
    String v = cmd["value"] | "";
    if (v != "info" && v != "debug") return "refused: use info or debug";
    logSetDebug(v == "debug");
    return "log level " + v + (v == "debug" ? " (until power loss)" : "");
  }
  if (action == "wifiscan") {
    wifiScanPending = true;
    return "scanning";
  }
  if (action == "ota") {
    if (rtc.battLow) return "refused: battery too low";
    String v = cmd["value"] | "";
    return ota::request(v, cmd["cell"] | false);
  }
  if (action == "crash") {
    crashPending = true;
    return "crashing after this report";
  }
  if (action == "fakebatt") {
    int v = cmd["value"] | -1;
    if (v == 0) {
      rtc.fakeBattUntil = 0;
      return "fake battery cleared";
    }
    if (v < 3000 || v > 4300) return "refused: use 3000-4300 mV, or 0 to clear";
    if (!now) return "refused: clock not set";
    rtc.fakeBattMv = v;
    rtc.fakeBattUntil = now + FAKE_TTL_S;
    return "fake battery " + String(v) + " mV for 60 min";
  }
  if (action == "fakeboard") {
    float v = cmd["value"] | -1.0f;
    if (v == 0) {
      rtc.fakeBoardUntil = 0;
      return "fake board temp cleared";
    }
    if (v < 20 || v > 100) return "refused: use 20-100 C, or 0 to clear";
    if (!now) return "refused: clock not set";
    rtc.fakeBoardC = v;
    rtc.fakeBoardUntil = now + FAKE_TTL_S;
    return "fake board " + String(v, 0) + " C for 60 min";
  }
  if (action == "fakemove") {
    if (!now) return "refused: clock not set";
    rtc.trip.movedUntilEpoch = now + MOVED_TRACK_S;
    return "moved for 10 min (no alert)";
  }
  if (action == "resetdata") {
    memset(&rtc.counters, 0, sizeof(rtc.counters));
    rtc.counters.sinceEpoch = now;
    tls.bytesSent = tls.bytesRecv = tls.opens = 0;
    streamTls.bytesSent = streamTls.bytesRecv = streamTls.opens = 0;
    saveCounters(true);
    return "data counter reset";
  }
  if (action == "lock" || action == "unlock") return "refused: signed commands arrive in Phase 4";
  return "refused: unknown action";
}

// A new command: record its seq (so a crash can never replay it), run its quick part now, and
// keep its ack for the next write: the report (parked) or an immediate ack write (streaming).
// Slow work (diag, log, Wi-Fi scan, reboot, crash) runs after that write, in runDeferred().
// Returns true if a new command ran.
static bool takeCommand(const String& json, bool viaStream) {
  if (json.isEmpty() || json == "null") return false;
  JsonDocument cmd;
  if (deserializeJson(cmd, json)) return false;
  uint64_t seq = cmd["seq"] | (uint64_t)0;
  if (seq <= prefs.getULong64("cmdseq", 0)) return false;

  prefs.putULong64("cmdseq", seq);
  String result = runCommand(cmd);
  LOG("[cmd] seq %llu %s -> %s\n", seq, (const char*)(cmd["action"] | "?"), result.c_str());
  rtc.ack.pending = true;
  rtc.ack.viaStream = viaStream;
  rtc.ack.seq = seq;
  strlcpy(rtc.ack.action, cmd["action"] | "", sizeof(rtc.ack.action));
  strlcpy(rtc.ack.result, result.c_str(), sizeof(rtc.ack.result));
  return true;
}

// Reads /cmd once. Returns true if a new command ran.
static bool pollCommand() {
  String json;
  return fb.get(CAR_PATH + "/cmd", json) && takeCommand(json, false);
}

static void addAck(JsonDocument& doc) {
  JsonObject a = doc["ack"].to<JsonObject>();
  a["seq"] = rtc.ack.seq;
  a["action"] = rtc.ack.action;
  a["result"] = rtc.ack.result;
  a["via"] = rtc.ack.viaStream ? "stream" : "poll";
  a["ts"][".sv"] = "timestamp";
}

// Streaming: write the ack (and settings) straight away rather than with the next report.
// If it fails they stay pending and go out with the next report.
static bool sendAckNow() {
  if (!rtc.ack.pending && !rtc.cfgUnsent) return true;
  JsonDocument doc;
  if (rtc.ack.pending) addAck(doc);
  if (rtc.cfgUnsent) addConfig(doc);
  String body;
  serializeJson(doc, body);
  bool ok = fb.patch(CAR_PATH, body);
  if (ok) rtc.ack.pending = rtc.cfgUnsent = false;
  return ok;
}

// Work a command asked for that must wait until its ack is written. Uploads need the link;
// reboot and crash happen regardless.
static void runDeferred(bool linkOk) {
  if (linkOk) {
    if (diagPending) {
      diagPending = false;
      writeDiag();
    }
    if (logPending) {  // also set after a crash
      logPending = false;
      uploadLog(logReason);
    }
    if (wifiScanPending) {
      wifiScanPending = false;
      writeWifiScan();
    }
  }
  if (rebootPending || crashPending) {
    saveTrip();
    saveCounters(true);
    stream.close();
    tls.close();
    wifiHttps.close();
    if (crashPending) {
      LOG("[cmd] crashing on purpose\n");
      Serial.flush();
      abort();
    }
    modemPowerOff();
    LOG("[cmd] rebooting\n");
    Serial.flush();
    delay(200);
    ESP.restart();
  }
}

// ---------------------------------------------------------------------------
// Reporting

// Cabin heat alert (A3): one per hot spell, re-armed when the cabin is HOT_ALERT_HYST_C cooler.
static void checkCabinHeat(float c) {
  if (hotAlertC <= 0) return;
  if (!rtc.trip.cabinHot && c >= hotAlertC) {
    addAlert("hot", c);
    rtc.trip.cabinHot = true;
  } else if (rtc.trip.cabinHot && c < hotAlertC - HOT_ALERT_HYST_C) {
    rtc.trip.cabinHot = false;
  }
}

static String e6(int32_t v) { return String(v / 1e6, 6); }

// 0.21: more values on the report's own history row, so the page can graph them over time. Not
// kept in HistPoint: the RTC buffer has no room (120 points), so rows from failed check-ins,
// sent later, don't have them.
struct HistExtras {
  uint32_t dataKB;
  bool hasCrate;
  float crate;   // %/h, + charging
  float boardC;
  float rh;      // NAN = none
  int wifiRssi;  // dBm, 0 = not on Wi-Fi
  int csq;       // 0-31, 99 = not on cellular / unknown
  // GPS and modem this run (0.22), so a trip without fixes can be explained afterwards.
  uint16_t ttffS;     // first fix came this long after GPS on (0 = none yet)
  uint32_t gpsWaitS;  // GPS on this long without any fix (0 = had one, or GPS not used)
  uint16_t gnssRestarts, modemReboots;
  uint8_t agps;       // 0 not tried, 1 ok, 2 failed
  String cell;        // "<plmn>/<tac>/<cell id>" on cellular check-ins (0.26, P4), else empty
};

static void addHistory(JsonDocument& doc, const HistPoint& p, const HistExtras* x = nullptr) {
  JsonObject h = doc["history/" + String(p.t)].to<JsonObject>();
  if (p.flags & HP_POS) {
    h["lat"] = serialized(e6(p.latE6));
    h["lon"] = serialized(e6(p.lonE6));
    if (p.speedKmh) h["kmh"] = p.speedKmh;
  } else {
    h["fix"] = (p.flags & HP_GPSFAIL) ? "failed" : "skipped";  // P2
  }
  if (p.battPct != 255) h["battPct"] = p.battPct;
  h["awakeS"] = p.awakeS;
  h["mode"] = modeName((Mode)p.mode);
  if (p.flags & HP_CABIN) h["cabinC"] = serialized(String(p.cabinC10 / 10.0f, 1));
  if (p.battMv) h["battMv"] = p.battMv;
  if (p.battRestMv && p.battRestMv != p.battMv) h["battRestMv"] = p.battRestMv;
  if (p.flags & HP_FAILED) h["net"] = "failed";
  if (!x) return;
  h["dataKB"] = x->dataKB;
  if (x->hasCrate) h["crate"] = serialized(String(x->crate, 1));
  h["boardC"] = serialized(String(x->boardC, 1));
  if (!isnan(x->rh)) h["rh"] = serialized(String(x->rh, 0));
  if (x->wifiRssi) h["wifiRssi"] = x->wifiRssi;
  if (x->csq != 99) h["csq"] = x->csq;
  if (x->ttffS) h["ttffS"] = x->ttffS;
  if (x->gpsWaitS) h["gpsWaitS"] = x->gpsWaitS;
  if (x->gnssRestarts) h["gnssR"] = x->gnssRestarts;
  if (x->modemReboots) h["modemR"] = x->modemReboots;
  if (x->agps) h["agps"] = x->agps == 1 ? "ok" : "failed";
  if (x->cell.length()) h["cell"] = x->cell;
}

// This run's history point: battery and temperature always. 0.26 (P2): a position only when a new
// fix was taken since the previous point, so every position in history was measured for its row.
// Until 0.25 rows repeated the last fix (marked stale) or the saved parked spot (est); the last
// real position is now status/lastFix instead.
static HistPoint makePoint(uint32_t now, bool hasBatt, int mv, float pct, bool hasCabin, float cabinC) {
  HistPoint p{};
  p.t = now;
  dateFix(now);
  if (rtc.lastFixEpoch > 1 && rtc.lastFixEpoch > rtc.histFixEpoch) {
    p.latE6 = lround(rtc.lat * 1e6);
    p.lonE6 = lround(rtc.lon * 1e6);
    p.flags |= HP_POS;
    p.speedKmh = (uint8_t)constrain(lroundf(rtc.speedKmh), 0, 254);
    rtc.histFixEpoch = rtc.lastFixEpoch;
  } else if (gnssFirstOnMs) {
    p.flags |= HP_GPSFAIL;  // GPS was on this run but gave nothing new
  }
  p.mode = (uint8_t)mode;
  if (hasCabin) {
    p.cabinC10 = (int16_t)lroundf(cabinC * 10);
    p.flags |= HP_CABIN;
  }
  if (hasBatt) p.battMv = (uint16_t)mv;
  p.battRestMv = (uint16_t)restMv;
  p.battPct = hasBatt ? (uint8_t)constrain(lroundf(pct), 0, 100) : 255;
  p.awakeS = (uint16_t)min<uint32_t>(millis() / 1000, 65535);
  return p;
}

// Keep a point for the next report that gets through; drop the oldest when full.
static void keepPoint(const HistPoint& p) {
  if (rtc.histCount == HIST_BUF) {
    rtc.histHead = (rtc.histHead + 1) % HIST_BUF;
    rtc.histCount--;
  }
  rtc.hist[(rtc.histHead + rtc.histCount) % HIST_BUF] = p;
  rtc.histCount++;
  LOG("[report] point kept for later (%u waiting)\n", rtc.histCount);
}

// One write with everything: status, history, alerts, plus the latest command's ack and the
// settings when they're waiting. With pollCmd the command is read and run first, so the report
// already shows its effect.
static bool report(bool pollCmd) {
  led(Led::Send);
  if (!cfgRev && !cfgChecked) restoreSettings();  // no settings saved (flash erased): look in /config
  if (pollCmd && pollCommand() && !isAwakeMode(mode)) updateHeat(false);  // e.g. fakeboard
  readGnss();
  NetInfo net;
  if (!onWifi && modemReady && !rtc.modemRadioOff) net = modem.netInfo();
  uint32_t now = nowEpoch();
  dateFix(now);
  if (isAwakeMode(mode)) updateHeat(true);
  if (now && !rtc.counters.sinceEpoch) rtc.counters.sinceEpoch = now;

  int mv;
  float pct, cabinC, rh;
  bool hasBatt = readBattery(mv, pct);
  bool hasCabin = sensors.readCabin(cabinC, rh);
  if (hasCabin) checkCabinHeat(cabinC);

  JsonDocument doc;
  JsonObject s = doc["status"].to<JsonObject>();
  s["ts"][".sv"] = "timestamp";
  s["mode"] = modeName(mode);
  s["reason"] = reasonName();
  if (debugActive()) s["debugUntil"] = rtc.debugUntil;
  s["ign"] = ignitionOn();
  s["intervalS"] = intervalFor(mode);  // current interval; the settings themselves are in /config
  if (rtc.lastFixEpoch) {
    s["lat"] = serialized(String(rtc.lat, 6));
    s["lon"] = serialized(String(rtc.lon, 6));
    s["hdop"] = rtc.hdop;
    s["sats"] = rtc.sats;
    s["speedKmh"] = serialized(String(rtc.speedKmh, 1));
    if (now && rtc.lastFixEpoch > 1) s["fixAgeS"] = now - rtc.lastFixEpoch;
    if (rtc.trip.anchorSet) s["moveM"] = (int)rtc.moveM;
    s["posSrc"] = "gps";
  } else if (rtc.trip.anchorSet) {
    // No fix since boot (e.g. rebooted at home, where we skip GPS): show the saved parked spot.
    s["lat"] = serialized(String(rtc.trip.anchorLat, 6));
    s["lon"] = serialized(String(rtc.trip.anchorLon, 6));
    s["posSrc"] = "parked";
  }
  // P1: the last real position, whatever happened since (no fix this run, power-on).
  const LastFix& lf = rtc.lastFix;
  if (lf.ts) {
    JsonObject l = s["lastFix"].to<JsonObject>();
    l["lat"] = serialized(e6(lf.latE6));
    l["lon"] = serialized(e6(lf.lonE6));
    l["ts"] = lf.ts;  // epoch seconds (status ts is server milliseconds)
    l["source"] = lf.source == LF_HOME ? "home-wifi" : "gnss";
    if (lf.source == LF_GNSS) {
      l["sats"] = lf.sats;
      l["hdop"] = serialized(String(lf.hdop10 / 10.0f, 1));
    }
  }
  if (hasBatt) {
    s["battMv"] = mv;
    s["battPct"] = serialized(String(pct, 0));
  }
  if (hasCabin) {
    s["cabinC"] = serialized(String(cabinC, 1));
    if (!isnan(rh)) s["rh"] = serialized(String(rh, 0));
  }
  s["boardC"] = serialized(String(boardC(isAwakeMode(mode)), 1));
  s["heat"] = heatName((Heat)rtc.heat);
  PowerState pw = power();
  s["extPower"] = pw.ext;
  if (pw.hasCrate) s["crate"] = serialized(String(pw.crate, 1));
  if (debugActive()) {
    // Debug extras: whether this check-in ends in a live (fake) sleep, and why not.
    const char* why = liveBlocker();
    s["live"] = !why;
    if (why) s["liveWhy"] = why;
    s["heap"] = ESP.getFreeHeap();
    s["wakeModem"] = wakeModemState;
    if (fakeWoke) s["fakeWake"] = true;
  }
  s["motionSensor"] = sensors.hasMotion();
  s["cabinSensor"] = sensors.cabinSensor();
  s["net"] = onWifi ? "wifi" : "cell";
  s["modemRadio"] = modemRadioName();
  s["modemPwr"] = modemPwrName();
  if (gnssRestarts) s["gnssRestarts"] = gnssRestarts;
  if (modemReboots) s["modemReboots"] = modemReboots;
  if (restMv) s["battRestMv"] = restMv;
  if (onWifi) {
    s["wifiSsid"] = wifilink::ssid();
    s["wifiRssi"] = wifilink::rssi();
  } else {
    s["csq"] = net.csq;
    s["rsrp"] = net.rsrp;
    s["plmn"] = net.plmn;
    s["band"] = net.band;
    // P4: serving cell, for a rough position (~1-5 km) from a cell database on the page.
    if (net.cellId.length()) {
      s["tac"] = net.tac;
      s["cellId"] = net.cellId;
    }
  }
  s["stream"] = stream.healthy();
  s["dataKB"] = dataBytesEstimate() / 1024;
  s["wifiKB"] = wifiBytes() / 1024;
  s["fwSlot"] = ota::slot();
  s["otaState"] = ota::state();
  s["logLevel"] = logDebug() ? "debug" : "info";
  if (rtc.counters.sinceEpoch) s["dataSince"] = rtc.counters.sinceEpoch;
  s["tlsOpens"] = rtc.counters.opens + tls.opens + streamTls.opens;
  s["wakes"] = rtc.wakes;
  s["awakeS"] = millis() / 1000;
  s["fw"] = FW_VERSION;
  s["reset"] = (int)esp_reset_reason();
  if (fakeBattActive() || fakeBoardActive()) {
    JsonObject f = s["fake"].to<JsonObject>();
    if (fakeBattActive()) f["battMv"] = rtc.fakeBattMv;
    if (fakeBoardActive()) f["boardC"] = rtc.fakeBoardC;
    f["until"] = max(fakeBattActive() ? rtc.fakeBattUntil : 0, fakeBoardActive() ? rtc.fakeBoardUntil : 0);
  } else {
    s["fake"] = nullptr;  // PATCH with null deletes the key
  }

  // History: this report's point, plus up to HIST_BATCH points left over from failed reports.
  HistPoint cur{};
  if (now) cur = makePoint(now, hasBatt, mv, pct, hasCabin, cabinC);
  int backlog = min<int>(rtc.histCount, HIST_BATCH);
  for (int i = 0; i < backlog; i++) addHistory(doc, rtc.hist[(rtc.histHead + i) % HIST_BUF]);
  if (now) {
    HistExtras x{dataBytesEstimate() / 1024, pw.hasCrate, pw.crate, boardC(isAwakeMode(mode)),
                 hasCabin ? rh : NAN, onWifi ? wifilink::rssi() : 0, onWifi ? 99 : net.csq,
                 ttffS, gpsWaitS(), gnssRestarts, modemReboots, agpsState,
                 net.cellId.length() ? net.plmn + "/" + net.tac + "/" + net.cellId : String()};
    addHistory(doc, cur, &x);
  }
  s["histQueued"] = rtc.histCount - backlog;
  if (now) {
    for (int i = 0; i < alertCount; i++) {
      // Several alerts in one report: "<epoch>", "<epoch>_1", ... (the page uses parseInt).
      JsonObject a = doc["alerts/" + String(now) + (i ? "_" + String(i) : "")].to<JsonObject>();
      a["type"] = alerts[i].type;
      if (!isnan(alerts[i].value)) a["c"] = serialized(String(alerts[i].value, 1));
      if (rtc.lastFixEpoch) {
        a["lat"] = serialized(String(rtc.lat, 6));
        a["lon"] = serialized(String(rtc.lon, 6));
      }
    }
  }
  bool withAck = rtc.ack.pending, withCfg = rtc.cfgUnsent;
  if (withAck) addAck(doc);
  if (withCfg) addConfig(doc);

  String body;
  serializeJson(doc, body);
  bool ok = fb.patch(CAR_PATH, body);
  if (ok) {
    if (withAck) rtc.ack.pending = false;
    if (withCfg) rtc.cfgUnsent = false;
    if (backlog) {
      rtc.histHead = (rtc.histHead + backlog) % HIST_BUF;
      rtc.histCount -= backlog;
      LOG("[report] sent %d buffered points (%u still waiting)\n", backlog, rtc.histCount);
    }
  } else if (now) {
    cur.flags |= HP_FAILED;
    keepPoint(cur);
  }
  if (ok && now) {
    alertCount = 0;
    rtc.movedPending = 0;
  }
  if (ok) {
    checkRestoredAge();
    saveTrip();
  }
  if (ok) {
    ota::confirm();  // a new image is good once it has reported (no-op otherwise)
    if (ota::statusDirty()) writeOtaStatus();
  }
  LOG("[report] %s %s via %s fix=%d csq=%d heat=%s%s%s cell~%luKB wifi~%luKB (%u bytes)\n", modeName(mode),
      ok ? "ok" : "FAILED", onWifi ? "wifi" : "cell", rtc.lastFixEpoch > 0, net.csq,
      heatName((Heat)rtc.heat), withAck ? " +ack" : "", withCfg ? " +config" : "",
      dataBytesEstimate() / 1024, wifiBytes() / 1024, body.length());
  led(ok ? (onWifi ? Led::Ok : Led::OkCell) : now ? Led::Queued : Led::Fail);
  runDeferred(ok);  // may reboot
  return ok;
}

// ---------------------------------------------------------------------------
// Sleep

// Before this run ends (sleep or restart): save state and carry this run's data counts in RTC.
static void endRun() {
  saveTrip();
  saveCounters();
  saveLastFix();
  rtc.counters.bytes += tls.bytesSent + tls.bytesRecv + streamTls.bytesSent + streamTls.bytesRecv;
  rtc.counters.opens += tls.opens + streamTls.opens;
  rtc.counters.wifiBytes += wifiHttps.bytesSent + wifiHttps.bytesRecv;
  rtc.lastMode = (uint8_t)mode;
}

// Why a live (fake sleep) run ended in a restart; the next boot treats it as that kind of wake.
enum : uint8_t { FW_NONE, FW_TIMER, FW_COMMAND, FW_IGNITION, FW_MOTION };

// Debug bench mode ("live"): instead of deep sleep, stay awake on Wi-Fi with the command stream
// open, so a command is handled within a second or two: ack, settings and status in one write.
// The timer, the ignition or motion pin, or a command that needs the full wake path (mode
// change, locate, update) end it with a restart that the next boot treats as a wake. Returns
// the seconds left if the conditions lapse, so the caller sleeps for real instead.
static uint32_t fakeSleep(uint32_t seconds) {
  LOG("[live] fake sleep %lus (debug mode, external power, Wi-Fi)\n", seconds);
  setGnss(false);
  tls.close();
  stream.setLink(wifiStreamLink);
  if (sensors.hasMotion()) sensors.armMotion(MOTION_THRESHOLD_MG, MOTION_DURATION_SAMPLES);
  led(Led::Live);
  const String cmdPath = CAR_PATH + "/cmd";
  uint32_t t0 = millis(), checkMs = t0, logMs = 0;
  size_t loggedBytes = 0;
  uint8_t why = FW_NONE;
  while (why == FW_NONE) {
    esp_task_wdt_reset();
    String json;
    if (stream.service(cmdPath, json)) {
      bool ran = json.length() ? takeCommand(json, true) : pollCommand();
      if (ran) {
        expireFakes();
        updateHeat(false);
        bool full = decideMode() != mode || rtc.fixRequested || ota::wanted();
        report(false);  // ack, settings and status together; runs slow work (may reboot)
        statusled::finish(LED_FLASH_MS);  // let the result show before going back to purple
        led(Led::Live);
        if (full) why = FW_COMMAND;
        checkMs = millis() - 10000;  // re-check the live conditions now (e.g. after "debug off")
      }
    }
    if (millis() - t0 >= seconds * 1000UL) why = FW_TIMER;
    if (override_ != Override::Parked && ignitionOn()) why = FW_IGNITION;
    if (sensors.hasMotion() && digitalRead(PIN_MOTION_INT) == LOW) why = FW_MOTION;
    if (millis() - checkMs >= 10000) {
      checkMs = millis();
      expireFakes();
      if (const char* b = liveBlocker()) {
        LOG("[live] ending: %s\n", b);
        stream.close();
        uint32_t done = (millis() - t0) / 1000;
        return seconds > done + 10 ? seconds - done : 10;
      }
    }
    // Live log: the page's Log panel follows along (Wi-Fi only, so no mobile data).
    if ((!logMs || millis() - logMs >= LIVE_LOG_S * 1000UL) && logBytes() != loggedBytes) {
      logMs = millis();
      loggedBytes = logBytes();
      uploadLog("live");
    }
    delay(20);
  }
  static const char* names[] = {"", "timer", "command", "ignition", "motion"};
  LOG("[live] wake (%s) after %lus\n", names[why], (millis() - t0) / 1000);
  stream.close();
  wifiHttps.close();
  modemPowerOff();
  endRun();
  rtc.fakeWake = why;
  Serial.flush();
  delay(50);
  esp_restart();
}

[[noreturn]] static void goToSleep(uint32_t seconds, bool radioOff = false) {
  if (!radioOff && liveAllowed()) seconds = fakeSleep(seconds);  // returns only if live lapsed
  stream.close();
  tls.close();
  wifiHttps.close();
  wifilink::off();
  setGnss(false);
  endRun();
  bool shutdown = mode == Mode::Shutdown;

  probeModemPower();  // cold boot that never needed the modem: find out how to leave it
  if (rtc.modemPwr == MP_GPIO) {
    modemPowerOff();  // CPOF, then GPIO21 low (held through the sleep)
    gpio_hold_en((gpio_num_t)PIN_MODEM_PWR);
  } else if (modemReady) {
    // gnssOn is RAM-only, so after a wake it reads false even if the receiver was left on. Always
    // switch it off explicitly; it would otherwise run (~30 mA) through the whole sleep.
    modem.gnssPower(false);
    if ((shutdown || radioOff || onWifi) && !rtc.modemRadioOff) {
      at.cmd("AT+CFUN=0", nullptr, 10000);  // radio off
      rtc.modemRadioOff = true;
    }
    at.cmd("AT+CSCLK=1");  // modem may sleep while DTR is high (stays registered)
  }
  digitalWrite(PIN_MODEM_DTR, HIGH);
  gpio_hold_en((gpio_num_t)PIN_MODEM_DTR);
  gpio_deep_sleep_hold_en();

  uint64_t mask = 0;
  // Wake on ignition, but not if it's already on (that would wake us straight away).
  if ((override_ != Override::Parked || shutdown) && !ignitionOn()) mask |= 1ULL << PIN_IGN_SENSE;
  if (sensors.hasMotion() && !shutdown && !radioOff) {
    sensors.armMotion(MOTION_THRESHOLD_MG, MOTION_DURATION_SAMPLES);
    mask |= 1ULL << PIN_MOTION_INT;
  }
  for (int pin : {PIN_IGN_SENSE, PIN_MOTION_INT}) {
    if (mask & (1ULL << pin)) {
      rtc_gpio_pullup_en((gpio_num_t)pin);
      rtc_gpio_pulldown_dis((gpio_num_t)pin);
    }
  }
  // Shutdown also wakes on a timer: every few hours to see if the cell recovered (solar/USB; no
  // network unless it did), or when a fake battery value expires, so a test can't strand it.
  if (shutdown) seconds = fakeBattActive() ? max<uint32_t>(rtc.fakeBattUntil - nowEpoch() + 5, 60) : SHUTDOWN_RECHECK_S;
  seconds = max<uint32_t>(seconds, 10);
  const bool timer = true;
  // Internal pull-ups on wake pins only work in deep sleep if the RTC peripheral domain stays
  // powered; without this the ignition pin floats and wakes us immediately.
  esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
  if (mask) esp_sleep_enable_ext1_wakeup(mask, ESP_EXT1_WAKEUP_ANY_LOW);
  if (timer) esp_sleep_enable_timer_wakeup((uint64_t)seconds * 1000000ULL);
  uint32_t nowS = nowEpoch();
  rtc.sleepUntilEpoch = nowS ? nowS + seconds : 0;

  LOG("[sleep] %s%s, %s, awake %lus\n", modeName(mode), radioOff ? " (radio off)" : "",
                timer ? (String(seconds) + "s").c_str() : "until ignition", millis() / 1000);
  Serial.flush();
  // A1: show the result briefly, then dark for the whole sleep.
  statusled::finish(LED_FLASH_MS);
  if (shutdown) {
    led(Led::LowBatt);
    statusled::finish(LED_FLASH_MS);
  }
  led(Led::Off);
  statusled::holdPhasePins();  // phase code 0 through the sleep (gpio_deep_sleep_hold_en above)
  esp_deep_sleep_start();
}

static uint32_t sleepFor(uint32_t intervalS) {
  uint32_t awake = millis() / 1000;
  return intervalS > awake + 10 ? intervalS - awake : 10;
}

// A4 critical heat: report once, then radio off for an hour.
static void sleepIfCritical() {
  if ((Heat)rtc.heat != Heat::Critical) return;
  LOG("[heat] critical: radio off for an hour\n");
  goToSleep(CRIT_SLEEP_S, true);
}

// A9: download/install a requested update if the link allows it; reboots when installed.
static void runOta() {
  if (!ota::wanted()) return;
  if (!onWifi && !ota::allowCell()) {
    LOG("[ota] waiting for Wi-Fi\n");
    return;
  }
  led(Led::Ota);
  ota::run(fb, 240000);
  writeOtaStatus();
  if (ota::rebootNeeded()) {
    saveTrip(true);
    saveCounters(true);
    stream.close();
    tls.close();
    wifiHttps.close();
    modemPowerOff();
    LOG("[ota] rebooting into the new firmware\n");
    Serial.flush();
    delay(300);
    ESP.restart();
  }
}

// A9: a freshly installed image must report successfully before any reboot (deep sleep
// included), or the bootloader rolls it back. Stay awake up to 10 minutes trying.
static void verifyNewFirmware() {
  LOG("[ota] new firmware %s: confirming with a report\n", FW_VERSION);
  uint32_t t0 = millis();
  while (millis() - t0 < 600000) {
    esp_task_wdt_reset();
    if (ensureParkedLink() && report(true) && !ota::pendingVerify()) return;
    delay(20000);
  }
  ota::rollback("no successful report within 10 min");
}

// A parked check-in that didn't get its report through (0.20): keep this run's point so history
// has no gap, then sleep with back-off. Before 0.20 every failure retried after 120 s; with Wi-Fi
// skipped and LTE failing (2026-12-11) that was a 64 s modem run, ~1 mAh, every 2 minutes.
[[noreturn]] static void failedCheckIn(bool keep) {
  statusled::phase(Led::NoLink);  // PPK2 logic port: no result code otherwise (goes straight to sleep)
  if (rtc.failStreak < 255) rtc.failStreak++;
  uint32_t now = nowEpoch();
  if (keep && now) {
    int mv;
    float pct, cabinC, rh;
    bool hasBatt = readBattery(mv, pct);
    bool hasCabin = sensors.readCabin(cabinC, rh);
    HistPoint p = makePoint(now, hasBatt, mv, pct, hasCabin, cabinC);
    p.flags |= HP_FAILED;
    keepPoint(p);
  }
  uint32_t normal = intervalFor(mode) ? intervalFor(mode) : CRIT_SLEEP_S;
  uint32_t backoff = FAILED_CHECKIN_RETRY_S << min<uint8_t>(rtc.failStreak - 1, FAILED_CHECKIN_MAX_DOUBLINGS);
  uint32_t s = min(normal, backoff);
  LOG("[checkin] failed %u in a row; next try in %lus\n", rtc.failStreak, (unsigned long)s);
  goToSleep(s);
}

// One check-in for the sleeping modes, then back to sleep (or on into an awake mode if a command
// changed things).
static void parkedCheckIn() {
  if (!ensureParkedLink()) failedCheckIn(true);
  fb.ensureToken();  // after a power-on this also sets the clock
  checkRestoredAge();
  if (!cfgRev && !cfgChecked) restoreSettings();  // no settings saved (flash erased): look in /config

  // Command first, so this check-in's single report already shows its effect (new settings,
  // debug mode, fake values) and carries its ack.
  if (pollCommand()) {
    expireFakes();
    updateHeat(false);
    Mode next = decideMode();
    if (next != mode) {
      LOG("[mode] %s -> %s (command)\n", modeName(mode), modeName(next));
      mode = next;
    }
  }
  if (mode == Mode::Shutdown) addAlert("shutdown");
  if (rtc.battLow && mode != Mode::Shutdown && !rtc.lowBattAlerted) addAlert("lowbatt");
  if (!rtc.battLow) rtc.lowBattAlerted = false;

  // A7: at home on Wi-Fi the car hasn't moved, so skip the GPS fix. If home Wi-Fi was there last
  // time and isn't now (no ignition), check with GPS; with no fix twice in a row, call it moved.
  // 0.20: "isn't now" needs evidence. Wi-Fi skipped after recent failures, or a scan that found
  // nothing at all, said nothing about where the car is; on 2026-12-11 such check-ins counted as
  // misses and raised three false moved_wifi alerts (router or radio trouble, car at home).
  bool home = onWifi && wifilink::onHome();
  onHomeWifiNow = home;
  bool homeMissing = false;
  if (wifilink::configured()) {
    if (home) {
      wifilink::setLastWasHome(true);
      wifilink::setHomeMisses(0);
    } else if (wifilink::lastWasHome() && !ignitionOn() && override_ == Override::Auto) {
      if (wifilink::homeAbsent()) homeMissing = true;
      else LOG("[wifi] home not seen, but no scan says it's gone: not counted as a miss\n");
    }
  }
  // Driving clears the parked spot (anchor). Once stopped, take it from the last fix if that fix
  // was taken standing still, so the spot survives a restart and the page can start the next
  // trip there.
  Trip& t = rtc.trip;
  if (!t.anchorSet && rtc.lastFixEpoch && rtc.speedKmh < 10 && mode == Mode::Parked) {
    t.anchorSet = true;
    t.anchorLat = rtc.lat;
    t.anchorLon = rtc.lon;
    rtc.moveM = 0;
    LOG("[gnss] parked spot taken from the last fix\n");
  }
  // At home with no parked spot and no fix since a restart: try GPS once to learn it.
  bool learnSpot = home && !t.anchorSet && rtc.lastFixEpoch == 0 && !rtc.anchorFixTried &&
                   !rtc.battLow && mode != Mode::Shutdown;
  if (learnSpot) rtc.anchorFixTried = true;
  uint32_t nowP = nowEpoch();
  // P1: on home Wi-Fi the car is at its parked spot, so that is a real position. A GPS fix below
  // (hourly) replaces it.
  if (home && t.anchorSet && nowP)
    rtc.lastFix = {(int32_t)lround(t.anchorLat * 1e6), (int32_t)lround(t.anchorLon * 1e6), nowP, 0, 0, LF_HOME};
  bool hot = (Heat)rtc.heat != Heat::Ok;
  // P3: a GPS attempt every hour while parked, even at home.
  bool gpsDue = nowP && nowP >= rtc.nextGpsEpoch && !hot && !rtc.battLow && mode != Mode::Shutdown;
  bool needFix = (!sensors.hasMotion() && !hot && !home && !rtc.battLow && mode != Mode::Shutdown) ||
                 homeMissing || (rtc.lastFixEpoch == 0 && !home) || learnSpot || gpsDue;
  bool gotFix = needFix && waitForFix(GNSS_FIX_TIMEOUT_S);
  if (needFix && !gotFix && nowP) {  // a fix pushes the next attempt on by itself (setLastFixFromGps)
    if (rtc.gpsFails < 255) rtc.gpsFails++;
    rtc.nextGpsEpoch = nowP + PARKED_GPS_S;
    LOG("[gnss] parked fix failed (%u in a row): next try in %lu min\n", rtc.gpsFails, (unsigned long)(PARKED_GPS_S / 60));
  }
  if (homeMissing) {
    if (gotFix) {
      wifilink::setHomeMisses(0);
      if (decideMode() == Mode::Moving) wifilink::setLastWasHome(false);  // GPS confirmed a move
    } else {
      uint8_t misses = wifilink::homeMisses() + 1;
      wifilink::setHomeMisses(misses);
      LOG("[wifi] home network missing (%u) and no GPS fix\n", misses);
      if (misses >= 2) {
        uint32_t now = nowEpoch();
        if (now) rtc.trip.movedUntilEpoch = now + MOVED_TRACK_S;
        movedAlert("moved_wifi");
        wifilink::setLastWasHome(false);
        wifilink::setHomeMisses(0);
      }
    }
  }
  if (millis() / 1000 > PARKED_AWAKE_LIMIT_S) failedCheckIn(true);
  if (decideMode() == Mode::Moving) mode = Mode::Moving;  // GPS (or Wi-Fi) says the car moved

  bool ok = report(false);  // the command was read above (a failed report keeps its own point)
  if (ok) {
    if (rtc.failStreak >= 3) uploadLog("after failed check-ins");
    rtc.failStreak = 0;
  }
  if (ok && rtc.battLow && mode != Mode::Shutdown) rtc.lowBattAlerted = true;
  // Slow commands, after the report has acked them.
  if (ok && rtc.fixRequested) {
    rtc.fixRequested = false;
    waitForFix(GNSS_FIX_TIMEOUT_S);
    report(false);
  }
  if (ok) runOta();  // reboots if it installs
  if (ok) sleepIfCritical();

  expireFakes();
  Mode next = decideMode();  // a command may have changed the mode
  if (isAwakeMode(next)) {
    mode = next;
    onHomeWifiNow = false;  // moving now: GPS movement detection applies again
    setGnss(true);
    lastReportMs = millis();
    return;
  }
  mode = next;
  if (!ok) failedCheckIn(false);
  uint32_t interval = intervalFor(next);
  if (recheckS && (!interval || recheckS < interval)) interval = recheckS;
  goToSleep(sleepFor(interval));
}

// ---------------------------------------------------------------------------
// Motion confirmation (0.16)

// A motion wake: keep watching the accelerometer (modem still off, ~40 mA) until motion repeats
// MOTION_CONFIRM_EVENTS more times within MOTION_CONFIRM_S. A car pulling away keeps triggering
// it; a knock on the desk or a door closing doesn't. 0.20: the events must also spread over
// MOTION_CONFIRM_SPAN_S, and the log gives the peak change in acceleration for tuning.
static bool confirmMotion() {
  led(Led::MotionCheck);  // orange (0.28; was dark), and code 13 on the PPK2 logic port
  sensors.armMotion(MOTION_THRESHOLD_MG, MOTION_DURATION_SAMPLES);  // clears the latch, re-references the high-pass filter
  uint8_t events = 0;
  uint32_t t0 = millis(), firstMs = 0;
  int16_t x0 = 0, y0 = 0, z0 = 0, x, y, z;
  bool haveRef = sensors.readAccelMg(x0, y0, z0);
  int peak = 0;
  while (millis() - t0 < MOTION_CONFIRM_S * 1000UL) {
    esp_task_wdt_reset();
    if (ignitionOn()) return true;
    if (haveRef && sensors.readAccelMg(x, y, z))
      peak = max(peak, max(abs(x - x0), max(abs(y - y0), abs(z - z0))));
    if (digitalRead(PIN_MOTION_INT) == LOW && sensors.motionLatched()) {
      uint32_t at = millis() - t0;
      if (!events) firstMs = at;
      ++events;
      LOG("[motion] event %u at %.1fs, peak %d mg\n", events, at / 1000.0f, peak);
      if (events >= MOTION_CONFIRM_EVENTS && at - firstMs >= MOTION_CONFIRM_SPAN_S * 1000UL) {
        LOG("[motion] confirmed in %lus\n", (unsigned long)(at / 1000));
        return true;
      }
      delay(300);  // count bumps, not samples
    }
    delay(50);
  }
  LOG("[motion] %u more event(s) in %lus, peak %d mg: not a drive\n", events, (unsigned long)MOTION_CONFIRM_S, peak);
  return false;
}

// While moving: true when the last MOTION_CONFIRM_EVENTS motion events all fell within
// MOTION_CONFIRM_S, so someone bumping a parked car doesn't keep it "moving" for hours.
static bool motionBurst() {
  static uint32_t eventMs[MOTION_CONFIRM_EVENTS] = {};
  static uint8_t next = 0;
  eventMs[next] = millis() ? millis() : 1;
  next = (next + 1) % MOTION_CONFIRM_EVENTS;
  uint32_t oldest = eventMs[next];
  return oldest && millis() - oldest <= MOTION_CONFIRM_S * 1000UL;
}

// ---------------------------------------------------------------------------

void setup() {
  // Chip temperature first, before the modem and GNSS warm the board (A4).
  wakeBoardC = temperatureRead();

  // Release the DTR hold kept through deep sleep; LOW keeps the modem awake while we work.
  pinMode(PIN_MODEM_DTR, OUTPUT);
  digitalWrite(PIN_MODEM_DTR, LOW);
  gpio_hold_dis((gpio_num_t)PIN_MODEM_DTR);
  gpio_deep_sleep_hold_dis();
  modemPin(false);  // modem supply off until something needs it (no effect if the 4G DIP is on)

  esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
  uint64_t ext1 = cause == ESP_SLEEP_WAKEUP_EXT1 ? esp_sleep_get_ext1_wakeup_status() : 0;
  for (int pin : {PIN_IGN_SENSE, PIN_MOTION_INT}) {
    rtc_gpio_deinit((gpio_num_t)pin);
    pinMode(pin, INPUT_PULLUP);
  }

  Serial.begin(115200);
  esp_reset_reason_t resetReason = esp_reset_reason();
  logBegin(rtc.magic == RTC_MAGIC ? rtc.wakes + 1 : 1, resetReason == ESP_RST_POWERON);
#ifdef OTA_BAD_TEST
  LOG("[ota] OTA_BAD_TEST build: crashing on purpose to test rollback\n");
  abort();
#endif
  esp_task_wdt_init(WATCHDOG_TIMEOUT_S, true);
  esp_task_wdt_add(nullptr);

  prefs.begin("carremote", false);
  override_ = (Override)prefs.getUChar("override", (uint8_t)Override::Auto);
  parkedIntervalS = prefs.getUInt("pinterval", DEFAULT_PARKED_INTERVAL_S);
  hotAlertC = prefs.getFloat("hotalert", HOT_ALERT_DEFAULT_C);
  cfgRev = prefs.getUInt("cfgrev", 0);

  bool crashed = resetReason == ESP_RST_PANIC || resetReason == ESP_RST_INT_WDT || resetReason == ESP_RST_TASK_WDT ||
                 resetReason == ESP_RST_WDT || resetReason == ESP_RST_BROWNOUT;
  // 0.25: a brownout is the supply dipping (modem power-on on a tired cell), not bad state, so
  // the RTC state is kept: the trip, the motion wake's tracking window, queued history and the
  // Wi-Fi skip. 12-14: three brownouts at the start of a drive each restarted it as parked, with
  // no moved alert, and tracking began ~4 min late.
  bool keepState = resetReason == ESP_RST_BROWNOUT && rtc.magic == RTC_MAGIC;
  // Power-on (or after a crash, in case bad state caused it): start fresh, then restore what
  // flash kept. Deep sleep and software restarts keep the RTC state.
  if (rtc.magic != RTC_MAGIC || (crashed && !keepState)) {
    memset(&rtc, 0, sizeof(rtc));
    rtc.magic = RTC_MAGIC;
    rtc.lastMode = (uint8_t)Mode::Parked;
    restoreFromFlash();
  }
  if (keepState) {
    // The clock restarts at 0: put back the last known time (off by this run's awake time at
    // most) until the next server reply sets it properly.
    if (!nowEpoch() && rtc.clockEpoch > 1700000000) {
      timeval tv{(time_t)rtc.clockEpoch, 0};
      settimeofday(&tv, nullptr);
    }
    if (rtc.movedPending < 4 && MOVED_TYPES[rtc.movedPending]) addAlert(MOVED_TYPES[rtc.movedPending]);
    LOG("[boot] brownout: state kept, clock %s, %s\n", nowEpoch() ? "restored" : "unknown",
        rtc.movedPending ? "moved alert re-queued" : "no alert pending");
  }
  if (uint32_t n = nowEpoch()) rtc.clockEpoch = n;
  // A live (fake sleep) run restarted to "wake": treat it as the wake it stands for.
  if (rtc.fakeWake && resetReason == ESP_RST_SW) {
    fakeWoke = true;
    cause = rtc.fakeWake == FW_IGNITION || rtc.fakeWake == FW_MOTION ? ESP_SLEEP_WAKEUP_EXT1 : ESP_SLEEP_WAKEUP_TIMER;
    ext1 = rtc.fakeWake == FW_IGNITION ? 1ULL << PIN_IGN_SENSE : rtc.fakeWake == FW_MOTION ? 1ULL << PIN_MOTION_INT : 0;
  }
  rtc.fakeWake = FW_NONE;
  // Any start that isn't a wake from deep sleep (power-on, OTA, reboot, crash): refresh /config,
  // so it always shows what this firmware is actually using.
  if (cause == ESP_SLEEP_WAKEUP_UNDEFINED) rtc.cfgUnsent = true;
  rtc.wakes++;
  expireFakes();

  // A8: after a crash, watchdog or brownout, send an alert and the log leading up to it.
  if (crashed) {
    LOG("[boot] previous run ended badly (reset reason %d)\n", (int)resetReason);
    addAlert("crashed", (float)resetReason);
    logPending = true;
    logReason = "crash";
  }
  if (const char* a = ota::begin()) addAlert(a);

  sensors.begin();
  decisionMv();  // 0.24: resting battery reading, before Wi-Fi or the modem load the cell

  // Woken by a pin that isn't actually asserted: spurious (noise, floating input). Go straight
  // back to sleep without touching the network, so a fault can't turn into a data-burning loop.
  if (cause == ESP_SLEEP_WAKEUP_EXT1 && digitalRead(PIN_IGN_SENSE) == HIGH &&
      !(sensors.hasMotion() && (ext1 & (1ULL << PIN_MOTION_INT)))) {
    LOG("[wake] spurious pin wake; back to sleep\n");
    mode = (Mode)rtc.lastMode;
    goToSleep(intervalFor(mode) ? intervalFor(mode) : FAILED_CHECKIN_RETRY_S);
  }

  bool motionWake = (ext1 & (1ULL << PIN_MOTION_INT)) && !(ext1 & (1ULL << PIN_IGN_SENSE));
  if (motionWake && !ignitionEffective() && !confirmMotion()) {
    // A knock, not a drive: back to sleep until the check-in that was already due.
    mode = (Mode)rtc.lastMode;
    uint32_t now = nowEpoch();
    if (now && rtc.sleepUntilEpoch > now + 30) goToSleep(rtc.sleepUntilEpoch - now);
    LOG("[motion] check-in due anyway\n");
    ext1 = 0;
    cause = ESP_SLEEP_WAKEUP_TIMER;
    motionWake = false;
  }
  if (motionWake && !ignitionEffective() && homeWifiNow()) {
    LOG("[motion] confirmed, but home Wi-Fi is still here: no alert, looking again in %lus\n",
        (unsigned long)MOTION_HOME_RECHECK_S);
    mode = (Mode)rtc.lastMode;
    recheckS = MOTION_HOME_RECHECK_S;
    ext1 = 0;
    cause = ESP_SLEEP_WAKEUP_TIMER;
    motionWake = false;
  }
  led(Led::Boot);
  if (motionWake) {
    uint32_t now = nowEpoch();
    if (now) rtc.trip.movedUntilEpoch = now + MOVED_TRACK_S;
    movedAlert("moved");
  }

  const char* wakeName = cause == ESP_SLEEP_WAKEUP_TIMER  ? "timer"
                         : cause == ESP_SLEEP_WAKEUP_EXT1 ? (ext1 & (1ULL << PIN_IGN_SENSE) ? "ignition" : "motion")
                                                          : "power-on/reset";
  if (fakeWoke) wakeName = cause == ESP_SLEEP_WAKEUP_TIMER ? "live: timer/command" : ext1 & (1ULL << PIN_IGN_SENSE) ? "live: ignition" : "live: motion";
  updateHeat(false);
  mode = decideMode();
  LOG("\nCarRemoteESP %s, car '%s', wake #%lu (%s), mode %s (%s), override %s, board %.1f C (%s)\n",
                FW_VERSION, CAR_ID, rtc.wakes, wakeName, modeName(mode), reasonName(), overrideName(override_),
                boardC(false), heatName((Heat)rtc.heat));

  at.verbose = false;
  if (rtc.modemPwr == MP_DIP) {
    modemReady = modem.begin(20000);
    if (modemReady) {
      // Power hunt: what the modem was doing while we slept (before we change anything).
      wakeModemState = "cfun " + atText("AT+CFUN?", "+CFUN:") + ", gnss " + atText("AT+CGNSSPWR?", "+CGNSSPWR:") +
                       ", csclk " + atText("AT+CSCLK?", "+CSCLK:");
      LOG("[modem] at wake: %s\n", wakeModemState.c_str());
    } else {
      LOG("[modem] no response (4G DIP switch)\n");
    }
  } else {
    // GPIO mode: off until needed. Unknown (cold boot): settled when first needed, or at sleep.
    wakeModemState = rtc.modemPwr == MP_GPIO ? "power off (gpio)" : "not checked yet";
  }
  if (ota::pendingVerify()) verifyNewFirmware();  // returns only once confirmed

  // Already reported the shutdown: stay off until ignition (or the fake value expires).
  if (mode == Mode::Shutdown && (Mode)rtc.lastMode == Mode::Shutdown) goToSleep(0);

  if (isAwakeMode(mode)) {
    useCell();
    setGnss(true);
    ensureNetwork(180000);
    return;  // continue in loop()
  }
  parkedCheckIn();
}

void loop() {
  esp_task_wdt_reset();
  uint32_t now = nowEpoch();
  expireFakes();
  if (onWifi) useCell();  // awake modes use cellular (and the command stream)

  if (mode == Mode::Moving && !ignitionEffective() && digitalRead(PIN_MOTION_INT) == LOW && sensors.motionLatched() && now &&
      motionBurst()) {
    rtc.trip.movedUntilEpoch = now + MOVED_TRACK_S;  // still moving: keep tracking
  }

  Mode next = decideMode();
  if (isAwakeMode(mode) && !isAwakeMode(next)) {
    rtc.trip.ignOffEpoch = now;  // ignition off, override cleared, or movement stopped: just parked
    next = decideMode();
  }
  if (next != mode) {
    LOG("[mode] %s -> %s\n", modeName(mode), modeName(next));
    mode = next;
    if (!wantStream()) stream.close();
    if (!isAwakeMode(mode)) {
      if (mode == Mode::Shutdown) addAlert("shutdown");
      if (rtc.battLow && mode != Mode::Shutdown && !rtc.lowBattAlerted) addAlert("lowbatt");
      // 0.22: the log only holds the last ~3 KB, so sum up the trip's GPS and modem in one line,
      // and upload the log when the trip had no fix or the modem restarted by itself.
      uint32_t waitS = gpsWaitS();
      String gps = ttffS ? "first fix after " + String(ttffS) + " s" : "no fix in " + String(waitS) + " s";
      String agps = agpsState == 1 ? "ok at " + String(agpsAtS) + " s"
                    : agpsState == 2 ? "failed at " + String(agpsAtS) + " s" : String("not used");
      LOG("[trip] GPS %s, %u GPS restarts, %u modem restarts, A-GPS %s, battery %d mV\n", gps.c_str(),
          gnssRestarts, modemReboots, agps.c_str(), batteryMv());
      // 0.24: a first fix that came late (7 min on 12-14) uploads too
      bool slowFix = waitS >= NOFIX_LOG_MIN_S || ttffS >= NOFIX_LOG_MIN_S;
      if ((slowFix || modemReboots) && !logPending) {
        logPending = true;  // sent after the report below (runDeferred)
        logReason = waitS >= NOFIX_LOG_MIN_S ? "trip without GPS fix"
                    : ttffS >= NOFIX_LOG_MIN_S ? "trip with late GPS fix" : "modem restarted on trip";
      }
      // let the page see the new mode before sleeping
      if (networkUp && report(true) && rtc.battLow && mode != Mode::Shutdown) rtc.lowBattAlerted = true;
      goToSleep(intervalFor(mode));  // full interval: we just reported
    }
    lastReportMs = 0;
  }

  if (networkUp && wantStream()) {
    String json;
    if (stream.service(CAR_PATH + "/cmd", json)) {
      bool ran = json.length() ? takeCommand(json, true) : pollCommand();
      if (ran) runDeferred(sendAckNow());  // ack now; don't wait for the next report
    }
  } else if (stream.healthy()) {
    stream.close();  // e.g. the board got hot while moved
  }

  checkModemReboot();
  if (isAwakeMode(mode)) {
    gnssKeepOn();
    gnssWatchdog();
    tryAgps();
    // PPK2 logic port: once the result has played, mark the time between reports as tracking.
    // The LED keeps the result's colour.
    Led l = statusled::get();
    if (statusled::played() && (l == Led::Ok || l == Led::OkCell || l == Led::Queued || l == Led::Fail))
      statusled::phase(Led::Tracking);
  }

  if (lastReportMs == 0 || millis() - lastReportMs >= intervalFor(mode) * 1000UL) {
    lastReportMs = millis();
    bool ok = ensureNetwork(60000) && report(!wantStream() || !stream.healthy());
    if (ok) {
      consecutiveFailures = 0;
      sleepIfCritical();
      if (ota::wanted() && ota::allowCell()) runOta();
    } else {
      consecutiveFailures++;
      if (consecutiveFailures >= RESTART_AFTER_FAILURES) {
        LOG("[recover] too many failures, restarting\n");
        saveTrip();
        saveCounters(true);
        modemPowerOff();  // GPIO mode: the restart also gives the modem a clean power cycle
        ESP.restart();
      }
      if (consecutiveFailures % REATTACH_AFTER_FAILURES == 0) {
        // A real reset: drop the data context and restart the modem's TLS service. Just
        // re-checking registration wasn't enough after a network change (drive test 2026-11-13:
        // attached with CSQ 15, but every CCHOPEN failed until the ignition went off).
        LOG("[recover] resetting data connection and TLS service\n");
        stream.close();
        tls.reset();
        streamTls.reset();
        at.cmd("AT+CGACT=0,1", nullptr, 10000);
        networkUp = false;
      }
      // Cellular keeps failing but a known Wi-Fi is in range (e.g. pulled up at home with the
      // ignition still on): send this report over Wi-Fi. The next loop goes back to cellular.
      if (consecutiveFailures >= 2 && wifilink::configured() && wifilink::connect(8000)) {
        onWifi = true;
        fb.setTransport(wifiHttps);
        if (report(true)) {
          LOG("[report] sent over Wi-Fi while cellular is failing\n");
          consecutiveFailures = 0;
        }
      }
      lastReportMs = millis() - intervalFor(mode) * 1000UL + 20000;  // retry in 20 s
    }
  }
  at.poll(20);
}
