/**
 * =====================================================================
 *  SensorGraph Demo — ESP32-S3 + LCD ST77922 (3.5", QSPI, 320x480)
 *
 *  QUE HACE ESTE PROGRAMA:
 *  - Genera datos simulados de 4 sensores (valores aleatorios 0-100).
 *  - Muestra gráficos en tiempo real (Unico o Dividir, Lineas o Barras).
 *  - Guarda los datos en una tarjeta SD como archivos CSV rotativos.
 *  - Permite reproducir datos guardados desde la SD en un gráfico con
 *    slider de navegación.
 *  - Muestra los datos en un visor de texto paginado (Vivo o SD).
 *
 *  BOTONES (barra inferior):
 *    [Fte: Vivo|SD] — Cambia fuente entre Vivo y SD
 *    [Barras|Lineas] — Alterna tipo de gráfico
 *    [Dividir|Unico] — Cambia layout 4 charts o 1+leyenda (solo Vivo)
 *    [Texto|Grafico] — Cambia vista texto/gráfico
 *
 *  VERSION: v0.7
 * =====================================================================
 */

// =====================================================================
// INCLUDES — Librerías necesarias
// =====================================================================
#include <Arduino.h>      // Funciones básicas Arduino (millis, Serial, etc.)
#include <lvgl.h>         // LVGL — librería gráfica para pantallas táctiles
#include <FS.h>           // Sistema de archivos (base para SD)
#include "SD_MMC.h"       // Librería para tarjeta SD modo SDMMC (4 bits)
#include "display.h"      // Configuración de la pantalla (resolución, pines)
#include "esp_bsp.h"      // Board Support Package: inicializa LCD, touch, backlight
#include "lv_port.h"      // Puerto de LVGL para ESP32 (tarea, tick, flush, touch)

// =====================================================================
// INCLUDES — Audio (ES8311 codec via I2S)
// =====================================================================
#include <math.h>
#include <driver/i2s.h>
#include <esp_check.h>
#include "es8311.h"

// =====================================================================
// PINES DEL AUDIO (I2S -> ES8311 -> Amplificador -> Altavoz)
// =====================================================================
#define I2S_MCK     17
#define I2S_BCK     18
#define I2S_DOUT    15
#define I2S_WS      21
#define AP_ENABLE   1

// =====================================================================
// PINES DE LA TARJETA SD (SDMMC 4-bit)
//
// En la placa ESP32-S3 con pantalla 3.5", la SD se conecta mediante el
// periférico SDMMC interno en modo 4-bit (no SPI). Usa estos pines fijos.
// =====================================================================
#define SD_SCK  5   // Reloj
#define SD_CMD  4   // Comando / Datos
#define SD_D0   6   // Línea de datos 0
#define SD_D1   7   // Línea de datos 1
#define SD_D2   2   // Línea de datos 2
#define SD_D3   3   // Línea de datos 3

// =====================================================================
// CONSTANTES DEL PROGRAMA
//
// POINT_COUNT:     Puntos visibles en el chart (ventana corrediza de 50).
// MAX_LOG_ENTRIES: Máximo de muestras guardadas en RAM para vista Live Text.
// MAX_SD_ENTRIES:  Máximo de muestras que podemos leer de un CSV a RAM.
// ENTRIES_PER_PAGE: Cuántas líneas de texto se muestran por página.
// LOG_ROTATE_MS:   Cada 24h se cierra el CSV actual y se abre uno nuevo.
// =====================================================================
#define VERSION             "v0.7"
#define SENSOR_COUNT        4
#define POINT_COUNT         50
#define LOG_LINE_MAX        128
#define MAX_LOG_ENTRIES     300
#define MAX_SD_ENTRIES      2000
#define ENTRIES_PER_PAGE    12
#define LOG_ROTATE_MS       86400000UL

// =====================================================================
// COLORES DE LOS SENSORES
// Cada sensor se dibuja con un color distinto para distinguirlos.
// =====================================================================
static const lv_color_t sensor_colors[SENSOR_COUNT] = {
    LV_COLOR_MAKE(255, 80, 80),     // S1: Rojo
    LV_COLOR_MAKE(80, 255, 80),     // S2: Verde
    LV_COLOR_MAKE(80, 180, 255),    // S3: Azul claro
    LV_COLOR_MAKE(255, 220, 80),    // S4: Amarillo
};
static const char *sensor_tags[SENSOR_COUNT] = { "S1", "S2", "S3", "S4" };

// =====================================================================
// SISTEMA DE CONFIGURACION
//
// Cada parámetro tiene: clave, etiqueta, tipo (INT/SEL/BOOL), valor
// actual, valor por defecto, y rango (min/max).
//
// INT:   se edita con slider en la UI
// BOOL:  se edita con switch
// SEL:   se edita con dropdown (lista de opciones)
//
// Los valores se guardan en /config.cfg de la SD con formato clave=valor.
// Si no hay SD o no existe el archivo, se usan los valores por defecto.
// =====================================================================
#define SETTINGS_FILE "/config.cfg"

typedef enum { ST_INT, ST_BOOL, ST_SEL } setting_type_t;

#define MAX_SETTINGS 16

typedef struct {
    const char *key;         // Clave en config.cfg
    const char *label;       // Texto visible en la UI
    const char *unit;        // Unidad (ej. "ms", "pts") — vacio "" si no aplica
    setting_type_t type;
    int val;                 // Valor actual
    int def;                 // Valor por defecto
    int min;
    int max;
    const char *const *opts; // Opciones para ST_SEL (array terminado en NULL)
    // Internos de la UI (se llenan al crear el panel)
    lv_obj_t *ctrl;          // Widget de control (slider, switch, dropdown)
    lv_obj_t *val_label;     // Label que muestra el valor actual (INT)
} setting_t;

// IDs de cada parámetro (índice en el arreglo settings[])
enum {
    SI_SAMPLE_INTERVAL,      // 0: Tiempo entre muestras (ms)
    SI_SD_INTERVAL,          // 1: Tiempo entre escrituras SD (ms)
    SI_SENSOR_MAX,           // 2: Rango máximo del eje Y
    SI_LOGGING,              // 3: Logging SD activo
    SI_ROTATION,             // 4: Rotación diaria de archivos
    SI_THEME,                // 5: Tema visual (Oscuro / Claro)
    SI_SOURCE,               // 6: Origen de datos (Aleatorio / ADC)
    SI_AUDIO,                // 7: Sonido activo (bool)
    SI_COUNT                 // 8: Total de parámetros
};

static setting_t settings[SI_COUNT];
static lv_obj_t *config_panel = NULL;  // Panel de configuración (NULL si cerrado)

// Opciones para dropdowns
static const char *opts_theme[]  = { "Oscuro", "Claro", NULL };
static const char *opts_source[] = { "Aleatorio", "ADC", NULL };

// =====================================================================
// ESTRUCTURA sample_t
// Una "muestra" contiene:
//   - ms:  el timestamp (millis() del ESP32) cuando se tomó la muestra
//   - val: arreglo de 4 valores enteros (S1, S2, S3, S4)
// =====================================================================
typedef struct {
    uint32_t ms;
    int16_t  val[SENSOR_COUNT];
} sample_t;

// =====================================================================
// ESTADO GLOBAL
//
// Variables que controlan en qué modo estamos y el estado de la SD.
//   - is_live_source: true = datos en vivo; false = desde SD
//   - is_line_mode:   true = líneas; false = barras
//   - is_split_mode:  true = 4 charts separados; false = 1 chart combinado
//   - is_chart_view:  true = gráficos; false = visor de texto
//   - sd_ok:          true si la SD se montó correctamente
//
// Las variables log_file, log_file_start y last_flush controlan el
// archivo CSV abierto y la frecuencia de escritura.
// =====================================================================
static bool  is_live_source = true;
static bool  is_line_mode   = true;
static bool  is_split_mode  = false;
static bool  is_chart_view  = true;
static bool  sd_ok          = false;
static File  log_file;
static uint32_t last_flush     = 0;
static uint32_t log_file_start = 0;
static char     log_filename[32]   = "";
static char     latest_csv_path[32] = "";

// =====================================================================
// BUFFER CIRCULAR (Ring Buffer) — para datos en vivo
//
// log_ring[] almacena las últimas MAX_LOG_ENTRIES muestras en RAM.
// log_head apunta a la siguiente posición a escribir.
// log_count cuenta cuántas muestras tenemos (máximo MAX_LOG_ENTRIES).
//
// ¿Por qué un ring buffer?
//   Para no tener que guardar todas las muestras para siempre en RAM
//   (se acabaría la memoria). Solo guardamos las últimas 300.
// =====================================================================
static sample_t log_ring[MAX_LOG_ENTRIES];
static int      log_head = 0, log_count = 0;

