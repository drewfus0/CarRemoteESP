#pragma once
#include <Arduino.h>

// I2C sensors on the shared bus (GPIO15/16). Each is optional and detected at start-up:
//   MAX17048 fuel gauge (on the board), SHT40 or BMP280/BME280 cabin temp, LIS2DH12 accelerometer.
class Sensors {
 public:
  void begin();

  bool hasGauge() const { return gauge_; }
  bool hasCabin() const { return sht_ || bmeAddr_; }
  const char* cabinSensor() const { return sht_ ? "sht40" : bmeAddr_ ? (bmeHum_ ? "bme280" : "bmp280") : "none"; }
  bool hasMotion() const { return accelAddr_ != 0; }

  // Cell voltage (mV) and state of charge. Returns false if no gauge or no cell fitted.
  bool readBattery(int& mv, float& pct);
  // Charge (+) or discharge (-) rate from the gauge, % per hour (MAX17048 CRATE).
  bool readCrate(float& pctPerHour);

  // Cabin temperature (°C) and relative humidity (%).
  bool readCabin(float& c, float& rh);

  // Configures the LIS2DH12 to pull INT1 low (latched) when acceleration changes by more than
  // `thresholdMg`. Clears any pending event.
  void armMotion(uint16_t thresholdMg, uint8_t durationSamples = 0);

  // True if a motion event latched since the last call; clears the latch.
  bool motionLatched();

  // Raw acceleration in mg (low-power mode: 16 mg steps, gravity included). For logging how hard
  // a motion wake shook the board, to tune the threshold (0.20).
  bool readAccelMg(int16_t& x, int16_t& y, int16_t& z);

 private:
  bool write8(uint8_t addr, uint8_t reg, uint8_t v);
  bool read8(uint8_t addr, uint8_t reg, uint8_t& v);
  bool gaugeRead16(uint8_t reg, uint16_t& v);
  bool readN(uint8_t addr, uint8_t reg, uint8_t* buf, uint8_t n);
  bool bmeBegin(uint8_t addr);
  bool bmeRead(float& c, float& rh);

  bool gauge_ = false;
  bool sht_ = false;
  uint8_t accelAddr_ = 0;

  // BMP280 (chip id 0x58) / BME280 (0x60, adds humidity) at 0x76 or 0x77
  uint8_t bmeAddr_ = 0;
  bool bmeHum_ = false;
  uint16_t digT1_ = 0;
  int16_t digT2_ = 0, digT3_ = 0;
  uint8_t digH1_ = 0, digH3_ = 0;
  int16_t digH2_ = 0, digH4_ = 0, digH5_ = 0;
  int8_t digH6_ = 0;
};
