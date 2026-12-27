#pragma once
// ============================================================================
//  MeshController — the BRMesh/FastCon bridge core.
//
//  Owns everything that is *protocol + radio*: the 4-byte mesh key, the light
//  list, FastCon advertising (WAKE / SET_KEY / control), discovery + keying,
//  and NVS persistence of the key + lights. It is stack-specific (NimBLE) but
//  transport-agnostic — it knows nothing about WiFi, MQTT, Home Assistant,
//  HTTP, or the serial console.
//
//  Drivers consume a MeshController instance through the public methods below:
//    * the serial console (Phase 0/1 UI)                 -> console.cpp
//    * HTTP + HA/MQTT (bridge front ends, Phase 1/3)     -> main.cpp / web/
//  Adding a new driver never touches this class.
//
//  The FastCon byte codec — the load-bearing part — lives separately in
//  protocol.{h,cpp}, pure and unit-testable. This class only drives it.
// ============================================================================
#include <Arduino.h>
#include <NimBLEDevice.h>
#include <NimBLEAdvertising.h>
#include <NimBLEScan.h>
#include <NimBLEAdvertisedDevice.h>
#include <Preferences.h>

#include <functional>
#include <map>
#include <string>
#include <vector>

#include "config.h"
#include "protocol.h"
#include "light.h"

class MeshController {
 public:
  MeshController() = default;

  // ---- lifecycle ----------------------------------------------------------
  /// NimBLE init + restore (or generate + persist) the mesh key. Does NOT
  /// restore the light list — call loadLights() when you're ready. (Bridge mode
  /// needs that ordering: HA discovery is lost if entities exist before
  /// mqtt->begin(); see BRIDGE_PLAN.md §7.)
  void begin();

  /// True once begin() has run. The console uses it to reject radio commands
  /// on a provisioning boot (bridge mode), where the engine is deliberately
  /// never started — Improv owns the BLE radio for that boot.
  bool started() const { return started_; }

  /// Per-loop work: run a pending background scan request (requestScan()).
  /// Cheap to call every loop(); a no-op when nothing is queued.
  void loop();

  // ---- state (read) -------------------------------------------------------
  const uint8_t* key() const { return my_key; }
  const std::vector<LightDevice>& lights() const { return myLights; }
  int lightCount() const;
  LightDevice* findLightById(const std::string& id);
  LightDevice* findLightByMac(const std::string& mac);
  LightDevice* findLightByNumber(uint8_t number);
  /// Number of the first registered light (used as the default control target).
  uint8_t firstLightNumber();

  // ---- control (broadcast) ------------------------------------------------
  // Every control STAMPS the believed state and ENQUEUES the light — the pacer
  // in loop() is the only sender (BRIDGE_PLAN §8; nothing transmits directly).
  // Returns true when the command was accepted, false when rejected (a scan is
  // running — the queue and the scan are mutually exclusive, §8.2).
  bool state(uint8_t number, bool on);
  bool brightness(uint8_t number, uint8_t level);      // 0-127
  /// Colour temperature — the separate white LED (RGBW). `t` is a Kelvin label,
  /// 2700 (warm) → 6000 (cool); split into a WW/CW crossfade only at TX
  /// (protocol.md §2.5b).
  bool colorTemp(uint8_t number, uint16_t t);
  bool rgb(uint8_t number, uint8_t r, uint8_t g, uint8_t b);

  // ---- groups (group-level control) ---------------------------------------
  // A group is a group-id byte; membership = the bulbs whose LightDevice.gid
  // equals it (derived — FastCon has no group readback). Group control is ONE
  // broadcast addressed by gid (0x43 on/off, 0x93 colour) instead of N per-bulb
  // frames — a 9-bulb room changes in one frame, not nine. Every group method
  // STAMPS the group's believed state and requests one frame; loop() sends it
  // (same sole-air-owner rule as the per-light queue, §8). Rejected while a scan
  // owns the radio.
  const std::map<uint8_t, GroupInfo>& groups() const { return groups_; }
  bool hasGroup(uint8_t gid) const { return groups_.count(gid) != 0; }
  /// Group control — each stamps the group's believed state (like the single
  /// methods) so a later control sends the full current state in one frame.
  bool groupState(uint8_t gid, bool on);
  bool groupBrightness(uint8_t gid, uint8_t level);    // 0-127
  bool groupColorTemp(uint8_t gid, uint16_t t);
  bool groupRgb(uint8_t gid, uint8_t r, uint8_t g, uint8_t b);
  /// Assign a light to a group — one 0x21 `<light> <gid>` frame. gid 0 is the
  /// wire-level unassign primitive; the UI keeps every light in a group
  /// (leaving/deleting returns it to gid 1). Updates the bulb's gid + persists.
  bool assignGroup(uint8_t lightNumber, uint8_t gid);
  /// Named-group CRUD. The gid byte is the wire identity; the name is our label.
  bool groupCreate(const std::string& name, uint8_t& outGid);  // picks next free gid
  bool groupRename(uint8_t gid, const std::string& name);
  bool groupDelete(uint8_t gid);   // returns members to the default group (gid 1) on the air + removes locally
  /// Members of a group = the registered lights holding this gid (in list order).
  int  groupMembers(uint8_t gid, std::vector<uint8_t>& outNumbers) const;
  /// Every gid in use (named groups ∪ gids referenced by a light), ascending.
  void listGroupGids(std::vector<uint8_t>& out) const;

