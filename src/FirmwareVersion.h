#ifndef FIRMWARE_VERSION_H
#define FIRMWARE_VERSION_H

// ============================================================================
//  FirmwareVersion.h — the SINGLE SOURCE OF TRUTH for the firmware version.
//
//  Every surface that reports a version reads THIS (lora-relay convention):
//    - the boot banner (main.cpp)
//    - Improv provisioning device info (main.cpp)
//    - /api/status  "fw" (web/WebServer.cpp)
//    - Phase 2: tools/build_spa.py bakes it into the SPA for the mismatch
//      check (same regex as lora-relay)
//
//  Rules:
//    - Bump FIRMWARE_VERSION HERE after EVERY source edit (e.g. 1.3.0 ->
//      1.3.1) so the board's running build is always identifiable via
//      /api/status `fw` without asking which one it was flashed with.
//    - Only the CURRENT release is described below (one short block).
//      Do NOT accumulate a changelog here.
//    - Commit once per phase; the version string is the contract.
// ============================================================================

#define FIRMWARE_VERSION  "1.7.0"

#ifndef kBoardModel
#define kBoardModel  "Waveshare ESP32-S3 Zero (ESP32-S3)"
#endif

// --- Current release --------------------------------------------------------
// 1.7.0 — Group support. Group-level control: one FastCon broadcast frame to a
//         group id drives every member bulb (0x43 on/off, 0x93 colour) instead
//         of N per-bulb frames. Assignment: a per-bulb 0x21 to a gid — a bulb
//         holds ONE gid (gid 1 = default, gid >= 2 = a named group, gid 0 = the
//         wire-level unassign primitive; the UI keeps every light in a group).
//         Named groups carry a believed state (on/brightness/rgb/ct), persisted
//         in NVS, and are surfaced three ways: REST (/api/groups list / create /
//         control / rename / delete / assign), a SPA Groups page (group control
//         cards + a per-light membership dropdown), and console commands. The
//         periodic resync is now group-aware (delta detection): a named group
//         whose members all share one state re-asserts as a SINGLE group frame
//         (one air slot for N bulbs); a diverged group — or the default bucket
//         (gid 1) — falls back to per-bulb, so a bulb set individually is never
//         clobbered (drainResyncGroups() re-verifies agreement right before TX).
#endif // FIRMWARE_VERSION_H
