# SensorGraph Demo — ESP32-S3 + ST77922 (LVGL)

Demo de adquisición de datos de sensores (simulados) en tiempo real, con gráficos en
pantalla táctil LCD 3.5" (320×480), registro a tarjeta SD, reproducción histórica
desde SD, visor de texto paginado, configuración en vivo guardada en SD,
y pantalla de inicio con árboles decorativos.

**Versión actual: v0.8** — Interfaz completamente en español.

## Hardware

| Componente           | Conexión                                                  |
|----------------------|-----------------------------------------------------------|
| LCD ST77922          | QSPI: PCLK=GPIO12, CS=GPIO10, D0=11, D1=13, D2=14, D3=9 |
| Touch (integrado)    | I²C: SDA=GPIO38, SCL=GPIO39, RST=GPIO48, INT=GPIO47      |
| Backlight            | GPIO45 (PWM)                                              |
| TE (Tearing Effect)  | GPIO46                                                    |
| SD Card (SDMMC 4bit) | SCK=5, CMD=4, D0=6, D1=7, D2=2, D3=3                    |

La pantalla usa color RGB565 con `LV_COLOR_16_SWAP=1` y orientación apaisada
(rotación 90°, 480×320).

## Flujo General

```
  ┌─ INICIO ─────────────────────────────┐
  │  Splash: árboles + "Analizador       │
  │  Autonomo / Vida Lenta" + INICIAR    │
  └──────────────┬───────────────────────┘
                 │ (toca INICIAR)
                 ▼
        Config ⚙ ←──► App Principal
                          │
                 Timer (configurable) ──► Gráfico Vivo (Unico/Dividir, Lineas/Barras)
                          │
                          ├──► Ring Buffer 300 muestras ──► Visor Texto "Vivo"
                          │
                          └──► SD Card (CSV) ──► Gráfico Replay (SD)
                                                  └──► Visor Texto "SD"
```

## Secuencia de Inicio (Splash)

Al encender el ESP32 aparece una pantalla de presentación con:
- Fondo verde oscuro (`#1a3a1a`).
- 3 árboles decorativos hechos con círculos LVGL (tronco marrón, copa verde).
- Título "Analizador Autonomo" y subtítulo "Vida Lenta".
- Botón verde "INICIAR".

El timer de datos NO arranca hasta presionar INICIAR. Mientras tanto:
- La SD ya está montada y el archivo de log abierto (si hay SD).
- La UI principal ya está creada pero oculta bajo el splash.
- No se genera ningún dato ni se escribe nada en SD.

Al presionar INICIAR se elimina el splash (`lv_obj_del`) y la app principal
aparece con los datos fluyendo.

## Botones (Bottom Bar)

| Botón       | Label Inicial | Qué hace                                                                 |
|-------------|---------------|--------------------------------------------------------------------------|
| **Fte**     | `Fte: Vivo`   | Alterna fuente: **Vivo** (datos en vivo) ↔ **SD** (reproduce CSV en SD). |
| **Tipo**    | `Barras`      | Alterna tipo de gráfico: **Barras** ↔ **Lineas**. Aplica a todos.        |
| **Layout**  | `Dividir`     | Alterna diseño (solo Vivo): **Dividir** (4 charts) ↔ **Unico** (1+leyenda). |
| **Ver**     | `Texto`       | Alterna vista: **Grafico** ↔ **Texto** (visor paginado).                 |
| **⚙**      | —             | Abre el panel de **Configuración** (engranaje).                          |

Los botones Src y Layout solo se muestran disponibles cuando la vista es Chart.
El botón Ver conmuta entre Chart y Text en cualquier fuente.
El botón ⚙ (engranaje) abre el panel de configuración desde cualquier vista.

## Visor de Texto

- **Live**: mustra las últimas 300 muestras del ring buffer en memoria.
- **SD**: lee el archivo CSV más reciente de la SD y muestra sus líneas.
- Navegación con `< Page` y `Page >` (12 líneas por página).

## Gráfico Replay (SD)