  /// Queue a light for transmission (latest-wins per light; rejected while a
  /// scan owns the radio). The control methods call this; drivers may too.
  bool enqueue(uint8_t number);
  int queueDepth() const;        // pending commands (P3.9 /api/status)
  unsigned long queueOverflow() const;  // commands dropped for a full queue

  // ---- discovery / keying -------------------------------------------------
  /// WAKE + listen for factory-key bulbs, add them to the list (NO keying).
  void scan(int seconds);
  /// scan() + key every newly-detected factory bulb under our key.
  void addLights(int seconds);
  /// Queue addLights() to run on the next loop() (non-blocking request).
  void requestScan(int seconds = SCAN_DURATION);
  bool isScanning() const { return isScanning_; }

  /// Rename a light by number (the friendly name; the HA object id and the
  /// number never change). Persists to NVS. Returns false when no light has
  /// that number. (FR-13.)
  bool rename(uint8_t number, const std::string& name);
  /// Remove a light from list + NVS by mac ("aa:bb:..") or number. Bulb key
  /// untouched — nothing is sent over the air.
  void forget(const std::string& macOrNumber);
  /// Wipe the light list + its NVS records; keeps our mesh key.
  void clearLights();

  // ---- debug (raw capture / WAKE replay) ----------------------------------
  void raw(int seconds);           // active scan, every frame, unfiltered
  void rawPassive(int seconds);    // passive listen, every frame (one-shot capture)
  void rawWake(int seconds);       // time-sliced WAKE + raw capture
  void scanStop();                 // end a running background scan

  // ---- persistence --------------------------------------------------------
  /// Restore registered lights from NVS (fires the onRegistered hook for each).
  void loadLights();
  void saveLights();
  /// Restore / persist the named groups + their believed state (NVS). loadLights()
  /// calls loadGroups() so a single boot restore covers both.
  void loadGroups();
  void saveGroups();
  /// Backup/restore (web /api/restore): overwrite the stored mesh key with a
  /// restored 4-byte key. The web handler calls this, then reboots — begin()'s
  /// loadKeyOrGenerate() picks the restored key up and no re-keying happens.
  void restoreKey(const uint8_t key[4]);
  /// Replace the light list (registered entries only) and persist it. The web
  /// restore handler calls this, then reboots so loadLights() re-fires the
  /// onRegistered hook (HA re-publish) for the restored list.
  void restoreLights(const std::vector<LightDevice>& lights);

  // ---- driver hooks -------------------------------------------------------
  /// Called whenever a light becomes registered — on key and on load. Bridge
  /// mode uses it to create the HA entity (publish discovery + retained state);
  /// POC leaves it unset (no-op).
  void setOnRegistered(std::function<void(LightDevice&)> cb) { onRegistered_ = std::move(cb); }
  /// Renamed by number (FR-13) — the bridge re-publishes the bulb's discovery
  /// config with the new dev.name (ids/uniq_id unchanged, §7.2).
  void setOnRenamed(std::function<void(uint8_t)> cb) { onRenamed_ = std::move(cb); }
  /// Forgotten (FR-12) — the bridge purges the bulb's discovery (empty retained
  /// payload on the config topic) so HA drops the device.
  void setOnForgotten(std::function<void(uint8_t)> cb) { onForgotten_ = std::move(cb); }
  /// Scan state flipped (true = a discovery/keying scan just started, false = it
  /// just ended). The bridge re-publishes the hub state so the HA "Scan" sensor
  /// tracks it live — isScanning_ is only true DURING the (blocking) scan, which
  /// the periodic hub-state publish can't land within.
  void setOnScanState(std::function<void(bool)> cb) { onScanState_ = std::move(cb); }
  /// Phase 3 (HA): a group changed (created / renamed / a bulb assigned into it /
  /// its state set) — the bridge re-publishes that group entity's discovery+state.
  void setOnGroupChanged(std::function<void(uint8_t)> cb) { onGroupChanged_ = std::move(cb); }
  /// Phase 3 (HA): a group was deleted — the bridge purges its discovery.
  void setOnGroupDeleted(std::function<void(uint8_t)> cb) { onGroupDeleted_ = std::move(cb); }

