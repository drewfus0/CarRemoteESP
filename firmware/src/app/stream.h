#pragma once
#include <Arduino.h>
#include <HttpsTransport.h>
#include <TlsClient.h>
#include <WiFiClientSecure.h>

#include "firebase.h"

// Where a stream's bytes come from: the modem's TLS session (cellular) or a Wi-Fi TLS socket.
class StreamLink {
 public:
  virtual ~StreamLink() = default;
  virtual bool connect(const char* host) = 0;
  virtual bool send(const String& data) = 0;
  virtual String& rx() = 0;              // bytes received and not yet consumed
  virtual bool connected() = 0;
  virtual void poll(uint32_t timeoutMs) = 0;  // move newly arrived bytes into rx()
  virtual void close() = 0;
  virtual void countRecv(size_t n) = 0;  // add to the right data counter
  virtual const char* name() const = 0;
};

// Cellular: session 1 of the modem's TLS client.
class CellStreamLink : public StreamLink {
 public:
  explicit CellStreamLink(TlsClient& tls) : tls_(tls) {}
  bool connect(const char* host) override { return tls_.connect(host); }
  bool send(const String& data) override { return tls_.send(data); }
  String& rx() override { return tls_.rx(); }
  bool connected() override { return tls_.connected(); }
  void poll(uint32_t timeoutMs) override { tls_.poll(timeoutMs); }
  void close() override { tls_.close(); }
  void countRecv(size_t n) override { tls_.bytesRecv += n; }
  const char* name() const override { return "cell"; }

 private:
  TlsClient& tls_;
};

// Wi-Fi: its own TLS socket (requests keep using WifiHttps), counted as Wi-Fi data.
class WifiStreamLink : public StreamLink {
 public:
  explicit WifiStreamLink(HttpsTransport& counter) : counter_(counter) {}
  bool connect(const char* host) override;
  bool send(const String& data) override;
  String& rx() override { return rx_; }
  bool connected() override { return open_ && (client_.connected() || client_.available()); }
  void poll(uint32_t timeoutMs) override;
  void close() override;
  void countRecv(size_t n) override { counter_.bytesRecv += n; }
  const char* name() const override { return "wifi"; }

 private:
  WiFiClientSecure client_;
  HttpsTransport& counter_;
  String rx_;
  bool open_ = false;
};

// Firebase REST streaming (Server-Sent Events) on its own TLS session, so commands arrive within
// seconds while the device is awake. Firebase sends a keep-alive event every ~30 s, which also
// stops the mobile network from closing the idle connection.
class CommandStream {
 public:
  CommandStream(StreamLink& link, FirebaseClient& fb) : link_(&link), fb_(fb) {}

  // Switch to another link (closes the current stream).
  void setLink(StreamLink& link);
  const char* linkName() const { return link_->name(); }

  // Call often. Keeps the stream open and parses incoming events. Returns true when the watched
  // value changed: `json` then holds the new value, or is empty if it must be fetched with a GET.
  bool service(const String& path, String& json);

  // Open and heard from within the last 90 s.
  bool healthy() const;

  void close();

 private:
  bool open(const String& path);
  bool parseEvents(String& json, bool& changed);
  void decodeBody();

  StreamLink* link_;
  FirebaseClient& fb_;
  String host_;  // set if Firebase redirected us to another server
  bool open_ = false;
  bool chunked_ = false;
  long chunkLeft_ = 0;
  String text_;  // decoded event-stream text not yet parsed
  uint32_t lastActivityMs_ = 0;
  uint32_t nextAttemptMs_ = 0;
  uint32_t failures_ = 0;
};
