#pragma once
#include <Arduino.h>

// Line-oriented AT command helper for the SIM7670G.
// Also captures data pushed by the modem's TLS client (+CCHRECV) so payload bytes are never
// mistaken for command responses.
class AtPort {
 public:
  static constexpr int TLS_SESSIONS = 2;  // the modem supports CCH sessions 0 and 1

  void begin(HardwareSerial& s, int rxPin, int txPin, uint32_t baud);
  void end();

  // Sends `command`, collects response lines until OK / ERROR / +CME ERROR or timeout.
  // Returns true only on OK. `out` receives the response lines (echo stripped), '\n'-joined.
  bool cmd(const char* command, String* out = nullptr, uint32_t timeoutMs = 1000);

  // Reads lines until one contains `token`. Returns true if found. `out` gets that line.
  bool waitFor(const char* token, String* out, uint32_t timeoutMs);

  // Sends `command`, waits for the '>' prompt, writes `len` bytes, then waits for OK.
  bool sendPayload(const char* command, const uint8_t* data, size_t len, uint32_t timeoutMs = 5000);

  // Processes unsolicited output (TLS data, peer-closed notices) for up to `timeoutMs`.
  void poll(uint32_t timeoutMs);

  HardwareSerial* serial() { return port_; }
  bool verbose = true;  // echo AT traffic to the console

  // Per-session TLS receive buffers, appended by +CCHRECV.
  String tlsRx[TLS_SESSIONS];
  bool tlsPeerClosed[TLS_SESSIONS] = {false, false};

  // Set when the modem prints its boot banner ("RDY" / "*ATREADY:"), i.e. it restarted. Modem::begin()
  // clears it, so only a restart we didn't ask for stays set (e.g. a supply dip on battery).
  bool rebooted = false;

 private:
  bool readLine(String& line, uint32_t deadline);
  bool handleUrc(const String& line);
  HardwareSerial* port_ = nullptr;
};
