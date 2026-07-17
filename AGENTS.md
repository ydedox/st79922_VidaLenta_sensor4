# AGENTS.md — SensorGraph Demo

Arduino sketch for ESP32-S3 + ST77922 LCD (320×480 QSPI) with capacitive touch, LVGL v8 UI, SD logging, 4-channel sensor data visualization, and audio tones via ES8311 I2S codec.

## Build & Run

- **Build system**: Arduino IDE or `arduino-cli` only. **NO** PlatformIO, NO ESP-IDF CMake, NO Makefile.
- **Board**: ESP32-S3 (any variant with PSRAM + QSPI + SDMMC support).
- **Compilation**: All `.c` / `.h` files in this sketch directory are auto-compiled by Arduino IDE — no extra config needed.
- **Flash command** (arduino-cli):
  ```
  arduino-cli compile --fqbn esp32:esp32:esp32s3 SensorGraph_Demo_ok
  arduino-cli upload --fqbn esp32:esp32:esp32s3 -p COMx SensorGraph_Demo_ok
  ```

## Key Architecture

- **`SensorGraph_Demo_ok.ino`**: Monolithic 1444-line sketch containing ALL application logic (UI, data gen, SD I/O, settings, splash, replay, audio tones). Single entrypoint.
- **BSP layer**: `esp_bsp.h/c` + `esp_lcd_st77922.h/c` + `esp_lcd_touch.h/c` — vendored Espressif drivers for LCD init, TE sync, backlight PWM, touch via I2C.
- **LVGL port**: `lv_port.h/c` — FreeRTOS task (prio 4, 4KB stack), 5 ms tick timer, software rotation (90° = landscape), full-refresh mode.
- **Display buffer**: Allocated in SPIRAM, full screen (320×480×2 = 307 KB).
- **Touch**: I2C addr `0x55`, single-touch only (CONFIG_ESP_LCD_TOUCH_MAX_POINTS=1).

## Pinout (source of truth = code in `esp_bsp.h`, NOT README)

| Function | GPIO | Notes |
|---|---|---|
| QSPI CS | 10 | |
| QSPI PCLK | 12 | 80 MHz |
| QSPI D0–D3 | 11, 13, 14, 9 | |
| TE (tearing) | **42** | README wrongly says 46 |
| Backlight PWM | **41** | README wrongly says 45 |
| I2C SCL | 39 | Touch |
| I2C SDA | 38 | Touch |
| Touch RST | 48 | |
| Touch INT | 47 | |
| SDMMC SCK | 5 | 4-bit mode |
| SDMMC CMD | 4 | |
| SDMMC D0–D3 | 6, 7, 2, 3 | |
| I2S MCLK | 17 | ES8311 codec |
| I2S BCLK | 18 | |
| I2S WS | 21 | |
| I2S DOUT | 15 | |
| I2S DIN | 16 | (unused for playback) |
| AP_ENABLE | **1** | Amplifier, LOW = on |
| ES8311 I2C addr | `0x18` | Shares bus with touch |

## SD Card (SDMMC 4-bit)

- **Config file**: `/config.cfg` — `key=value` lines for 7 settings (sample_interval, sd_interval, sensor_max, logging, rotation, theme, source). Loaded on boot, written from config panel.
- **Log files**: Sequential `D????.csv` files, auto-rotate every 24 h (`LOG_ROTATE_MS=86400000`). Max 2000 entries per file.
- **Replay**: Reads latest CSV into `sd_log[2000]` buffer.

## Critical Gotchas

- **README has stale/wrong pinout** — always trust `esp_bsp.h` for GPIO assignments.
- **Version mismatch**: README says v0.8, but `#define VERSION` in `.ino` says `"v0.7"`.
- **LVGL version**: `lv_conf.h` header says 8.4.0, README says 8.3.6. The conf file is the runtime truth.
- **Sensor data is fake**: `data_timer_cb` generates `rand() % 80 + 10` for all 4 channels. The "ADC" source option in settings is a **placeholder** — not implemented.
- **Spanish accents broken**: Montserrat fonts only cover ASCII 0x20–0x7F. Accented chars (e.g. ó in "Autonomo") render as boxes. Requires LVGL font converter workaround.
- **Timer is gated**: LVGL data timer does NOT start until the splash screen "INICIAR" button is pressed.
- **Full refresh**: `full_refresh=1` in LVGL port — redraws entire screen each frame. Useful to know when evaluating performance.
- **LVGL color config**: `LV_COLOR_DEPTH=16`, `LV_COLOR_16_SWAP=1` (RGB565 big-endian byte swap for QSPI).
- **BSP error handling**: `CONFIG_BSP_ERROR_CHECK` is **disabled** by default — errors return `esp_err_t` without aborting.
- **No tests, no CI, no linter, no formatter config** in this repo.

## Language

- UI strings: Spanish
- Code comments: mixed Spanish / English (BSP driver layer = English, app layer = Spanish)
- This AGENTS.md: kept in English for tool compatibility
