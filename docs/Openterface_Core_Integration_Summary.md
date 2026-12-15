# Openterface_Core Integration Summary (Changes and Architecture)

> Branch: `feature/openterface-core-integration`
> Core source: `third_party/Openterface_Core` (git submodule, HTTPS, **hard dependency**)
> Related doc: `Openterface_Core_Integration_Plan.md` (same folder; phased plan and progress)

---

## 1. Goal

Replace the hardware-protocol layer of Openterface_QT with Openterface_Core (C17 static library) so that every Openterface frontend (Mini-KVM / KVM-Go / KeyMod, future Web/iPad) shares one protocol engine and one connection state machine, while keeping the Qt application behaviour verifiable and revertible at every step.

---

## 2. Architecture after the integration

```
┌──────────────────────────────────────────────────────────────────────┐
│ UI / MCP Server / Script Engine                                      │
│   KeyboardManager / MouseManager   Scripts(KeyboardMouse/Executor)   │
└───────────────┬──────────────────────────────────────────────────────┘
                │ packet body (no checksum)
        ┌───────▼────────┐
        │  InputAdapter  │  target/InputAdapter
        │ (Core input.h) │  op_input_build_keyboard / mouse_rel / mouse_abs
        └───────┬────────┘  op_input_build_media / apple_fn / macro_parse
                │
┌───────────────▼──────────────────────────────────────────────────────┐
│ SerialPortManager (lifecycle / worker thread / queue / rate limit /  │
│                    statistics / hotplug)                             │
│   SerialCommandCoordinator                                           │
│     · checksum        → ProtocolAdapter (Core op_ch9329_checksum)    │
│     · executeCommand  → setWriteDelegate (transport when installed)  │
└───────────────┬──────────────────────────────────────────────────────┘
                │ op_transport_write (single byte exit)
┌───────────────▼──────────────────────────────────────────────────────┐
│ Core transport (op_transport_t, op_native_transport_init_serial)     │
│   └─ serial backend (core/qt_serial_context)                         │
│        └─ SerialIoBridge (core/serial_io_bridge, ISerialIo)          │
│             └─ SerialPortManager (ISerialEndpoint, the only          │
│                QSerialPort instance)                                 │
└──────────────────────────────────────────────────────────────────────┘

Receive: QSerialPort::readyRead → SerialPortManager::readData
      → SerialProtocol::parsePacket → ProtocolAdapter → Core op_ch9329_parse_packet
      → also feeds the Core receive buffer (16 KB cap, for future consumers)

┌──────────────────────────────────────────────────────────────────────┐
│ Video-chip HID                                                       │
│  VideoHid (polling / firmware / EEPROM stay on the legacy code)      │
│    usbXdataRead4Byte / usbXdataWrite4Byte                            │
│      ├─ OPF_CORE_CHIP_IO=1 (default) → ChipRegisterAdapter           │
│      │     Core HID session (core/qt_hid_context) +                  │
│      │     op_video_chip_controller_{detect,read,write}              │
│      └─ on failure / disabled → legacy chip implementation           │
│  Chip detection: ChipDetector → ChipControllerAdapter (Core first,   │
│      keeps 345F:0001 recovery and Linux sysfs fallbacks)             │
└──────────────────────────────────────────────────────────────────────┘

┌──────────────────────────────────────────────────────────────────────┐
│ Connection health monitoring                                         │
│  ConnectionWatchdog                                                  │
│    ├─ OPF_CORE_WATCHDOG=1 → CoreWatchdogBridge → op_watchdog_*       │
│    │     (state/threshold/backoff in Core; the actual recovery is    │
│    │      still executed by performRecovery)                         │
│    └─ default → legacy implementation (not switched yet)             │
└──────────────────────────────────────────────────────────────────────┘
```

---

## 3. Module mapping (legacy → Core → adapter)

| Legacy module | Core API | Adapter / entry point | Status |
|---|---|---|---|
| `target/KeyboardManager` / `MouseManager` packet builds | `op_input_build_keyboard/mouse_rel/mouse_abs/media/apple_fn` | `target/InputAdapter` | ✅ Core by default |
| `scripts/KeyboardMouse` packet assembly (historically double checksum) | same as above | `scripts/KeyboardMousePackets.h` (`km_packets::*`) | ✅ fixed, Core |
| `serial/ch9329.h` constants + manual checksum | `op_ch9329_checksum` / `op_input_checksum` | `serial/ProtocolAdapter` | ✅ |
| `serial/protocol/SerialProtocol::parsePacket` | `op_ch9329_parse_packet` (legacy tolerance kept) | `serial/ProtocolAdapter` | ✅ |
| USB host/target switch commands | `op_ch9329_build_usb_switch_packet` | `ProtocolAdapter::usbSwitchBody` | ✅ |
| Serial byte I/O | `op_native_transport_init_serial` + `op_transport_write/read` | `core/serial_io_bridge` + `SerialPortManager::ISerialEndpoint` | ✅ Core by default |
| Video-chip detection | `op_video_chip_detect_from_device` | `video/ChipControllerAdapter` (Core first + platform fallbacks) | ✅ |
| Video-chip register tables | `op_video_chip_get_register_set` | `video/ChipControllerAdapter` | ✅ |
| Video-chip register read/write (HID) | `op_video_chip_controller_read/write_register` | `video/ChipRegisterAdapter` | ✅ `OPF_CORE_CHIP_IO` default on |
| Watchdog state machine | `op_watchdog_*` | `serial/watchdog/CoreWatchdogBridge` | 🚧 `OPF_CORE_WATCHDOG` opt-in, A/B pending |
| Firmware / EEPROM / EDID | — (not covered by Core) | legacy `video/videohid*` / `video/firmware` | kept as-is |