// =====================================================================
// BUFFER DE LECTURA SD — para el gráfico Replay y visor SD
//
// sd_log[] guarda hasta MAX_SD_ENTRIES muestras leídas del archivo CSV.
// sd_log_count dice cuántas se leyeron realmente.
//
// replay_data[][] es el arreglo externo que LVGL usa para dibujar el
// chart de replay (conexión mediante lv_chart_set_ext_y_array).
// =====================================================================
static sample_t sd_log[MAX_SD_ENTRIES];
static int      sd_log_count = 0;

static lv_coord_t replay_data[SENSOR_COUNT][POINT_COUNT];

// =====================================================================
// PAGINACIÓN DEL VISOR DE TEXTO
//
// text_page:       página actual (0-based)
// text_total_pages: total de páginas calculado dinámicamente
// text_is_sd:      true = estamos viendo datos de SD en texto
// =====================================================================
static int text_page = 0;
static int text_total_pages = 0;
static bool text_is_sd = false;

// =====================================================================
// OBJETOS LVGL (punteros a widgets en pantalla)
//
// LVGL es una librería gráfica orientada a objetos. Cada elemento en
// pantalla (botón, label, chart) es un "objeto" (lv_obj_t*).
//
// Estos punteros globales nos permiten modificar los widgets desde
// cualquier función (cambiar texto, ocultar/mostrar, etc.).
// =====================================================================
static lv_obj_t *title;                   // Label del título arriba
static lv_obj_t *chart_combined;          // Chart combinado (1 chart con 4 series)
static lv_chart_series_t *combined_series[SENSOR_COUNT]; // Series del chart combinado
static lv_obj_t *chart_split[SENSOR_COUNT];              // 4 charts separados
static lv_chart_series_t *split_series[SENSOR_COUNT];    // Series de cada split
static lv_obj_t *chart_replay;            // Chart de replay (SD)
static lv_chart_series_t *replay_series[SENSOR_COUNT];   // Series del replay
static lv_obj_t *legend_dots[SENSOR_COUNT];    // Puntos de colores en la leyenda
static lv_obj_t *legend_labels[SENSOR_COUNT];  // Texto "S1", "S2" etc.
static lv_obj_t *log_panel, *log_text, *log_page_label;  // Panel de texto
static lv_obj_t *chart_panel;             // Panel contenedor del replay + slider
static lv_obj_t *replay_slider, *replay_pos_label, *replay_file_label;  // Slider y labels

// Botones de la barra inferior
static lv_obj_t *btn_src,    *btn_src_label;
static lv_obj_t *btn_type,   *btn_type_label;
static lv_obj_t *btn_layout, *btn_layout_label;
static lv_obj_t *btn_view,   *btn_view_label;
static lv_obj_t *btn_config;

static lv_timer_t *data_timer;    // Timer periódico que genera datos (arranca al presionar INICIAR)
static lv_obj_t *splash = NULL;  // Pantalla de presentación (portada con árboles + botón)

// =====================================================================
// AUDIO — I2S handler para ES8311
// =====================================================================
static const char *AUDIO_TAG = "audio";

static esp_err_t audio_i2s_init(void) {
    i2s_config_t i2s_config = {
        .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX),
        .sample_rate = EXAMPLE_SAMPLE_RATE,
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
    ESP_RETURN_ON_ERROR(i2s_driver_install(I2S_NUM_0, &i2s_config, 0, NULL), AUDIO_TAG, "install i2s driver failed");

    i2s_pin_config_t pin_config = {
        .mck_io_num = I2S_MCK,
        .bck_io_num = I2S_BCK,
        .ws_io_num = I2S_WS,
        .data_out_num = I2S_DOUT,
        .data_in_num = I2S_PIN_NO_CHANGE,
    };
    ESP_RETURN_ON_ERROR(i2s_set_pin(I2S_NUM_0, &pin_config), AUDIO_TAG, "set i2s pins failed");
    return ESP_OK;
}

// =====================================================================
// play_sensor_tone: reproduce un tono corto según el valor medio
//   Bajo  (0-33)  → 262 Hz (C4)
//   Medio (34-66) → 440 Hz (A4)
//   Alto  (67-100)→ 784 Hz (G5)
// =====================================================================
static void play_sensor_tone(int16_t avg) {
    if (!settings[SI_AUDIO].val) return;
    static const int tone_freqs[] = { 262, 440, 784 };
    int idx = (avg < 34) ? 0 : (avg < 67) ? 1 : 2;
    int freq = tone_freqs[idx];

    const int tone_ms = 25;
    const int amp = 6000;
    int nsamples = (EXAMPLE_SAMPLE_RATE * tone_ms) / 1000;
    size_t bytes = nsamples * 2 * sizeof(int16_t);
    int16_t *buf = (int16_t *)malloc(bytes);
    if (!buf) return;

    for (int i = 0; i < nsamples; i++) {
        float t = (float)i / (float)EXAMPLE_SAMPLE_RATE;
        int16_t v = (int16_t)(amp * sinf(2.0f * (float)M_PI * (float)freq * t));
        buf[i * 2] = v;
        buf[i * 2 + 1] = v;
    }

    size_t written = 0;
    i2s_write(I2S_NUM_0, buf, bytes, &written, pdMS_TO_TICKS(50));
    free(buf);
}

// =====================================================================
// FUNCIONES DE CONFIGURACION — se definen aquí porque usan sd_ok,
// SD_MMC y File que ya están declarados arriba.
// =====================================================================

static void settings_init(void) {
    setting_t tbl[] = {
        { "sample_interval", "Intervalo muestra",      "ms",  ST_INT,  250,  250,   50, 5000,  NULL },
        { "sd_interval",     "Intervalo SD",            "ms",  ST_INT, 1000, 1000,  250,30000,  NULL },
        { "sensor_max",      "Rango max sensor",        "",    ST_INT,  100,  100,   10, 1000,  NULL },
        { "logging",         "Logging SD activo",       "",    ST_BOOL,   1,    1,    0,    1,  NULL },
        { "rotation",        "Rotacion archivos SD",    "",    ST_BOOL,   1,    1,    0,    1,  NULL },
        { "theme",           "Tema visual",             "",    ST_SEL,    0,    0,    0,    1,  opts_theme },
        { "source",          "Origen datos",            "",    ST_SEL,    0,    0,    0,    1,  opts_source },
        { "audio",           "Sonido activo",           "",    ST_BOOL,   1,    1,    0,    1,  NULL },
    };
    int n = sizeof(tbl) / sizeof(tbl[0]);
    for (int i = 0; i < n; i++) {
        settings[i] = tbl[i];
        settings[i].ctrl = NULL;
        settings[i].val_label = NULL;
    }
}

static int setting_find(const char *key) {
    for (int i = 0; i < SI_COUNT; i++)
        if (strcmp(settings[i].key, key) == 0) return i;
    return -1;
}

static void settings_load(void) {
    if (!sd_ok) return;
    File f = SD_MMC.open(SETTINGS_FILE, FILE_READ);
    if (!f) return;
    char line[64];
    while (f.available()) {
        int len = f.readBytesUntil('\n', line, sizeof(line) - 1);
        if (len <= 0) break;
        line[len] = 0;
        char *cr = strchr(line, '\r');
        if (cr) *cr = 0;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        int idx = setting_find(line);
        if (idx >= 0) {
            int v = atoi(eq + 1);
            if (v >= settings[idx].min && v <= settings[idx].max)
                settings[idx].val = v;
        }
    }
    f.close();
}

static void settings_save(void) {
    if (!sd_ok) return;
    File f = SD_MMC.open(SETTINGS_FILE, FILE_WRITE);
    if (!f) return;
    for (int i = 0; i < SI_COUNT; i++)
        f.printf("%s=%d\n", settings[i].key, settings[i].val);
    f.close();
}

// =====================================================================
// FUNCIÓN: fmt_time
//
// Convierte millisegundos a un string formato "d+HH:MM:SS".
// Ejemplo: 90061000 ms → "1+01:01:01" (1 día, 1 hora, 1 min, 1 seg).
//
// ¿Por qué formato propio en vez de UNIX epoch?
//   Porque el ESP32 no tiene RTC con batería; millis() cuenta desde
//   el reset. Este formato es útil para saber cuánto tiempo lleva
//   el sistema funcionando.
// =====================================================================
static void fmt_time(char *buf, int len, uint32_t ms) {
    uint32_t s = ms / 1000;
    uint32_t d = s / 86400; s %= 86400;
    uint32_t h = s / 3600; s %= 3600;
    uint32_t m = s / 60; s %= 60;
    snprintf(buf, len, "%u+%02u:%02u:%02u", d, h, m, s);
}

