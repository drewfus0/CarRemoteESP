// Phase 0 bring-up console for the Waveshare ESP32-S3-SIM7670G-4G.
//
// Type AT commands to talk to the modem directly, or "!" commands for scripted checks.
// "!all" runs every check and prints a PASS/FAIL summary. See docs/PHASE0.md.

#include <Arduino.h>
#include <Preferences.h>
#include <Wire.h>

#include <AtPort.h>
#include <Board.h>

static AtPort modem;
static Preferences prefs;
static bool modemFound = false;
static String consoleLine;

enum class Result { Pass, Fail, Skip };
static const char* resultName(Result r) {
  return r == Result::Pass ? "PASS" : r == Result::Fail ? "FAIL" : "SKIP";
}

static void led(uint8_t r, uint8_t g, uint8_t b) { neopixelWrite(PIN_RGB_LED, r, g, b); }

static String fieldAfter(const String& s, const char* prefix) {
  int i = s.indexOf(prefix);
  if (i < 0) return "";
  int start = i + strlen(prefix);
  int end = s.indexOf('\n', start);
  String v = s.substring(start, end < 0 ? s.length() : end);
  v.trim();
  return v;
}

static int splitCsv(const String& s, String* out, int maxParts) {
  int n = 0, start = 0;
  while (n < maxParts) {
    int comma = s.indexOf(',', start);
    out[n++] = s.substring(start, comma < 0 ? s.length() : comma);
    if (comma < 0) break;
    start = comma + 1;
  }
  return n;
}

// ---------------------------------------------------------------------------
// Checks

static Result checkChip() {
  Serial.println("\n== ESP32 chip ==");
  uint32_t psram = ESP.getPsramSize();
  Serial.printf("Model: %s rev %d, cores %d\n", ESP.getChipModel(), ESP.getChipRevision(),
                ESP.getChipCores());
  Serial.printf("Flash: %u MB, PSRAM: %u MB, internal temp: %.1f C\n",
                ESP.getFlashChipSize() / (1024 * 1024), psram / (1024 * 1024), temperatureRead());
  if (psram >= 7 * 1024 * 1024) {
    Serial.println("=> ESP32-S3R8 (8 MB octal PSRAM): rated -40..65 C ambient. See DESIGN.md 0.2.");
  } else if (psram >= 1024 * 1024) {
    Serial.println("=> ESP32-S3R2 (2 MB PSRAM): rated -40..85 C ambient.");
  } else {
    Serial.println("=> No PSRAM detected. Check board_build.arduino.memory_type in platformio.ini.");
    return Result::Fail;
  }
  return Result::Pass;
}

static bool gaugeRead16(uint8_t reg, uint16_t& v) {
  Wire.beginTransmission(GAUGE_ADDR);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(GAUGE_ADDR, (uint8_t)2) != 2) return false;
  v = (Wire.read() << 8) | Wire.read();
  return true;
}

static Result checkBattery() {
  Serial.println("\n== Battery (MAX17048) ==");
  const int pins[2][2] = {{PIN_GAUGE_SDA_V2, PIN_GAUGE_SCL_V2}, {PIN_GAUGE_SDA_V1, PIN_GAUGE_SCL_V1}};
  for (int rev = 0; rev < 2; rev++) {
    Wire.end();
    Wire.begin(pins[rev][0], pins[rev][1], 100000);
    uint16_t version, vcell, soc;
    if (!gaugeRead16(0x08, version)) continue;
    gaugeRead16(0x02, vcell);
    gaugeRead16(0x04, soc);
    Serial.printf("Found on SDA=%d SCL=%d (board %s), version 0x%04X\n", pins[rev][0], pins[rev][1],
                  rev == 0 ? "V2" : "V1", version);
    float volts = vcell * 78.125e-6f;
    Serial.printf("Cell: %.3f V, SoC: %.1f %%\n", volts, soc / 256.0f);
    if (volts < 2.5f) Serial.println("(No 18650 fitted, or battery switch off.)");
    Wire.end();
    return Result::Pass;
  }
  Wire.end();
  Serial.println("MAX17048 not found on either pin pair.");
  return Result::Fail;
}

