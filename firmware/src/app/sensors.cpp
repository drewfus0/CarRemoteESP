#include "sensors.h"

#include <Board.h>
#include <Wire.h>

#include "log.h"

static constexpr uint8_t SHT40_ADDR = 0x44;

// LIS2DH12 registers
static constexpr uint8_t LIS_WHO_AM_I = 0x0F, LIS_ID = 0x33;
static constexpr uint8_t LIS_CTRL1 = 0x20, LIS_CTRL2 = 0x21, LIS_CTRL3 = 0x22, LIS_CTRL4 = 0x23;
static constexpr uint8_t LIS_CTRL5 = 0x24, LIS_CTRL6 = 0x25, LIS_REFERENCE = 0x26;
static constexpr uint8_t LIS_INT1_CFG = 0x30, LIS_INT1_SRC = 0x31, LIS_INT1_THS = 0x32,
                         LIS_INT1_DUR = 0x33;
static constexpr uint8_t LIS_OUT_X_L = 0x28;

bool Sensors::write8(uint8_t addr, uint8_t reg, uint8_t v) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  Wire.write(v);
  return Wire.endTransmission() == 0;
}

bool Sensors::read8(uint8_t addr, uint8_t reg, uint8_t& v) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(addr, (uint8_t)1) != 1) return false;
  v = Wire.read();
  return true;
}

bool Sensors::gaugeRead16(uint8_t reg, uint16_t& v) {
  Wire.beginTransmission(GAUGE_ADDR);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(GAUGE_ADDR, (uint8_t)2) != 2) return false;
  v = (Wire.read() << 8) | Wire.read();
  return true;
}

bool Sensors::readN(uint8_t addr, uint8_t reg, uint8_t* buf, uint8_t n) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(addr, n) != n) return false;
  for (uint8_t i = 0; i < n; i++) buf[i] = Wire.read();
  return true;
}

static uint8_t sht40Crc(const uint8_t* d) {
  uint8_t crc = 0xFF;
  for (int i = 0; i < 2; i++) {
    crc ^= d[i];
    for (int b = 0; b < 8; b++) crc = (crc & 0x80) ? (crc << 1) ^ 0x31 : crc << 1;
  }
  return crc;
}

void Sensors::begin() {
  Wire.begin(PIN_GAUGE_SDA_V2, PIN_GAUGE_SCL_V2, 100000);
  uint16_t v;
  gauge_ = gaugeRead16(0x08, v);

  Wire.beginTransmission(SHT40_ADDR);
  sht_ = Wire.endTransmission() == 0;

  for (uint8_t addr : {0x18, 0x19}) {
    Wire.beginTransmission(addr);  // quiet presence check before a register read
    if (Wire.endTransmission() != 0) continue;
    uint8_t id;
    if (read8(addr, LIS_WHO_AM_I, id) && id == LIS_ID) {
      accelAddr_ = addr;
      break;
    }
  }
  for (uint8_t addr : {0x76, 0x77}) {
    Wire.beginTransmission(addr);
    if (Wire.endTransmission() == 0 && bmeBegin(addr)) break;
  }
  LOG("[sensors] gauge=%d cabin=%s lis2dh12=%s\n", gauge_, cabinSensor(),
                accelAddr_ ? String(accelAddr_, HEX).c_str() : "no");
}

bool Sensors::readBattery(int& mv, float& pct) {
  uint16_t vcell, soc;
  if (!gauge_ || !gaugeRead16(0x02, vcell) || !gaugeRead16(0x04, soc)) return false;
  mv = (int)(vcell * 0.078125f);
  pct = min(100.0f, soc / 256.0f);
  return mv > 2500;  // below this there is no cell (or the battery switch is off)
}

bool Sensors::readCrate(float& pctPerHour) {
  uint16_t v;
  if (!gauge_ || !gaugeRead16(0x16, v)) return false;
  pctPerHour = (int16_t)v * 0.208f;
  return true;
}

bool Sensors::bmeBegin(uint8_t addr) {
  uint8_t id;
  if (!read8(addr, 0xD0, id) || (id != 0x58 && id != 0x60)) return false;
  uint8_t t[6];
  if (!readN(addr, 0x88, t, 6)) return false;
  digT1_ = t[0] | (t[1] << 8);
  digT2_ = (int16_t)(t[2] | (t[3] << 8));
  digT3_ = (int16_t)(t[4] | (t[5] << 8));
  bmeHum_ = id == 0x60;
  if (bmeHum_) {
    uint8_t h[7];
    if (!read8(addr, 0xA1, digH1_) || !readN(addr, 0xE1, h, 7)) return false;
    digH2_ = (int16_t)(h[0] | (h[1] << 8));
    digH3_ = h[2];
    digH4_ = (int16_t)((int8_t)h[3] * 16 | (h[4] & 0x0F));
    digH5_ = (int16_t)((int8_t)h[5] * 16 | (h[4] >> 4));
    digH6_ = (int8_t)h[6];
  }
  write8(addr, 0xF5, 0x00);  // no IIR filter, no standby
  write8(addr, 0xF4, 0x00);  // sleep (~0.1 uA) between forced measurements
  bmeAddr_ = addr;
  return true;
}