 private:
  // --- control plumbing ---
  void armMfgAdvertise(const std::string& sd);
  void singleControl(const uint8_t key[4], const uint8_t data[8]);
  // Send ONE broadcast carrying a light's ENTIRE desired state (on + brightness
  // + colour/white). There is no "brightness-only" or "colour-only" TX — this is
  // the single sender behind state/brightness/colorTemp/rgb AND the re-transmit.
  void applyLight(const LightDevice& l);

  // --- group TX (loop-owned; one frame to a gid, repeated CMD_REPEAT times) --
  // Build + send ONE variable-length CONTROL frame (assign 0x21 / group 0x43/0x93)
  // under our key. Uses my_key — every control frame we send is addressed to bulbs
  // that hold our key. Blocking (loop task only), same shape as singleControl.
  void sendFrame(const std::vector<uint8_t>& data);
  // Build + send ONE group frame carrying the group's ENTIRE believed state —
  // the group analog of applyLight (off → 0x43 on/off; else 0x93 colour).
  void applyGroup(uint8_t gid, const GroupInfo& g);
  // loop(): send the pending group frame + any pending assign one-shots.
  void drainGroupCommands();
  // A group control means "every member is now in the group's state" — mirror the
  // group's believed state onto each member's LightDevice so the retransmitTick
  // convergence (which re-asserts per-bulb state) stays consistent with the air.
  void syncMembersToGroup(uint8_t gid);

  // --- scan plumbing ---
  void waitScanDone(uint32_t timeoutMs);
  void slicedAdvertiseScan(int totalSec, int advMs, int scanMs,
                           NimBLEScanCallbacks* cb, bool active);
  // Shared raw-capture setup for raw()/rawPassive() (differ only in active-scan).
  void startRawScan(int seconds, bool active);

  // --- keying ---
  void addLight(uint8_t number, LightDevice& light);

  // --- persistence plumbing ---
  void loadKeyOrGenerate();
  void fireRegistered(LightDevice& l) { if (onRegistered_) onRegistered_(l); }
  void fireScanState(bool scanning) { if (onScanState_) onScanState_(scanning); }
  // Debounced NVS persist of group records (name + believed state) — loop(), the
  // group analog of saveStateIfDirty() (mirrors the 500 ms debounce).
  void saveGroupIfDirty();

  // --- believed state (FR-05) + convergence (FR-16) ------------------------
  /// Persist a dirty believed-state (debounced — called from loop()).
  void saveStateIfDirty();
  /// P2.9: re-assert every light's last known state so a bulb that missed a
  /// command (unpowered) converges. Off stays off; skipped while scanning.
  /// Group-aware: a named group (gid ≥ 2) whose members all share one state is
  /// re-asserted with a SINGLE group frame; any group with a diverged member
  /// falls back to per-bulb re-assert. Default bucket (gid 1) is always per-bulb.
  void retransmitTick();
  /// Do two registered lights carry the identical desired state (the fields a
  /// frame carries for the current colorMode)? Used by the resync to decide
  /// whether a group's members can be collapsed into one group frame.
  bool memberStateEq(uint8_t n1, uint8_t n2);
  /// loop()-only: send the resync plan's agreed-group frames (one per gid),
  /// re-verifying agreement before each TX. The group analog of drainCommandQueue.
  void drainResyncGroups();

  // --- NimBLE scan callbacks (nested so they reach private state) ---------
  class AddDeviceCallback : public NimBLEScanCallbacks {
   public:
    explicit AddDeviceCallback(MeshController* m) : m_(m) {}
    void onResult(const NimBLEAdvertisedDevice* dev);
   private:
    MeshController* m_;
  };
  class AddLightCallback : public NimBLEScanCallbacks {
   public:
    explicit AddLightCallback(MeshController* m) : m_(m) {}
    void onResult(const NimBLEAdvertisedDevice* dev);
   private:
    MeshController* m_;
  };
  class RawScanCallback : public NimBLEScanCallbacks {
   public:
    void onResult(const NimBLEAdvertisedDevice* dev);
  };

