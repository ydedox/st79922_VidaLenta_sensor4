# Pinout Reference — ST77922 3.5" LCD + ESP32-S3

> **Source of truth**: `esp_bsp.h` (lines 27–47), `SensorGraph_Demo_ok.ino` (lines 40–45) and `esp_bsp.c`.
> El README.md tiene pines incorrectos para TE (dice 46, es 42) y Backlight (dice 45, es 41).

## Interfaz QSPI — LCD ST77922

| Función | GPIO | Notas |
|---------|------|-------|
| QSPI CS | 10 | `EXAMPLE_PIN_NUM_QSPI_CS` |
| QSPI PCLK | 12 | 80 MHz, `ST77922_PANEL_IO_QSPI_CONFIG` |
| QSPI DATA0 | 11 | `EXAMPLE_PIN_NUM_QSPI_DATA0` |
| QSPI DATA1 | 13 | `EXAMPLE_PIN_NUM_QSPI_DATA1` |
| QSPI DATA2 | 14 | `EXAMPLE_PIN_NUM_QSPI_DATA2` |
| QSPI DATA3 | 9 | `EXAMPLE_PIN_NUM_QSPI_DATA3` |
| QSPI RST | NC | No conectado, reset por hardware |
| QSPI DC | NC | No usado en QSPI (comando de 32 bits) |
| TE (Tearing) | **42** | Interrupción GPIO `ANYEDGE`, tarea "Tear task" prio 4, stack 2048 |
| Backlight PWM | **41** | LEDC: 5 kHz, 10-bit resolution, canal `LCD_LEDC_CH` |

**Bus SPI**: `SPI2_HOST` (segundo bus SPI del ESP32-S3).

## Touch Capacitivo — I2C (integrado ST77922)

| Función | GPIO | Notas |
|---------|------|-------|
| I2C SCL | 39 | `EXAMPLE_PIN_NUM_QSPI_TOUCH_SCL` |
| I2C SDA | 38 | `EXAMPLE_PIN_NUM_QSPI_TOUCH_SDA` |
| Touch RST | 48 | `EXAMPLE_PIN_NUM_QSPI_TOUCH_RST`, compartido con LCD |
| Touch INT | 47 | `EXAMPLE_PIN_NUM_QSPI_TOUCH_INT`, nivel bajo activo |

**Config I2C**: Puerto `I2C_NUM_0`, 400 kHz, `control_phase_bytes=1`, `lcd_cmd_bits=16`, sin fase de control.
**Dirección touch**: `0x55` (7-bit).
**Máximo de puntos**: 1 (single-touch, `CONFIG_ESP_LCD_TOUCH_MAX_POINTS=1`).
**Formato reporte**: 7 bytes/punto — `{x_h:6, valid:1, reserved:1, x_l, y_h, y_l, area, intensity}`.

## SD Card — SDMMC 4-bit

| Función | GPIO | Notas |
|---------|------|-------|
| SDMMC SCK | 5 | `SD_SCK` |
| SDMMC CMD | 4 | `SD_CMD` |
| SDMMC D0 | 6 | `SD_D0` |
| SDMMC D1 | 7 | `SD_D1` |
| SDMMC D2 | 2 | `SD_D2` |
| SDMMC D3 | 3 | `SD_D3` |

**Importante**: Se debe llamar `SD_MMC.setPins(SD_SCK, SD_CMD, SD_D0, SD_D1, SD_D2, SD_D3)` **antes** de `SD_MMC.begin()`.

## Audio — ES8311 Codec via I2S + I2C

| Función | GPIO | Notas |
|---------|------|-------|
| I2S MCLK | 17 | Master Clock 6.144 MHz (16kHz × 384), output del I2S |
| I2S BCLK | 18 | Bit Clock |
| I2S WS | 21 | Word Select (LRCK) |
| I2S DOUT | 15 | Data Out (ESP32 → ES8311) |
| I2S DIN | 16 | Data In (ES8311 → ESP32, usado para mic, no usado) |
| AP_ENABLE | **1** | Amplificador, LOW = activado |
| ES8311 I2C addr | `0x18` | En el bus I2C_NUM_0 (compartido con touch) |

