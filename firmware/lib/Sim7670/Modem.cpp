#include "Modem.h"

#include "Board.h"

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

bool Modem::begin(uint32_t timeoutMs) {
  at_.begin(Serial1, PIN_MODEM_RX, PIN_MODEM_TX, MODEM_BAUD);
  uint32_t deadline = millis() + timeoutMs;
  bool prev = at_.verbose;
  at_.verbose = false;
  bool ok = false;
  while (!ok && (int32_t)(deadline - millis()) > 0) ok = at_.cmd("AT", nullptr, 500);
  at_.verbose = prev;
  if (!ok) return false;
  at_.cmd("ATE0");
  at_.cmd("AT+CMEE=2");
  at_.rebooted = false;  // a boot banner seen while starting it up is expected
  return true;
}

bool Modem::isAttached() {
  String r;
  bool prev = at_.verbose;
  at_.verbose = false;
  at_.cmd("AT+CEREG?", &r);
  String p[3];
  int n = splitCsv(fieldAfter(r, "+CEREG:"), p, 3);
  int stat = n >= 2 ? p[1].toInt() : -1;
  bool registered = stat == 1 || stat == 5;
  bool ip = false;
  if (registered) {
    at_.cmd("AT+CGPADDR=1", &r);
    String addr = fieldAfter(r, "+CGPADDR:");
    ip = addr.indexOf('.') > 0;
  }
  at_.verbose = prev;
  return registered && ip;
}

bool Modem::attach(uint32_t timeoutMs) {
  at_.cmd("AT+CFUN=1", nullptr, 10000);
  uint32_t deadline = millis() + timeoutMs;
  while ((int32_t)(deadline - millis()) > 0) {
    String r;
    bool prev = at_.verbose;
    at_.verbose = false;
    at_.cmd("AT+CEREG?", &r);
    at_.verbose = prev;
    String p[3];
    int n = splitCsv(fieldAfter(r, "+CEREG:"), p, 3);
    int stat = n >= 2 ? p[1].toInt() : -1;
    if (stat == 1 || stat == 5) {
      at_.cmd("AT+CGACT=1,1", nullptr, 30000);
      return isAttached();
    }
    delay(2000);
  }
  return false;
}

NetInfo Modem::netInfo() {
  NetInfo info;
  String r;
  bool prev = at_.verbose;
  at_.verbose = false;
  if (at_.cmd("AT+CSQ", &r)) info.csq = fieldAfter(r, "+CSQ:").toInt();
  if (at_.cmd("AT+CPSI?", &r)) {
    // +CPSI: LTE,Online,505-03,0x767F,8439604,431,EUTRAN-BAND5,2460,3,3,-12,-111,-99,5
    String p[14];
    int n = splitCsv(fieldAfter(r, "+CPSI:"), p, 14);
    if (n > 2) info.plmn = p[2];
    if (n > 6) info.band = p[6];
    if (n > 11) info.rsrp = p[11].toInt();  // dBm
    if (n > 4 && p[0] == "LTE" && p[1] == "Online") {  // cell tower, for a rough position (P4)
      info.tac = p[3];
      info.cellId = p[4];
    }
  }
  at_.verbose = prev;
  return info;
}

bool Modem::gnssPower(bool on) {
  return at_.cmd(on ? "AT+CGNSSPWR=1" : "AT+CGNSSPWR=0", nullptr, 5000);
}

// SIM76xx firmware versions differ in lat/lon format (dd.dddd vs ddmm.mmmm).
static double toDegrees(const String& v, const String& hemi) {
  double x = v.toDouble();
  if (x > 180.0) {
    int deg = (int)(x / 100);
    x = deg + (x - deg * 100) / 60.0;
  }
  return (hemi == "S" || hemi == "W") ? -x : x;
}

bool Modem::gnssRead(GnssFix& fix) {
  String r;
  bool prev = at_.verbose;
  at_.verbose = false;
  bool ok = at_.cmd("AT+CGNSSINFO", &r, 2000);
  at_.verbose = prev;
  fix.valid = false;
  if (!ok) return false;

  // Layout seen on SIM767XM5_B01V01_241209:
  // mode,GPS,GLONASS,BEIDOU,GALILEO,lat,N/S,lon,E/W,date,time,alt,speed(kn),course,PDOP,HDOP,VDOP,n
  // Anchor on the hemisphere letter so other layouts still parse.
  String p[24];
  int n = splitCsv(fieldAfter(r, "+CGNSSINFO:"), p, 24);
  int ns = -1;
  for (int i = 1; i + 2 < n; i++) {
    if ((p[i] == "N" || p[i] == "S") && p[i - 1].length()) {
      ns = i;
      break;
    }
  }
  if (ns < 0) return false;
  fix.lat = toDegrees(p[ns - 1], p[ns]);
  fix.lon = toDegrees(p[ns + 1], p[ns + 2]);
  fix.sats = 0;
  for (int i = 1; i < ns - 1; i++) fix.sats += p[i].toInt();
  if (n > ns + 5) fix.altM = p[ns + 5].toFloat();
  if (n > ns + 6) fix.speedKmh = p[ns + 6].toFloat() * 1.852f;
  if (n > ns + 7) fix.courseDeg = p[ns + 7].toFloat();
  if (n > ns + 9) fix.hdop = p[ns + 9].toFloat();
  // Right after GNSS power-up the module can echo its last stored position with no satellites
  // in use. Don't treat that as a fresh fix.
  fix.valid = fix.sats > 0;
  return fix.valid;
}
