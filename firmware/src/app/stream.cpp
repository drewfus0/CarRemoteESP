#include "stream.h"

#include <ArduinoJson.h>

#include "config.h"
#include "google_roots.h"
#include "log.h"

static constexpr uint32_t STREAM_IDLE_TIMEOUT_MS = 90000;

static String headerValue(const String& headers, const char* name) {
  String lower = headers;
  lower.toLowerCase();
  String key = String("\r\n") + name + ":";
  key.toLowerCase();
  int i = lower.indexOf(key);
  if (i < 0) return "";
  int start = i + key.length();
  int end = headers.indexOf("\r\n", start);
  String v = headers.substring(start, end < 0 ? headers.length() : end);
  v.trim();
  return v;
}

// ---------------------------------------------------------------------------
// Wi-Fi link

bool WifiStreamLink::connect(const char* host) {
  close();
  client_.setCACert(GOOGLE_ROOTS_PEM);
  client_.setHandshakeTimeout(20);  // seconds
  open_ = client_.connect(host, 443);
  if (!open_) {
    char err[100] = "";
    client_.lastError(err, sizeof(err));
    LOG("[stream] Wi-Fi TLS to %s failed: %s\n", host, err);
    return false;
  }
  counter_.opens++;
  return true;
}

bool WifiStreamLink::send(const String& data) {
  size_t n = client_.write((const uint8_t*)data.c_str(), data.length());
  counter_.bytesSent += n;
  return n == data.length();
}

void WifiStreamLink::poll(uint32_t timeoutMs) {
  uint32_t deadline = millis() + timeoutMs;
  do {
    int a;
    while ((a = client_.available()) > 0) {
      uint8_t buf[512];
      int r = client_.read(buf, min(a, (int)sizeof(buf)));
      if (r <= 0) break;
      rx_.concat((const char*)buf, r);
    }
    if (!timeoutMs) break;
    delay(5);
  } while ((int32_t)(deadline - millis()) > 0);
}

void WifiStreamLink::close() {
  client_.stop();
  open_ = false;
  rx_ = "";
}

// ---------------------------------------------------------------------------
// Stream

void CommandStream::setLink(StreamLink& link) {
  if (&link == link_) return;
  close();
  link_ = &link;
  host_ = "";
  nextAttemptMs_ = 0;
  failures_ = 0;
}

bool CommandStream::healthy() const {
  return open_ && link_->connected() && millis() - lastActivityMs_ < STREAM_IDLE_TIMEOUT_MS;
}

void CommandStream::close() {
  if (open_) link_->close();
  open_ = false;
  text_ = "";
}

bool CommandStream::open(const String& path) {
  close();
  if (!fb_.ensureToken()) {
    LOG("[stream] no token\n");
    return false;
  }
  for (int hop = 0; hop < 2; hop++) {  // follow at most one redirect
    const char* host = host_.length() ? host_.c_str() : FIREBASE_DB_HOST;
    if (!link_->connect(host)) {
      LOG("[stream] connect failed\n");
      return false;
    }
    String req = "GET " + path + ".json?auth=" + fb_.idToken() + " HTTP/1.1\r\nHost: " + host +
                 "\r\nUser-Agent: CarRemoteESP\r\nAccept: text/event-stream\r\n\r\n";
    if (!link_->send(req)) {
      LOG("[stream] send failed\n");
      return false;
    }

    // Wait for the response headers.
    uint32_t deadline = millis() + 20000;
    int hdrEnd = -1;
    while (hdrEnd < 0 && (int32_t)(deadline - millis()) > 0 && link_->connected()) {
      link_->poll(20);
      hdrEnd = link_->rx().indexOf("\r\n\r\n");
    }
    if (hdrEnd < 0) {
      LOG("[stream] no response headers (connected=%d, %u bytes)\n", link_->connected(), link_->rx().length());
      return false;
    }
    String headers = link_->rx().substring(0, hdrEnd);
    link_->rx().remove(0, hdrEnd + 4);
    link_->countRecv(hdrEnd + 4);
    int status = headers.substring(9, 12).toInt();

    if (status == 307 || status == 302 || status == 301) {
      String loc = headerValue(headers, "Location");  // https://<host>/<path>...
      int s = loc.indexOf("://");
      int e = loc.indexOf('/', s + 3);
      host_ = loc.substring(s + 3, e < 0 ? loc.length() : e);
      LOG("[stream] redirected to %s\n", host_.c_str());
      continue;
    }
    if (status == 401) fb_.invalidateToken();
    if (status != 200) {
      LOG("[stream] HTTP %d\n", status);
      link_->close();
      return false;
    }
    chunked_ = headerValue(headers, "Transfer-Encoding").equalsIgnoreCase("chunked");
    chunkLeft_ = 0;
    text_ = "";
    open_ = true;
    lastActivityMs_ = millis();
    LOG("[stream] open over %s%s\n", link_->name(), chunked_ ? " (chunked)" : "");
    return true;
  }
  return false;
}

