#include "wifi_link.h"

#include <ArduinoJson.h>
#include <WiFi.h>

#include "config.h"
#include "firebase.h"
#include "google_roots.h"
#include "log.h"
#include "status_led.h"

struct WifiNet {
  const char* ssid;
  const char* pass;
  bool home;
};

#ifdef WIFI_NETWORKS
static const WifiNet NETS[] = WIFI_NETWORKS;
static constexpr int NET_COUNT = sizeof(NETS) / sizeof(NETS[0]);
#else
static const WifiNet* NETS = nullptr;
static constexpr int NET_COUNT = 0;
#endif

// Fast-reconnect cache and home tracking, kept through deep sleep.
struct WifiCache {
  uint32_t magic;
  int8_t idx;  // index into NETS, -1 = none
  uint8_t bssid[6];
  int32_t channel;
  uint8_t failures;
  uint32_t skipUntil;  // epoch: don't try before this
  bool lastWasHome;
  uint8_t homeMisses;
};
RTC_NOINIT_ATTR static WifiCache cache;  // also kept through restarts (live mode); magic-checked
static constexpr uint32_t CACHE_MAGIC = 0x51F10001;
static int curIdx = -1;
static bool homeAbsent_ = false;  // see wifilink::homeAbsent()

static void cacheInit() {
  if (cache.magic != CACHE_MAGIC) {
    memset(&cache, 0, sizeof(cache));
    cache.magic = CACHE_MAGIC;
    cache.idx = -1;
  }
}

static bool waitConnected(uint32_t deadline) {
  while ((int32_t)(deadline - millis()) > 0) {
    if (WiFi.status() == WL_CONNECTED) return true;
    delay(50);
  }
  return WiFi.status() == WL_CONNECTED;
}

