---
name: kaleido-m1-bridge
description: >-
  Standalone hardware wiring, CP210x/CH340 driver setup, per-machine incremental Artisan configuration, and
  troubleshooting for a pre-flashed Kaleido M1 USB ESP32 bridge (2026-12-24 pure Artisan-passthrough + safety-core
  firmware). Triggers: 新电脑配M1, Artisan连接M1, M1接线, Kaleido M1 bridge, CP210x, CH340, 没读数, ESP32.
---

# Kaleido M1 ESP32 Bridge Setup

> **Scope boundary:** This standalone skill covers **wiring, USB serial drivers, incremental Artisan-to-M1 connection setup, and troubleshooting for a pre-flashed Kaleido M1 ESP32 bridge**. Firmware flashing/updating is **out of scope** (the ESP32 board is pre-flashed before delivery with the 2026-12-24 pure Artisan-passthrough + safety-core firmware). RoastCommons / 大可咖啡 itself assumes the roaster is already connected and returning readings in Artisan.

---

## 1. Safety Guardrails (Always Enforce)

- **Never touch serial ports while Artisan is running:** Do not open, read, or probe `/dev/cu.usbserial-*`, `/dev/SLAB_USBtoUART*`, `/dev/wchusbserial*`, or `COM*` while Artisan, `artisanviewer`, or any windowless `artisan.exe` process is running. Opening a USB serial port resets the ESP32 and corrupts an active session.
- **Operating wiring (M1 USB-A cable ↔ ESP32):**
  - Green → **GPIO16** (`Serial2` RX2, internal pull-up enabled)
  - White → **GPIO17** (`Serial2` TX2)
  - Black → **GND**
  - **Red 5V wire MUST stay disconnected while Type-C is plugged in** (prevents 5V backfeed).
  - *(Note: `Serial1` Pad port is GPIO25 RX / GPIO26 TX, unused in direct USB bridge setups; GPIO25 is pulled up so it does not float.)*
- **Explicit user confirmation required** before:
  1. Sending/reading serial commands (`READ`, `LOG`, `esp32-read`)
  2. Modifying Artisan preferences (macOS plist or Windows registry)
- **Preferred link is USB (57600 8N1):** USB is the supported reliable link (do not rely on Bluetooth SPP).

### Pre-Flashed Firmware Behavior (Read-Only Reference)

The board ships pre-flashed with the **2026-12-24 USB pure Artisan-passthrough + safety-core firmware** (only `MODE;ARTISAN` is supported; `KIT` mode is rejected). Keep these built-in rules in mind when configuring or troubleshooting Artisan:

| Constant / Symbol | Value / Behavior |
|---|---|
| Serial baud | `57600` 8N1 on `Serial` (USB), `Serial1` (Pad, 25/26), `Serial2` (M1, 16/17) |
| `mBootSafe` | Starts `false`; refuses positive `OT1`/`SV` until a valid BT frame (`0 < mBTmp`, `BT <= 300 °C`) arrives and boot heater-off (`CMD_OT1=0`, `CMD_SV=0`) is sent |
| `WATCHDOG_MS` | `5000` ms (5 s); if Artisan stops sending valid commands while `mHeatOn && mCeilingUp`, cuts `OT1=0`, `SV=0` and latches `mArtisanLocked` |
| `MAX_BT` | `235` °C (with valid frame guard `BT <= 300 °C`); cuts `OT1=0`, `SV=0` and latches `mArtisanLocked` |
| `MAX_ET` | `260` °C; cuts `OT1=0`, `SV=0` and latches `mArtisanLocked` |
| `CEILING_SV` | `225` °C; in manual mode M1 treats its own SV as a ceiling (no heat when BT > SV), so the first positive `OT1` lifts SV to `225` once and immediately sends `OT1`. Subsequent `SV` commands are ignored while `mCeilingUp` is true |
| `PREHEAT_SV` | `165` °C fallback when `PID;ON` arrives before any positive `SV` |
| `MODE;ARTISAN` | Only supported mode; `MODE;KIT` replies `MODE refused: ARTISAN only`; others reply `MODE unknown: ARTISAN only` |
| Immediate off / latch | `OT1 0`, `PID;OFF`, and `EVT;8` (`DROP`) cut `OT1=0` immediately (`PID;OFF` & `EVT;8` also send `SV=0` and latch `mArtisanLocked`; `EVT;8` starts cooler `CMD_COOLER=1`) |
| Lock release | `mArtisanLocked` clears only on strict integer `OT1 0`, `PID;ON`, `EVT;1` (`CHARGE`), or `EVT;9` (`COOL END`, also stops cooler `CMD_COOLER=0`) — only when `mBootSafe && !is_over_temp()` |
| Input validation | `OT1` accepts only strict integer `0`–`100` (`parse_strict_int`) or `UP`/`DOWN` (±5%); invalid/trailing-junk rejected without changing heater or lock. `CMD_SV` rejects `> 230`; `CMD_OT1/OT2/IO3` reject `< 0` or `> 100`. Single-second BT spikes (`> 15 °C` jump) are skipped |
| Diagnostics | `READ` → `0,<ET.d>,<BT.d>,<Power>,<Smoke>,<SV>,C\n` (0.1 °C tenths); `LOG` → 160-entry ring buffer (`LOG now=... heat=... sv=... mode=ARTISAN`, entries, `END`) |

