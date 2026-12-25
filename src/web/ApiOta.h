#pragma once
// ============================================================================
//  ApiOta — Phase 4 software update over the web shell (A/B safe).
//
//    POST /api/ota/firmware  body = the APP image (.pio/.../firmware.bin —
//                            NOT firmware.factory.bin); the board streams it
//                            into the inactive OTA slot (esp_ota_begin/write/
//                            end), validates the image, and reboots into it.
//                            A boot that never marks itself valid rolls back
//                            automatically (esp_ota_mark_app_valid_cancel_
//                            rollback in main.cpp).
//    POST /api/ota/spa       body = the raw LittleFS image (pio -t buildfs ->
//                            littlefs.bin); streamed into the INACTIVE spa_*
//                            slot; the NVS active-slot flag flips only after
//                            the full verified write (SpaSlot) — a torn
//                            upload stays in the inert slot. Reboots to remount.
//    GET  /api/ota/status    in-flight / last-attempt state + the running
//                            OTA partition + active SPA slot.
//
//  Both uploads accept an optional `x-ota-sha256` header (64 hex chars);
//  when present the whole body is digested (mbedtls) and compared before the
//  image is committed — a corrupted transfer is rejected, never flashed.
//
//  Note: esp_http_server runs all handlers on ONE task, so an upload blocks
//  other requests for its duration (progress is reported client-side; see
//  the SPA Update panel / curl -#).
// ============================================================================
#include <esp_http_server.h>

/// Register the three OTA routes. False on registration failure.
bool registerOtaRoutes(httpd_handle_t srv);