---

## 4. Changes by phase

### Phase 1–2: build and platform backends
- New submodule `third_party/Openterface_Core`; CMake now treats it as a **hard requirement** (`FATAL_ERROR` if missing)
- Platform backends: `core/qt_platform_backend` (HID/serial vtable + I/O factory seams), `core/qt_hid_context`, `core/qt_serial_context`
- Both startup paths (GUI and headless MCP) register the backends and the serial bridge

### Phase 3–4: input and protocol
- `target/InputAdapter`: keyboard/mouse/media/AppleFn packet bodies (**without checksum**), HID lookup, macro parsing
- `serial/ProtocolAdapter`: checksum, packet build/verify, `parsePacket` (strict slicing while keeping "bad checksum still usable" and "trailing bytes ignored"), USB-switch build/parse
- Body contract: the send layer appends **exactly one** checksum (the historical double-checksum bug is fixed)

### Phase 5: serial transport takeover
- `core/serial_endpoint.h` + `core/serial_io_bridge`: Core transport reuses the single QSerialPort owned by SerialPortManager (never a second open)
- `SerialPortManager`: `ISerialEndpoint` implementation (raw write on the worker thread, queued cross-thread writes, `readData` feeds the receive buffer)
- `sendAsyncCommand` → `ensureCoreTransportReady()` → `op_transport_write`
- Hotplug hardening: release and rebind the transport on reconnect; skip the RTS recovery when the port is already gone; the target-status stale fallback is opt-in (`OPF_TARGET_STALE_FALLBACK=1`)

### Phase 6: video chip
- `video/ChipControllerAdapter`: Core-first detection keeping 345F:0001 recovery and Linux sysfs fallbacks; register tables from Core
- `video/ChipRegisterAdapter`: Core HID session + `op_video_chip_controller_*`
- Entry point: `VideoHid::usbXdataRead4Byte/write4Byte` (`OPF_CORE_CHIP_IO`, **default on**, falls back to legacy on failure)
- Windows HID backend fix: `GENERIC_READ` + `FILE_FLAG_OVERLAPPED` (matching the legacy transport), HidD error logging, disable the Core path after 3 consecutive failures (previously every failure reopened the session)

### Phase 7: watchdog
- `serial/watchdog/CoreWatchdogBridge`: Core `op_watchdog_*` (tick-driven, no threads, no-op transport)
- `ConnectionWatchdog`: when `OPF_CORE_WATCHDOG=1`, driven by the bridge while keeping the existing signals and `IRecoveryHandler` recovery actions; the default remains legacy
- `syncState()` fills a gap where Core assigns "recovery exhausted → DISCONNECTED" without firing the state callback

### Phase 8: cleanup
- Removed legacy `#else` paths in KeyboardManager / MouseManager (incl. inline AutoMove) / scripts / SerialProtocol / SerialCommandCoordinator / SerialPortManager (USB switch) / ChipDetector's duplicate platform function
- Removed dead constants: `MOUSE_ABS/REL_ACTION_PREFIX`, `CMD_SWITCH_USB_TO_HOST/TARGET`, `CMD_CHECK_USB_STATUS`
- Diagnostics stress-mouse and AutoMove now use `InputAdapter`
- Every build workflow now checks out `submodules: recursive` (the Arch tarball contains Core)

---

## 5. Runtime switches and defaults

| Switch | Default | Effect |
|---|---|---|
| `USE_OPENTERFACE_CORE` | always defined (compile time) | Core is a hard dependency; no off switch |
| `OPENTERFACE_CORE_TRANSPORT` | on | `=0` reverts to the legacy direct write (diagnostics) |
| `OPF_CORE_CHIP_IO` | **on** | `=0` reverts to the legacy chip register I/O |
| `OPF_CORE_WATCHDOG` | off | `=1` enables the Core watchdog state machine (A/B pending) |
| `OPF_TARGET_STALE_FALLBACK` | off | `=1` enables the "9 s without GET_INFO → target disconnected" fallback |
| `OPF_TEST_PORT` / `OPF_TEST_BAUD` / `OPF_EXPECT_TARGET` | — | options for the live-hardware tool `tst_target_status_live` |

Log keywords:
- `Core serial transport attached/released/unavailable`
- `Core chip I/O enabled` / `Core chip read|write failed ... falling back` / `Disabling Core chip I/O...`
- `Core watchdog state machine enabled` / `degraded after N errors` / `recovering` / `recovery succeeded/exhausted`

