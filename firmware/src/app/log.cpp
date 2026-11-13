#include "log.h"

#include <esp_attr.h>
#include <time.h>

// RTC slow memory is small (8 KB, shared with the Firebase token and app state), so 3 KB.
static constexpr size_t LOG_SIZE = 3072;
static constexpr uint32_t LOG_MAGIC = 0x10C0FFEE;

struct LogRing {
  uint32_t magic;
  uint32_t start;  // index of the oldest byte
  uint32_t len;    // bytes in use
  uint32_t debug;  // debug level on
  char buf[LOG_SIZE];
};
RTC_NOINIT_ATTR static LogRing ring;

static uint32_t wake_ = 0;
static bool atLineStart_ = true;

static bool ringValid() { return ring.magic == LOG_MAGIC && ring.start < LOG_SIZE && ring.len <= LOG_SIZE; }

void logBegin(uint32_t wake, bool powerOn) {
  wake_ = wake;
  if (powerOn || !ringValid()) {
    ring.magic = LOG_MAGIC;
    ring.start = 0;
    ring.len = 0;
    ring.debug = 0;
  }
}

void logSetDebug(bool on) { ring.debug = on; }
bool logDebug() { return ringValid() && ring.debug; }

static void ringPut(const char* s, size_t n) {
  if (!ringValid()) return;
  for (size_t i = 0; i < n; i++) {
    ring.buf[(ring.start + ring.len) % LOG_SIZE] = s[i];
    if (ring.len < LOG_SIZE) ring.len++;
    else ring.start = (ring.start + 1) % LOG_SIZE;
  }
}

static void emit(const char* text) {
  // Prefix each new line; the text may hold several lines or end mid-line.
  const char* p = text;
  while (*p) {
    if (atLineStart_) {
      char pre[40];
      time_t t = time(nullptr);
      int n;
      if (t > 1700000000) {
        struct tm tmv;
        gmtime_r(&t, &tmv);
        n = snprintf(pre, sizeof(pre), "w%lu +%lus %02d:%02d:%02dZ ", (unsigned long)wake_,
                     (unsigned long)(millis() / 1000), tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
      } else {
        n = snprintf(pre, sizeof(pre), "w%lu +%lus ", (unsigned long)wake_, (unsigned long)(millis() / 1000));
      }
      ringPut(pre, n);
      atLineStart_ = false;
    }
    const char* nl = strchr(p, '\n');
    size_t n = nl ? (size_t)(nl - p + 1) : strlen(p);
    ringPut(p, n);
    if (nl) atLineStart_ = true;
    p += n;
  }
  Serial.print(text);
}

static void vlog(const char* fmt, va_list ap) {
  char buf[256];
  vsnprintf(buf, sizeof(buf), fmt, ap);
  emit(buf);
}

void logf(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vlog(fmt, ap);
  va_end(ap);
}

void logDebugf(const char* fmt, ...) {
  if (!logDebug()) return;
  va_list ap;
  va_start(ap, fmt);
  vlog(fmt, ap);
  va_end(ap);
}

size_t logBytes() { return ringValid() ? ring.len : 0; }

String logText() {
  String out;
  if (!ringValid()) return out;
  out.reserve(ring.len + 1);
  for (uint32_t i = 0; i < ring.len; i++) out += ring.buf[(ring.start + i) % LOG_SIZE];
  if (ring.len == LOG_SIZE) {  // wrapped: drop the partial first line
    int nl = out.indexOf('\n');
    if (nl >= 0) out.remove(0, nl + 1);
  }
  return out;
}
