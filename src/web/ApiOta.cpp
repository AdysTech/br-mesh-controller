// ============================================================================
//  ApiOta.cpp — see ApiOta.h for the contract.
//
//  Model (lora-relay's A/B discipline, transport swapped BLE -> HTTP):
//    * firmware lands in the OTHER OTA slot via the IDF app_update API;
//      esp_ota_end() is the validation gate — on failure the slot is aborted
//      and the board keeps running the current app.
//    * the SPA image is written by LABEL to the inactive spa_* partition;
//      the NVS flag flip (SpaSlot) is the only commit; the write is plain
//      esp_partition_write (no LittleFS driver involved — the body IS the
//      raw image that `pio -t buildfs` produces).
// ============================================================================
#include "ApiOta.h"

#include <Arduino.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <mbedtls/sha256.h>
#include <cstring>

#include "config.h"
#include "web/WebLog.h"
#include "web/ApiHttp.h"
#include "web/WebServer.h"
#include "SpaSlot.h"

// --- in-flight / last-attempt state (RAM only — a reboot clears it; the     --
// --- observable result of a committed update is the partition/slot flip) ---
static volatile bool s_busy = false;
static char         s_state[16] = "idle";     // idle | uploading | done | error
static const char * s_lastTarget = "";        // "firmware" | "spa"
static bool         s_lastOk = false;
static size_t       s_lastBytes = 0;
static char         s_lastMsg[80] = "";

static void noteResult(bool ok, const char *msg) {
  s_lastOk = ok;
  snprintf(s_lastMsg, sizeof(s_lastMsg), "%s", msg ? msg : "");
  memcpy(s_state, ok ? "done" : "error", 5);
  s_busy = false;
}

// --- optional x-ota-sha256 digest (64 hex chars) ----------------------------
static int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static bool parseHexDigest(const char *s, uint8_t out[32]) {
  if (!s || strlen(s) != 64) return false;
  for (int i = 0; i < 32; i++) {
    int hi = hexVal(s[2 * i]), lo = hexVal(s[2 * i + 1]);
    if (hi < 0 || lo < 0) return false;
    out[i] = (uint8_t)((hi << 4) | lo);
  }
  return true;
}

/// Present + valid digest -> true (digest in out); absent -> false (no check).
static bool readOptDigest(httpd_req_t *req, uint8_t out[32]) {
  char val[65];   // 64 hex chars + NUL
  if (httpd_req_get_hdr_value_str(req, "x-ota-sha256", val, sizeof(val)) != ESP_OK)
    return false;   // header absent
  return parseHexDigest(val, out);
}

static bool digestMatches(const uint8_t a[32], const uint8_t b[32]) {
  uint8_t diff = 0;
  for (int i = 0; i < 32; i++) diff |= a[i] ^ b[i];
  return diff == 0;
}