**Inicialización**:
1. `pinMode(AP_ENABLE, OUTPUT); digitalWrite(AP_ENABLE, LOW);` — activa amplificador
2. `es8311_codec_init(bus_handle)` — configura el codec por I2C
3. `audio_i2s_init()` — instala driver I2S y configura pines

**Particularidades técnicas**:
- **I2S**: Usa API **legacy** (`i2s_driver_install`/`i2s_set_pin`/`i2s_write`). No usar la API nueva de canales.
- **I2C**: Usa API **nueva** (`i2c_master_bus_add_device`/`i2c_master_transmit`). El BSP ya inicializa el bus con `i2c_new_master_bus`; NO usar `i2c_master_write_to_device` (vieja) porque causa abort por `CONFLICT! driver_ng`.
- **Sample rate**: 16 kHz, 16-bit, estéreo (mismos datos ambos canales).
- **MCLK multiple**: 384× sample rate = 6.144 MHz.
- **Volumen**: 85% (`EXAMPLE_VOICE_VOLUME`).

## Resumen — Todos los GPIO usados

| GPIO | Uso | Periférico |
|------|-----|------------|
| 1 | AP_ENABLE | Amplificador audio |
| 2 | SDMMC D2 | SD Card |
| 3 | SDMMC D3 | SD Card |
| 4 | SDMMC CMD | SD Card |
| 5 | SDMMC SCK | SD Card |
| 6 | SDMMC D0 | SD Card |
| 7 | SDMMC D1 | SD Card |
| 9 | QSPI DATA3 | LCD ST77922 |
| 10 | QSPI CS | LCD ST77922 |
| 11 | QSPI DATA0 | LCD ST77922 |
| 12 | QSPI PCLK | LCD ST77922 |
| 13 | QSPI DATA1 | LCD ST77922 |
| 14 | QSPI DATA2 | LCD ST77922 |
| 15 | I2S DOUT | Audio ES8311 |
| 16 | I2S DIN | Audio ES8311 |
| 17 | I2S MCLK | Audio ES8311 |
| 18 | I2S BCLK | Audio ES8311 |
| 21 | I2S WS | Audio ES8311 |
| 38 | I2C SDA | Touch + ES8311 |
| 39 | I2C SCL | Touch + ES8311 |
| 41 | Backlight PWM | LCD ST77922 |
| 42 | TE (Tearing) | LCD ST77922 |
| 47 | Touch INT | Touch ST77922 |
| 48 | Touch RST | Touch ST77922 |

**Total**: 24 GPIOs usados. El bus I2C (38/39) es compartido entre touch (addr `0x55`) y ES8311 (addr `0x18`).

## Notas de diseño para portabilidad

- **QSPI vs SPI**: El ST77922 soporta ambos modos. En QSPI no se necesitan pines DC/MOSI/MISO individuales.
- **Resistores pull-up**: El I2C usa pull-ups internas (`GPIO_PULLUP_ENABLE`), configurado en `bsp_i2c_init()`. Revisar si la placa destino necesita pull-ups externas.
- **Backlight PWM**: LEDC timer 1, canal `LCD_LEDC_CH` (definido internamente en `esp_bsp.c`). Frecuencia 5 kHz.
- **TE sincronización**: Usa un semáforo + tarea dedicada para evitar tearing. El tiempo Tvdl/Tvdh es específico del panel ST77922 (13/3 ms).
- **Buffer display**: Alocado en SPIRAM (307 KB). Si la placa destino no tiene PSRAM, reducir buffer o usar DMA.
- **SDMMC**: El periférico SDMMC usa pines fijos en el ESP32-S3 (no se pueden reasignar arbitrariamente). Algunos pines (GPIO 2, 3) tienen funciones secundarias de depuración — tenerlo en cuenta.
