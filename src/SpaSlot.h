#pragma once
// ============================================================================
//  SpaSlot — the single source of truth for "which SPA slot is live".
//
//  The board serves its Svelte SPA from one of TWO 96 KB LittleFS
//  partitions ("spa_a" / "spa_b", partitions.csv) instead of a single one.
//  An SPA update (POST /api/ota/spa) streams the new image to the INACTIVE
//  slot; only once the FULL image is written is spaSetActiveSlot() called to
//  flip this flag — the one and only commit. A torn upload lands in the inert
//  inactive slot and is never served, which a single SPA partition has no
//  equivalent of.
//
//  The active-slot value lives in NVS, so the flip itself is NVS-atomic and
//  can never tear. Default is slot 0 ("spa_a") when unset — the factory slot
//  that `pio uploadfs` writes (platformio.ini board_build.filesystem_partition).
//
//  This file is the ONLY place that knows the active slot: WebServer reads it
//  to pick a mount label; ApiOta reads it to pick the target (inactive) slot.
// ============================================================================

#include <Arduino.h>
#include <Preferences.h>

/// Slot indices (NVS value): 0 = "spa_a", 1 = "spa_b".
#define SPA_SLOT_COUNT     2
/// Default active slot when NVS is unset (first boot): the factory slot the
/// image is written to, so a fresh board serves the SPA immediately.
#define SPA_SLOT_DEFAULT   0

/// NVS namespace + key for the flag.
#define SPA_NVS_NAMESPACE  "spa"
#define SPA_KEY_ACTIVE     "active"

/// Seed the "spa" NVS namespace once at boot (before any read-only open) so a
/// missing key does not log `nvs_open failed: NOT_FOUND`. Safe to call more
/// than once — writes the key only if genuinely absent, never clobbers a flip.
void spaSeedNamespace(void);

/// The currently-active slot index (0 or 1); SPA_SLOT_DEFAULT when NVS unset.
int spaActiveSlot(void);

/// Flip the active slot — the ONLY commit in the SPA A/B flow. Returns false
/// if the NVS write failed (the new slot must then not be served). Accepts
/// only 0/1.
bool spaSetActiveSlot(int slot);

/// The partition LABEL (matching partitions.csv) for a slot index, nullptr
/// for an out-of-range index. One source of truth for both the LittleFS mount
/// label and ApiOta's esp_partition_find_first() label.
const char* spaSlotLabel(int slot);