  // --- state ---
  uint8_t my_key[4] = { 0, 0, 0, 0 };
  std::vector<LightDevice> myLights;
  NimBLEAdvertising* pAdvertising = nullptr;
  NimBLEScan* pBLEScan = nullptr;
  Preferences prefs;
  std::function<void(LightDevice&)> onRegistered_;
  std::function<void(uint8_t)>      onRenamed_;
  std::function<void(uint8_t)>      onForgotten_;
  std::function<void(bool)>         onScanState_;
  std::function<void(uint8_t)>      onGroupChanged_;   // Phase 3 (HA group entities)
  std::function<void(uint8_t)>      onGroupDeleted_;

  // --- command queue (P3.9, BRIDGE_PLAN §8) --------------------------------
  // Bounded FIFO of light NUMBERS; latest-wins per light (re-enqueue moves it
  // to the tail). Guarded by cmdMux_ — enqueue() is called from MQTT/web/serial
  // contexts, drained from loop(). Full queue: drop oldest, count the overflow.
  uint8_t         cmdQueue_[CMD_QUEUE_SIZE];
  int             cmdHead_ = 0;   // index of the oldest pending entry
  int             cmdCount_ = 0;  // pending entries (0..CMD_QUEUE_SIZE)
  SemaphoreHandle_t cmdMux_ = nullptr;
  unsigned long   queueOverflowCount_ = 0;
  // Pacer state (loop-context only): timestamp of the last TX slot sent.
  uint32_t        lastQueueSlotMs_ = 0;
  // Send ONE broadcast for the oldest queued light (loop-context; the caller
  // owns the T_TX_MS gap between slots).
  void sendOneQueuedLight();
  // Drain as many queue slots as T_TX_MS allows this loop() pass.
  void drainCommandQueue();

  // --- groups (Phase 1: group-level control) --------------------------------
  // Named groups + believed state, keyed by the gid byte. Auto-maintained so it
  // always contains every gid a light references (see ensureGroup).
  std::map<uint8_t, GroupInfo> groups_;
  // Pending one-shots, set from any context (web/serial), drained by loop().
  // Protected by cmdMux_ (shared with the light queue) so the radio is touched
  // by one task only. groupPending_ is latest-wins (one group frame in flight);
  // assignQ_ is a small FIFO (a group delete enqueues one unassign per member).
  bool         groupPending_ = false;
  uint8_t      groupGid_ = 0;
  struct AssignCmd { uint8_t light; uint8_t gid; };
  AssignCmd    assignQ_[ASSIGN_QUEUE_SIZE];
  int          assignQHead_ = 0;   // index of the oldest pending assign
  int          assignQCount_ = 0;  // pending assigns (0..ASSIGN_QUEUE_SIZE)
  unsigned long assignOverflow_ = 0;  // assigns dropped for a full queue
  // Ensure a named entry exists for `gid` (auto-name when absent).
  GroupInfo&   ensureGroup(uint8_t gid);

  bool scanRequested_ = false;
  int scanSeconds_ = SCAN_DURATION;
  bool isScanning_ = false;
  bool started_ = false;

  // Believed state (FR-05): dirty flag + debounce so rapid slider drags don't
  // hammer NVS. Re-transmit (FR-16/P2.9): cadence + last-fire timestamp.
  bool      stateDirty_ = false;
  uint32_t  lastStateSaveMs_ = 0;
  bool      groupDirty_ = false;      // a group record (name/state) changed
  uint32_t  lastGroupSaveMs_ = 0;
  uint32_t  lastRetransmitMs_ = 0;
  uint32_t  retransmitIntervalMs_ = 10000;   // default 10 s
  // Resync plan (P2.9 group optimization): a ring of named gids that agreed to
  // one state this tick, sent as one group frame each by drainResyncGroups().
  // loop()-only producer AND consumer (retransmitTick + drainResyncGroups both
  // run in loop()), so no mutex — like the group-pending slot it rides alongside.
  uint8_t      resyncQ_[RESYNC_QUEUE_SIZE];
  int          resyncHead_   = 0;   // index of the oldest pending resync gid
  int          resyncCount_  = 0;   // pending resync gids (0..RESYNC_QUEUE_SIZE)
};
