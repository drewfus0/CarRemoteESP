#include "ota.h"

#include <ArduinoJson.h>
#include <Preferences.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_task_wdt.h>
#include <mbedtls/base64.h>
#include <mbedtls/sha256.h>

#include <memory>

#include "config.h"
#include "log.h"

// Arduino core hook: don't auto-mark a new image valid at boot; we do it after a good report.
// The core declares it in a .c file, so it needs C linkage or it never overrides the weak default.
extern "C" bool verifyRollbackLater() { return true; }

struct OtaRtc {
  uint32_t magic;
  char version[32];  // requested version ("" = none)
  bool allowCell;
  uint16_t nextChunk;
  uint8_t attempts;
  char sha[65];  // manifest SHA-256 for the download in progress
  uint32_t size;
};
RTC_DATA_ATTR static OtaRtc st;
static constexpr uint32_t OTA_MAGIC = 0x07A00001;
static String state_ = "idle";
static bool dirty_ = false;
static bool reboot_ = false;

static void setState(const String& s) {
  if (s != state_) {
    state_ = s;
    dirty_ = true;
    LOG("[ota] %s\n", s.c_str());
  }
}

static Preferences& nvs() {
  static Preferences p;
  static bool open = false;
  if (!open) open = p.begin("ota", false);
  return p;
}