---

## 2. Workflow 1 — Per-Machine Incremental Artisan Configuration

> **Why NOT import a static `.aset` file:** A static `.aset` is **not portable** across machines — serial port names differ (`/dev/cu.usbserial-*` vs `COM*`), autosave and `next.alog` paths differ, and full `.aset` import wipes the user's language, °C/°F unit, layout, window geometry, and shortcuts. Always apply **incremental deltas** to the target machine's existing preferences.

### Prerequisites (Both OSes)

1. Have the user open Artisan once (so initial preferences exist) and then **quit every Artisan completely**:
   - **macOS:** `⌘Q` (Artisan saves only on normal quit; edits made while running are overwritten).
   - **Windows:** Close window / `File › Quit`. If a second launch opens as **`artisanviewer`**, end every `artisan.exe` in **Task Manager** (`Ctrl+Shift+Esc` › Details) — never while roasting.
2. **Back up preferences before any write:**
   - **macOS (`org.artisan-scope.Artisan`):**
     ```sh
     defaults export org.artisan-scope.Artisan artisan-backup.plist
     ```
     Apply changes to a copy of the plist and re-import with `defaults import org.artisan-scope.Artisan <updated.plist>`.
   - **Windows (`HKCU\Software\artisan-scope\Artisan`, Qt `QSettings`):**
     ```cmd
     reg export HKCU\Software\artisan-scope\Artisan artisan-backup.reg /y
     ```
     Write only changed keys under `Group\key`: booleans are `REG_SZ` (`"true"`/`"false"`), integers are `REG_DWORD`, non-empty string lists are `REG_MULTI_SZ`, and **lists containing any empty string `""` must be encoded as Qt `REG_BINARY` `@Variant(...)` (QDataStream 4.0 UTF-16-LE)**.
3. **Windows USB drivers (if no new COM port appears in Device Manager):**
   - CP210x (`VID_10C4`): `https://www.silabs.com/developer-tools/usb-to-uart-bridge-vcp-drivers`
   - CH340 (`VID_1A86`): `https://www.wch.cn/downloads/CH341SER_EXE.html`
   - FTDI (`VID_0403`) / ESP32 native USB (`VID_303A`) usually enumerate automatically.
   - Install driver, unplug/replug USB, confirm new `COM*` under **Ports (COM & LPT)**.

### Exact Incremental Delta Keys

All keys below are verified from `artisan_machine.py` (`KALEIDO_M1_ESP32`), `artisan_setup.py`, `artisan_auto.py` (`M1_AUTO_CONTROL_SPEC`), and `preheat.py`.

#### A. Connection — `Kaleido › Legacy` (57600 8N1)

