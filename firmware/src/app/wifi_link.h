#pragma once
#include <Arduino.h>
#include <HttpsTransport.h>
#include <WiFiClientSecure.h>

// HTTPS over Wi-Fi, with Google's root certificates verified (A7).
class WifiHttps : public HttpsTransport {
 public:
  bool request(const char* host, const char* method, const String& path, const String& body,
               HttpResponse& resp, const char* contentType = "application/json") override;
  void close() override;
  const char* name() const override { return "wifi"; }

 private:
  bool readResponse(HttpResponse& resp, uint32_t timeoutMs);
  WiFiClientSecure client_;
  String host_;
};

// Known networks come from WIFI_NETWORKS in secrets.h. Without it, Wi-Fi is disabled.
namespace wifilink {
bool configured();

// Connects to the last good network (cached channel/BSSID), or scans and picks the strongest
// known one. Gives up after `timeoutMs`. Skips trying for an hour after 3 failures in a row.
bool connect(uint32_t timeoutMs);
bool up();
void off();

String ssid();
int rssi();
bool onHome();  // connected to a network marked "home"

// Whether the last check-in was on a home network (kept through deep sleep).
bool lastWasHome();
void setLastWasHome(bool home);
uint8_t homeMisses();  // consecutive check-ins with home Wi-Fi missing after being home
void setHomeMisses(uint8_t n);

// Scans and returns JSON: [{"ssid","rssi","ch","known"}...], strongest first (max 15).
String scanJson();
}  // namespace wifilink
