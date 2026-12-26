# Kaleido M1 USB ESP32 Bridge

Standalone USB ESP32 bridge firmware (2026-12-24 pure Artisan-passthrough + safety-core) and agent skill for connecting a **Kaleido M1** coffee roaster to **Artisan** over USB serial (`57600 8N1`).

这是一个独立于 RoastCommons 的开源仓库，用于存放 **Kaleido M1** 烘豆机的 **ESP32 USB 透传 + 安全核心固件**（2026-12-24 版）以及面向 AI 助手 / 用户的 **Artisan 增量配置 Skill**。

> **Safety Disclaimer / 安全提示**：Coffee roasting involves high temperatures, combustible chaff, and fire risk. Always supervise the roaster in person and be ready to cut power / stop manually. Software safeguards are supplementary only. 咖啡烘焙涉及高温与明火/电热风险，**必须全程在场值守**并随时准备人工停机。

---

## Hardware Wiring / 硬件接线

M1 USB-A cable ↔ ESP32 DevKit v1 (`esp32doit-devkit-v1`):

| M1 Wire / 线色 | ESP32 Pin | Notes / 说明 |
|---|---|---|
| Green / 绿 | **GPIO16** | `Serial2` RX2 (internal pull-up enabled) |
| White / 白 | **GPIO17** | `Serial2` TX2 |
| Black / 黑 | **GND** | Common ground / 共地 |
| Red / 红 (5V) | **Disconnected / 悬空** | **MUST stay disconnected while Type-C is plugged in** (prevents 5V backfeed / 防止倒灌烧板) |

- **Never open or probe the serial port while Artisan is running** — opening USB serial resets the ESP32 and interrupts an active roast.
- **USB link (`57600 8N1`) is recommended**; do not rely on Bluetooth SPP during roasting.
- `Serial1` (Pad port: GPIO25 RX / GPIO26 TX) is unused in direct USB bridge setups; GPIO25 is pulled up so it does not float.

---

## Built-in Safety Core (2026-12-24) / 内置安全核心

- **`MODE;ARTISAN` only**：纯 Artisan 透传 + 安全核心；`MODE;KIT` 会返回 `MODE refused: ARTISAN only`。
- **`mBootSafe`**：启动时为 `false`，在收到合法温度帧（`0 < BT <= 300 °C`）并完成上电关火（`CMD_OT1=0`, `CMD_SV=0`）前拒绝任何正向 `OT1`/`SV`。
- **`WATCHDOG_MS = 5000` (5 s)**：加热中若 Artisan 超过 5 秒未发合法指令，立即 `OT1=0`、`SV=0` 并锁定 `mArtisanLocked`。
- **过温保护**：`MAX_BT = 235 °C`、`MAX_ET = 260 °C` 触发立即关火（`OT1=0`, `SV=0`）并锁定；单秒跳变 `> 15 °C` 的异常 BT 帧会被忽略。
- **`CEILING_SV = 225 °C` / `PREHEAT_SV = 165 °C`**：手动控火模式下首次正向 `OT1` 将 SV 抬升至 `225 °C` 顶格并立即发 `OT1`；`PID;ON` 若未先收到正向 `SV` 则默认 `165 °C`。
- **立即停火与冷却锁存**：`OT1 0`、`PID;OFF`、`EVT;8`（DROP）立即 `OT1=0`（`PID;OFF` 与 `EVT;8` 同时 `SV=0` 并锁定，`EVT;8` 启动冷却 `CMD_COOLER=1`）；仅在 `mBootSafe && !is_over_temp()` 时由严格整数 `OT1 0`、`PID;ON`、`EVT;1`（CHARGE）或 `EVT;9`（COOL END，同时关冷却）解锁。
- **严格参数校验**：`OT1` 仅接受严格整数 `0`–`100` 或 `UP`/`DOWN`（±5%），非法/夹带字符会被拒绝且不改动火力和锁状态；`CMD_SV` 上限 `230`，`CMD_OT1/OT2/IO3` 限定 `0`–`100`。
- **诊断指令**：`READ`（返回 `0,<ET.d>,<BT.d>,<Power>,<Smoke>,<SV>,C`）与 `LOG`（160 条环形日志缓存）。

---

## Flash Prebuilt Firmware / 刷入预编译固件

Download the latest release assets from [Releases](https://github.com/DakePeng/kaleido-m1-bridge/releases) and verify `SHA256SUMS.txt`.

Replace `<PORT>` with your ESP32 serial port (e.g., `/dev/cu.usbserial-0001` on macOS or `COM3` on Windows):

```bash
esptool.py --chip esp32 --port <PORT> --baud 460800 write_flash 0x0 kaleido-m1-bridge-2026-12-24.ino.merged.bin
```

## Build from Source / 从源码编译

Target FQBN: `esp32:esp32:esp32doit-devkit-v1:FlashFreq=80` (verified with Arduino ESP32 core `3.3.12`):

```bash
arduino-cli compile \
  --fqbn esp32:esp32:esp32doit-devkit-v1:FlashFreq=80 \
  --output-dir build \
  firmware/kaleido
```

---

## USB Drivers & Artisan Setup / 驱动与 Artisan 配置

- **Windows USB-to-Serial Drivers** (only if no COM port appears in Device Manager):
  - CP210x (`VID_10C4`): https://www.silabs.com/developer-tools/usb-to-uart-bridge-vcp-drivers
  - CH340 (`VID_1A86`): https://www.wch.cn/downloads/CH341SER_EXE.html
- **Artisan Incremental Configuration Skill**: See [`skills/kaleido-m1-bridge/SKILL.md`](skills/kaleido-m1-bridge/SKILL.md) for exact per-machine incremental configuration keys (`Kaleido › Legacy`, `57600 8N1`, macOS plist / Windows QSettings rules, and troubleshooting). Do **not** blindly import static `.aset` files across machines.

---

## License & Attribution / 许可与致谢

- Based on `kaleido` ESP32 bridge firmware, **Copyright (c) 2023 Tuan Phan (`pttuan@gmail.com`)**.
- Licensed under the **GNU General Public License v3.0 (GPL-3.0)** — see [`LICENSE`](LICENSE).