---

## 6. Behaviour changes and compatibility notes

1. **One checksum per packet**: packet bodies (input/scripts) no longer carry a checksum; `SerialCommandCoordinator` appends it once. The script-engine double-checksum bug is fixed.
2. **Core HID handle**: opened with `GENERIC_READ + OVERLAPPED` (same as the legacy transport) to avoid the HID class driver holding the write channel exclusively.
3. **Failure policy**: after 3 consecutive failures the Core chip I/O path is disabled until the next chip re-detection; the session is no longer reopened on every read.
4. **Hotplug**: the transport is released/rebound on reconnect; the RTS reset only runs while the port is alive, so it cannot fight re-enumeration.
5. **Target status**: firmware-side. The final implementation (upstream KM `main`) keeps `USBFS_Connect`, cleared on bus reset and after a 2-second USB-activity timeout; `GET_INFO` also reports a real `FIRMWARE_VERSION`. The earlier `MIS_ST.SOF_PRES` experiment (which produced false "disconnected" reports) is superseded and was not merged. No app-side debounce is used; verified idle: 12/12 `targetUsbConnected=true`, zero RTS resets.
6. **USB switch 0x17**: on KeyMod-family firmware 0x17 is an SD switch and a missing 0x97 reply is expected; Mini-KVM/KVM-Go protocol is unaffected.
7. **Source tarballs without Core are no longer supported**: packaging must include the submodule (already covered by CI).

---

## 7. Test coverage

| Test target | Cases | Coverage |
|---|---|---|
| `core_link` | 9 | Core linkage, version, HID lookup, profile |
| `platform_backend` | 22 | HID/serial vtable lifecycle and error semantics (mock) |
| `input_adapter` | 28 | keyboard/mouse/media golden bytes, HID lookup, macro |
| `protocol_adapter` | 23 | checksum, build/parse tolerance, USB switch, legacy equivalence |
| `serial_transport` | 14 | Core transport ↔ bridge ↔ stub endpoint, single-port guarantee |
| `script_packets` | 8 | script packet bodies (no checksum, golden) |
| `chip_controller` | 12 | chip detection (Core + platform fallbacks), register tables |
| `chip_register` | 9 | Core HID-session register protocol (mock) |
| `core_watchdog` | 8 | Core state machine thresholds/backoff/recovery/disconnect |
| 4 pre-existing targets | — | EDID / DeviceInfo / UI layout / aspect ratio (not covered by Core) |

- Live-hardware tool: `tst_target_status_live` (not registered with ctest; needs exclusive port access)
- Full suite: `ctest --test-dir build/Debug` → 13/13
- CI: Linux (build-shared + Arch packaging) and Windows Installer are green; every build workflow checks out submodules

---

## 8. New / key files

```
third_party/Openterface_Core/           # submodule (hard dependency)

core/
├── qt_platform_backend.{h,cpp}         # HID/serial vtable + registration
├── qt_hid_context.{h,cpp}              # HID backend (Windows/Linux platform I/O)
├── qt_serial_context.{h,cpp}           # serial backend (QSerialPort)
├── serial_endpoint.h                   # ISerialEndpoint (never opens/closes the port)
└── serial_io_bridge.{h,cpp}            # Core transport ↔ SerialPortManager

target/
├── InputAdapter.{h,cpp}                # Core input wrapper (bodies without checksum)

serial/
├── ProtocolAdapter.{h,cpp}             # Core CH9329 wrapper
└── watchdog/CoreWatchdogBridge.{h,cpp} # Core watchdog bridge

video/
├── ChipControllerAdapter.{h,cpp}       # chip detection + register tables
└── ChipRegisterAdapter.{h,cpp}         # Core HID-session register I/O

scripts/KeyboardMousePackets.h          # script packet builders (km_packets)

tests/core_integration/                 # 9 Core test targets + mock/ + live tool
```

---

## 9. Open items

1. **Phase 7 A/B**: validate `OPF_CORE_WATCHDOG=1` on hardware (hotplug recovery, long-run stability); then make it default and delete the legacy watchdog.
2. Remove the remaining `#ifdef USE_OPENTERFACE_CORE` wrappers (the macro is now always defined).
3. Add a Core-layer section to README / architecture docs.
4. Firmware recommendation: target-side VBUS sensing (the most reliable way to settle target plug/unplug detection).

---

## 10. Change log

| Date | Change |
|---|---|
| 2026-12-01 | Phases 1–4 completed; serial-transport feasibility validated |
| 2026-12-01 | Phase 5 steps 1–3 wired; fixed transport write without fallback and a writeBytes self-deadlock risk |
| 2026-12-02 | P0 (target plug/unplug) root cause located; firmware patch v1 → v2 (SOF bus-liveness) |
| 2026-12-03 | Phase 6 detection/register tables/HID I/O adapters; CI enabled for both platforms and green |
| 2026-12-07 | Hotplug fix; Phase 7 watchdog (opt-in); Core HID backend fix (zero failures on hardware); Phase 8 batch 1 + deletion batch |