// =====================================================================
// FUNCIÓN: make_chart
//
// Crea un widget lv_chart con estilo oscuro, listo para usar.
// Es una función auxiliar para no repetir la misma configuración
// cada vez que creamos un chart (combinado, splits, replay).
//
// Parámetros:
//   parent — el contenedor donde se crea el chart
//   x, y   — posición en píxeles
//   w, h   — ancho y alto
//
// Devuelve: el puntero al chart creado.
// =====================================================================
static lv_obj_t *make_chart(lv_obj_t *parent, int x, int y, int w, int h) {
    lv_obj_t *c = lv_chart_create(parent);
    lv_obj_set_pos(c, x, y);
    lv_obj_set_size(c, w, h);
    lv_chart_set_type(c, LV_CHART_TYPE_LINE);
    lv_chart_set_range(c, LV_CHART_AXIS_PRIMARY_Y, 0, 100);
    lv_chart_set_point_count(c, POINT_COUNT);      // 50 puntos visibles
    lv_chart_set_div_line_count(c, 3, 8);          // 3 líneas Y, 8 líneas X
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(c, lv_color_hex(0x1A1A2E), 0);  // Fondo azul oscuro
    lv_obj_set_style_border_width(c, 1, 0);
    lv_obj_set_style_border_color(c, lv_color_hex(0x444466), 0);
    lv_obj_set_style_pad_all(c, 4, 0);
    lv_chart_set_axis_tick(c, LV_CHART_AXIS_PRIMARY_Y, 6, 3, 3, 1, true, 30);
    return c;
}

// =====================================================================
// FUNCIONES DE TARJETA SD
// =====================================================================

// ------------------------------------------------------------------
// sd_init: Inicializa la SD en modo SDMMC 4-bit
//
// SD_MMC.setPins() es OBLIGATORIO porque los pines por defecto no
// coinciden con nuestro hardware. Sin esto, SD_MMC.begin() falla.
//
// Devuelve: true si la SD se montó correctamente.
// ------------------------------------------------------------------
static bool sd_init(void) {
    if (!SD_MMC.setPins(SD_SCK, SD_CMD, SD_D0, SD_D1, SD_D2, SD_D3)) {
        Serial.println("SD setPins failed");
        return false;
    }
    if (!SD_MMC.begin()) {
        Serial.println("SD mount failed");
        return false;
    }
    Serial.printf("SD card ok, size: %llu MB\n", SD_MMC.cardSize() / (1048576));
    return true;
}

// ------------------------------------------------------------------
// open_next_log_file: Abre el siguiente archivo CSV disponible
//
// ¿Cómo elige el nombre?
//   1. Escanea la raíz de la SD buscando archivos "D????.csv".
//   2. Encuentra el número más alto (ej. D0122).
//   3. Crea el siguiente: D0123.csv.
//   Así nunca sobrescribe datos existentes.
//
// Si el archivo está vacío (size() == 0), escribe la cabecera CSV.
// Usamos FILE_APPEND para no truncar si el archivo ya existe.
// ------------------------------------------------------------------
static void open_next_log_file(void) {
    if (log_file) log_file.close();  // Cerramos el anterior si estaba abierto
    int next = 0;
    File root = SD_MMC.open("/");
    if (root) {
        File f = root.openNextFile();
        while (f) {
            const char *name = f.name();
            if (name[0] == 'D' && strstr(name, ".csv")) {
                int n = atoi(name + 1);  // Extrae el número después de 'D'
                if (n >= next) next = n + 1;
            }
            f.close();
            f = root.openNextFile();
        }
        root.close();
    }
    snprintf(log_filename, sizeof(log_filename), "/D%04d.csv", next);
    log_file = SD_MMC.open(log_filename, FILE_APPEND);
    if (!log_file) {
        Serial.printf("Cannot open %s\n", log_filename);
    } else {
        Serial.printf("Log file: %s\n", log_filename);
        if (log_file.size() == 0) {
            log_file.println("ms,time,S1,S2,S3,S4");  // Cabecera
        }
    }
}

// ------------------------------------------------------------------
// log_append: Escribe una línea en el archivo CSV abierto
//
// Formato: ms,time,S1,S2,S3,S4
//   ms   = millis() del ESP32
//   time = formato "d+HH:MM:SS" calculado por fmt_time()
//   S1..S4 = valores de sensores (0-100)
//
// Devuelve: false si no hay SD o el archivo no está abierto.
// ------------------------------------------------------------------
static bool log_append(uint32_t ms, int16_t v0, int16_t v1, int16_t v2, int16_t v3) {
    if (!sd_ok || !log_file) return false;
    char ts[16];
    fmt_time(ts, sizeof(ts), ms);
    log_file.printf("%u,%s,%d,%d,%d,%d\n", ms, ts, v0, v1, v2, v3);
    return true;
}

// ------------------------------------------------------------------
// read_csv_file: Lee un archivo CSV y lo parsea en el arreglo sd_log[]
//
// El formato esperado (compatible con la cabecera):
//   ms,time,S1,S2,S3,S4
//   o alternativamente: ms,S1,S2,S3,S4 (sin columna time)
//
// Soporta dos formatos de sscanf para ser compatible con archivos
// viejos que no tenían la columna de tiempo.
//
// Máximo: MAX_SD_ENTRIES (2000) líneas.
//
// Parámetros:
//   path — ruta completa en la SD (ej. "/D0122.csv")
//
// Devuelve: cantidad de líneas parseadas correctamente.
// ------------------------------------------------------------------
static int read_csv_file(const char *path) {
    File f = SD_MMC.open(path, FILE_READ);
    if (!f) return 0;  // No se pudo abrir
    int cnt = 0;
    char line[LOG_LINE_MAX];
    while (f.available() && cnt < MAX_SD_ENTRIES) {
        int len = f.readBytesUntil('\n', line, sizeof(line)-1);
        if (len <= 0) break;
        line[len] = 0;
        if (line[0] == 'm' || line[0] == 'T') continue;  // Salta cabecera
        unsigned long ms; int v0, v1, v2, v3;
        // Intenta dos formatos:
        //   1. Con columna time: ms,time,val1,val2,val3,val4
        //   2. Sin columna time: ms,val1,val2,val3,val4
        int ok = (sscanf(line, "%lu,%*[^,],%d,%d,%d,%d", &ms, &v0, &v1, &v2, &v3) >= 5)
              || (sscanf(line, "%lu,%d,%d,%d,%d",     &ms, &v0, &v1, &v2, &v3) == 5);
        if (ok) {
            sd_log[cnt].ms = ms;
            sd_log[cnt].val[0] = v0;
            sd_log[cnt].val[1] = v1;
            sd_log[cnt].val[2] = v2;
            sd_log[cnt].val[3] = v3;
            cnt++;
        }
    }
    f.close();
    return cnt;
}

// ------------------------------------------------------------------
// read_latest_csv: Busca el CSV más reciente en la SD y lo lee
//
// 1. Escanea la raíz de la SD buscando archivos "D????.csv".
// 2. Encuentra el de número más alto (el más reciente).
// 3. Lee su contenido con read_csv_file().
//
// ¿Por qué necesitamos '/' delante del nombre?
//   SD_MMC.open() en ESP32 a veces requiere la ruta absoluta "/archivo".
//   open_next_log_file() crea archivos con "/", pero f.name() devuelve
//   el nombre sin "/". Por eso lo anteponemos aquí.
//
// Devuelve: cantidad de líneas leídas, o 0 si no hay CSVs.
// ------------------------------------------------------------------
static int read_latest_csv(void) {
    if (!sd_ok) return 0;
    int best = -1;
    char best_path[32] = "";
    File root = SD_MMC.open("/");
    if (root) {
        File f = root.openNextFile();
        while (f) {
            const char *name = f.name();
            if (name[0] == 'D' && strstr(name, ".csv")) {
                int n = atoi(name + 1);
                if (n > best) {
                    best = n;
                    strncpy(best_path, name, sizeof(best_path)-1);
                }
            }
            f.close();
            f = root.openNextFile();
        }
        root.close();
    }
    if (best < 0) {
        latest_csv_path[0] = 0;
        return 0;
    }
    // Anteponemos '/' porque SD_MMC.open() lo necesita
    char full_path[32];
    snprintf(full_path, sizeof(full_path), "/%s", best_path);
    strncpy(latest_csv_path, full_path, sizeof(latest_csv_path)-1);
    Serial.printf("Loading latest: %s\n", full_path);
    return read_csv_file(full_path);
}

// =====================================================================
// FUNCIÓN: ring_idx
//
// Traduce un índice "lógico" (0 = muestra más vieja, log_count-1 = más nueva)
// a un índice "físico" dentro del arreglo circular log_ring[].
//
// Cuando log_count < MAX_LOG_ENTRIES, el buffer no se ha llenado aún
// y los índices son directos (0,0 1,1 ...).
// Cuando está lleno, el índice físico es (log_head + i) % MAX_LOG_ENTRIES
// porque log_head apunta a la muestra más vieja.
// =====================================================================
static int ring_idx(int i) {
    if (log_count < MAX_LOG_ENTRIES) return i;
    return (log_head + i) % MAX_LOG_ENTRIES;
}