static Result modemDetect() {
  Serial.println("\n== Modem UART detect ==");
  // Verified order first; the swapped order is kept in case another board revision differs.
  const int orders[2][2] = {{PIN_MODEM_RX, PIN_MODEM_TX}, {PIN_MODEM_TX, PIN_MODEM_RX}};  // {rx, tx}
  uint32_t deadline = millis() + 30000;  // modem can take ~15 s to boot after power-up
  while ((int32_t)(deadline - millis()) > 0) {
    for (auto& o : orders) {
      modem.end();
      modem.begin(Serial1, o[0], o[1], 115200);
      delay(50);
      bool prev = modem.verbose;
      modem.verbose = false;
      for (int i = 0; i < 3; i++) {
        if (modem.cmd("AT", nullptr, 400)) {
          modem.verbose = prev;
          Serial.printf("Modem answered: ESP RX=GPIO%d, TX=GPIO%d, 115200 baud\n", o[0], o[1]);
          modem.cmd("ATE0");
          modem.cmd("AT+CMEE=2");  // verbose error strings
          modemFound = true;
          return Result::Pass;
        }
      }
      modem.verbose = prev;
    }
    Serial.print(".");
  }
  Serial.println("\nNo response. Check the 4G DIP switch is ON and the modem has power (red LED).");
  modemFound = false;
  return Result::Fail;
}

static bool needModem() {
  if (modemFound) return true;
  return modemDetect() == Result::Pass;
}

static Result checkSim() {
  Serial.println("\n== Modem + SIM ==");
  if (!needModem()) return Result::Fail;
  String r;
  modem.cmd("ATI", &r);
  modem.cmd("AT+SIMCOMATI", &r);
  if (!modem.cmd("AT+CPIN?", &r, 5000) || r.indexOf("READY") < 0) {
    Serial.println("SIM not ready. Is it inserted the right way round? PIN locked?");
    return Result::Fail;
  }
  modem.cmd("AT+CICCID", &r);
  Serial.printf("SIM ICCID: %s\n", fieldAfter(r, "+ICCID:").c_str());
  return Result::Pass;
}

static Result checkNetwork() {
  Serial.println("\n== Network registration (LTE Cat-1) ==");
  if (!needModem()) return Result::Fail;
  String r;
  modem.cmd("AT+CFUN=1", &r, 10000);
  modem.cmd("AT+CTZU=1");  // take time zone/clock from network

  // Wait up to 2 min for EPS registration: stat 1 = home, 5 = roaming (MVNOs may show 5).
  Serial.println("Waiting for registration (up to 120 s)...");
  int stat = -1;
  bool prev = modem.verbose;
  for (uint32_t t0 = millis(); millis() - t0 < 120000;) {
    modem.verbose = false;
    modem.cmd("AT+CEREG?", &r);
    modem.verbose = prev;
    String parts[4];
    int n = splitCsv(fieldAfter(r, "+CEREG:"), parts, 4);
    if (n >= 2) stat = parts[1].toInt();
    if (stat == 1 || stat == 5) break;
    if (stat == 3) break;  // registration denied
    Serial.printf("  CEREG stat=%d, %lus\n", stat, (millis() - t0) / 1000);
    delay(3000);
  }
  modem.verbose = prev;

  modem.cmd("AT+CSQ", &r);
  modem.cmd("AT+COPS?", &r, 5000);
  modem.cmd("AT+CPSI?", &r, 3000);
  String cpsi = fieldAfter(r, "+CPSI:");
  modem.cmd("AT+CCLK?", &r);

  if (stat == 3) {
    Serial.println("Registration DENIED. The SIM is probably not provisioned for Cat-1/standard LTE.");
    Serial.println("=> This is the LTE-M-only case: see DESIGN.md 0.1 (switch to an LTE-M board).");
    return Result::Fail;
  }
  if (stat != 1 && stat != 5) {
    Serial.println("Not registered after 120 s. Check antenna, coverage and that the SIM plan is active.");
    return Result::Fail;
  }

  String p[8];
  int n = splitCsv(cpsi, p, 8);
  String band;
  for (int i = 0; i < n; i++) {
    if (p[i].indexOf("BAND") >= 0) band = p[i];
  }
  Serial.printf("Registered (%s). System: %s, PLMN: %s, %s\n", stat == 1 ? "home" : "roaming",
                n > 0 ? p[0].c_str() : "?", n > 2 ? p[2].c_str() : "?", band.c_str());
  if (n > 2 && p[2] != "505-01") {
    Serial.println("Note: PLMN is not 505-01 (Telstra). Lemon may present a different code; check.");
  }
  return Result::Pass;
}