namespace ota {

const char* begin() {
  if (st.magic != OTA_MAGIC) {
    memset(&st, 0, sizeof(st));
    st.magic = OTA_MAGIC;
  }
  String expected = nvs().getString("expect", "");
  if (expected.isEmpty()) return nullptr;
  if (expected == FW_VERSION) {
    if (pendingVerify()) {
      setState("installed, pending");
    } else {
      nvs().remove("expect");  // already valid: nothing left to check
      setState("confirmed");
    }
    return nullptr;
  }
  // We expected the new version but are running something else: the bootloader rolled back.
  nvs().remove("expect");
  setState("rolled_back from " + expected);
  return "ota_rolled_back";
}

bool pendingVerify() {
  esp_ota_img_states_t s;
  return esp_ota_get_state_partition(esp_ota_get_running_partition(), &s) == ESP_OK &&
         s == ESP_OTA_IMG_PENDING_VERIFY;
}

void confirm() {
  if (!pendingVerify()) return;
  esp_ota_mark_app_valid_cancel_rollback();
  nvs().remove("expect");
  setState("confirmed " FW_VERSION);
}

void rollback(const char* why) {
  LOG("[ota] rolling back: %s\n", why);
  Serial.flush();
  esp_ota_mark_app_invalid_rollback_and_reboot();
  esp_restart();  // only reached if there's nothing to roll back to
}

String request(const String& version, bool allowCell) {
  if (version.isEmpty() || version.length() >= sizeof(st.version)) return "refused: bad version";
  if (version == FW_VERSION) return "refused: already running " + version;
  if (pendingVerify()) return "refused: current update not confirmed yet";
  strcpy(st.version, version.c_str());
  st.allowCell = allowCell;
  st.nextChunk = 0;
  st.attempts = 0;
  st.sha[0] = 0;
  setState("requested " + version);
  return "update to " + version + (allowCell ? " (cellular allowed)" : " (on Wi-Fi)");
}

bool wanted() { return st.magic == OTA_MAGIC && st.version[0]; }
bool allowCell() { return st.allowCell; }

static bool fail(const String& why) {
  st.attempts++;
  if (st.attempts >= 3) {
    setState("failed: " + why + " (gave up)");
    st.version[0] = 0;
  } else {
    setState("failed: " + why + " (will retry)");
  }
  return false;
}

static bool shaOfPartition(const esp_partition_t* part, uint32_t size, char out[65]) {
  mbedtls_sha256_context ctx;
  mbedtls_sha256_init(&ctx);
  mbedtls_sha256_starts(&ctx, 0);
  static uint8_t buf[4096];
  for (uint32_t off = 0; off < size; off += sizeof(buf)) {
    uint32_t n = min<uint32_t>(sizeof(buf), size - off);
    if (esp_partition_read(part, off, buf, n) != ESP_OK) return false;
    mbedtls_sha256_update(&ctx, buf, n);
  }
  uint8_t hash[32];
  mbedtls_sha256_finish(&ctx, hash);
  mbedtls_sha256_free(&ctx);
  for (int i = 0; i < 32; i++) sprintf(out + i * 2, "%02x", hash[i]);
  return true;
}

bool run(FirebaseClient& fb, uint32_t budgetMs) {
  if (!wanted()) return true;
  uint32_t t0 = millis();
  const String base = String("/ota/") + CAR_ID;

  String json;
  if (!fb.get(base + "/manifest", json)) return fail("manifest fetch");
  JsonDocument m;
  if (deserializeJson(m, json) || m.isNull()) return fail("no manifest");
  String version = m["version"] | "";
  String sha = m["sha256"] | "";
  uint32_t size = m["size"] | 0;
  uint32_t chunkSize = m["chunkSize"] | 0;
  uint32_t chunks = m["chunks"] | 0;
  if (version != st.version) {
    st.version[0] = 0;
    setState("failed: published " + version + ", asked for something else");
    return false;
  }
  const esp_partition_t* part = esp_ota_get_next_update_partition(nullptr);
  if (!part || size == 0 || size > part->size || chunkSize == 0 || chunkSize % 4096 ||
      chunks != (size + chunkSize - 1) / chunkSize || sha.length() != 64) {
    st.version[0] = 0;
    setState("failed: bad manifest");
    return false;
  }
  if (strcmp(st.sha, sha.c_str()) != 0) {  // new or republished image: start over
    strcpy(st.sha, sha.c_str());
    st.size = size;
    st.nextChunk = 0;
  }

  std::unique_ptr<uint8_t[]> bin(new uint8_t[chunkSize]);
  while (st.nextChunk < chunks) {
    if (millis() - t0 > budgetMs) {
      setState("paused " + String(st.nextChunk) + "/" + String(chunks));
      return true;
    }
    esp_task_wdt_reset();
    uint32_t n = st.nextChunk;
    String b64;
    if (!fb.get(base + "/chunks/" + n, b64)) return fail("chunk " + String(n) + " fetch");
    b64.trim();
    if (b64.length() < 2 || b64[0] != '"') return fail("chunk " + String(n) + " missing");
    b64 = b64.substring(1, b64.length() - 1);
    size_t got = 0;
    uint32_t expect = min(chunkSize, size - n * chunkSize);
    if (mbedtls_base64_decode(bin.get(), chunkSize, &got, (const uint8_t*)b64.c_str(), b64.length()) != 0 ||
        got != expect) {
      return fail("chunk " + String(n) + " decode");
    }
    uint32_t off = n * chunkSize;
    if (esp_partition_erase_range(part, off, chunkSize) != ESP_OK ||
        esp_partition_write(part, off, bin.get(), got) != ESP_OK) {
      return fail("flash write");
    }
    st.nextChunk++;
    if (st.nextChunk % 8 == 0 || st.nextChunk == chunks)
      setState("downloading " + String(st.nextChunk) + "/" + String(chunks));
  }

  char have[65];
  if (!shaOfPartition(part, size, have) || sha != have) {
    st.nextChunk = 0;
    st.sha[0] = 0;
    return fail("sha mismatch");
  }
  esp_err_t e = esp_ota_set_boot_partition(part);  // also validates the image
  if (e != ESP_OK) {
    st.nextChunk = 0;
    st.sha[0] = 0;
    return fail(String("image rejected (") + esp_err_to_name(e) + ")");
  }
  nvs().putString("expect", st.version);
  setState("installed " + String(st.version) + ", rebooting");
  st.version[0] = 0;
  reboot_ = true;
  LOG("[ota] %u bytes in %lus\n", size, (millis() - t0) / 1000);
  return true;  // caller reports the state, then reboots
}

String state() { return state_; }
String slot() {
  const esp_partition_t* p = esp_ota_get_running_partition();
  return p ? String(p->label) : String("?");
}
bool rebootNeeded() { return reboot_; }
bool statusDirty() { return dirty_; }
void clearDirty() { dirty_ = false; }

}  // namespace ota
