#include "status_led.h"

#include <Board.h>
#include <driver/gpio.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

namespace {

struct Rgb {
  uint8_t r, g, b;
};

// Each step is 100 ms: 'A' = colour a, 'B' = colour b, '.' = dark. An empty pattern is solid a.
struct Look {
  Rgb a, b;
  const char* pattern;
  bool loop;
};

constexpr uint32_t STEP_MS = 100;

// Kept dim: the car battery pays for every mA while awake.
const Look LOOKS[] = {
    /* Off     */ {{0, 0, 0}, {0, 0, 0}, "", false},
    /* Boot    */ {{8, 8, 8}, {0, 0, 0}, "", false},
    /* Wifi    */ {{0, 20, 20}, {0, 0, 0}, "", false},
    /* Lte     */ {{0, 0, 40}, {0, 0, 0}, "", false},
    /* Gnss    */ {{20, 20, 0}, {0, 0, 0}, "", false},
    /* Send    */ {{16, 16, 16}, {0, 0, 0}, "", false},
    /* Ota     */ {{30, 0, 30}, {0, 0, 0}, "AAAA....", true},
    /* Live    */ {{8, 0, 8}, {0, 0, 0}, "", false},
    /* Ok      */ {{0, 20, 0}, {0, 0, 0}, "AAAAAAA.", false},
    /* OkCell  */ {{0, 20, 0}, {0, 0, 40}, "AAAAA.B.", false},
    /* Queued  */ {{20, 20, 0}, {0, 0, 0}, "AA.AA...", false},
    /* Fail    */ {{40, 0, 0}, {0, 0, 0}, "AA.AA...", false},
    /* LowBatt */ {{40, 0, 0}, {0, 0, 0}, "A.A.A...", false},
};

SemaphoreHandle_t lock = nullptr;
esp_timer_handle_t timer = nullptr;
Led current = Led::Off;
uint8_t step = 0;
volatile bool played = true;  // pattern has run through once

// This board's LED takes red and green the other way round from neopixelWrite's order (drive test
// 2026-11-13: successful reports showed red, failures green), so swap them here.
void write(Rgb c) { neopixelWrite(PIN_RGB_LED, c.g, c.r, c.b); }

Rgb colourAt(const Look& l, uint8_t i) {
  char s = l.pattern[i];
  return s == 'A' ? l.a : s == 'B' ? l.b : Rgb{0, 0, 0};
}

void tick(void*) {
  xSemaphoreTake(lock, portMAX_DELAY);
  const Look& l = LOOKS[(int)current];
  size_t n = strlen(l.pattern);
  if (n) {
    step++;
    if (step >= n) {
      played = true;
      if (l.loop) {
        step = 0;
      } else {
        esp_timer_stop(timer);
        write(l.a);  // hold the colour once played
        xSemaphoreGive(lock);
        return;
      }
    }
    write(colourAt(l, step));
  }
  xSemaphoreGive(lock);
}

// Phase code on the PPK2 marker pins. Nothing else is on these pins, so driving them costs nothing.
void writePhase(Led state) {
  for (int i = 0; i < 4; i++) digitalWrite(PIN_PHASE[i], ((uint8_t)state >> i) & 1);
}

void ensureInit() {
  if (lock) return;
  for (int pin : PIN_PHASE) {
    gpio_hold_dis((gpio_num_t)pin);  // held low through the last deep sleep
    pinMode(pin, OUTPUT);
  }
  lock = xSemaphoreCreateMutex();
  esp_timer_create_args_t args = {};
  args.callback = tick;
  args.name = "led";
  esp_timer_create(&args, &timer);
}

}  // namespace

namespace statusled {

void set(Led state) {
  ensureInit();
  xSemaphoreTake(lock, portMAX_DELAY);
  esp_timer_stop(timer);  // no-op if not running
  current = state;
  writePhase(state);
  step = 0;
  const Look& l = LOOKS[(int)state];
  if (l.pattern[0]) {
    played = false;
    write(colourAt(l, 0));
    esp_timer_start_periodic(timer, STEP_MS * 1000);
  } else {
    played = true;
    write(l.a);
  }
  xSemaphoreGive(lock);
}

Led get() { return current; }

void holdPhasePins() {
  ensureInit();
  for (int pin : PIN_PHASE) gpio_hold_en((gpio_num_t)pin);
}

void finish(uint32_t maxMs) {
  uint32_t t0 = millis();
  while (!played && millis() - t0 < maxMs) delay(STEP_MS / 2);
}

}  // namespace statusled
