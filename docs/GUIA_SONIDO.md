# Guía de Audio — ES8311 + I2S en SensorGraph Demo

## Hardware necesario

| Componente | Ejemplo |
|---|---|
| Codec I2S | ES8311 (o ES8311 compatible) |
| Amplificador | Cualquier amplificador mono/estéreo con enable activo bajo |
| Altavoz | 4-8 ohmios, 1-3 W |
| Condensadores | 10 µF + 100 nF en VDD del codec (desacople) |

## Conexiones

### I2S (audio digital)

| ESP32-S3 | ES8311 |
|---|---|
| GPIO 17 (MCLK) | MCLK (pin 2) |
| GPIO 18 (BCLK) | SCLK / BCLK (pin 6) |
| GPIO 21 (WS) | LRCK / WS (pin 7) |
| GPIO 15 (DOUT) | SDOUT / DAC (pin 8) |
| GPIO 16 (DIN) | SDIN / ADC (pin 9) — no usado en reproducción |

### I2C (control del codec)

| ESP32-S3 | ES8311 |
|---|---|
| GPIO 38 (SDA) | SDA (pin 10) |
| GPIO 39 (SCL) | SCL (pin 11) |

El bus I2C es **compartido** con el touch de la pantalla. Ambos en I2C_NUM_0.

### Alimentación y amplificador

| ESP32-S3 | Amplificador / ES8311 |
|---|---|
| GPIO 1 (AP_ENABLE) | Enable del amplificador (LOW = activo) |
| 3.3V | VDD del ES8311 y del amplificador |
| GND | GND común |

## Configuración de software (activa y funcionando)

### I2S — API legacy

```c
i2s_config_t i2s_config = {
    .mode = I2S_MODE_MASTER | I2S_MODE_TX,
    .sample_rate = 16000,
    .bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT,
    .channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT,
    .communication_format = I2S_COMM_FORMAT_STAND_I2S,
    .intr_alloc_flags = 0,
    .dma_desc_num = 6,
    .dma_frame_num = 240,
    .use_apll = false,
    .tx_desc_auto_clear = true,
    .fixed_mclk = 0,
    .mclk_multiple = I2S_MCLK_MULTIPLE_384,
    .bits_per_chan = I2S_BITS_PER_CHAN_DEFAULT,
};
i2s_driver_install(I2S_NUM_0, &i2s_config, 0, NULL);
i2s_set_pin(I2S_NUM_0, &pin_config);
```

### I2C — API nueva (driver_ng)

El BSP ya inicializa el bus con `i2c_new_master_bus()`. El driver ES8311 se agrega como dispositivo en ese bus:

```c
i2c_device_config_t dev_cfg = {
    .dev_addr_length = I2C_ADDR_BIT_LEN_7,
    .device_address = 0x18,
    .scl_speed_hz = 400000,
};
i2c_master_bus_add_device(bus_handle, &dev_cfg, &dev_handle);
i2c_master_transmit(dev_handle, write_buf, size, timeout_ms);
i2c_master_transmit_receive(dev_handle, write_buf, w_size, read_buf, r_size, timeout_ms);
```

**Importante**: NO mezclar APIs. El BSP usa la nueva, el ES8311 debe usar la misma. Si usas `i2c_master_write_to_device()` (API vieja) el programa aborta con `CONFLICT! driver_ng`.

### Secuencia de inicio

```
pinMode(AP_ENABLE, OUTPUT);
digitalWrite(AP_ENABLE, LOW);          // Enciende amplificador
es8311_codec_init(bus_handle);         // Configura codec por I2C
audio_i2s_init();                      // Instala driver I2S
```

### Generación de tonos

- Se reproducen en `data_timer_cb()` después de generar los valores de sensor
- Según el promedio de los 4 sensores:
  - **0-33** → C4 (262 Hz)
  - **34-66** → A4 (440 Hz)
  - **67-100** → G5 (784 Hz)
- Duración: 25 ms
- Sample rate: 16 kHz
- Formato: 16-bit signed, estéreo (mismo dato en L y R)
- Volumen: ~6000 de amplitud (sobre ±32767)

### Control desde la interfaz

En el panel de Configuración hay un toggle **"Sonido activo"** que guarda el valor en `/config.cfg` como `audio=1` o `audio=0`. Al desactivarlo, no se genera ningún tono.

## Archivos involucrados

| Archivo | Rol |
|---|---|
| `SensorGraph_Demo_ok.ino` | Lógica de aplicación: init, data_timer_cb, play_sensor_tone() |
| `es8311.h` / `es8311.cpp` | Driver del codec ES8311 (configuración por I2C) |
| `es8311_reg.h` | Definiciones de registros del ES8311 |
| `esp_bsp.h` / `esp_bsp.c` | Inicialización del bus I2C (`bsp_i2c_init`, `bus_handle`) |
| `docs/pinout_reference.md` | Tabla completa de pines |

## Troubleshooting

### "CONFLICT! driver_ng is not allowed to be used with this old driver"

El driver I2C del ES8311 está usando la API vieja (`i2c_master_write_to_device`). Debe migrarse a la API nueva:
- `i2c_master_transmit()` en lugar de `i2c_master_write_to_device()`
- `i2c_master_transmit_receive()` en lugar de `i2c_master_write_read_device()`
- `i2c_master_bus_add_device()` para crear el device handle

### "i2s_chan_config_t was not declared"

El código intenta usar la API nueva de I2S (canales), pero el Arduino ESP32 3.3.10 usa la API legacy por defecto con `#include <driver/i2s.h>`. Solución: usar `i2s_driver_install()` / `i2s_set_pin()` / `i2s_write()` de la API legacy.

### No se escucha nada

1. Verificar que AP_ENABLE (GPIO 1) esté en LOW
2. Verificar que el toggle "Sonido activo" esté activado
3. Verificar con osciloscopio que MCLK (GPIO 17) tenga una señal de 6.144 MHz
4. Verificar que el ES8311 esté alimentado (3.3V)
5. Verificar que el amplificador esté alimentado

### Distorsión o volumen bajo

- Reducir la amplitud en `play_sensor_tone()` (variable `amp`, actualmente 6000)
- Cambiar `EXAMPLE_VOICE_VOLUME` en `es8311.h` (actualmente 85)
- Verificar condensadores de desacople en VDD del codec

## Referencias

- [ES8311 datasheet](https://www.espressif.com/sites/default/files/documentation/ES8311_Application_Note.pdf)
- [ESP32-S3 I2S documentation](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/api-reference/peripherals/i2s.html)
- [ESP-IDF I2C driver (new)](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/api-reference/peripherals/i2c.html)
