#include "firebase.h"

#include <ArduinoJson.h>
#include <sys/time.h>

#include "config.h"
#include "log.h"

static const char* AUTH_HOST = "identitytoolkit.googleapis.com";
static const char* TOKEN_HOST = "securetoken.googleapis.com";

// Survive deep sleep (cleared on power loss).
RTC_DATA_ATTR static char rtcIdToken[1500];
RTC_DATA_ATTR static uint32_t rtcIdTokenExpiry;

uint32_t nowEpoch() {
  time_t t = time(nullptr);
  return t > 1700000000 ? (uint32_t)t : 0;
}

void setClockFromHttpDate(const String& date) {
  static const char* months = "JanFebMarAprMayJunJulAugSepOctNovDec";
  int d, y, hh, mm, ss;
  char mon[4] = {0};
  if (sscanf(date.c_str(), "%*3s, %d %3s %d %d:%d:%d", &d, mon, &y, &hh, &mm, &ss) != 6) return;
  const char* p = strstr(months, mon);
  if (!p) return;
  int m = (p - months) / 3 + 1;
  // Days from civil (Howard Hinnant's algorithm)
  y -= m <= 2;
  int era = y / 400;
  unsigned yoe = y - era * 400;
  unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  long days = era * 146097L + doe - 719468;
  timeval tv = {(time_t)(days * 86400L + hh * 3600 + mm * 60 + ss), 0};
  settimeofday(&tv, nullptr);
}

void FirebaseClient::storeToken() {
  if (idToken_.length() < sizeof(rtcIdToken)) {
    strcpy(rtcIdToken, idToken_.c_str());
    rtcIdTokenExpiry = tokenExpiry_;
  }
}

void FirebaseClient::invalidateToken() {
  idToken_ = "";
  tokenExpiry_ = 0;
  rtcIdTokenExpiry = 0;
}

bool FirebaseClient::signIn() {
  if (!SECRETS_CONFIGURED) {
    LOG("[fb] include/secrets.h is missing; see docs/PHASE1.md\n");
    return false;
  }
  JsonDocument req;
  req["email"] = DEVICE_EMAIL;
  req["password"] = DEVICE_PASSWORD;
  req["returnSecureToken"] = true;
  String body;
  serializeJson(req, body);

  HttpResponse resp;
  String path = String("/v1/accounts:signInWithPassword?key=") + FIREBASE_API_KEY;
  if (!tls_->request(AUTH_HOST, "POST", path, body, resp)) return false;
  setClockFromHttpDate(resp.date);
  lastStatus_ = resp.status;
  JsonDocument doc;
  if (resp.status != 200 || deserializeJson(doc, resp.body)) {
    LOG("[fb] sign-in failed: HTTP %d %s\n", resp.status, resp.body.substring(0, 200).c_str());
    return false;
  }
  idToken_ = doc["idToken"].as<String>();
  refreshToken_ = doc["refreshToken"].as<String>();
  tokenExpiry_ = nowEpoch() + atoi(doc["expiresIn"] | "3600");
  storeToken();
  prefs_.putString("rtok", refreshToken_);
  LOG("[fb] signed in, token %u chars\n", idToken_.length());
  return true;
}

bool FirebaseClient::refresh() {
  HttpResponse resp;
  String path = String("/v1/token?key=") + FIREBASE_API_KEY;
  String body = "grant_type=refresh_token&refresh_token=" + refreshToken_;
  if (!tls_->request(TOKEN_HOST, "POST", path, body, resp, "application/x-www-form-urlencoded")) {
    return false;
  }
  setClockFromHttpDate(resp.date);
  lastStatus_ = resp.status;
  JsonDocument doc;
  if (resp.status != 200 || deserializeJson(doc, resp.body)) {
    LOG("[fb] token refresh failed: HTTP %d\n", resp.status);
    if (resp.status == 400) {  // refresh token revoked/expired: forget it, sign in next time
      refreshToken_ = "";
      prefs_.remove("rtok");
    }
    return false;
  }
  idToken_ = doc["id_token"].as<String>();
  refreshToken_ = doc["refresh_token"].as<String>();
  tokenExpiry_ = nowEpoch() + atoi(doc["expires_in"] | "3600");
  storeToken();
  prefs_.putString("rtok", refreshToken_);
  LOG("[fb] token refreshed\n");
  return true;
}

bool FirebaseClient::ensureToken() {
  uint32_t now = nowEpoch();
  if (idToken_.isEmpty() && now && rtcIdTokenExpiry > now) {  // token kept through deep sleep
    idToken_ = rtcIdToken;
    tokenExpiry_ = rtcIdTokenExpiry;
  }
  if (idToken_.length() && now && tokenExpiry_ > now + 300) return true;
  if (refreshToken_.isEmpty() && prefs_.isKey("rtok")) refreshToken_ = prefs_.getString("rtok");
  if (refreshToken_.length() && refresh()) return true;
  return signIn();
}

bool FirebaseClient::rtdb(const char* method, const String& path, const String& query,
                          const String& body, HttpResponse& resp) {
  for (int attempt = 0; attempt < 2; attempt++) {
    if (!ensureToken()) return false;
    String url = path + ".json?" + query + (query.length() ? "&" : "") + "auth=" + idToken_;
    if (!tls_->request(FIREBASE_DB_HOST, method, url, body, resp)) return false;
    setClockFromHttpDate(resp.date);
    lastStatus_ = resp.status;
    if (resp.status != 401) return resp.status >= 200 && resp.status < 300;
    invalidateToken();  // token rejected: get a new one and retry once
  }
  return false;
}

bool FirebaseClient::patch(const String& path, const String& json) {
  HttpResponse resp;
  bool ok = rtdb("PATCH", path, "print=silent", json, resp);
  if (!ok) LOG("[fb] PATCH %s failed: HTTP %d %s\n", path.c_str(), resp.status, resp.body.substring(0, 200).c_str());
  return ok;
}

bool FirebaseClient::get(const String& path, String& json, const String& query) {
  HttpResponse resp;
  bool ok = rtdb("GET", path, query, "", resp);
  if (ok) json = resp.body;
  else LOG("[fb] GET %s failed: HTTP %d\n", path.c_str(), resp.status);
  return ok;
}