namespace wifilink {

bool configured() { return NET_COUNT > 0; }
bool up() { return curIdx >= 0 && WiFi.status() == WL_CONNECTED; }
String ssid() { return up() ? String(NETS[curIdx].ssid) : String(); }
int rssi() { return up() ? WiFi.RSSI() : 0; }
bool onHome() { return up() && NETS[curIdx].home; }
bool homeAbsent() { return homeAbsent_; }

bool lastWasHome() { cacheInit(); return cache.lastWasHome; }
void setLastWasHome(bool home) { cacheInit(); cache.lastWasHome = home; }
uint8_t homeMisses() { cacheInit(); return cache.homeMisses; }
void setHomeMisses(uint8_t n) { cacheInit(); cache.homeMisses = n; }

void off() {
  curIdx = -1;
  WiFi.disconnect(true, false);
  WiFi.mode(WIFI_OFF);
  statusled::mark(statusled::Mark::Wifi, false);  // PPK2 D7
}

bool connect(uint32_t timeoutMs) {
  if (!configured()) return false;
  cacheInit();
  if (up()) return true;
  homeAbsent_ = false;
  uint32_t now = nowEpoch();
  if (cache.skipUntil && now && now < cache.skipUntil) {
    LOG("[wifi] skipping (failed recently)\n");
    return false;
  }
  uint32_t t0 = millis(), deadline = t0 + timeoutMs;
  WiFi.persistent(false);
  WiFi.setAutoReconnect(false);
  WiFi.mode(WIFI_STA);
  statusled::mark(statusled::Mark::Wifi, true);  // PPK2 D7: radio on until off()

  // 1. Last good network, straight to its channel and access point.
  if (cache.idx >= 0 && cache.idx < NET_COUNT && cache.channel > 0) {
    const WifiNet& n = NETS[cache.idx];
    WiFi.begin(n.ssid, n.pass, cache.channel, cache.bssid);
    if (waitConnected(min<uint32_t>(deadline, millis() + 4000))) {
      curIdx = cache.idx;
      homeAbsent_ = !n.home;  // straight onto a non-home network: not at home
    }
    else WiFi.disconnect(false, false);
  }

  // 2. Scan and try the strongest known network.
  if (curIdx < 0 && (int32_t)(deadline - millis()) > 1500) {
    int found = WiFi.scanNetworks(false, false, false, 120);
    int best = -1, bestNet = -1, bestRssi = -1000;
    bool homeSeen = false;
    for (int i = 0; i < found; i++) {
      for (int k = 0; k < NET_COUNT; k++) {
        if (WiFi.SSID(i) == NETS[k].ssid && NETS[k].home) homeSeen = true;
        if (WiFi.SSID(i) == NETS[k].ssid && WiFi.RSSI(i) > bestRssi) {
          best = i;
          bestNet = k;
          bestRssi = WiFi.RSSI(i);
        }
      }
    }
    homeAbsent_ = found > 0 && !homeSeen;
    LOG("[wifi] scan: %d network(s), home %s\n", found < 0 ? 0 : found, homeSeen ? "seen" : "not seen");
    if (best >= 0) {
      int32_t ch = WiFi.channel(best);
      uint8_t bssid[6];
      memcpy(bssid, WiFi.BSSID(best), 6);
      WiFi.scanDelete();
      WiFi.begin(NETS[bestNet].ssid, NETS[bestNet].pass, ch, bssid);
      if (waitConnected(deadline)) curIdx = bestNet;
    } else {
      WiFi.scanDelete();
    }
  }

  if (curIdx >= 0) {
    cache.idx = curIdx;
    cache.channel = WiFi.channel();
    memcpy(cache.bssid, WiFi.BSSID(), 6);
    cache.failures = 0;
    cache.skipUntil = 0;
    LOG("[wifi] up: %s RSSI %d ch %ld in %lums\n", NETS[curIdx].ssid, WiFi.RSSI(), (long)cache.channel,
        (unsigned long)(millis() - t0));
    return true;
  }
  off();
  cache.failures++;
  if (cache.failures >= 3 && now) {
    cache.skipUntil = now + 3600;
    cache.failures = 0;
  }
  LOG("[wifi] no known network (%lums)\n", (unsigned long)(millis() - t0));
  return false;
}

String scanJson() {
  bool wasOff = WiFi.getMode() == WIFI_OFF;
  if (wasOff) {
    WiFi.mode(WIFI_STA);
    statusled::mark(statusled::Mark::Wifi, true);
  }
  int found = WiFi.scanNetworks(false, true, false, 150);
  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();
  // Strongest first (the scan isn't guaranteed sorted).
  bool used[64] = {false};
  for (int k = 0; k < found && k < 15; k++) {
    int best = -1;
    for (int i = 0; i < found && i < 64; i++)
      if (!used[i] && (best < 0 || WiFi.RSSI(i) > WiFi.RSSI(best))) best = i;
    if (best < 0) break;
    used[best] = true;
    JsonObject o = arr.add<JsonObject>();
    String s = WiFi.SSID(best);
    o["ssid"] = s.length() ? s : String("(hidden)");
    o["rssi"] = WiFi.RSSI(best);
    o["ch"] = WiFi.channel(best);
    bool known = false;
    for (int n = 0; n < NET_COUNT; n++) known |= s == NETS[n].ssid;
    o["known"] = known;
  }
  WiFi.scanDelete();
  if (wasOff) {
    WiFi.mode(WIFI_OFF);
    statusled::mark(statusled::Mark::Wifi, false);
  }
  String out;
  serializeJson(doc, out);
  LOG("[wifi] scan: %d networks\n", found);
  return out;
}

}  // namespace wifilink

// ---------------------------------------------------------------------------

void WifiHttps::close() {
  client_.stop();
  host_ = "";
}

