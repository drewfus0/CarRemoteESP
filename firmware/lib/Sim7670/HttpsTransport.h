#pragma once
#include <Arduino.h>

struct HttpResponse {
  int status = 0;  // 0 = no response
  String body;
  String date;     // "Date:" header, used as a trusted UTC clock
};

// Something that can carry one HTTPS request/response: the modem's TLS client, or Wi-Fi.
class HttpsTransport {
 public:
  virtual ~HttpsTransport() = default;

  // Sends one request and reads the full response. Content headers are sent when `body` is
  // non-empty or the method isn't GET.
  virtual bool request(const char* host, const char* method, const String& path, const String& body,
                       HttpResponse& resp, const char* contentType = "application/json") = 0;
  virtual void close() = 0;
  virtual const char* name() const = 0;

  // Payload byte counters (HTTP only; TLS overhead is extra) and handshake count.
  uint32_t bytesSent = 0, bytesRecv = 0, opens = 0;
};