// =====================================================================
// FUNCIÓN: fill_replay_from
//
// Llena el arreglo replay_data[][] (usado por el chart de replay) con
// una ventana de POINT_COUNT (50) puntos comenzando desde start_idx.
//
// ¿Por qué usamos lv_chart_set_ext_y_array?
//   Porque podemos cambiar todos los puntos de golpe y refrescar el
//   chart, en vez de insertar uno por uno. Es mucho más rápido para
//   el slider de navegación.
//
// Si no hay suficientes datos para llenar 50 puntos, los restantes
// se marcan como LV_CHART_POINT_NONE (no se dibujan).
// =====================================================================
static void fill_replay_from(sample_t *src, int src_count, int start_idx) {
    int n = src_count - start_idx;  // Cuántos puntos disponibles
    if (n > POINT_COUNT) n = POINT_COUNT;
    for (int p = 0; p < POINT_COUNT; p++) {
        if (p < n) {
            int si = start_idx + p;
            for (int c = 0; c < SENSOR_COUNT; c++)
                replay_data[c][p] = src[si].val[c];
        } else {
            for (int c = 0; c < SENSOR_COUNT; c++)
                replay_data[c][p] = LV_CHART_POINT_NONE;
        }
    }
    lv_chart_refresh(chart_replay);  // Obliga a LVGL a redibujar
}

// =====================================================================
// CALLBACK DEL TIMER DE DATOS (data_timer_cb)
//
// Se ejecuta cada 250ms (configurado en setup()).
// Hace TRES cosas:
//
//   1. GENERA DATOS ALEATORIOS para 4 sensores (rand() % 80 + 10 = 10..89).
//      En un proyecto real, aquí se leerían los ADCs o sensores físicos.
//
//   2. ALIMENTA LOS GRÁFICOS EN VIVO usando lv_chart_set_next_value().
//      LVGL maneja internamente el buffer de datos desplazándose.
//
//   3. GUARDA EN EL RING BUFFER log_ring[] para la vista Live Text.
//
//   4. CADA "Intervalo SD" ms (configurable): escribe a la SD si está disponible.
//      ¿Por qué no cada tick de datos? Escribir a SD es lento y desgasta la
//      tarjeta. Se puede configurar desde el panel de Config. También verifica
//      si pasaron 24h para rotar el archivo (si la opción está activa).
// =====================================================================
static void data_timer_cb(lv_timer_t *tmr) {
    uint32_t now = millis();
    int16_t vals[SENSOR_COUNT];

    // --- PASO 1: Generar y enviar a charts ---
    for (int s = 0; s < SENSOR_COUNT; s++) {
        vals[s] = (lv_coord_t)((rand() % 80) + 10);
        lv_chart_set_next_value(chart_combined, combined_series[s], vals[s]);
        lv_chart_set_next_value(chart_split[s], split_series[s], vals[s]);
    }

    // --- PASO 1b: Tono audio según valor medio ---
    int16_t avg = (vals[0] + vals[1] + vals[2] + vals[3]) / 4;
    play_sensor_tone(avg);

    // --- PASO 2: Guardar en ring buffer ---
    sample_t *e = &log_ring[log_head];  // Posición actual en el ring
    e->ms = now;
    for (int i = 0; i < SENSOR_COUNT; i++)
        e->val[i] = vals[i];
    log_head = (log_head + 1) % MAX_LOG_ENTRIES;
    if (log_count < MAX_LOG_ENTRIES) log_count++;

    // --- PASO 3: Escribir a SD según config ---
    int sd_int = settings[SI_SD_INTERVAL].val;
    if (sd_ok && now - last_flush >= (uint32_t)sd_int) {
        // Rotación diaria (si activa en config)
        if (settings[SI_ROTATION].val && now - log_file_start >= LOG_ROTATE_MS) {
            open_next_log_file();
            log_file_start = now;
        }
        // Escribir solo si logging activo
        if (settings[SI_LOGGING].val) {
            log_append(now, e->val[0], e->val[1], e->val[2], e->val[3]);
            log_file.flush();
            Serial.printf("Logged %u,%d,%d,%d,%d\n", now, e->val[0], e->val[1], e->val[2], e->val[3]);
            Serial.flush();
        }
        last_flush = now;
    }
}

// =====================================================================
// FUNCIÓN: update_title
//
// Actualiza el label del título para reflejar el modo actual.
// El formato depende de si estamos en Chart o Text, Live o SD.
//
// Ejemplos:
//   "v0.7 Vivo Unico Lineas"
//   "v0.7 D0122.csv Lineas"
//   "v0.7 Vivo - Texto"
//   "v0.7 D0122.csv - Texto"
// =====================================================================
static void update_title(void) {
    char buf[64];
    if (!is_chart_view) {
        snprintf(buf, sizeof(buf), VERSION " %s - Texto",
                 is_live_source ? "Vivo" : (latest_csv_path[0] ? latest_csv_path : "SD"));
    } else if (is_live_source) {
        snprintf(buf, sizeof(buf), VERSION " Vivo %s %s",
                 is_split_mode ? "Dividir" : "Unico",
                 is_line_mode  ? "Lineas" : "Barras");
    } else {
        snprintf(buf, sizeof(buf), VERSION " %s %s",
                 latest_csv_path[0] ? latest_csv_path : "SD",
                 is_line_mode ? "Lineas" : "Barras");
    }
    lv_label_set_text(title, buf);
}

// =====================================================================
// FUNCIÓN: rebuild_text
//
// Reconstruye el contenido del visor de texto paginado.
// Lee desde log_ring[] (Live) o sd_log[] (SD) dependiendo de text_is_sd.
//
// Cada página muestra ENTRIES_PER_PAGE (12) líneas con formato:
//   d+HH:MM:SS   S1   S2   S3   S4
// Ejemplo:
//   0+00:01:23   42   55   68   23
// =====================================================================
static void rebuild_text(void) {
    int n = text_is_sd ? sd_log_count : log_count;
    if (n == 0) {
        lv_label_set_text(log_text, text_is_sd ? "Sin datos SD." : "Sin datos en vivo.");
        lv_label_set_text(log_page_label, "0 / 0");
        return;
    }

    text_total_pages = (n + ENTRIES_PER_PAGE - 1) / ENTRIES_PER_PAGE;
    if (text_page >= text_total_pages) text_page = text_total_pages - 1;
    if (text_page < 0) text_page = 0;

    int start = text_page * ENTRIES_PER_PAGE;
    int end = start + ENTRIES_PER_PAGE;
    if (end > n) end = n;

    String body;
    char buf[72];
    for (int i = start; i < end; i++) {
        sample_t *s = text_is_sd ? &sd_log[i] : &log_ring[ring_idx(i)];
        char ts[16];
        fmt_time(ts, sizeof(ts), s->ms);
        snprintf(buf, sizeof(buf), "%s  %3d  %3d  %3d  %3d\n",
                 ts, s->val[0], s->val[1], s->val[2], s->val[3]);
        body += buf;
    }
    lv_label_set_text(log_text, body.c_str());
    snprintf(buf, sizeof(buf), "Pag %d/%d", text_page + 1, text_total_pages);
    lv_label_set_text(log_page_label, buf);
}

