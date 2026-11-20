#include "AtPort.h"

void AtPort::begin(HardwareSerial& s, int rxPin, int txPin, uint32_t baud) {
  port_ = &s;
  port_->setRxBufferSize(4096);
  port_->begin(baud, SERIAL_8N1, rxPin, txPin);
}

void AtPort::end() {
  if (port_) port_->end();
}

bool AtPort::readLine(String& line, uint32_t deadline) {
  line = "";
  while ((int32_t)(deadline - millis()) > 0) {
    while (port_->available()) {
      char c = port_->read();
      if (c == '\n') {
        line.trim();
        if (line.length()) return true;
      } else if (c != '\r') {
        line += c;
      }
    }
    delay(1);
  }
  line.trim();
  return line.length() > 0;
}

// Returns true if `line` was an unsolicited result this class consumes.
bool AtPort::handleUrc(const String& line) {
  if (line.startsWith("+CCHRECV: DATA,")) {
    // "+CCHRECV: DATA,<session>,<len>" followed by exactly <len> raw bytes.
    int session = line.substring(15).toInt();
    int len = line.substring(line.lastIndexOf(',') + 1).toInt();
    String* rx = (session >= 0 && session < TLS_SESSIONS) ? &tlsRx[session] : nullptr;
    uint32_t deadline = millis() + 3000;
    while (len > 0 && (int32_t)(deadline - millis()) > 0) {
      while (len > 0 && port_->available()) {
        char c = port_->read();
        if (rx) *rx += c;
        len--;
      }
      if (len) delay(1);
    }
    return true;
  }
  if (line.startsWith("+CCH_PEER_CLOSED:") || line.startsWith("+CCHCLOSE:")) {
    // "+CCH_PEER_CLOSED: <session>" / "+CCHCLOSE: <session>,<err>"
    int session = line.substring(line.indexOf(':') + 1).toInt();
    if (session >= 0 && session < TLS_SESSIONS) tlsPeerClosed[session] = true;
    return true;
  }
  if (line == "RDY" || line.startsWith("*ATREADY")) {
    rebooted = true;
    if (verbose) Serial.printf("  < %s (modem boot)\n", line.c_str());
    return true;
  }
  return line.startsWith("+CCHSEND:") || line.startsWith("+CCHEVENT:");
}

void AtPort::poll(uint32_t timeoutMs) {
  String line;
  uint32_t deadline = millis() + timeoutMs;
  do {
    while (port_->available()) {
      if (!readLine(line, millis() + 200)) break;
      if (!handleUrc(line) && verbose) Serial.printf("  < %s\n", line.c_str());
    }
    if (timeoutMs) delay(1);
  } while ((int32_t)(deadline - millis()) > 0);
}

bool AtPort::cmd(const char* command, String* out, uint32_t timeoutMs) {
  poll(0);
  if (verbose) Serial.printf("  > %s\n", command);
  port_->print(command);
  port_->print("\r");

  String collected, line;
  uint32_t deadline = millis() + timeoutMs;
  while (readLine(line, deadline)) {
    if (line == command) continue;  // echo
    if (handleUrc(line)) continue;
    if (verbose) Serial.printf("  < %s\n", line.c_str());
    if (line == "OK") {
      if (out) *out = collected;
      return true;
    }
    if (line == "ERROR" || line.startsWith("+CME ERROR") || line.startsWith("+CMS ERROR")) {
      if (out) *out = collected.length() ? collected + "\n" + line : line;
      return false;
    }
    if (collected.length()) collected += '\n';
    collected += line;
  }
  if (verbose) Serial.println("  ! timeout");
  if (out) *out = collected;
  return false;
}

bool AtPort::waitFor(const char* token, String* out, uint32_t timeoutMs) {
  String line;
  uint32_t deadline = millis() + timeoutMs;
  while (readLine(line, deadline)) {
    if (line.indexOf(token) >= 0) {
      if (verbose) Serial.printf("  < %s\n", line.c_str());
      if (out) *out = line;
      handleUrc(line);  // e.g. waiting for +CCHCLOSE still records the close
      return true;
    }
    if (handleUrc(line)) continue;
    if (verbose) Serial.printf("  < %s\n", line.c_str());
  }
  return false;
}

bool AtPort::sendPayload(const char* command, const uint8_t* data, size_t len, uint32_t timeoutMs) {
  poll(0);
  port_->print(command);
  port_->print("\r");

  // The '>' prompt has no line ending, so scan characters rather than lines.
  String line;
  bool prompt = false;
  uint32_t deadline = millis() + timeoutMs;
  while (!prompt && (int32_t)(deadline - millis()) > 0) {
    while (port_->available()) {
      char c = port_->read();
      if (c == '>') {
        prompt = true;
        break;
      }
      if (c == '\n') {
        line.trim();
        if (line.length() && !handleUrc(line)) {
          if (verbose) Serial.printf("  < %s\n", line.c_str());
          if (line == "ERROR" || line.startsWith("+CME ERROR")) return false;
        }
        line = "";
      } else if (c != '\r') {
        line += c;
      }
    }
    if (!prompt) delay(1);
  }
  if (!prompt) {
    if (verbose) Serial.printf("  ! no prompt for %s\n", command);
    return false;
  }
  port_->write(data, len);

  deadline = millis() + timeoutMs;
  while (readLine(line, deadline)) {
    if (handleUrc(line)) continue;
    if (line == "OK") return true;
    if (verbose) Serial.printf("  < %s\n", line.c_str());
    if (line == "ERROR" || line.startsWith("+CME ERROR")) return false;
  }
  return false;
}