| Key | Value | Notes |
|---|---|---|
| `Device.id` | `19` | Kaleido Legacy (TC4 serial protocol) |
| `roastertype_setup` | `"Kaleido Legacy"` | |
| `roasterheating_setup` | `3` | |
| `Delay` | `1500` | ms sampling interval |
| `Device.ArduinoFILT` | `[95, 95, 95, 95]` | |
| `dropDuplicates` | `true` | |
| `SerialPort.comport` | `<local port>` | Machine-specific (`/dev/cu.usbserial-*` or `COM*`); never copy |
| `SerialPort.baudrate` | `57600` | |
| `SerialPort.bytesize` | `8` | |
| `SerialPort.parity` | `"N"` | |
| `SerialPort.stopbits` | `1` | |
| `SerialPort.timeout` | `0.6` | |

#### B. Extra Devices & ExtraComm Alignment (Critical)

Array lengths of `ExtraDev.extradevices` and `ExtraComm.extracomport` **must match**, or Artisan aborts sampling with `"extra devices lengths don't match"` (no readings).

| Key | Value |
|---|---|
| `ExtraDev.extradevices` | `[32, 44]` |
| `ExtraDev.extraname1` | `["{3}", "SV"]` |
| `ExtraDev.extraname2` | `["{0}", ""]` |
| `ExtraComm.extracomport` | `["COM1", "COM1"]` |
| `ExtraComm.extrabaudrate` | `[19200, 19200]` |
| `ExtraComm.extrabytesize` | `[8, 8]` |
| `ExtraComm.extraparity` | `["N", "N"]` |
| `ExtraComm.extrastopbits` | `[1, 1]` |
| `ExtraComm.extratimeout` | `[0.4, 0.4]` |

*(Also copy `ExtraDev.extraCurveVisibility{1,2}`, `extraDelta{1,2}`, `extraFill{1,2}`, `extraLCDvisibility{1,2}`, `extradevicecolor{1,2}`, `extramathexpression{1,2}` only when initializing a device with no Kaleido setup yet.)*

#### C. `artisan` Mode Software PID (Overrides Legacy Defaults)

| Key | `artisan` mode | Note vs. Legacy base |
|---|---|---|
| `Device.PIDbuttonflag` | `false` | Legacy is `true`; **must be `false`** so Artisan runs software PID |
| `Device.Controlbuttonflag` | `true` | Shows Control button / PID window |
| `ArduinoPID.pidPositiveTarget` | `4` | Heater slider #4 (`OT1`); Legacy base is `1` |
| `ArduinoPID.pidNegativeTarget` | `0` | |
| `ArduinoPID.positiveTargetRangeLimit` | `true` | Enables dynamic feed-forward window |
| `ArduinoPID.svMode` | `2` | Follow background BT |
| `ArduinoPID.svLookahead` | `15` | Seconds (Legacy default `8` lags) |
| `ArduinoPID.pidSource` | `1` | Software PID reads BT; Legacy base is `2` |
| `ArduinoPID.pidOnCHARGE` | `true` | Legacy base is `false` |
| `ArduinoPID.pidOffDROP` | `true` | |
| `ArduinoPID.loadpidfrombackground` | `true` | Loads `pidKp`/`pidKi`/`pidKd` from plan (`Kp=8.0*100/60=13.333`, `Ki=0`, `Kd=0`; °F scales `Kp` by `5/9`) |
| `ArduinoPID.createEvents` | `true` | Records PID heater moves |
| `ArduinoPID.dutyMin` / `dutyMax` | `0` / `100` | Legacy base `dutyMin` is `10` |
| `ArduinoPID.dutySteps` / `invertControl` | `1` / `false` | |
| `ArduinoPID.svSlider` / `Min` / `Max` | `true` / `50` / `230` | Keeps temperature slider enabled |

#### D. Sliders, Event Playback & Alarms