// ----------------------------------------------------------------------------
//  POST /api/ota/firmware
// ----------------------------------------------------------------------------
static esp_err_t otaFirmwareHandler(httpd_req_t *req) {
  if (s_busy) { apiSendError(req, 429, "another transfer is in progress"); return ESP_OK; }
  const size_t total = (size_t)req->content_len;
  if (total == 0) { apiSendError(req, 400, "empty body (expected the app image)"); return ESP_OK; }

  const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
  if (!part) { apiSendError(req, 500, "no OTA partition available"); return ESP_OK; }
  if (total > part->size) {
    apiSendError(req, 413,
      "image too large for the OTA slot (expected firmware.bin, not firmware.factory.bin)");
    return ESP_OK;
  }

  uint8_t expect[32];
  const bool haveDigest = readOptDigest(req, expect);

  s_busy = true;
  memcpy(s_state, "uploading", 10);
  s_lastTarget = "firmware";
  s_lastOk = false;
  s_lastBytes = 0;
  snprintf(s_lastMsg, sizeof(s_lastMsg), "firmware -> %s (%u bytes)", part->label, (unsigned)total);
  LOGF("ota: firmware upload started -> %s (%u bytes, digest %s)",
       part->label, (unsigned)total, haveDigest ? "checked" : "unchecked");

  esp_ota_handle_t h = 0;
  esp_err_t err = esp_ota_begin(part, total, &h);
  if (err != ESP_OK) {
    LOGE("ota: esp_ota_begin failed: %s", esp_err_to_name(err));
    noteResult(false, "esp_ota_begin failed");
    apiSendError(req, 500, "esp_ota_begin failed");
    return ESP_OK;
  }

  uint8_t digest[32];
  mbedtls_sha256_context ctx;
  mbedtls_sha256_init(&ctx);
  mbedtls_sha256_starts(&ctx, 0);

  static char buf[4096];   // static: the httpd task stack is only 8 KB
  size_t received = 0;
  bool ok = true;
  for (;;) {
    int r = httpd_req_recv(req, buf, sizeof(buf));
    if (r < 0) { ok = false; break; }
    if (r == 0) break;
    if (esp_ota_write(h, (const uint8_t *)buf, (size_t)r) != ESP_OK) { ok = false; break; }
    mbedtls_sha256_update(&ctx, (const unsigned char *)buf, (size_t)r);
    received += (size_t)r;
  }
  bool digOk = true;
  if (haveDigest && ok) {
    mbedtls_sha256_finish(&ctx, digest);
    digOk = digestMatches(digest, expect);
  }
  mbedtls_sha256_free(&ctx);
  s_lastBytes = received;

  if (!ok) {
    esp_ota_abort(h);
    LOGE("ota: firmware stream aborted at %u/%u bytes", (unsigned)received, (unsigned)total);
    noteResult(false, "upload aborted mid-transfer (board unchanged)");
    apiSendError(req, 400, "upload aborted mid-transfer — board unchanged");
    return ESP_OK;
  }
  if (received != total) {
    esp_ota_abort(h);
    LOGE("ota: firmware size mismatch %u != %u", (unsigned)received, (unsigned)total);
    noteResult(false, "body shorter than declared");
    apiSendError(req, 400, "body shorter than declared Content-Length");
    return ESP_OK;
  }
  if (!digOk) {
    esp_ota_abort(h);
    LOGE("ota: firmware SHA-256 MISMATCH — rejected");
    noteResult(false, "SHA-256 digest mismatch — image rejected");
    apiSendError(req, 400, "SHA-256 digest mismatch — image rejected");
    return ESP_OK;
  }

  // Commit gate: validates the image structure (bad image -> slot ABORTED,
  // the current app is untouched and still the boot target).
  err = esp_ota_end(h);
  if (err != ESP_OK) {
    LOGE("ota: esp_ota_end rejected the image: %s", esp_err_to_name(err));
    noteResult(false, "image validation failed");
    apiSendError(req, 400,
      "image validation failed (esp_ota_end) — board unchanged; "
      "expected the app image (firmware.bin)");
    return ESP_OK;
  }

  // esp_ota_end() validates the image but does NOT select the next boot slot in
  // this core — set it explicitly, else the bootloader stays on the running
  // partition and the "update" is never booted (observed: flash ota_1, reboot,
  // back on ota_0). Switching to a freshly-written image is what also arms the
  // rollback latch that main.cpp's markAppValidOnce() confirms away ~10 s in.
  err = esp_ota_set_boot_partition(part);
  if (err != ESP_OK) {
    LOGE("ota: esp_ota_set_boot_partition failed: %s", esp_err_to_name(err));
    noteResult(false, "boot partition select failed (image written, not activated)");
    apiSendError(req, 500, "boot partition select failed — board unchanged");
    return ESP_OK;
  }

  LOGF("ota: firmware committed to %s — rebooting (auto-rollback if it fails to boot)",
       part->label);
  noteResult(true, "committed; rebooting into the new slot");

  cJSON *o = cJSON_CreateObject();
  if (!o) { apiSendError(req, 500, "response build failed"); return ESP_OK; }
  cJSON_AddBoolToObject(o, "ok", true);
  cJSON_AddStringToObject(o, "target_partition", part->label);
  cJSON_AddNumberToObject(o, "bytes", (double)received);
  cJSON_AddNumberToObject(o, "rebooting_in_ms", 1500);
  apiSendCJson(req, 200, o);

  delay(1500);      // let the response flush
  ESP.restart();
  return ESP_OK;    // unreachable
}