Cuando se selecciona **Src: SD** en modo Chart, el programa:
1. Busca en la SD el archivo CSV con el número más alto (`D0122.csv`, etc.).
2. Lo lee completo (hasta 2000 muestras) en el arreglo `sd_log[]`.
3. Llena `replay_data[4][50]` con los primeros 50 puntos y muestra el chart.
4. Un slider permite navegar por todo el dataset (ventana corrediza de 50 pts).
- Arriba del chart se muestra el nombre del archivo y el rango de la ventana
  (ej. `1-50 / 1234`).

## Registro a SD (CSV)

- Se crean archivos `/D0000.csv`, `/D0001.csv`, etc. (nunca sobrescribe).
- Rotación cada 24h de uptime (`LOG_ROTATE_MS = 86400000`).
- Formato de cada línea: `ms,time,S1,S2,S3,S4`
  - `ms` = millis() del ESP32 al momento de la muestra.
  - `time` = timestamp legible `d+HH:MM:SS` (días desde boot).
  - `S1..S4` = valores de los 4 "sensores" (0–100).
- Primera línea del archivo: cabecera `ms,time,S1,S2,S3,S4`.
- Se escribe 1 línea por segundo (aunque los datos se generan cada 250ms).
- Después de cada escritura se hace `flush()` para garantizar persistencia.

## Estructura del Código

### `SensorGraph_Demo.ino`
Archivo principal (~1440 líneas). Contiene toda la lógica:
- Configuración DINÁMICA: sistema de parámetros con tipos INT/BOOL/SEL,
  guardado/carga desde SD (`settings_init`, `settings_load`, `settings_save`).
- Pantalla de inicio (splash) con árboles decorativos y botón INICIAR
  (`create_splash`, `splash_start_cb`).
- Panel de configuración superpuesto con slider, switch, dropdown
  (`create_config_panel`, `config_int_cb`, `config_bool_cb`, `config_sel_cb`).
- Inicialización (SD, pantalla, LVGL, UI).
- Timer de generación de datos (`data_timer_cb`, periodo configurable).
- Manejo de botones y modos (`src_cb`, `type_cb`, `layout_cb`, `view_cb`).
- Lectura/escritura de SD (`sd_init`, `log_append`, `read_csv_file`, `read_latest_csv`, `open_next_log_file`).
- Gráfico de replay y slider (`fill_replay_from`, `slider_cb`).
- Visor de texto paginado (`rebuild_text`, `lprev_cb`, `lnext_cb`).
- Buffer circular (`log_ring[]`) de 300 muestras para la vista Vivo Text.
- **Interfaz completamente en español** (botones, títulos, textos).

### `lv_conf.h`
Configuración de LVGL v8.3.6. Valores clave:
- `LV_COLOR_DEPTH=16`, `LV_COLOR_16_SWAP=1` (RGB565 con byte swap).
- `LV_TICK_CUSTOM=0` (el tick lo provee el BSP port).
- `LV_USE_CHART=1` (widget de gráficos).
- `LV_USE_SLIDER=1` (widget de slider para el replay).
- `LV_DPI_DEF=130`.
- `LV_MEM_SIZE=48KB`.

### `esp_bsp.c` / `.h`
Board Support Package para el LCD + Touch:
- Inicializa el bus SPI QSPI para la pantalla ST77922.
- Inicializa I²C para el táctil capacitivo integrado.
- Configura PWM para el backlight.
- Maneja TE (Tearing Effect) para sincronización VSync.

### `lv_port.c` / `.h`
Puerto de LVGL para el ESP32:
- Crea una tarea FreeRTOS dedicada a LVGL (`lvgl_port_task`).
- Callback de flush (`lvgl_port_flush_callback`) con soporte de rotación por software.
- Tick timer (`lv_tick_inc`) cada 5ms usando `esp_timer`.
- Lectura de touch (`lvgl_port_touchpad_read`) con interrupción.

### `esp_lcd_st77922.c` / `.h`
Driver del panel LCD ST77922 + táctil por I²C:
- Comunicación QSPI (4 líneas de datos) para el display.
- Comandos de inicialización del fabricante.
- Driver de táctil capacitivo con dirección I²C 0x55.
- Coordenadas de touch rotadas según la orientación.