| Key | Value | Notes |
|---|---|---|
| `Sliders.slideractions` | `[1, 1, 16, 1]` | Slot 0=fan (`OT2`), 1=drum (`IO3`), 2=window (`16`=Artisan Command), 3=heater (`OT1`) |
| `Sliders.slidercommands` | `["OT2,{}", "IO3,{}", "<WINDOW_CMD>", "OT1,{}"]` | `<WINDOW_CMD>` below |
| `Sliders.slidermin` / `slidermax` | `[0, 10, 0, 0]` / `[100, 100, 900, 100]` | Slot 2 max = `(5-1)*200 + 100 = 900` |
| `Sliders.sliderfactors` / `slideroffsets` | `[1.0, 1.0, 1.0, 1.0]` / `[0.0, 0.0, 0.0, 0.0]` | |
| `Sliders.eventsliderBernoulli` | `[0, 0, 0, 0]` | |
| `Sliders.eventslidercoarse` | `[2, 1, 0, 0]` | **Slot 2 (window) and slot 3 (heater) = `0`** for 1% exact step (Legacy defaults heater to `2` = 5%) |
| `Sliders.slidervisibilities` / `eventslidersflags` | `[1, 1, 0, 1]` / `[0, 1, 1]` | Window slider hidden (`0`) |
| `events.etypes` (slot 2 / index 2) | `"窗口"` | Keep others `""` for Artisan default labels |
| `backgroundPlaybackEvents` | `true` | |
| `specialeventplayback` | `[true, true, true, false]` | **Heater OFF (`false`); fan, drum, window slot 3/index 2 ON (`true`)** |
| `specialeventplaybackramp` | `[false, false, false, false]` | Never ramp (would blend window phases) |
| `Alarms.loadAlarmsFromBackground` | `true` | **Artisan 5.0 quirk:** Artisan discards the entire `Alarms` group on quit if `Alarms.alarmtime` is empty — ensure at least 1 saved alarm row exists |

Exact `<WINDOW_CMD>` (`M1_AUTO_CONTROL_SPEC`, phases `(0,0), (10,50), (30,30), (15,45), (5,15)`, `PHASE_STEP=200`):
```text
pidPositiveTargetMin(max(0,{}%200-(0,10,30,15,5)[int({}//200)]));pidPositiveTargetMax(min(100,{}%200+(0,50,30,45,15)[int({}//200)]));pidPositiveTargetMin(max(0,{}%200-(0,10,30,15,5)[int({}//200)]))
```

#### E. Control Buttons (`DefaultButtons` & `ExtraEventButtons`)

- **`RESET`** (`DefaultButtons.xextrabuttonactions[0] = 18` Artisan Command):
  - `artisan` mode: `clearBackground;pidPositiveTargetMin(0);pidPositiveTargetMax(0)`
  - Non-auto / standalone: `clearBackground`
- **`CHARGE`** (`DefaultButtons.buttonactions[0]`):
  - Legacy base already maps `[EVT,1, EVT,3, EVT,4, EVT,5, EVT,6, EVT,7, EVT,8, EVT,9]` with action `1` (Serial) — **never overwrite `EVT,1`**.
  - `artisan` mode adds `pidmode(2);pidIWP(0);pidILF(0);pidPositiveTargetMin(0);pidPositiveTargetMax(0)` (`Artisan Command` = `18`), wrapped **together with the existing `EVT,1` Serial action** (and any custom user action) via `Multiple Event` (`20`) in `DefaultButtons` (matching `artisan_setup.py`).
- **`PIDon` / `PIDoff`** (`ExtraEventButtons`, action `20` = Artisan Command in ExtraEventButtons namespace):
  - `PIDon`: `pidmode(0);pidIWP(1);pidILF(1);p-i-d(15,0.07,0.06);pidPositiveTargetMin(0);pidPositiveTargetMax(100);PIDon`
  - `PIDoff`: `pidPositiveTargetMin(0);pidPositiveTargetMax(0);sleep(2);PIDoff`
- **Optional `ON` button** (`DefaultButtons.extrabuttonactions[0]`):
  - `sleep(8);PIDon` (optional auto-heat on connect).
  - For homing Air/Drum at `ON` without touching heater: `kaleido.cpp` parses only the first `;`/`,` per line, so send `OT2,<air>` and `IO3,<drum>` as **two separate** `ExtraEventButtons` (action `1` = Serial) triggered via `Multiple Event` (`20`), never a combined `OT2,50;IO3,50`.

