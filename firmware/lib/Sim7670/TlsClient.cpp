#include "TlsClient.h"

static constexpr size_t SEND_CHUNK = 512;  // bytes per AT+CCHSEND

bool TlsClient::start() {
  if (started_) return true;
  // TLS without certificate verification (authmode 0) for now. Phase 7 loads Google's root CAs
  // with AT+CCERTDOWN and switches to authmode 1.
  at_.cmd("AT+CSSLCFG=\"sslversion\",0,4");
  at_.cmd("AT+CSSLCFG=\"authmode\",0,0");
  at_.cmd("AT+CSSLCFG=\"enableSNI\",0,1");
  at_.cmd("AT+CCHSET=1,0");  // report send results; push received data as +CCHRECV
  // ERROR here usually means the service is already running (e.g. after ESP32 deep sleep).
  if (at_.cmd("AT+CCHSTART", nullptr, 10000)) at_.waitFor("+CCHSTART:", nullptr, 3000);
  started_ = true;
  return true;
}

void TlsClient::reset() {
  close();
  // ERROR just means the service was already stopped (by the other client's reset).
  if (at_.cmd("AT+CCHSTOP", nullptr, 10000)) at_.waitFor("+CCHSTOP:", nullptr, 5000);
  started_ = false;
}

bool TlsClient::connect(const char* host) {
  close();
  String c = String("AT+CCHSSLCFG=") + session_ + ",0";
  if (!at_.cmd(c.c_str())) return false;
  c = String("AT+CCHOPEN=") + session_ + ",\"" + host + "\",443,2";
  String line;
  if (!at_.cmd(c.c_str(), nullptr, 10000)) return false;
  if (!at_.waitFor((String("+CCHOPEN: ") + session_).c_str(), &line, 30000)) return false;
  if (!line.endsWith(",0")) return false;  // "+CCHOPEN: <session>,<err>"
  host_ = host;
  open_ = true;
  at_.tlsPeerClosed[session_] = false;
  rx() = "";
  opens++;
  return true;
}

void TlsClient::close() {
  // Always try: after a failed request the modem may still hold the session open.
  // ERROR just means there was nothing to close.
  if (started_) {
    String c = String("AT+CCHCLOSE=") + session_;
    if (at_.cmd(c.c_str(), nullptr, 5000)) at_.waitFor("+CCHCLOSE:", nullptr, 5000);
  }
  open_ = false;
  rx() = "";
}

bool TlsClient::send(const String& data) {
  for (size_t i = 0; i < data.length(); i += SEND_CHUNK) {
    size_t n = min(SEND_CHUNK, data.length() - i);
    String c = String("AT+CCHSEND=") + session_ + "," + n;
    if (!at_.sendPayload(c.c_str(), (const uint8_t*)data.c_str() + i, n)) return false;
  }
  bytesSent += data.length();
  return true;
}

// Decodes a chunked body. Returns true once the terminating zero-length chunk has arrived.
static bool dechunk(const String& in, String& out) {
  out = "";
  int pos = 0;
  for (;;) {
    int le = in.indexOf("\r\n", pos);
    if (le < 0) return false;
    long n = strtol(in.substring(pos, le).c_str(), nullptr, 16);
    if (n == 0) return (int)in.length() >= le + 4;
    if ((int)in.length() < le + 2 + n + 2) return false;
    out += in.substring(le + 2, le + 2 + n);
    pos = le + 2 + n + 2;
  }
}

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

bool TlsClient::readResponse(HttpResponse& resp, uint32_t timeoutMs) {
  uint32_t deadline = millis() + timeoutMs;
  bool& peerClosed = at_.tlsPeerClosed[session_];
  while ((int32_t)(deadline - millis()) > 0) {
    at_.poll(20);
    String& buf = rx();
    int hdrEnd = buf.indexOf("\r\n\r\n");
    if (hdrEnd < 0) {
      if (peerClosed) return false;
      continue;
    }
    String headers = buf.substring(0, hdrEnd);
    int bodyStart = hdrEnd + 4;
    if (!headers.startsWith("HTTP/1.")) return false;
    resp.status = headers.substring(9, 12).toInt();
    resp.date = headerValue(headers, "Date");

    String te = headerValue(headers, "Transfer-Encoding");
    String cl = headerValue(headers, "Content-Length");
    bool done = false;
    int consumed = 0;
    if (te.equalsIgnoreCase("chunked")) {
      String body;
      done = dechunk(buf.substring(bodyStart), body);
      if (done) {
        resp.body = body;
        consumed = buf.length();
      }
    } else if (cl.length()) {
      int len = cl.toInt();
      if ((int)buf.length() >= bodyStart + len) {
        resp.body = buf.substring(bodyStart, bodyStart + len);
        consumed = bodyStart + len;
        done = true;
      }
    } else if (resp.status == 204 || resp.status == 304) {
      resp.body = "";
      consumed = bodyStart;
      done = true;
    } else if (peerClosed) {  // body delimited by connection close
      resp.body = buf.substring(bodyStart);
      consumed = buf.length();
      done = true;
    }
    if (done) {
      bytesRecv += consumed;
      buf.remove(0, consumed);
      if (headerValue(headers, "Connection").equalsIgnoreCase("close")) peerClosed = true;
      return true;
    }
    if (peerClosed) return false;
  }
  return false;
}

bool TlsClient::request(const char* host, const char* method, const String& path,
                        const String& body, HttpResponse& resp, const char* contentType) {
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
    if (!connected() || host_ != host) {
      if (!connect(host)) continue;
    }
    rx() = "";
    if (send(req) && readResponse(resp, 30000)) return true;
    open_ = false;  // stale keep-alive connection; reconnect and retry once
  }
  return false;
}