bool WifiHttps::request(const char* host, const char* method, const String& path, const String& body,
                        HttpResponse& resp, const char* contentType) {
  String req;
  req.reserve(path.length() + body.length() + 256);
  req += method;
  req += ' ';
  req += path;
  req += " HTTP/1.1\r\nHost: ";
  req += host;
  req += "\r\nUser-Agent: CarRemoteESP\r\nConnection: keep-alive\r\n";
  if (body.length() || strcmp(method, "GET") != 0) {
    req += "Content-Type: ";
    req += contentType;
    req += "\r\nContent-Length: ";
    req += body.length();
    req += "\r\n";
  }
  req += "\r\n";
  req += body;

  for (int attempt = 0; attempt < 2; attempt++) {
    resp = HttpResponse();
    if (!wifilink::up()) return false;
    if (!client_.connected() || host_ != host) {
      client_.stop();
      client_.setCACert(GOOGLE_ROOTS_PEM);
      client_.setHandshakeTimeout(20);  // seconds
      uint32_t t0 = millis();
      if (!client_.connect(host, 443)) {
        char err[100] = "";
        client_.lastError(err, sizeof(err));
        LOG("[wifi] TLS connect to %s failed: %s\n", host, err);
        continue;
      }
      LOGD("[wifi] TLS to %s in %lums\n", host, (unsigned long)(millis() - t0));
      client_.setTimeout(20);  // seconds; only once the socket exists
      host_ = host;
      opens++;
    }
    size_t sent = client_.write((const uint8_t*)req.c_str(), req.length());
    if (sent == req.length() && readResponse(resp, 30000)) {
      bytesSent += sent;
      return true;
    }
    client_.stop();  // stale keep-alive connection; reconnect and retry once
    host_ = "";
  }
  return false;
}

// Reads status line, headers and body (Content-Length, chunked, or until close).
bool WifiHttps::readResponse(HttpResponse& resp, uint32_t timeoutMs) {
  uint32_t deadline = millis() + timeoutMs;
  auto readLine = [&](String& line) -> bool {
    line = "";
    while ((int32_t)(deadline - millis()) > 0) {
      while (client_.available()) {
        char c = client_.read();
        bytesRecv++;
        if (c == '\n') {
          line.trim();
          return true;
        }
        line += c;
      }
      if (!client_.connected()) return false;
      delay(2);
    }
    return false;
  };
  auto readN = [&](String& out, long n) -> bool {
    while (n > 0 && (int32_t)(deadline - millis()) > 0) {
      int a = client_.available();
      if (a <= 0) {
        if (!client_.connected()) return false;
        delay(2);
        continue;
      }
      uint8_t buf[512];
      int r = client_.read(buf, min<long>(min<long>(a, sizeof(buf)), n));
      if (r <= 0) continue;
      out.concat((const char*)buf, r);
      bytesRecv += r;
      n -= r;
    }
    return n == 0;
  };

  String line;
  if (!readLine(line) || !line.startsWith("HTTP/1.")) return false;
  resp.status = line.substring(9, 12).toInt();
  long contentLength = -1;
  bool chunked = false, closeConn = false;
  while (readLine(line) && line.length()) {
    int c = line.indexOf(':');
    if (c < 0) continue;
    String k = line.substring(0, c), v = line.substring(c + 1);
    v.trim();
    if (k.equalsIgnoreCase("Content-Length")) contentLength = v.toInt();
    else if (k.equalsIgnoreCase("Transfer-Encoding")) chunked = v.equalsIgnoreCase("chunked");
    else if (k.equalsIgnoreCase("Date")) resp.date = v;
    else if (k.equalsIgnoreCase("Connection")) closeConn = v.equalsIgnoreCase("close");
  }
  if (resp.status == 204 || resp.status == 304 || resp.status < 200) {
    // No body by definition (RTDB's print=silent PATCH answers 204 with no Content-Length).
  } else if (chunked) {
    for (;;) {
      if (!readLine(line)) return false;
      long n = strtol(line.c_str(), nullptr, 16);
      if (n == 0) {
        readLine(line);  // trailing CRLF
        break;
      }
      if (!readN(resp.body, n) || !readLine(line)) return false;
    }
  } else if (contentLength >= 0) {
    if (!readN(resp.body, contentLength)) return false;
  } else {
    while (client_.connected() && (int32_t)(deadline - millis()) > 0) {
      while (client_.available()) {
        resp.body += (char)client_.read();
        bytesRecv++;
      }
      delay(2);
    }
    closeConn = true;
  }
  if (closeConn) {
    client_.stop();
    host_ = "";
  }
  return true;
}
