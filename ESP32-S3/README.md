# YiHezai (易盒崽)

([中文](README_zh.md) | English)

> ESP32-S3 dual-eye desktop robot firmware, built on the open-source
> [XiaoZhi AI (xiaozhi-esp32)](https://github.com/78/xiaozhi-esp32) project.
> This repository is the **single-board product firmware for YiHezai**; the only board
> implementation is `main/boards/qlb/yihezai/`.

Two 1.28" GC9A01 round LCDs act as eyes (21 emotion animations), an ES8311 + ES7210
dual-microphone audio path with AEC handles voice, and a servo/wheel slave board is driven over
UART. Through MCP tools, the LLM can make the robot act and read its status.

## Features

- **Dual-eye emotion animations** — 21 emotion GIFs are converted to RLE offline and packed
  into an 8MB assets partition; once standby begins, the eye-animation player takes over both
  eyes, which share one frame timer to stay in sync.
- **Two-stage display** — from boot until the first standby (provisioning / activation),
  the native XiaoZhi UI (provisioning hint, activation code, progress) stays visible; the
  first standby triggers a one-time switch to the eye animations, after which status and hint
  messages never occupy the screen again.
- **Voice** — offline wake word via ESP-SR MultiNet7 (custom wake word “易盒崽” / `yi he zai`)
  with the clearer of the two microphones selected by sound level, resynchronisation during
  silence and automatic gain on the wake-word branch; Opus streaming; conversations use
  XiaoZhi's streaming ASR / LLM / TTS.
- **Audio front end** — ES8311 (DAC) + ES7210 (ADC) at 24 kHz. In standby a single-microphone
  recognition front end runs the wake word (AEC always on) on the microphone that stands out
  most above its own noise floor, chosen with a 96 ms debounce window, so either microphone alone can wake
  the device; during a conversation it switches to full-duplex AEC on the microphone selected
  at wake time, so the device can hear while it speaks. The NS4150B amplifier is tied
  always-on in hardware.
- **Robot slave board** — UART1 @115200 8N1 with the custom `AA 55` framing (command frame /
  state frame / Wi-Fi info frame): forward, backward, turn left/right, stop, plus status
  read-back of voltage, board temperature, four servo angles, wheel speeds and battery.
- **Device-side MCP tools**:

  | Tool | Purpose |
  | --- | --- |
  | `self.robot.basic_control` | Continuous chassis motion: forward / backward / turn_left / turn_right / stop |
  | `self.robot.get_message` | Read back slave status fields on demand (status / error / voltage / temperature / servo / speed / battery) |
  | `self.display.revive` | Re-initialise the panels and repaint the screen when one or both eyes go black, no reboot required |

- **Display self-healing** — `DISPON` is re-sent to both panels every 10 s against stray
  display-off commands; panel resets are recovered with `self.display.revive`.
- **Networking and provisioning** — WebSocket and MQTT + UDP transports; hotspot provisioning
  from the BOOT button (Bluetooth is not enabled by default, so there is no BluFi); when a
  saved network cannot be reached, provisioning leaves the hotspot and retries every 180 s.
- **Robustness** — a session watchdog ends the session when no downlink arrives for a long time
  while listening or speaking; NVS read/write failures are logged instead of causing a boot
  loop; the reset reason (watchdog / panic / brownout / power-on) is decoded at boot and heap
  watermark trends are logged every 30 s for after-the-fact forensics.
- **Online upgrade / asset download are off by default** — gated by Kconfig switches
  (`ENABLE_ONLINE_FIRMWARE_UPGRADE` / `ENABLE_ONLINE_ASSETS_DOWNLOAD`), because the current
  implementation has no signature check and erases in place without a backup partition.

## Hardware

| Item | Configuration |
| --- | --- |
| MCU | ESP32-S3, 16MB flash + 8MB PSRAM |
| Display | 2 × GC9A01 240×240 round LCDs sharing SPI2, separate CS |
| Display pins | MOSI 11 / CLK 12 / DC 17 / RST 18 (shared); CS 10 (right eye) / CS 9 (left eye); backlight 38 |
| Audio | ES8311 (DAC) + ES7210 (ADC), 24 kHz, dual microphone input (MIC1 + MIC2), ES7210 reference channel for AEC |
| Audio pins | I2S MCLK 16 / BCLK 6 / WS 3 / DOUT 1 / DIN 15; I2C SDA 7 / SCL 8 |
| Button | BOOT (GPIO0): provisioning during startup, chat toggle at runtime |
| Robot slave | UART1, TX GPIO4 / RX GPIO5, 115200 8N1 |
| Partition table | `partitions/v2/16m.csv`: two 3.94MB app slots (ota_0 / ota_1) + 8MB assets partition |

Pin definitions live in `main/boards/qlb/yihezai/config.h`.

## Quick start

### Requirements

- **ESP-IDF v6.0.2** (required): the component versions in `main/idf_component.yml` are pinned
  for 6.0.2. 6.1.1 was tried and rolled back — the wake word stopped working because internal
  RAM ran out at startup.
- **Windows**: `build.cmd` is a cmd batch file and the only verified build entry point. It
  activates ESP-IDF 6.0.2 and looks for it in the standard install locations
  (`C:\Espressif\frameworks\esp-idf-v6.0.2`, `%USERPROFILE%\.espressif\frameworks\esp-idf-v6.0.2`, …);
  set the `YIHEZAI_IDF_PATH` environment variable if yours lives elsewhere.
- **Network access**: the first build downloads about 520MB of components into `managed_components/`.
- **ASCII-only path**: do not clone into a path containing non-ASCII characters — CMake crashes
  during configure. With a non-ASCII Windows user name, install the ESP-IDF tools into an ASCII
  path as well.
- The build scripts depend only on the Python standard library; no extra pip installs.

### One-command build (Windows)

Run from the repository root and replace the COM port with yours:

| Command | What it does |
| --- | --- |
| `build.cmd` | Incremental build; output lands in `build/` (`YiHeZai.bin` and the full image `merged-binary.bin`) |
| `build.cmd clean` | Delete `build/` and rebuild from scratch |
| `build.cmd flash COM16` | Build + flash (including the assets partition) |
| `build.cmd fc COM16` | Build + flash + open the serial monitor |
| `build.cmd monitor COM16` | Open the serial monitor only |

The port can also be given through the `COM` environment variable (default COM3); the
positional argument wins.

### Manual build (other systems, unverified)

```sh
source $IDF_PATH/export.sh                            # ESP-IDF v6.0.2
python3 scripts/build.py qlb/yihezai --name yihezai   # picks the board and injects its sdkconfig_append
idf.py -p /dev/ttyUSB0 flash monitor                  # replace the port with yours
```

### Notes

- `build.cmd` / `build.py` regenerate `sdkconfig` on every run from `sdkconfig.defaults` plus
  the `sdkconfig_append` of the board's `config.json`, so hand edits made in menuconfig do not
  survive. To make a change permanent, edit the `sdkconfig_append` in
  `main/boards/qlb/yihezai/config.json` or the defaults in `main/Kconfig.projbuild`.
- After changing the wake word, partition table or menuconfig, always rebuild **and** reflash.
- Run `idf.py erase-flash` first when the partition layout changed.
- Set `CONFIG_DISPLAY_ONLY_TEST` to exercise the display path only (skips audio, network, MCP,
  buttons and UART).
- The wake-word options live in `main/Kconfig.projbuild` under `CONFIG_CUSTOM_WAKE_WORD*`
  (phrase, threshold, decode window, dual mic, AGC); this board's values are injected from
  `main/boards/qlb/yihezai/config.json`. With `CONFIG_CUSTOM_WAKE_WORD_DIAG` and
  `CONFIG_AUDIO_INPUT_LEVEL_DIAG` enabled, diagnostics are printed every 10 s.

## Layout

| Path | Contents |
| --- | --- |
| `main/boards/qlb/yihezai/` | The only board implementation: dual display, eye animations, synchronised flush, servo UART, MCP tools; `config.h` holds the pin definitions, `config.json` the build-time config injection |
| `main/application.*` | Main event loop, protocol lifecycle, state machine, session watchdog |
| `main/protocols/` | Transport-neutral protocol layer plus WebSocket and MQTT + UDP |
| `main/audio/` | Codecs, audio tasks, AFE front end (dual mic / AEC), MultiNet custom wake word |
| `main/display/`, `main/led/` | Reusable display implementation and LED interface |
| `main/mcp_server.*` | Device-side MCP tool registration and dispatch |
| `main/Kconfig.projbuild` | Every build option: board, wake-word threshold / decode window, AEC mode, diagnostics switches, online-upgrade master switches |
| `main/idf_component.yml` | Component manifest, versions pinned with `==` |
| `partitions/` | Partition tables; this board uses `v2/16m.csv` |
| `scripts/` | Build entry point (`build.py`), asset packing (`build_default_assets.py`), language table generation (`gen_lang.py`), media conversion tools |
| `build.cmd` | Windows one-command build / flash script |
| `sdkconfig.defaults*` | Config defaults read by `build.py` |

## Documentation

- [Board notes: YiHezai](main/boards/qlb/yihezai/README.md) — MCP tools, directory layout, animation asset pipeline, two-stage display, dual-panel refresh architecture, debug switches
- Robot UART frame protocol: the frame layout and the command / state frame fields are documented in the header comment of `main/boards/qlb/yihezai/robot_driver.h`
- The protocols (WebSocket / MQTT + UDP / MCP) follow the XiaoZhi conventions; see the upstream repository [78/xiaozhi-esp32](https://github.com/78/xiaozhi-esp32).

## Status and known issues

- **Occasional dropped callback on the shared SPI2 bus**: mitigated with a synchronised flush
  wrapper (LVGL is only released after the DMA completion callback) plus a 1000 Hz system tick.
  The flush wait is a two-stage timeout: after 100 ms it only warns and keeps waiting; if no
  completion event arrives within 2 s the event is presumed lost and the device resets
  immediately, so the log points at the real failure (previously it froze for about 28 s and
  the log pointed at the wrong place).
- **Occasional hang**: a batch of fixes committed on 2026-12-02 addresses the causes that were
  identified — a session left hanging when the server disconnects (session watchdog), a lost
  sync_flush completion event (two-stage timeout above) and a boot loop on NVS read/write
  failures. Verified on real hardware qualitatively; there is no long-run quantitative baseline
  yet. Reset-reason and heap-watermark logging are kept for after-the-fact forensics.
- **Wake-up chain**: the 6 s decode window, 10% threshold, dual-microphone selection and AGC
  are the values tuned on real hardware; there is no quantitative baseline. Each item has its own Kconfig
  switch (`CONFIG_CUSTOM_WAKE_WORD_*`, `CONFIG_CONVERSATION_AEC_FULL_DUPLEX`) and can be
  rolled back individually — retest on real hardware after changing any of them.

## Origin and licence

Based on [78/xiaozhi-esp32](https://github.com/78/xiaozhi-esp32) (MIT). Modifications and
additions are released under the same MIT licence; the original copyright notice is preserved
in [LICENSE](LICENSE). The upstream board matrix and release-variant documentation does not
apply to this repository — only the YiHezai board is maintained here.