static Result checkData() {
  Serial.println("\n== Data session + HTTP ==");
  if (!needModem()) return Result::Fail;
  String r;
  String apn = prefs.isKey("apn") ? prefs.getString("apn") : "";
  if (apn.length()) {
    String c = "AT+CGDCONT=1,\"IP\",\"" + apn + "\"";
    modem.cmd(c.c_str(), &r);
  } else {
    Serial.println("No APN set (use \"!apn <name>\"); using the network default.");
  }
  modem.cmd("AT+CGDCONT?", &r);
  modem.cmd("AT+CGACT=1,1", &r, 30000);
  modem.cmd("AT+CGPADDR=1", &r);
  String ip = fieldAfter(r, "+CGPADDR:");
  if (ip.indexOf('.') < 0 && ip.indexOf(':') < 0) {
    Serial.println("No IP address. Set the APN from Lemon Mobile with \"!apn <name>\" and retry.");
    return Result::Fail;
  }
  Serial.printf("PDP context up: %s\n", ip.c_str());

  modem.cmd("AT+HTTPTERM");  // in case a previous session was left open
  if (!modem.cmd("AT+HTTPINIT", &r, 5000)) return Result::Fail;
  modem.cmd("AT+HTTPPARA=\"URL\",\"http://connectivitycheck.gstatic.com/generate_204\"", &r);
  uint32_t t0 = millis();
  Result res = Result::Fail;
  if (modem.cmd("AT+HTTPACTION=0", &r, 5000) && modem.waitFor("+HTTPACTION:", &r, 60000)) {
    String p[3];
    splitCsv(fieldAfter(r, "+HTTPACTION:"), p, 3);
    int status = p[1].toInt();
    Serial.printf("HTTP status %d in %lu ms\n", status, millis() - t0);
    res = (status == 204 || status == 200) ? Result::Pass : Result::Fail;
  } else {
    Serial.println("No HTTP response.");
  }
  modem.cmd("AT+HTTPTERM");
  return res;
}

// SIM76xx firmware versions differ in CGNSSINFO layout and lat/lon format (dd.dddd vs ddmm.mmmm),
// so anchor on the N/S and E/W tokens rather than fixed positions.
static double toDegrees(const String& v, const String& hemi) {
  double x = v.toDouble();
  if (x > 180.0) {  // ddmm.mmmm
    int deg = (int)(x / 100);
    x = deg + (x - deg * 100) / 60.0;
  }
  return (hemi == "S" || hemi == "W") ? -x : x;
}

static Result checkGnss(uint32_t timeoutS) {
  Serial.printf("\n== GNSS (up to %lu s; antenna needs open sky) ==\n", timeoutS);
  if (!needModem()) return Result::Fail;
  String r;
  modem.cmd("AT+CGNSSPWR=1", &r, 5000);
  modem.waitFor("READY", &r, 20000);  // "+CGNSSPWR: READY!" on most firmware; not fatal if absent

  uint32_t t0 = millis();
  bool prev = modem.verbose;
  Result res = Result::Fail;
  while (millis() - t0 < timeoutS * 1000) {
    modem.verbose = false;
    modem.cmd("AT+CGNSSINFO", &r, 2000);
    modem.verbose = prev;
    String info = fieldAfter(r, "+CGNSSINFO:");
    String p[20];
    int n = splitCsv(info, p, 20);
    int ns = -1;
    for (int i = 1; i + 2 < n; i++) {
      if ((p[i] == "N" || p[i] == "S") && p[i - 1].length()) {
        ns = i;
        break;
      }
    }
    if (ns > 0) {
      double lat = toDegrees(p[ns - 1], p[ns]);
      double lon = toDegrees(p[ns + 1], p[ns + 2]);
      Serial.printf("FIX after %lu s: %.6f, %.6f\n", (millis() - t0) / 1000, lat, lon);
      Serial.printf("Raw: %s\n", info.c_str());
      Serial.printf("Map: https://maps.google.com/?q=%.6f,%.6f\n", lat, lon);
      res = Result::Pass;
      break;
    }
    Serial.printf("  no fix yet, %lus\n", (millis() - t0) / 1000);
    delay(3000);
  }
  if (res == Result::Fail) Serial.println("No fix. Try outdoors with the GNSS antenna facing the sky.");
  modem.cmd("AT+CGNSSPWR=0", &r, 5000);
  return res;
}