// =====================================================================
// FUNCIÓN: apply_mode
//
// Se llama cada vez que cambia algún modo (Src, Layout, View).
// Su trabajo es:
//   1. Ocultar TODO (todos los paneles, charts, leyendas).
//   2. Según el modo actual, mostrar solo lo necesario.
//   3. Si es modo SD, leer el archivo CSV y cargar datos.
//
// ¿Por qué ocultar todo primero?
//   Para evitar que se vean dos cosas superpuestas. LVGL dibuja en
//   orden de creación, y queremos que solo se vea el panel activo.
//
// ¡ATENCIÓN! Cuando pasamos a SD Chart:
//   Primero se llenan los datos (fill_replay_from) y DESPUÉS se
//   muestra el chart (clear_flag). Si se hace al revés, LVGL intenta
//   dibujar el chart mientras está oculto y los datos no aparecen.
//
// ¡ATENCIÓN! El slider:
//   Si sd_log_count ≤ POINT_COUNT, max_slider = 0, pero el slider
//   necesita rango > 0, sino lv_bar.c divide por 0 y CRASHEA.
//   Por eso usamos "max_slider > 0 ? max_slider : 1".
// =====================================================================
static void apply_mode(void) {
    update_title();

    // Ocultar todo
    lv_obj_add_flag(log_panel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(chart_panel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(chart_combined, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(chart_replay, LV_OBJ_FLAG_HIDDEN);
    for (int i = 0; i < SENSOR_COUNT; i++) {
        lv_obj_add_flag(chart_split[i], LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(legend_dots[i], LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(legend_labels[i], LV_OBJ_FLAG_HIDDEN);
    }

    if (is_chart_view) {
        // ===== MODO GRÁFICO =====
        if (is_live_source) {
            // --- LIVE CHART ---
            if (is_split_mode) {
                lv_obj_add_flag(chart_combined, LV_OBJ_FLAG_HIDDEN);
                for (int i = 0; i < SENSOR_COUNT; i++)
                    lv_obj_clear_flag(chart_split[i], LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_clear_flag(chart_combined, LV_OBJ_FLAG_HIDDEN);
                for (int i = 0; i < SENSOR_COUNT; i++) {
                    lv_obj_clear_flag(legend_dots[i], LV_OBJ_FLAG_HIDDEN);
                    lv_obj_clear_flag(legend_labels[i], LV_OBJ_FLAG_HIDDEN);
                }
            }
        } else {
            // --- SD CHART (Replay) ---
            sd_log_count = 0;
            if (sd_ok) sd_log_count = read_latest_csv();
            Serial.printf("SD load: %s count=%d\n", latest_csv_path, sd_log_count);
            Serial.flush();

            // Primero llenar datos, luego mostrar (importante el orden)
            if (sd_log_count > 0) {
                fill_replay_from(sd_log, sd_log_count, 0);
            }
            lv_obj_clear_flag(chart_panel, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(chart_replay, LV_OBJ_FLAG_HIDDEN);

            // Configurar slider (¡nunca con rango 0-0!)
            int max_slider = sd_log_count > POINT_COUNT
                             ? sd_log_count - POINT_COUNT : 0;
            lv_slider_set_range(replay_slider, 0, max_slider > 0 ? max_slider : 1);
            lv_slider_set_value(replay_slider, 0, LV_ANIM_OFF);

            char buf[64];
            snprintf(buf, sizeof(buf), "1-%d / %d",
                     sd_log_count > POINT_COUNT ? POINT_COUNT : sd_log_count,
                     sd_log_count);
            lv_label_set_text(replay_pos_label, buf);
            lv_label_set_text(replay_file_label,
                               latest_csv_path[0] ? latest_csv_path : "(sin archivo)");
        }
    } else {
        // ===== MODO TEXTO =====
        text_page = 0;
        text_is_sd = !is_live_source;
        if (text_is_sd && sd_ok) {
            sd_log_count = read_latest_csv();
            if (sd_log_count == 0) lv_label_set_text(replay_file_label, "(sin archivo)");
        }
        lv_obj_clear_flag(log_panel, LV_OBJ_FLAG_HIDDEN);
        rebuild_text();
    }
}

// =====================================================================
// CALLBACKS DE BOTONES
//
// Estos callbacks se ejecutan cuando el usuario toca un botón.
// Cambian el estado y llaman a apply_mode() para refrescar la pantalla.
// =====================================================================

// ------------------------------------------------------------------
// src_cb: Botón "Src: Live/SD"
//   Alterna is_live_source. Cambia la etiqueta del botón y refresca.
// ------------------------------------------------------------------
static void src_cb(lv_event_t *e) {
    is_live_source = !is_live_source;
    Serial.printf("src_cb: live=%d chart=%d split=%d\n", is_live_source, is_chart_view, is_split_mode);
    lv_label_set_text(btn_src_label, is_live_source ? "Fte: Vivo" : "Fte: SD");
    lv_obj_align(btn_src_label, LV_ALIGN_CENTER, 0, 0);
    apply_mode();
}

// ------------------------------------------------------------------
// type_cb: Botón "Bar/Line"
//   Alterna entre LV_CHART_TYPE_LINE y LV_CHART_TYPE_BAR.
//   Aplica el cambio a TODOS los charts (combinado, splits, replay).
// ------------------------------------------------------------------
static void type_cb(lv_event_t *e) {
    is_line_mode = !is_line_mode;
    Serial.printf("type_cb: line=%d\n", is_line_mode);
    lv_chart_type_t mode = is_line_mode ? LV_CHART_TYPE_LINE : LV_CHART_TYPE_BAR;
    lv_chart_set_type(chart_combined, mode);
    lv_chart_set_type(chart_replay, mode);
    for (int i = 0; i < SENSOR_COUNT; i++)
        lv_chart_set_type(chart_split[i], mode);
    lv_label_set_text(btn_type_label, is_line_mode ? "Barras" : "Lineas");
    lv_obj_align(btn_type_label, LV_ALIGN_CENTER, 0, 0);
    update_title();
}

// ------------------------------------------------------------------
// layout_cb: Botón "Split/Combine"
//   Solo funciona en modo Live (en SD siempre muestra un chart).
//   Alterna entre 4 charts individuales o 1 chart con 4 series + leyenda.
// ------------------------------------------------------------------
static void layout_cb(lv_event_t *e) {
    if (!is_live_source) return;
    is_split_mode = !is_split_mode;
    lv_label_set_text(btn_layout_label, is_split_mode ? "Unico" : "Dividir");
    apply_mode();
}

// ------------------------------------------------------------------
// view_cb: Botón "Text/Chart"
//   Alterna entre vista de gráficos y visor de texto paginado.
// ------------------------------------------------------------------
static void view_cb(lv_event_t *e) {
    is_chart_view = !is_chart_view;
    Serial.printf("view_cb: chart=%d\n", is_chart_view);
    lv_label_set_text(btn_view_label, is_chart_view ? "Grafico" : "Texto");
    lv_obj_align(btn_view_label, LV_ALIGN_CENTER, 0, 0);
    apply_mode();
}

// ------------------------------------------------------------------
// lprev_cb / lnext_cb: Navegación de páginas en el visor de texto
//   Avanzan o retroceden una página y reconstruyen el texto.
// ------------------------------------------------------------------
static void lprev_cb(lv_event_t *e) {
    if (text_page > 0) { text_page--; rebuild_text(); }
}
static void lnext_cb(lv_event_t *e) {
    if (text_page < text_total_pages - 1) { text_page++; rebuild_text(); }
}

// ------------------------------------------------------------------
// slider_cb: Callback del slider de replay
//   Cuando el usuario mueve el slider, se actualiza la ventana de
//   50 puntos en el chart de replay y se actualiza el label de
//   posición (ej. "23-72 / 1234").
// ------------------------------------------------------------------
static void slider_cb(lv_event_t *e) {
    if (sd_log_count == 0) return;
    int32_t val = lv_slider_get_value(replay_slider);
    fill_replay_from(sd_log, sd_log_count, val);
    int end = val + POINT_COUNT;
    if (end > sd_log_count) end = sd_log_count;
    char buf[64];
    snprintf(buf, sizeof(buf), "%d-%d / %d", val + 1, end, sd_log_count);
    lv_label_set_text(replay_pos_label, buf);
}

// =====================================================================
// SPLASH SCREEN (Pantalla de inicio)
// =====================================================================

// ------------------------------------------------------------------
// splash_start_cb: Callback del botón "INICIAR"
//   Elimina la pantalla de inicio y arranca el timer de datos.
//   A partir de aquí el programa funciona como antes.
// ------------------------------------------------------------------
static void splash_start_cb(lv_event_t *e) {
    if (!splash) return;
    lv_obj_del(splash);
    splash = NULL;

    int period = settings[SI_SAMPLE_INTERVAL].val;
    data_timer = lv_timer_create(data_timer_cb, period, NULL);
    Serial.printf("Timer started (%dms)\n", period);
}

// ------------------------------------------------------------------
// create_splash: Crea la pantalla de presentación
//
// Muestra:
//   - 3 árboles decorativos (tronco marrón + copa verde, círculos)
//   - Texto "Analizador Autónomo"
//   - Texto "Vida Lenta"
//   - Botón "INICIAR" verde
//
// La función devuelve el panel creado. Todos los elementos son hijos
// de este panel, por lo que al eliminar el panel se borra todo.
//
// El panel se crea DESPUÉS de la UI principal, por lo que queda
// superpuesto. Al presionar INICIAR se elimina y se ve la app.
// ------------------------------------------------------------------
static lv_obj_t *create_splash(lv_obj_t *parent) {
    lv_obj_t *sp = lv_obj_create(parent);
    lv_obj_set_size(sp, 480, 320);
    lv_obj_set_pos(sp, 0, 0);
    lv_obj_set_style_bg_color(sp, lv_color_hex(0x1a3a1a), 0);
    lv_obj_set_style_border_width(sp, 0, 0);
    lv_obj_set_style_radius(sp, 0, 0);
    lv_obj_set_style_pad_all(sp, 0, 0);
    lv_obj_clear_flag(sp, LV_OBJ_FLAG_SCROLLABLE);

    // ---- Dibujar 3 árboles ----
    // Cada árbol tiene un tronco rectangular marrón y una copa hecha
    // con 2 círculos verdes superpuestos para darle forma natural.
    auto make_tree = [&](int cx) {
        int trunk_w = 12, trunk_h = 40;

        // Tronco
        lv_obj_t *trunk = lv_obj_create(sp);
        lv_obj_set_size(trunk, trunk_w, trunk_h);
        lv_obj_set_pos(trunk, cx - trunk_w / 2, 120 - trunk_h);
        lv_obj_set_style_bg_color(trunk, lv_color_hex(0x6D4C2A), 0);
        lv_obj_set_style_border_width(trunk, 0, 0);
        lv_obj_set_style_radius(trunk, 2, 0);

        // Copa: círculo inferior (más grande)
        lv_obj_t *fol_bot = lv_obj_create(sp);
        int r_bot = 28;
        lv_obj_set_size(fol_bot, r_bot * 2, r_bot * 2);
        lv_obj_set_pos(fol_bot, cx - r_bot, 120 - trunk_h - r_bot);
        lv_obj_set_style_bg_color(fol_bot, lv_color_hex(0x2E7D32), 0);
        lv_obj_set_style_border_width(fol_bot, 0, 0);
        lv_obj_set_style_radius(fol_bot, r_bot, 0);
        lv_obj_set_style_opa(fol_bot, LV_OPA_COVER, 0);

        // Copa: círculo superior (más pequeño, encima)
        lv_obj_t *fol_top = lv_obj_create(sp);
        int r_top = 22;
        lv_obj_set_size(fol_top, r_top * 2, r_top * 2);
        lv_obj_set_pos(fol_top, cx - r_top, 120 - trunk_h - r_bot * 2 + r_top / 2);
        lv_obj_set_style_bg_color(fol_top, lv_color_hex(0x388E3C), 0);
        lv_obj_set_style_border_width(fol_top, 0, 0);
        lv_obj_set_style_radius(fol_top, r_top, 0);
        lv_obj_set_style_opa(fol_top, LV_OPA_COVER, 0);
    };

    // Posiciones X de los 3 árboles: izquierda, centro, derecha
    make_tree(90);
    make_tree(240);
    make_tree(390);

    // ---- Texto principal ----
    // NOTA: Las letras acentuadas (ó, ñ) NO están en el set ASCII de LVGL.
    //       Por ahora usamos texto sin acentos. Si quieres ver "Analizador
    //       Autónomo" con acento, necesitas generar una fuente .c personalizada
    //       con el conversor online de LVGL (lvgl.io/tools/fontconverter).
    lv_obj_t *title_l = lv_label_create(sp);
    lv_label_set_text(title_l, "Analizador Autonomo");
    lv_obj_set_style_text_color(title_l, lv_color_hex(0xA5D6A7), 0);
    lv_obj_set_style_text_font(title_l, &lv_font_montserrat_30, 0);
    lv_obj_align(title_l, LV_ALIGN_TOP_MID, 0, 150);

    // ---- Subtítulo ----
    lv_obj_t *sub_l = lv_label_create(sp);
    lv_label_set_text(sub_l, "Vida Lenta");
    lv_obj_set_style_text_color(sub_l, lv_color_hex(0x81C784), 0);
    lv_obj_set_style_text_font(sub_l, &lv_font_montserrat_20, 0);
    lv_obj_align(sub_l, LV_ALIGN_TOP_MID, 0, 190);

    // ---- Botón INICIAR ----
    lv_obj_t *btn = lv_btn_create(sp);
    lv_obj_set_size(btn, 150, 42);                         // Antes: 180x50
    lv_obj_align(btn, LV_ALIGN_BOTTOM_MID, 0, -50);       // Antes: -70
    lv_obj_set_style_bg_color(btn, lv_color_hex(0x388E3C), 0);
    lv_obj_set_style_radius(btn, 21, 0);                   // Antes: 25
    lv_obj_add_event_cb(btn, splash_start_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *btn_l = lv_label_create(btn);
    lv_label_set_text(btn_l, "INICIAR");
    lv_obj_set_style_text_color(btn_l, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(btn_l, &lv_font_montserrat_16, 0);
    lv_obj_center(btn_l);

    return sp;
}

// =====================================================================
// PANEL DE CONFIGURACION
// =====================================================================

// Callbacks para cada tipo de control
static void config_int_cb(lv_event_t *e) {
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    int v = lv_slider_get_value(settings[idx].ctrl);
    settings[idx].val = v;
    char buf[16];
    snprintf(buf, sizeof(buf), "%d %s", v, settings[idx].unit);
    lv_label_set_text(settings[idx].val_label, buf);
    // Si se cambió el intervalo de muestra y el timer ya arrancó, actualizamos
    if (idx == SI_SAMPLE_INTERVAL && data_timer) {
        lv_timer_set_period(data_timer, v);
    }
    // Si se cambió el rango máximo, actualizamos todos los charts
    if (idx == SI_SENSOR_MAX) {
        lv_chart_set_range(chart_combined, LV_CHART_AXIS_PRIMARY_Y, 0, v);
        lv_chart_set_range(chart_replay, LV_CHART_AXIS_PRIMARY_Y, 0, v);
        for (int i = 0; i < SENSOR_COUNT; i++)
            lv_chart_set_range(chart_split[i], LV_CHART_AXIS_PRIMARY_Y, 0, v);
    }
}

static void config_bool_cb(lv_event_t *e) {
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    settings[idx].val = lv_obj_has_state(settings[idx].ctrl, LV_STATE_CHECKED) ? 1 : 0;
}

static void config_sel_cb(lv_event_t *e) {
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    settings[idx].val = lv_dropdown_get_selected(settings[idx].ctrl);
}

// callback del botón de cerrar / cancelar
static void config_close_cb(lv_event_t *e) {
    // Recargar valores desde settings por si se modificaron
    // (deshace cambios si no se guardó)
    settings_load();
    lv_obj_add_flag(config_panel, LV_OBJ_FLAG_HIDDEN);
}

// callback del botón Guardar
static void config_save_cb(lv_event_t *e) {
    settings_save();
    lv_obj_add_flag(config_panel, LV_OBJ_FLAG_HIDDEN);
}

// callback del botón de la barra inferior
static void config_cb(lv_event_t *e) {
    if (!config_panel) return;
    lv_obj_clear_flag(config_panel, LV_OBJ_FLAG_HIDDEN);
}

// Crea el panel de configuración (oculto inicialmente)
static void create_config_panel(lv_obj_t *parent) {
    config_panel = lv_obj_create(parent);
    lv_obj_set_size(config_panel, 480, 320);
    lv_obj_set_pos(config_panel, 0, 0);
    lv_obj_set_style_bg_color(config_panel, lv_color_hex(0x0D1117), 0);
    lv_obj_set_style_border_width(config_panel, 0, 0);
    lv_obj_set_style_radius(config_panel, 0, 0);
    lv_obj_set_style_pad_all(config_panel, 0, 0);
    lv_obj_clear_flag(config_panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(config_panel, LV_OBJ_FLAG_HIDDEN);

    // --- Barra de título ---
    lv_obj_t *hdr = lv_obj_create(config_panel);
    lv_obj_set_size(hdr, 480, 36);
    lv_obj_set_pos(hdr, 0, 0);
    lv_obj_set_style_bg_color(hdr, lv_color_hex(0x1a3a1a), 0);
    lv_obj_set_style_border_width(hdr, 0, 0);
    lv_obj_set_style_radius(hdr, 0, 0);

    lv_obj_t *hdr_l = lv_label_create(hdr);
    lv_label_set_text(hdr_l, "CONFIGURACION");
    lv_obj_set_style_text_color(hdr_l, lv_color_hex(0xA5D6A7), 0);
    lv_obj_set_style_text_font(hdr_l, &lv_font_montserrat_18, 0);
    lv_obj_align(hdr_l, LV_ALIGN_LEFT_MID, 10, 0);

    lv_obj_t *close_btn = lv_btn_create(hdr);
    lv_obj_set_size(close_btn, 32, 28);
    lv_obj_align(close_btn, LV_ALIGN_RIGHT_MID, -8, 0);
    lv_obj_set_style_bg_color(close_btn, lv_color_hex(0x8B0000), 0);
    lv_obj_set_style_radius(close_btn, 4, 0);
    lv_obj_add_event_cb(close_btn, config_close_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cl_l = lv_label_create(close_btn);
    lv_label_set_text(cl_l, "X");
    lv_obj_set_style_text_color(cl_l, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(cl_l);

    // --- Área scrolleable con las settings ---
    lv_obj_t *body = lv_obj_create(config_panel);
    lv_obj_set_size(body, 480, 238);
    lv_obj_set_pos(body, 0, 36);
    lv_obj_set_style_bg_color(body, lv_color_hex(0x0D1117), 0);
    lv_obj_set_style_border_width(body, 0, 0);
    lv_obj_set_style_radius(body, 0, 0);
    lv_obj_set_style_pad_all(body, 0, 0);
    lv_obj_set_scrollbar_mode(body, LV_SCROLLBAR_MODE_AUTO);

    // Ancho de label y control dentro del body
    int lw = 200, cw = 220, row_h = 32;

    for (int i = 0; i < SI_COUNT; i++) {
        setting_t *s = &settings[i];
        int y = 4 + i * row_h;

        lv_obj_t *lb = lv_label_create(body);
        lv_label_set_text(lb, s->label);
        lv_obj_set_style_text_color(lb, lv_color_hex(0xCCCCCC), 0);
        lv_obj_set_size(lb, lw, row_h);
        lv_obj_set_pos(lb, 6, y);

        switch (s->type) {
        case ST_INT: {
            // Slider + label de valor
            lv_obj_t *sl = lv_slider_create(body);
            lv_obj_set_size(sl, cw - 60, 14);
            lv_obj_set_pos(sl, 6 + lw, y + (row_h - 14) / 2);
            lv_slider_set_range(sl, s->min, s->max);
            lv_slider_set_value(sl, s->val, LV_ANIM_OFF);
            lv_obj_add_event_cb(sl, config_int_cb, LV_EVENT_VALUE_CHANGED, (void*)(intptr_t)i);
            s->ctrl = sl;

            char buf[16];
            snprintf(buf, sizeof(buf), "%d %s", s->val, s->unit);
            lv_obj_t *vl = lv_label_create(body);
            lv_label_set_text(vl, buf);
            lv_obj_set_style_text_color(vl, lv_color_hex(0x81C784), 0);
            lv_obj_set_style_text_font(vl, &lv_font_montserrat_14, 0);
            lv_obj_set_pos(vl, 6 + lw + cw - 50, y + (row_h - 14) / 2);
            s->val_label = vl;
            break;
        }
        case ST_BOOL: {
            lv_obj_t *sw = lv_switch_create(body);
            lv_obj_set_pos(sw, 6 + lw, y + (row_h - 24) / 2);
            if (s->val) lv_obj_add_state(sw, LV_STATE_CHECKED);
            lv_obj_add_event_cb(sw, config_bool_cb, LV_EVENT_VALUE_CHANGED, (void*)(intptr_t)i);
            s->ctrl = sw;
            break;
        }
        case ST_SEL: {
            lv_obj_t *dd = lv_dropdown_create(body);
            lv_obj_set_size(dd, cw - 20, row_h - 4);
            lv_obj_set_pos(dd, 6 + lw, y + 2);
            // Construir lista de opciones
            String opts;
            for (int o = 0; s->opts[o]; o++) {
                if (o > 0) opts += "\n";
                opts += s->opts[o];
            }
            lv_dropdown_set_options(dd, opts.c_str());
            lv_dropdown_set_selected(dd, s->val);
            lv_obj_add_event_cb(dd, config_sel_cb, LV_EVENT_VALUE_CHANGED, (void*)(intptr_t)i);
            s->ctrl = dd;
            break;
        }
        }
    }

    // --- Botones inferiores (fijos abajo del todo) ---
    int btn_y = 36 + 238 + 6;

    lv_obj_t *save_btn = lv_btn_create(config_panel);
    lv_obj_set_size(save_btn, 120, 34);
    lv_obj_set_pos(save_btn, 120, btn_y);
    lv_obj_set_style_bg_color(save_btn, lv_color_hex(0x1B6F20), 0);
    lv_obj_set_style_radius(save_btn, 6, 0);
    lv_obj_add_event_cb(save_btn, config_save_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *sv_l = lv_label_create(save_btn);
    lv_label_set_text(sv_l, "Guardar");
    lv_obj_set_style_text_color(sv_l, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(sv_l);

    lv_obj_t *cancel_btn = lv_btn_create(config_panel);
    lv_obj_set_size(cancel_btn, 120, 34);
    lv_obj_set_pos(cancel_btn, 260, btn_y);
    lv_obj_set_style_bg_color(cancel_btn, lv_color_hex(0x5A2A2A), 0);
    lv_obj_set_style_radius(cancel_btn, 6, 0);
    lv_obj_add_event_cb(cancel_btn, config_close_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cn_l = lv_label_create(cancel_btn);
    lv_label_set_text(cn_l, "Cancelar");
    lv_obj_set_style_text_color(cn_l, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(cn_l);
}

// =====================================================================
// SETUP: Se ejecuta una vez al encender el ESP32
//
// Orden de inicialización:
//   1. Serial (para debug)
//   2. Semilla aleatoria (srand)
//   3. SD Card (si falla, seguimos igual pero sin logging)
//   4. BSP Display (inicializa pantalla, LVGL, touch, backlight)
//   5. Crear todos los widgets UI
//   6. apply_mode() para mostrar el modo inicial
//   7. Pantalla de presentación (splash) con logo y botón INICIAR
//   8. El timer de datos NO arranca hasta que se presiona INICIAR
//
// ¿Por qué bsp_display_lock() / unlock() alrededor de la creación UI?
//   LVGL no es thread-safe. La tarea de LVGL corre en otro núcleo.
//   lock() toma un mutex para que podamos crear/modificar widgets
//   desde setup() sin conflictos.
// =====================================================================
void setup() {
    Serial.begin(115200);
    delay(100);
    Serial.println();
    Serial.print("SensorGraph Demo ");
    Serial.println(VERSION);
    Serial.flush();

    // Semilla para rand() basada en tiempo de boot
    srand(esp_timer_get_time());

    // ---- Inicializar sistema de config (usa defaults) ----
    settings_init();

    // ---- Inicializar SD ----
    Serial.print("SD init...");
    Serial.flush();
    sd_ok = sd_init();
    Serial.println(sd_ok ? "OK" : "FAIL");
    Serial.flush();
    if (sd_ok) {
        settings_load();  // Carga config desde SD (si existe)
        open_next_log_file();
        log_file_start = millis();
        last_flush = millis();
    }

    // ---- Inicializar pantalla y LVGL ----
    Serial.print("BSP display...");
    Serial.flush();
    bsp_display_cfg_t cfg = {
        .lvgl_port_cfg = ESP_LVGL_PORT_INIT_CONFIG(),
        .buffer_size = EXAMPLE_LCD_QSPI_H_RES * EXAMPLE_LCD_QSPI_V_RES,
        .rotate = LV_DISP_ROT_90,  // Rotación 90° = modo apaisado
    };
    bsp_display_start_with_config(&cfg);
    Serial.println("BSP OK");
    Serial.flush();

    // ---- Inicializar audio (I2S + ES8311 + amplificador) ----
    Serial.print("Audio init...");
    Serial.flush();
    pinMode(AP_ENABLE, OUTPUT);
    digitalWrite(AP_ENABLE, LOW);
    esp_err_t audio_ret = es8311_codec_init(bus_handle);
    if (audio_ret == ESP_OK) {
        audio_ret = audio_i2s_init();
    }
    Serial.println(audio_ret == ESP_OK ? "OK" : "FAIL");
    Serial.flush();

    bsp_display_backlight_on();
    bsp_display_lock(0);  // Tomamos control de LVGL para crear la UI
    Serial.println("UI init...");
    Serial.flush();

    // ---- Fondo de la pantalla ----
    lv_obj_set_style_bg_color(lv_scr_act(), lv_color_hex(0x111111), 0);

    // ---- Título ----
    title = lv_label_create(lv_scr_act());
    lv_obj_set_style_text_color(title, lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 5);

    // ---- Chart combinado (Live, modo Combine) ----
    chart_combined = make_chart(lv_scr_act(), 5, 24, 470, 240);
    lv_chart_set_div_line_count(chart_combined, 4, 10);
    for (int i = 0; i < SENSOR_COUNT; i++) {
        combined_series[i] = lv_chart_add_series(
            chart_combined, sensor_colors[i], LV_CHART_AXIS_PRIMARY_Y);
    }

    // ---- Charts separados (Live, modo Split) ----
    // 4 charts en cuadrícula 2×2
    int cw = (480 - 15) / 2, ch = (268 - 8) / 2;
    int px[4] = { 5, 5 + cw + 5, 5, 5 + cw + 5 };
    int py[4] = { 24, 24, 24 + ch + 8, 24 + ch + 8 };
    for (int i = 0; i < SENSOR_COUNT; i++) {
        chart_split[i] = make_chart(lv_scr_act(), px[i], py[i], cw, ch);
        lv_chart_set_div_line_count(chart_split[i], 3, 6);
        lv_obj_add_flag(chart_split[i], LV_OBJ_FLAG_HIDDEN);  // Oculto inicialmente
        split_series[i] = lv_chart_add_series(
            chart_split[i], sensor_colors[i], LV_CHART_AXIS_PRIMARY_Y);
        // Etiqueta del sensor dentro de cada chart
        lv_obj_t *sl = lv_label_create(chart_split[i]);
        lv_label_set_text(sl, sensor_tags[i]);
        lv_obj_set_style_text_color(sl, sensor_colors[i], 0);
        lv_obj_align(sl, LV_ALIGN_TOP_LEFT, 4, 2);
    }

    // ---- Barra inferior de botones ----
    lv_obj_t *bb = lv_obj_create(lv_scr_act());
    lv_obj_set_size(bb, 480, 44);
    lv_obj_align(bb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_border_width(bb, 0, 0);
    lv_obj_set_style_bg_color(bb, lv_color_hex(0x16213E), 0);
    lv_obj_set_style_radius(bb, 0, 0);
    lv_obj_set_style_pad_all(bb, 0, 0);

    // Lambda para crear botones sin repetir código
    auto mkbtn = [&](int x, int w, const char *t, int col, lv_event_cb_t cb) -> lv_obj_t* {
        lv_obj_t *b = lv_btn_create(bb);
        lv_obj_set_size(b, w, 32);
        lv_obj_set_pos(b, x, 6);
        lv_obj_set_style_bg_color(b, lv_color_hex(col), 0);
        lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, t);
        lv_obj_set_style_text_color(l, lv_color_hex(0xFFFFFF), 0);
        lv_obj_center(l);
        return b;
    };

    btn_src    = mkbtn(6, 78, "Fte: Vivo", 0x1B6F20, src_cb);
    btn_src_label = lv_obj_get_child(btn_src, 0);
    btn_type   = mkbtn(90, 70, "Barras", 0x0F3460, type_cb);
    btn_type_label = lv_obj_get_child(btn_type, 0);
    btn_layout = mkbtn(166, 72, "Dividir", 0x533483, layout_cb);
    btn_layout_label = lv_obj_get_child(btn_layout, 0);
    btn_view   = mkbtn(244, 72, "Texto", 0x8B4513, view_cb);
    btn_view_label = lv_obj_get_child(btn_view, 0);

    // Botón Config (engranaje) — abre panel de configuración
    btn_config = mkbtn(322, 48, LV_SYMBOL_SETTINGS, 0x4A4A4A, config_cb);

    // ---- Leyenda de colores (para modo Combine) ----
    for (int i = 0; i < SENSOR_COUNT; i++) {
        legend_dots[i] = lv_obj_create(bb);
        lv_obj_set_size(legend_dots[i], 8, 8);
        lv_obj_set_style_bg_color(legend_dots[i], sensor_colors[i], 0);
        lv_obj_set_style_border_width(legend_dots[i], 0, 0);
        lv_obj_set_style_radius(legend_dots[i], 2, 0);
        lv_obj_align(legend_dots[i], LV_ALIGN_LEFT_MID, 322 + i * 38, 0);
        legend_labels[i] = lv_label_create(bb);
        lv_label_set_text(legend_labels[i], sensor_tags[i]);
        lv_obj_set_style_text_color(legend_labels[i], lv_color_hex(0xCCCCCC), 0);
        lv_obj_align_to(legend_labels[i], legend_dots[i], LV_ALIGN_OUT_RIGHT_MID, 3, 0);
    }

    // ---- Panel de texto paginado (Live o SD) ----
    log_panel = lv_obj_create(lv_scr_act());
    lv_obj_set_size(log_panel, 470, 240);
    lv_obj_set_pos(log_panel, 5, 24);
    lv_obj_set_style_bg_color(log_panel, lv_color_hex(0x0D1117), 0);
    lv_obj_set_style_border_width(log_panel, 1, 0);
    lv_obj_set_style_border_color(log_panel, lv_color_hex(0x444466), 0);
    lv_obj_set_style_pad_all(log_panel, 6, 0);
    lv_obj_add_flag(log_panel, LV_OBJ_FLAG_HIDDEN);  // Oculto inicialmente

    log_text = lv_label_create(log_panel);
    lv_label_set_text(log_text, "Usa < Ant Sig > para navegar");
    lv_obj_set_style_text_color(log_text, lv_color_hex(0xE6E6E6), 0);
    lv_obj_set_width(log_text, 450);
    lv_obj_align(log_text, LV_ALIGN_TOP_LEFT, 4, 4);

    log_page_label = lv_label_create(log_panel);
    lv_label_set_text(log_page_label, "0 / 0");
    lv_obj_set_style_text_color(log_page_label, lv_color_hex(0xAAAAAA), 0);
    lv_obj_align(log_page_label, LV_ALIGN_BOTTOM_MID, 0, -30);

    // Botones de paginación dentro del panel de texto
    auto lbtn = [&](int x, const char *t, lv_event_cb_t cb) {
        lv_obj_t *b = lv_btn_create(log_panel);
        lv_obj_set_size(b, 60, 26);
        lv_obj_set_pos(b, x, 210);
        lv_obj_set_style_bg_color(b, lv_color_hex(0x0F3460), 0);
        lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, t);
        lv_obj_set_style_text_color(l, lv_color_hex(0xFFFFFF), 0);
        lv_obj_center(l);
        return b;
    };
    lbtn(10, "< Ant", lprev_cb);
    lbtn(78, "Sig >", lnext_cb);

    // ---- Panel de Replay SD (chart + slider + labels) ----
    chart_panel = lv_obj_create(lv_scr_act());
    lv_obj_set_size(chart_panel, 470, 248);
    lv_obj_set_pos(chart_panel, 5, 24);
    lv_obj_set_style_bg_color(chart_panel, lv_color_hex(0x111111), 0);
    lv_obj_set_style_border_width(chart_panel, 0, 0);
    lv_obj_set_style_pad_all(chart_panel, 0, 0);
    lv_obj_add_flag(chart_panel, LV_OBJ_FLAG_HIDDEN);  // Oculto inicialmente

    // Chart de replay (usa arreglos externos)
    chart_replay = make_chart(chart_panel, 0, 18, 470, 170);
    lv_chart_set_div_line_count(chart_replay, 4, 10);
    for (int i = 0; i < SENSOR_COUNT; i++) {
        replay_series[i] = lv_chart_add_series(
            chart_replay, sensor_colors[i], LV_CHART_AXIS_PRIMARY_Y);
        // Conectamos el arreglo externo replay_data[i] a esta serie
        lv_chart_set_ext_y_array(chart_replay, replay_series[i], replay_data[i]);
    }
    lv_obj_add_flag(chart_replay, LV_OBJ_FLAG_HIDDEN);

    // Slider de navegación
    replay_slider = lv_slider_create(chart_panel);
    lv_obj_set_size(replay_slider, 430, 16);
    lv_obj_align(replay_slider, LV_ALIGN_BOTTOM_MID, 0, -28);
    lv_obj_set_style_bg_color(replay_slider, lv_color_hex(0x333355), LV_PART_MAIN);
    lv_obj_set_style_bg_color(replay_slider, lv_color_hex(0x6666AA), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(replay_slider, lv_color_hex(0x8888CC), LV_PART_KNOB);
    lv_obj_add_event_cb(replay_slider, slider_cb, LV_EVENT_VALUE_CHANGED, NULL);

    // Label de posición (ej. "1-50 / 1234")
    replay_pos_label = lv_label_create(chart_panel);
    lv_label_set_text(replay_pos_label, "0 / 0");
    lv_obj_set_style_text_color(replay_pos_label, lv_color_hex(0xCCCCCC), 0);
    lv_obj_align(replay_pos_label, LV_ALIGN_TOP_MID, 0, 2);

    // Label del nombre del archivo
    replay_file_label = lv_label_create(chart_panel);
    lv_label_set_text(replay_file_label, "");
    lv_obj_set_style_text_color(replay_file_label, lv_color_hex(0xAAAAAA), 0);
    lv_obj_align(replay_file_label, LV_ALIGN_TOP_LEFT, 6, 2);

    // ---- Aplicar modo inicial (oculto bajo el splash) ----
    apply_mode();

    // ---- Panel de configuración (oculto hasta pulsar engranaje) ----
    create_config_panel(lv_scr_act());

    // ---- Pantalla de presentación (se superpone a todo) ----
    splash = create_splash(lv_scr_act());

    bsp_display_unlock();  // Liberamos LVGL para que su tarea pueda dibujar
    Serial.println("SensorGraph Demo ready — press INICIAR to start");

    // NOTA: El timer de datos NO arranca aquí.
    //       data_timer_cb comenzará cuando el usuario presione INICIAR.
}

// =====================================================================
// LOOP: Se ejecuta infinitamente
//
// En este programa, loop() no hace mucho porque el timer de LVGL y el
// timer de datos corren en sus propias tareas FreeRTOS.
//
// Solo imprimimos un reporte de estado cada 5 segundos.
// =====================================================================
void loop() {
    static uint32_t last_report = 0;
    uint32_t now = millis();
    if (now - last_report >= 5000) {
        last_report = now;
        Serial.printf("loop: log_count=%d sd_ok=%d\n", log_count, sd_ok);
        Serial.flush();
    }
    delay(200);
}