## Decisiones de Diseño

### ¿Por qué `lv_chart_set_next_value` para Live y no arrays externos?
- LVGL v8.3.6 maneja el buffer internamente, evitando errores de memmove y
  desbordamiento.
- No necesitamos un arreglo `ext_y_array` externo para datos en vivo.

### ¿Por qué arrays externos en el Replay en cambio?
- `lv_chart_set_ext_y_array` nos permite cambiar todos los puntos de golpe
  cuando se mueve el slider, sin tener que "meter" un punto a la vez.
- El dataset completo (sd_log) se carga una vez, y solo re-pintamos la ventana
  de 50 puntos.

### ¿Por qué se llenan los datos antes de mostrar el chart?
- En `apply_mode()`, primero se llama `fill_replay_from()` y luego
  `lv_obj_clear_flag(hidden)`. Si se hace al revés, LVGL intenta dibujar el
  chart cuando aún está oculto (invalida la operación) y la data no aparece.

### ¿Por qué el slider tiene rango mínimo 1?
- `lv_bar.c:261` divide por `range = max - min`. Si `max == min => range = 0` →
  división por cero → crash. Por eso `max_slider > 0 ? max_slider : 1`.

### ¿Por qué el Logging cada 1s si los datos se generan cada 250ms?
- Escribir a SD consume tiempo y desgasta la tarjeta.
- Se registra solo la muestra más reciente cada segundo, lo cual es suficiente
  para análisis posteriores.

### ¿Por qué FILE_APPEND y no FILE_WRITE?
- `FILE_WRITE` trunca el archivo a 0 al abrirlo. Con `FILE_APPEND` podemos
  rotar archivos automáticamente (crear nuevos) sin perder datos anteriores.

### Rotación de archivos: ¿por qué `D` + número?
- Prefijo `D` (Data) + número correlativo de 4 dígitos (`D0000.csv`).
- `open_next_log_file()` escanea y elige el siguiente número disponible.
- Fácil de identificar en la SD y ordenado cronológicamente.

### ¿Por qué el splash y la app se crean juntos al inicio?
- Todo se construye en `setup()` para que el cambio al presionar INICIAR sea
  instantáneo (solo ocultar/mostrar). Si creáramos la UI después, habría una
  pausa visible.
- El splash se crea al final (DESPUÉS de la UI) para quedar superpuesto.

### ¿Por qué el timer de datos no arranca en setup()?
- Para que no se generen datos ni se escriba a SD antes de que el usuario
  presione INICIAR. El timer se crea en `splash_start_cb()` con el periodo
  configurado en `settings[SI_SAMPLE_INTERVAL].val`.

### ¿Por qué el panel de configuración se crea oculto y no sobre la marcha?
- Crear objetos LVGL toma tiempo. Al crearlo en `setup()` oculto, el panel
  aparece instantáneamente al tocar ⚙.
- `lv_obj_add_flag(config_panel, LV_OBJ_FLAG_HIDDEN)` lo mantiene invisible
  hasta que `config_cb()` lo muestra.

### ¿Por qué los valores de configuración se guardan en `/config.cfg` y no en CSV?
- Formato simple `clave=valor`, fácil de leer y editar desde un PC.
- Separado de los datos de sensores, cada uno con su propósito.
- Si no hay SD, los valores por defecto funcionan sin problemas.

### ¿Por qué la interfaz está en español?
- El usuario solicitó español. Todos los textos visibles (botones, títulos,
  etiquetas, mensajes) están traducidos.
- Los comentarios del código y el README también están en español para
  facilitar el mantenimiento por hablantes nativos.
- Los mensajes de debug por Serial se mantienen en inglés (no afectan al
  usuario final).

## Pantalla de Inicio (Splash)

Al encender, aparece una portada con:
- Fondo verde oscuro.
- 3 árboles decorativos (tronco marrón + copas verdes circulares).
- Texto "Analizador Autonomo / Vida Lenta".
- Botón "INICIAR".

