#pragma once
#include <Arduino.h>

#include "AtPort.h"
#include "HttpsTransport.h"

// HTTP/1.1 over one session of the SIM7670G's built-in TLS client (AT+CCH*).
// We build requests ourselves because AT+HTTPPARA caps URLs at ~600 characters, too short for a
// Firebase ID token in "?auth=". One keep-alive connection carries consecutive requests to a host.
// Two instances (sessions 0 and 1) can be open at once, e.g. requests plus a long-lived stream.
class TlsClient : public HttpsTransport {
 public:
  TlsClient(AtPort& at, int session) : at_(at), session_(session) {}

  // Configures TLS and starts the CCH service. Call after the PDP context is up.
  bool start();
  // Stops the modem's TLS service (AT+CCHSTOP) so the next start() really restarts it. Needed
  // after the data connection drops (e.g. the modem changed networks): the old service keeps
  // refusing every CCHOPEN. Stops all sessions, so reset both clients together.
  void reset();

  // Sends one request and reads the full response. Reconnects (once) if the server closed
  // the connection. Content headers are sent when `body` is non-empty or the method isn't GET.
  bool request(const char* host, const char* method, const String& path, const String& body,
               HttpResponse& resp, const char* contentType = "application/json") override;
  const char* name() const override { return "cell"; }

  // Lower-level access for streaming: connect, send raw bytes, read what arrives in rx().
  bool connect(const char* host);
  bool send(const String& data);
  String& rx() { return at_.tlsRx[session_]; }
  bool connected() const { return open_ && !at_.tlsPeerClosed[session_]; }
  void poll(uint32_t timeoutMs) { at_.poll(timeoutMs); }  // moves pending +CCHRECV data into rx()
  void close() override;

 private:
  bool readResponse(HttpResponse& resp, uint32_t timeoutMs);

  AtPort& at_;
  const int session_;
  String host_;
  bool open_ = false;
  bool started_ = false;
};
