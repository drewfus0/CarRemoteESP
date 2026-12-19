#pragma once
#include <Arduino.h>

#include "AtPort.h"

struct GnssFix {
  bool valid = false;
  double lat = 0, lon = 0;
  float altM = 0, speedKmh = 0, courseDeg = 0, hdop = 99;
  int sats = 0;
};

struct NetInfo {
  int csq = 99;     // 0-31, 99 = unknown
  int rsrp = 0;     // dBm, 0 = unknown
  String plmn;      // e.g. "505-03"
  String band;      // e.g. "EUTRAN-BAND5"
  String tac;       // tracking area code, e.g. "0x767F" (LTE only)
  String cellId;    // serving cell ID, e.g. "8439604" (LTE only)
};

// SIM7670G control: UART link, LTE attach, signal info, GNSS.
class Modem {
 public:
  explicit Modem(AtPort& at) : at_(at) {}

  // Opens the UART and waits (up to `timeoutMs`) for the modem to answer AT.
  bool begin(uint32_t timeoutMs = 30000);

  // Radio on, waits for EPS registration, activates the PDP context.
  bool attach(uint32_t timeoutMs = 180000);
  bool isAttached();

  NetInfo netInfo();
  bool gnssPower(bool on);
  bool gnssRead(GnssFix& fix);

  AtPort& at() { return at_; }

 private:
  AtPort& at_;
};