// Moves bytes from the TLS buffer into text_, removing chunked framing if present.
void CommandStream::decodeBody() {
  link_->poll(0);
  String& raw = link_->rx();
  size_t before = raw.length();
  if (!before) return;
  if (!chunked_) {
    text_ += raw;
    raw = "";
  }
  while (raw.length()) {
    if (chunkLeft_ == 0) {
      int le = raw.indexOf("\r\n");
      if (le < 0) break;  // wait for the rest of the size line
      String size = raw.substring(0, le);
      raw.remove(0, le + 2);
      if (size.isEmpty()) continue;  // CRLF that ends the previous chunk
      chunkLeft_ = strtol(size.c_str(), nullptr, 16);
      if (chunkLeft_ == 0) {  // end of stream
        open_ = false;
        break;
      }
    } else {
      size_t take = min((size_t)chunkLeft_, (size_t)raw.length());
      text_ += raw.substring(0, take);
      raw.remove(0, take);
      chunkLeft_ -= take;
    }
  }
  link_->countRecv(before - raw.length());
}

// Parses complete events ("event: X\ndata: Y\n\n"). Sets `changed` if the value changed.
bool CommandStream::parseEvents(String& json, bool& changed) {
  for (;;) {
    int end = text_.indexOf("\n\n");
    if (end < 0) return true;
    String block = text_.substring(0, end);
    text_.remove(0, end + 2);
    block.replace("\r", "");
    String event, data;
    int nl;
    while (block.length()) {
      nl = block.indexOf('\n');
      String line = nl < 0 ? block : block.substring(0, nl);
      block = nl < 0 ? "" : block.substring(nl + 1);
      if (line.startsWith("event:")) event = line.substring(6);
      else if (line.startsWith("data:")) data += line.substring(5);
    }
    event.trim();
    data.trim();
    lastActivityMs_ = millis();

    if (event == "put" || event == "patch") {
      // data: {"path":"/","data":<value>}. A put at the root gives us the whole value;
      // anything partial means "fetch it".
      JsonDocument doc;
      changed = true;
      json = "";
      if (event == "put" && !deserializeJson(doc, data) && doc["path"] == "/") {
        serializeJson(doc["data"], json);
      }
    } else if (event == "auth_revoked" || event == "cancel") {
      LOG("[stream] %s\n", event.c_str());
      if (event == "auth_revoked") fb_.invalidateToken();
      return false;
    }
    // "keep-alive" needs nothing beyond the activity timestamp.
  }
}

bool CommandStream::service(const String& path, String& json) {
  if (!open_) {
    if ((int32_t)(millis() - nextAttemptMs_) < 0) return false;
    if (!open(path)) {
      failures_++;
      nextAttemptMs_ = millis() + min<uint32_t>(300000, 5000u << min<uint32_t>(failures_, 6));  // back off
      close();
      return false;
    }
    failures_ = 0;
  }
  bool changed = false;
  decodeBody();
  bool ok = parseEvents(json, changed);
  if (!ok || !link_->connected() || !open_ || millis() - lastActivityMs_ > STREAM_IDLE_TIMEOUT_MS) {
    LOG("[stream] closed; will reopen\n");
    close();
    nextAttemptMs_ = millis() + 2000;
  }
  return changed;
}