// One forced-mode measurement (temperature x1, humidity x1, pressure skipped), datasheet
// integer compensation.
bool Sensors::bmeRead(float& c, float& rh) {
  if (bmeHum_) write8(bmeAddr_, 0xF2, 0x01);   // osrs_h x1 (takes effect on the ctrl_meas write)
  if (!write8(bmeAddr_, 0xF4, 0x21)) return false;  // osrs_t x1, osrs_p skip, forced
  uint32_t t0 = millis();
  uint8_t st = 0x08;
  do {
    delay(3);
    if (!read8(bmeAddr_, 0xF3, st)) return false;
  } while ((st & 0x08) && millis() - t0 < 50);
  uint8_t d[5];
  if (!readN(bmeAddr_, 0xFA, d, bmeHum_ ? 5 : 3)) return false;
  int32_t adcT = ((int32_t)d[0] << 12) | ((int32_t)d[1] << 4) | (d[2] >> 4);
  if (adcT == 0x80000) return false;  // measurement skipped / not ready
  int32_t var1 = ((((adcT >> 3) - ((int32_t)digT1_ << 1))) * (int32_t)digT2_) >> 11;
  int32_t var2 = (((((adcT >> 4) - (int32_t)digT1_) * ((adcT >> 4) - (int32_t)digT1_)) >> 12) *
                  (int32_t)digT3_) >> 14;
  int32_t tFine = var1 + var2;
  c = ((tFine * 5 + 128) >> 8) / 100.0f;
  rh = NAN;
  if (bmeHum_) {
    int32_t adcH = ((int32_t)d[3] << 8) | d[4];
    if (adcH == 0x8000) return true;
    int32_t v = tFine - 76800;
    v = (((((adcH << 14) - ((int32_t)digH4_ << 20) - ((int32_t)digH5_ * v)) + 16384) >> 15) *
         (((((((v * (int32_t)digH6_) >> 10) * (((v * (int32_t)digH3_) >> 11) + 32768)) >> 10) +
            2097152) * (int32_t)digH2_ + 8192) >> 14));
    v = v - (((((v >> 15) * (v >> 15)) >> 7) * (int32_t)digH1_) >> 4);
    v = constrain(v, 0, 419430400);
    rh = (v >> 12) / 1024.0f;
  }
  return true;
}

bool Sensors::readCabin(float& c, float& rh) {
  if (!sht_) return bmeAddr_ && bmeRead(c, rh);
  Wire.beginTransmission(SHT40_ADDR);
  Wire.write(0xFD);  // measure, high precision
  if (Wire.endTransmission() != 0) return false;
  delay(10);
  uint8_t d[6];
  if (Wire.requestFrom(SHT40_ADDR, (uint8_t)6) != 6) return false;
  for (auto& b : d) b = Wire.read();
  if (sht40Crc(d) != d[2] || sht40Crc(d + 3) != d[5]) return false;
  c = -45.0f + 175.0f * ((d[0] << 8) | d[1]) / 65535.0f;
  rh = constrain(-6.0f + 125.0f * ((d[3] << 8) | d[4]) / 65535.0f, 0.0f, 100.0f);
  return true;
}

void Sensors::armMotion(uint16_t thresholdMg, uint8_t durationSamples) {
  if (!accelAddr_) return;
  write8(accelAddr_, LIS_CTRL1, 0x2F);  // 10 Hz, low-power mode, X/Y/Z on (~6 uA)
  write8(accelAddr_, LIS_CTRL2, 0x01);  // high-pass filter on INT1: ignore gravity/orientation
  write8(accelAddr_, LIS_CTRL3, 0x40);  // IA1 interrupt to INT1
  write8(accelAddr_, LIS_CTRL4, 0x00);  // +/-2 g
  write8(accelAddr_, LIS_CTRL5, 0x08);  // latch INT1 until INT1_SRC is read
  write8(accelAddr_, LIS_CTRL6, 0x02);  // INT pins active-low
  write8(accelAddr_, LIS_INT1_THS, constrain(thresholdMg / 16, 1, 127));  // 16 mg/LSB at 2 g
  write8(accelAddr_, LIS_INT1_DUR, durationSamples > 127 ? 127 : durationSamples);  // samples (1/ODR) over the threshold
  uint8_t ref;
  read8(accelAddr_, LIS_REFERENCE, ref);  // resets the high-pass filter to the current position
  write8(accelAddr_, LIS_INT1_CFG, 0x2A);  // OR of X/Y/Z high events
  motionLatched();
}

bool Sensors::readAccelMg(int16_t& x, int16_t& y, int16_t& z) {
  uint8_t d[6];
  if (!accelAddr_ || !readN(accelAddr_, LIS_OUT_X_L | 0x80, d, 6)) return false;  // 0x80: auto-increment
  // Low-power mode is 8-bit, left-justified in the high byte: 16 mg per step at +/-2 g.
  x = (int8_t)d[1] * 16;
  y = (int8_t)d[3] * 16;
  z = (int8_t)d[5] * 16;
  return true;
}

bool Sensors::motionLatched() {
  uint8_t src = 0;
  if (!accelAddr_ || !read8(accelAddr_, LIS_INT1_SRC, src)) return false;
  return src & 0x40;  // IA
}