#### F. Optional RoastCommons Hooks

Only needed when pairing this Artisan install with RoastCommons:

| Key | Value | Purpose |
|---|---|---|
| `autosaveflag` / `autosavepath` | `1` / `<local Documents/Artisan or chosen dir>` | Auto-saves each roast `.alog` where RoastCommons watches |
| `START` (`DefaultButtons.xextrabuttonactions[1] = 18`) | `loadBackground("<local next.alog path>")` | Must point to **this computer's** `next.alog` |
| `WebLCDs.active` / `WebLCDs.alerts` | `true` / `true` | Live ET/BT + FC/drop reminders for companion HUD |

---

## 3. Workflow 2 — Verification & Troubleshooting

### Normal bring-up
1. Power on Kaleido M1 with the ESP32 connected (green→16, white→17, black→GND; **red 5V disconnected** while Type-C is plugged in).
2. Open **one** Artisan instance (verify the window title is **not** `artisanviewer`).
3. Click **`ON`**: readings stay **`0` for ~1 minute** while the ESP32 completes the M1 handshake, then real ET/BT temperatures appear at 0.1 °C resolution.

### Read-only serial check (`READ` / `LOG`) — requires user confirmation
- Only with **every Artisan completely closed** (no `artisan`, no `artisanviewer`, no `artisan.exe`).
- Open `<PORT>` at **57600 8N1** (no flow control); note opening USB resets the ESP32, so allow up to **~75 s** for the M1 handshake before concluding readings stay `0`.
  - Send `READ\n` → expect `0,<ET>,<BT>,<Power>,<Smoke>,<SV>,C\n` (e.g. `0,165.2,163.8,0,50,165,C`).
  - Send `LOG\n` → expect `LOG now=... heat=... sv=... mode=ARTISAN`, recent command ring buffer, and `END`.
  - *(On RoastCommons installs, `rl run esp32-read --zh` performs this read-only check.)*

### Common Failure Modes

| Symptom | Likely Cause | Fix |
|---|---|---|
| No COM port on Windows | Charge-only USB cable, or missing CP210x/CH340 driver | Try a data cable; install CP210x (`10C4`) or CH340 (`1A86`) driver, replug USB |
| No Control button, no sliders, no readings | Window is `artisanviewer` (second Artisan / windowless `artisan.exe`) | Close every Artisan; on Windows end every `artisan.exe` in Task Manager (never while roasting) and open one |
| Sampling stops immediately (`extra devices lengths don't match`) | `ExtraDev.extradevices` and `ExtraComm.extracomport` lengths differ | Align both to length 2 (`[32, 44]` and `["COM1", "COM1"]` + matching baud/byte/parity/stop/timeout lists) |
| `START` loads nothing / port missing after moving config | Copied foreign `SerialPort.comport` (`/dev/...` vs `COM*`) or foreign `next.alog` path | Replace with local port and local `next.alog` path |
| `READ` returns `0` even after > 1 min | M1 powered off, or green(16) / white(17) / black(GND) loose or swapped | Power off/unplug, check continuity & swap check on GPIO16/GPIO17, keep red 5V disconnected |
| ESP32 reboots / unstable when connecting M1 | Red 5V wire connected alongside Type-C power (backfeed) | Disconnect the red 5V wire whenever Type-C is plugged in |
| Heater ignores `PID;ON` or `OT1` | `mBootSafe` false, `over-temperature` (`BT > 235` / `ET > 260`), or `ARTISAN watchdog: heater off` (> 5 s quiet) | Close Artisan, run read-only `LOG` (with confirmation) to confirm cause; clear lock only with `OT1 0` / `PID;ON` / `EVT;1` / `EVT;9` once safe |
| `Alarms.loadAlarmsFromBackground` resets off after quitting Artisan 5.0 | `Alarms.alarmtime` was empty (Artisan 5.0 drops the whole `Alarms` group on quit) | Ensure at least one saved alarm row exists in `Alarms.alarmtime` |
