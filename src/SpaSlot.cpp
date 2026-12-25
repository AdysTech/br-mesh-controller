// ============================================================================
//  SpaSlot.cpp — NVS-backed active-slot flag for the A/B SPA partitions.
//
//  Mirrors the settings.* idiom: a static Preferences handle, begin(readonly)
//  for reads, begin(rw) only to write, and a one-time namespace seed so a
//  missing key does not spam `nvs_open failed: NOT_FOUND` on every read.
//  NVS write rule (CLAUDE.md §2): the rw begin() must be begin(name, false).
// ============================================================================
#include "SpaSlot.h"
#include "web/WebLog.h"

static const char* kLabels[SPA_SLOT_COUNT] = {"spa_a", "spa_b"};

void spaSeedNamespace(void) {
  static Preferences prefs;
  prefs.begin(SPA_NVS_NAMESPACE, false);   // rw: creates the namespace if missing
  // Only write if genuinely absent so we never clobber a real flip.
  if (prefs.getInt(SPA_KEY_ACTIVE, -1) == -1)
    prefs.putInt(SPA_KEY_ACTIVE, SPA_SLOT_DEFAULT);
  prefs.end();
}

int spaActiveSlot(void) {
  static Preferences prefs;
  prefs.begin(SPA_NVS_NAMESPACE, true);    // readonly: no namespace create
  int slot = prefs.getInt(SPA_KEY_ACTIVE, SPA_SLOT_DEFAULT);
  prefs.end();
  if (slot < 0 || slot >= SPA_SLOT_COUNT) return SPA_SLOT_DEFAULT;
  return slot;
}

bool spaSetActiveSlot(int slot) {
  if (slot < 0 || slot >= SPA_SLOT_COUNT) {
    LOGE("SpaSlot: setActiveSlot rejected: %d (valid 0..%d)", slot, SPA_SLOT_COUNT - 1);
    return false;
  }
  int cur = spaActiveSlot();
  if (cur == slot) return true;   // already active — nothing to commit

  static Preferences prefs;
  prefs.begin(SPA_NVS_NAMESPACE, false);  // rw mode for putInt
  bool ok = (prefs.putInt(SPA_KEY_ACTIVE, slot) > 0);
  prefs.end();

  if (ok) {
    LOGF("SpaSlot: active slot flipped %d (%s) -> %d (%s)",
         cur, kLabels[cur], slot, kLabels[slot]);
  } else {
    LOGE("SpaSlot: NVS putInt FAILED for active slot %d (stays %d)", slot, cur);
  }
  return ok;
}

const char* spaSlotLabel(int slot) {
  if (slot < 0 || slot >= SPA_SLOT_COUNT) return nullptr;
  return kLabels[slot];
}