El timer de datos NO arranca hasta que se presiona INICIAR. Al hacerlo,
el splash se elimina (`lv_obj_del`) y la app principal aparece funcionando.

## Panel de Configuración (⚙)

Al tocar el botón **⚙** (engranaje) en la barra inferior, se abre un panel
superpuesto con todos los parámetros ajustables:

| Parámetro | Tipo | Rango | Default | Efecto |
|---|---|---|---|---|
| Intervalo muestra | Slider | 50–5000 ms | 250ms | Velocidad de captura de datos. Cambia en vivo. |
| Intervalo SD | Slider | 250–30000 ms | 1000ms | Cada cuánto se escribe a la tarjeta SD. |
| Rango max sensor | Slider | 10–1000 | 100 | Escala del eje Y en todos los charts. Cambia en vivo. |
| Logging SD activo | Switch | on/off | on | Activa/desactiva la escritura a SD. |
| Rotacion archivos SD | Switch | on/off | on | Crea un archivo CSV nuevo cada 24h. |
| Tema visual | Dropdown | Oscuro / Claro | Oscuro | Reservado para cambio de tema. |
| Origen datos | Dropdown | Aleatorio / ADC | Aleatorio | Reservado para conectar sensores reales. |

**Botones inferiores del panel:**
- **Guardar**: persiste todos los valores en `/config.cfg` de la SD.
- **Cancelar**: recarga los valores desde SD (descarta cambios).

El archivo `/config.cfg` tiene formato simple `clave=valor`:
```
sample_interval=250
sd_interval=1000
sensor_max=100
logging=1
rotation=1
theme=0
source=0
```

Si no hay SD o no existe el archivo, se usan los valores por defecto (columna
Default de la tabla).

### Cómo añadir un nuevo parámetro

El sistema está diseñado para ser extensible. Solo hay que:

1. Agregar un nuevo `enum` en el bloque `SI_XXX` (ej. `SI_MI_PARAM`).
2. Agregar una fila en la tabla de `settings_init()` con clave, label, tipo,
   valor por defecto, min, max.
3. Opcional: agregar lógica en `config_int_cb()`, `data_timer_cb()`, etc.,
   para que el cambio tenga efecto en vivo.

El panel de configuración dibuja automáticamente cada entrada según su tipo
(INT → slider, BOOL → switch, SEL → dropdown).

## Acentos y Caracteres Españoles (ó, ñ, á, etc.)

Los fonts Montserrat incluidos en LVGL solo cubren el rango ASCII básico
(0x20–0x7F). Los caracteres acentuados NO están disponibles y se muestran
como un recuadro `□`.

**Solución**: generar una fuente personalizada en
https://lvgl.io/tools/fontconverter:
1. Subir Montserrat .ttf (o seleccionar de la lista).
2. Agregar rango Unicode: `U+00C0-00FF` (Latín-1 Supplement).
3. Descargar el `.c` e incluirlo en el proyecto con
   `LV_FONT_DECLARE(mi_font)` y `lv_label_set_text_font(label, &mi_font)`.

Por ahora el código usa texto sin acentos para compatibilidad inmediata.

## Problemas Conocidos

### División por cero en `lv_bar.c:261`
- Ocurre si `lv_slider_set_range(slider, 0, 0)` — slider sin rango.
- Síntoma: crash al presionar Src: Live en ciertas condiciones.
- Solución: siempre asegurar `max > min` (usar `: 1` como mínimo).

### SD no se monta (SD mount failed)
- Verificar que la microSD esté insertada.
- Revisar que `SD_MMC.setPins()` está antes de `SD_MMC.begin()`.
- Algunas tarjetas requieren formateo FAT32.

### Monitor Serial tarda en mostrar datos
- El USB CDC de ciertos ESP32-S3 tarda ~10s en inicializar. Esperar o enviar
  un caracter por terminal para "despertar" el puerto.

### `Y is 320 which is greater than ver. res`
- Es solo un warning del driver LCD, inofensivo.
