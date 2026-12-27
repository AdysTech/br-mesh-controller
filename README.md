# BRMesh → Home Assistant Controller (ESP32-S3)

Native C++ firmware for an **ESP32-S3** that bridges **BroadLink "FastCon" BLE broadcast lights** (the BRGD/BRMesh product line — Android app `com.brgd.brblmesh`) into **Home Assistant** over MQTT.

> This is an **independent interoperability implementation** of a vendor protocol. It is **not affiliated with or endorsed by BroadLink**.

## What these lights actually are

These bulbs are **not real BLE Mesh**. They are controlled entirely by **BLE advertising / broadcast frames** — BroadLink's **FastCon** air protocol. There is **no pairing, no connection, and no acknowledgement**: you broadcast a command frame and the bulb simply listens. Bulbs also **re-broadcast** a command they hear, which is what carries one controller's broadcast across the mesh.

**Naming (kept distinct in code and docs):**
- **FastCon** — BroadLink's patented BLE broadcast air technology.
- **BRMesh** — the product line of these bulbs.
- **BRMesh Controller** — this firmware.

## What it does

The controller is the **key originator**: it **generates its own 4-byte key** and **writes that key onto factory-keyed bulbs** (`SET_KEY`). The factory/default key ships **in the clear** inside the bulb's own advertisement — that is the enabler that makes `SET_KEY` possible. The controller deliberately **does not extract any key from the phone app**; it creates and installs its own. Each light is exposed **individually**, and lights can also be organised into **groups** (see below); the key + light list + group layout + settings are **persisted in NVS**, so a reboot does not re-key.

Implemented today (one build, one firmware):
- **WiFi** — STA mode with **Improv BLE** provisioning (boots into provisioning when unprovisioned or when the link keeps failing).
- **Web shell** — a REST API (`/api/*`), a live log WebSocket (`/ws/log`), and a **Svelte SPA** (Lights · Groups · Config · Console · Info) served from LittleFS.
- **Home Assistant bridge** — standard MQTT **device-based discovery**: one hub device (diagnostics + a "Start scan" + a "New group" button), one **light entity per bulb** (on/off, brightness, RGB, colour-temp), one **light entity per group** (drives all its members with a single frame; empty groups are hidden), and a per-bulb **select** for which group it belongs to — all as retained QoS1 JSON over the esp-mqtt client. 
<img width="1102" height="682" alt="image" src="https://github.com/user-attachments/assets/674c256f-a706-4adf-ae61-50f72ad6c988" />


- **Serial console** (115200) — discovery, per-light control, config, provisioning, and raw-capture debugging.
- **Portable backup / restore** — the board's full state (settings + mesh key + light list) as a JSON snapshot.
- **Group control** — lights can be grouped (per-light assign, rename, delete). A group is driven by a **single** broadcast frame to its group id — all its members at once — rather than one frame per bulb. The periodic re-assertion (resync) collapses an agreeing group into **one** frame per tick via delta-detection, and still re-asserts each member individually if the group has diverged.

> **Group management — HA vs. SPA.** From **Home Assistant** you can **create** a group (the hub's **"New group"** button — it lands auto-named, e.g. "Group 3"), **control** it (the group's light entity), and **re-assign** bulbs between groups (each bulb's group **select**). **Renaming** a group and **deleting** it are **SPA-only** (Groups page) — Home Assistant has no free-text or delete primitive for them. Typical flow: create + control + assign from HA, then visit the **SPA** to give the group a proper name or tidy it up (rename / delete, including a freshly-created empty group).
>
> **What you'll see in HA:** each bulb device carries **two** entities — its **light** and its **Group** select — so *N* bulbs show *2N* entities (the second one is the per-bulb assignment select, **not** a duplicate). Each membered group is a **separate device** with a single light entity; empty groups are hidden. Example: 2 bulbs in one group → 2 bulb devices (light + Group select each) + 1 group device = **5 entities**, not 4 "lights".

## Requirements

**Hardware** — any **ESP32-S3** with **4 MB flash** and **2 MB PSRAM**, using **native USB serial** (CDC-on-boot; no UART bridge). The checked-in build targets a Waveshare ESP32-S3 Zero as the reference board, but the code is board-agnostic for any equivalent ESP32-S3.

**Software** — [PlatformIO](https://platformio.org) with the `pioarduino` / Arduino-ESP32 core, C++17. The Svelte SPA needs Node.js to build (`npm`); everything else is standard C/C++.

## Building

```bash
pio run    # build the firmware (and the Svelte 5 SPA into the LittleFS image)
```

The Svelte SPA is built with Node.js (`npm run build` in `frontend/`); the firmware build packages it automatically. Flashing a particular board, and the serial / discovery / capture helpers, are board-specific operational steps — see [CLAUDE.md](CLAUDE.md) §5/§6b for the exact recipe. The `tools/` helpers are fully env-driven (`ESP_SERIAL_PORT`, `CAP_CMD`, `CAP_SEC`) with no machine-specific values checked in.

## Repository layout

| Path | What |
|---|---|
| `src/main.cpp` | thin app shell — setup/loop, the boot gate (NVS → STA → Improv) |
| `src/MeshController.{h,cpp}` | the engine — key + lights + groups, BLE advertise/scan, discovery/keying, group resync, NVS |
| `src/protocol.{h,cpp}` | the FastCon codec — stack-agnostic, the proven byte-level core |
| `src/HaBridge.{h,cpp}` | the HA bridge — one MQTT client, all device-discovery/state publishing |
| `src/web/` | the web shell — httpd routes, SPA handler, `/ws/log`, the REST handlers (incl. `ApiGroups` — group control / assign / rename / delete) |
| `src/console.{h,cpp}` | the serial console driver |
| `src/settings.{h,cpp}` | NVS-backed settings (creds, name, MQTT, scan window) |
| `src/statusled.{h,cpp}` | the WS2812 status LED |
| `frontend/` | the Svelte 5 SPA (Lights · Groups · Config · Console · Info) + its e2e smoke |
| `tools/` | pyserial serial + discovery/capture helpers (env-driven) |
| `CLAUDE.md` | the deep-dive: naming, provenance, protocol, toolchain, rules |

## How the protocol was obtained

Reverse-engineered from **manual over-the-air captures** (broadcast frames — nothing here requires a connection): the bulb's factory-identity advertisement, the phone app's `WAKE` broadcast, and the post-key identity frame. The byte-level layout, framing, and discovery/keying flow are documented in [protocol.md](protocol.md) and [CLAUDE.md](CLAUDE.md).

## Credit & attribution

The frame-packing in `src/protocol.{h,cpp}` is derived from the following community reverse-engineerings of the same FastCon protocol:

- **`dsclee1/BRmesh-esp32-mqtt`** — <https://github.com/dsclee1/BRmesh-esp32-mqtt> (ESP32 + MQTT). The ground truth our frame packing mirrors byte-for-byte.
- **`scross01/esphome-fastcon`** — <https://github.com/scross01/esphome-fastcon> (esphome component). An independent implementation of the same keying model; a useful cross-check.

Please see each project's own repository for its license terms.

## License

Released under the **MIT License** — see [LICENSE](LICENSE). Copyright AdysTech.

The frame-packing in `src/protocol.{h,cpp}` is derived from the community projects credited above and is **attributed accordingly**; please also observe their respective terms (`scross01/esphome-fastcon` is MIT; `dsclee1/BRmesh-esp32-mqtt` ships no explicit license).

---

Co-Authored-By: Self hosted Qwen 3.8:27b via Claude Code as harness
