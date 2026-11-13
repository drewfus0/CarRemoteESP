#pragma once
#include <Arduino.h>
#include <Preferences.h>
#include <TlsClient.h>

// Firebase Auth (email/password) + Realtime Database REST over an HttpsTransport (modem or Wi-Fi).
// The ID token goes in "?auth=" on every database request and is refreshed before it expires.
// The token is kept in RTC memory so it survives deep sleep, and the system clock is set from
// the servers' Date headers (the ESP32 RTC keeps time through deep sleep).
class FirebaseClient {
 public:
  FirebaseClient(HttpsTransport& t, Preferences& prefs) : tls_(&t), prefs_(prefs) {}

  // Switch transport (e.g. Wi-Fi when available, else the modem).
  void setTransport(HttpsTransport& t) { tls_ = &t; }
  HttpsTransport& transport() { return *tls_; }

  // Signs in, or refreshes the ID token if it expires within 5 minutes.
  bool ensureToken();
  const String& idToken() const { return idToken_; }
  void invalidateToken();

  // PATCH (multi-path update) at `path`, e.g. "/cars/crz". Response body is suppressed.
  bool patch(const String& path, const String& json);

  // GET `path`. `json` receives the value ("null" if empty). `query` is extra URL parameters.
  bool get(const String& path, String& json, const String& query = "");

  int lastStatus() const { return lastStatus_; }

 private:
  bool signIn();
  bool refresh();
  bool rtdb(const char* method, const String& path, const String& query, const String& body,
            HttpResponse& resp);
  void storeToken();

  HttpsTransport* tls_;
  Preferences& prefs_;
  String idToken_;
  String refreshToken_;
  uint32_t tokenExpiry_ = 0;  // Unix seconds
  int lastStatus_ = 0;
};

// Sets the system clock from an HTTP Date header ("Mon, 09 Nov 2026 03:49:53 GMT").
void setClockFromHttpDate(const String& date);

// Unix seconds, or 0 if the clock has never been set since power-on.
uint32_t nowEpoch();