static void runAll() {
  led(0, 0, 40);
  struct {
    const char* name;
    Result r;
  } results[] = {
      {"ESP32 chip", checkChip()},  {"Battery gauge", checkBattery()},
      {"Modem UART", modemDetect()}, {"SIM", Result::Skip},
      {"LTE network", Result::Skip}, {"Data/HTTP", Result::Skip},
      {"GNSS fix", Result::Skip},
  };
  if (results[2].r == Result::Pass) {
    results[3].r = checkSim();
    if (results[3].r == Result::Pass) {
      results[4].r = checkNetwork();
      if (results[4].r == Result::Pass) results[5].r = checkData();
    }
    results[6].r = checkGnss(180);
  }
  bool allPass = true;
  Serial.println("\n========== Phase 0 summary ==========");
  for (auto& x : results) {
    Serial.printf("  %-14s %s\n", x.name, resultName(x.r));
    if (x.r != Result::Pass) allPass = false;
  }
  Serial.println("=====================================");
  led(allPass ? 0 : 40, allPass ? 40 : 0, 0);
}

// ---------------------------------------------------------------------------
// Console

static void printHelp() {
  Serial.println(
      "\nCarRemoteESP Phase 0 bring-up\n"
      "  AT...          sent straight to the modem (e.g. AT+CSQ)\n"
      "  !all           run every check and print a summary\n"
      "  !chip          ESP32 variant, flash, PSRAM\n"
      "  !batt          18650 voltage / state of charge\n"
      "  !detect        find the modem UART\n"
      "  !sim           modem info, SIM status, ICCID\n"
      "  !net           wait for LTE registration, show band/operator\n"
      "  !data          open a data session and do an HTTP request\n"
      "  !gnss [secs]   wait for a GNSS fix (default 180 s)\n"
      "  !apn [name]    show or set the APN (saved in flash; \"!apn -\" clears)\n"
      "  !quiet         toggle printing of AT traffic during checks\n"
      "  !bridge        raw byte link to the modem until reset (for scripts)\n"
      "  !help          this list\n");
}

static void handleLocal(String line) {
  line.trim();
  String arg;
  int sp = line.indexOf(' ');
  if (sp > 0) {
    arg = line.substring(sp + 1);
    arg.trim();
    line = line.substring(0, sp);
  }
  if (line == "!all") runAll();
  else if (line == "!chip") checkChip();
  else if (line == "!batt") checkBattery();
  else if (line == "!detect") modemDetect();
  else if (line == "!sim") checkSim();
  else if (line == "!net") checkNetwork();
  else if (line == "!data") checkData();
  else if (line == "!gnss") checkGnss(arg.length() ? arg.toInt() : 180);
  else if (line == "!apn") {
    if (arg == "-") prefs.remove("apn");
    else if (arg.length()) prefs.putString("apn", arg);
    Serial.printf("APN: \"%s\"\n", prefs.isKey("apn") ? prefs.getString("apn").c_str() : "");
  } else if (line == "!bridge") {
    // Byte-transparent link to the modem (for scripts that send binary/CRLF payloads). Reset to exit.
    Serial.println("Bridge mode: raw bytes both ways. Press RESET to exit.");
    if (!needModem()) return;
    for (;;) {
      while (Serial.available()) modem.serial()->write(Serial.read());
      while (modem.serial()->available()) Serial.write(modem.serial()->read());
      delay(1);
    }
  } else if (line == "!quiet") {
    modem.verbose = !modem.verbose;
    Serial.printf("AT traffic %s\n", modem.verbose ? "shown" : "hidden");
  } else printHelp();
}

void setup() {
  pinMode(PIN_MODEM_DTR, OUTPUT);
  digitalWrite(PIN_MODEM_DTR, LOW);
  pinMode(PIN_MODEM_RI, INPUT_PULLUP);
  Serial.begin(115200);
  led(0, 0, 40);
  delay(1500);  // let the monitor attach
  prefs.begin("carremote", false);
  printHelp();
  modemDetect();
  led(modemFound ? 0 : 40, modemFound ? 40 : 0, 0);
  Serial.println("Ready. Type !all to run the Phase 0 checks.");
}

void loop() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\r' || c == '\n') {
      if (consoleLine.length()) {
        if (consoleLine[0] == '!') {
          handleLocal(consoleLine);
        } else if (needModem()) {
          modem.serial()->print(consoleLine);
          modem.serial()->print("\r");
        }
        consoleLine = "";
      }
    } else if (c == 8 || c == 127) {
      if (consoleLine.length()) consoleLine.remove(consoleLine.length() - 1);
    } else {
      consoleLine += c;
    }
  }
  // Pass unsolicited modem output (and replies to typed AT commands) through to the console.
  if (modemFound) {
    while (modem.serial()->available()) Serial.write(modem.serial()->read());
  }
  delay(1);
}