// ----------------------------------------------------------------------------
//  POST /api/ota/spa
// ----------------------------------------------------------------------------
static esp_err_t otaSpaHandler(httpd_req_t *req) {
  if (s_busy) { apiSendError(req, 429, "another transfer is in progress"); return ESP_OK; }
  const size_t total = (size_t)req->content_len;
  if (total == 0) { apiSendError(req, 400, "empty body (expected the LittleFS image)"); return ESP_OK; }

  const int target = 1 - spaActiveSlot();
  const char *label = spaSlotLabel(target);
  const esp_partition_t *part =
      esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                               ESP_PARTITION_SUBTYPE_DATA_SPIFFS, label);
  if (!part) { apiSendError(req, 500, "SPA partition not found"); return ESP_OK; }
  if (total > part->size) {
    apiSendError(req, 413, "image too large for the SPA slot");
    return ESP_OK;
  }

  uint8_t expect[32];
  const bool haveDigest = readOptDigest(req, expect);

  s_busy = true;
  memcpy(s_state, "uploading", 10);
  s_lastTarget = "spa";
  s_lastOk = false;
  s_lastBytes = 0;
  snprintf(s_lastMsg, sizeof(s_lastMsg), "spa -> %s (%u bytes)", label, (unsigned)total);
  LOGF("ota: spa image upload started -> %s (%u bytes, digest %s)",
       label, (unsigned)total, haveDigest ? "checked" : "unchecked");

  // Clear the target slot first: stale tail from a previous (larger) image
  // must not survive a smaller write, and a torn upload must leave no junk
  // the next upload inherits. ~24 x 4 KB erases — fast.
  for (size_t off = 0; off < part->size; off += 4096) {
    if (esp_partition_erase_range(part, off, 4096) != ESP_OK) {
      LOGE("ota: erase of %s failed", label);
      noteResult(false, "slot erase failed");
      apiSendError(req, 500, "slot erase failed");
      return ESP_OK;
    }
  }

  static char buf[4096];   // static: the httpd task stack is only 8 KB
  size_t received = 0, off = 0;
  bool ok = true;
  mbedtls_sha256_context ctx;
  mbedtls_sha256_init(&ctx);
  mbedtls_sha256_starts(&ctx, 0);
  for (;;) {
    int r = httpd_req_recv(req, buf, sizeof(buf));
    if (r < 0) { ok = false; break; }
    if (r == 0) break;
    if (esp_partition_write(part, off, (const uint8_t *)buf, (size_t)r) != ESP_OK) { ok = false; break; }
    off += (size_t)r;
    mbedtls_sha256_update(&ctx, (const unsigned char *)buf, (size_t)r);
    received += (size_t)r;
  }
  bool digOk = true;
  if (haveDigest && ok) {
    uint8_t digest[32];
    mbedtls_sha256_finish(&ctx, digest);
    digOk = digestMatches(digest, expect);
  }
  mbedtls_sha256_free(&ctx);
  s_lastBytes = received;

  if (!ok || received != total || !digOk) {
    // NOT committed — the active slot is untouched and still served.
    LOGE("ota: spa image rejected (ok=%d received=%u/%u digest=%s)",
         ok, (unsigned)received, (unsigned)total, digOk ? "ok" : "MISMATCH");
    const char *msg = !ok ? "upload aborted mid-transfer (active slot untouched)"
                  : (received != total ? "body shorter than declared Content-Length"
                                       : "SHA-256 digest mismatch — image rejected");
    noteResult(false, msg);
    apiSendError(req, 400, msg);
    return ESP_OK;
  }

  if (!spaSetActiveSlot(target)) {
    noteResult(false, "NVS commit failed (image written but NOT activated)");
    apiSendError(req, 500, "slot commit failed — the active slot is unchanged");
    return ESP_OK;
  }

  LOGF("ota: spa image committed to %s — rebooting to remount", label);
  noteResult(true, "committed; rebooting to the new slot");

  cJSON *o = cJSON_CreateObject();
  if (!o) { apiSendError(req, 500, "response build failed"); return ESP_OK; }
  cJSON_AddBoolToObject(o, "ok", true);
  cJSON_AddStringToObject(o, "target_slot", label);
  cJSON_AddNumberToObject(o, "bytes", (double)received);
  cJSON_AddNumberToObject(o, "rebooting_in_ms", 1500);
  apiSendCJson(req, 200, o);

  delay(1500);      // let the response flush
  ESP.restart();
  return ESP_OK;    // unreachable
}

// ----------------------------------------------------------------------------
//  GET /api/ota/status
// ----------------------------------------------------------------------------
static esp_err_t otaStatusHandler(httpd_req_t *req) {
  cJSON *o = cJSON_CreateObject();
  if (!o) { apiSendError(req, 500, "status build failed"); return ESP_FAIL; }

  cJSON_AddStringToObject(o, "state", s_state);
  cJSON_AddBoolToObject(o, "busy", (bool)s_busy);
  if (s_lastTarget[0]) {
    cJSON *last = cJSON_AddObjectToObject(o, "last");
    cJSON_AddStringToObject(last, "target", s_lastTarget);
    cJSON_AddBoolToObject(last, "ok", s_lastOk);
    cJSON_AddNumberToObject(last, "bytes", (double)s_lastBytes);
    cJSON_AddStringToObject(last, "msg", s_lastMsg);
  }

  const esp_partition_t *run = esp_ota_get_running_partition();
  cJSON_AddStringToObject(o, "fw", FIRMWARE_VERSION);
  cJSON_AddStringToObject(o, "fw_partition", run ? run->label : "unknown");
  cJSON_AddNumberToObject(o, "spa_slot", (int)spaActiveSlot());
  cJSON_AddStringToObject(o, "spa", webSpaVersion());

  apiSendCJson(req, 200, o);
  return ESP_OK;
}

// ----------------------------------------------------------------------------
bool registerOtaRoutes(httpd_handle_t srv) {
  struct route { const char *uri; httpd_method_t m; esp_err_t (*h)(httpd_req_t *); } routes[] = {
    { "/api/ota/firmware", HTTP_POST, otaFirmwareHandler },
    { "/api/ota/spa",      HTTP_POST, otaSpaHandler },
    { "/api/ota/status",   HTTP_GET,  otaStatusHandler },
  };
  for (auto &r : routes) {
    httpd_uri_t u;
    memset(&u, 0, sizeof(u));
    u.uri = r.uri;
    u.method = r.m;
    u.handler = r.h;
    if (httpd_register_uri_handler(srv, &u) != ESP_OK) {
      LOGE("ota: failed to register %s", r.uri);
      return false;
    }
  }
  LOGF("ota: routes up (POST /api/ota/firmware, POST /api/ota/spa, GET /api/ota/status)");
  return true;
}
