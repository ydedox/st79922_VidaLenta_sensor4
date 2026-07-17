#include <Arduino.h>
#include <lvgl.h>
#include <FS.h>
#include "SD_MMC.h"
#include "display.h"
#include "esp_bsp.h"
#include "lv_port.h"

/* ========== SD pins ========== */
#define SD_SCK  5
#define SD_CMD  4
#define SD_D0   6
#define SD_D1   7
#define SD_D2   2
#define SD_D3   3

/* ========== Constants ========== */
#define VERSION             "v0.6"
#define SENSOR_COUNT        4
#define POINT_COUNT         50
#define LOG_LINE_MAX        128
#define MAX_LOG_ENTRIES     300
#define MAX_SD_ENTRIES      2000
#define ENTRIES_PER_PAGE    12
#define LOG_ROTATE_MS       86400000UL

static const lv_color_t sensor_colors[SENSOR_COUNT] = {
    LV_COLOR_MAKE(255, 80, 80),
    LV_COLOR_MAKE(80, 255, 80),
    LV_COLOR_MAKE(80, 180, 255),
    LV_COLOR_MAKE(255, 220, 80),
};
static const char *sensor_tags[SENSOR_COUNT] = { "S1", "S2", "S3", "S4" };

typedef struct {
    uint32_t ms;
    int16_t  val[SENSOR_COUNT];
} sample_t;

/* ========== State ========== */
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

/* Ring buffer (live data) */
static sample_t log_ring[MAX_LOG_ENTRIES];
static int      log_head = 0, log_count = 0;

/* SD log (read from CSV for replay chart & text) */
static sample_t sd_log[MAX_SD_ENTRIES];
static int      sd_log_count = 0;

/* External array for replay chart (SD mode loads all points at once) */
static lv_coord_t replay_data[SENSOR_COUNT][POINT_COUNT];

/* Text pagination */
static int text_page = 0;
static int text_total_pages = 0;
static bool text_is_sd = false;

/* ========== LVGL objects ========== */
static lv_obj_t *title;
static lv_obj_t *chart_combined;
static lv_chart_series_t *combined_series[SENSOR_COUNT];
static lv_obj_t *chart_split[SENSOR_COUNT];
static lv_chart_series_t *split_series[SENSOR_COUNT];
static lv_obj_t *chart_replay;
static lv_chart_series_t *replay_series[SENSOR_COUNT];
static lv_obj_t *legend_dots[SENSOR_COUNT];
static lv_obj_t *legend_labels[SENSOR_COUNT];
static lv_obj_t *log_panel, *log_text, *log_page_label;
static lv_obj_t *chart_panel;
static lv_obj_t *replay_slider, *replay_pos_label, *replay_file_label;

/* Bottom bar buttons */
static lv_obj_t *btn_src,    *btn_src_label;
static lv_obj_t *btn_type,   *btn_type_label;
static lv_obj_t *btn_layout, *btn_layout_label;
static lv_obj_t *btn_view,   *btn_view_label;

static lv_timer_t *data_timer;

/* ========== Helpers ========== */
static void fmt_time(char *buf, int len, uint32_t ms) {
    uint32_t s = ms / 1000;
    uint32_t d = s / 86400; s %= 86400;
    uint32_t h = s / 3600; s %= 3600;
    uint32_t m = s / 60; s %= 60;
    snprintf(buf, len, "%u+%02u:%02u:%02u", d, h, m, s);
}

static lv_obj_t *make_chart(lv_obj_t *parent, int x, int y, int w, int h) {
    lv_obj_t *c = lv_chart_create(parent);
    lv_obj_set_pos(c, x, y);
    lv_obj_set_size(c, w, h);
    lv_chart_set_type(c, LV_CHART_TYPE_LINE);
    lv_chart_set_range(c, LV_CHART_AXIS_PRIMARY_Y, 0, 100);
    lv_chart_set_point_count(c, POINT_COUNT);
    lv_chart_set_div_line_count(c, 3, 8);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(c, lv_color_hex(0x1A1A2E), 0);
    lv_obj_set_style_border_width(c, 1, 0);
    lv_obj_set_style_border_color(c, lv_color_hex(0x444466), 0);
    lv_obj_set_style_pad_all(c, 4, 0);
    lv_chart_set_axis_tick(c, LV_CHART_AXIS_PRIMARY_Y, 6, 3, 3, 1, true, 30);
    return c;
}

/* ========== SD Card ========== */
static bool sd_init(void) {
    if (!SD_MMC.setPins(SD_SCK, SD_CMD, SD_D0, SD_D1, SD_D2, SD_D3))
        { Serial.println("SD setPins failed"); return false; }
    if (!SD_MMC.begin()) { Serial.println("SD mount failed"); return false; }
    Serial.printf("SD card ok, size: %llu MB\n", SD_MMC.cardSize() / (1048576));
    return true;
}

static void open_next_log_file(void) {
    if (log_file) log_file.close();
    int next = 0;
    File root = SD_MMC.open("/");
    if (root) {
        File f = root.openNextFile();
        while (f) {
            const char *name = f.name();
            if (name[0] == 'D' && strstr(name, ".csv")) {
                int n = atoi(name + 1);
                if (n >= next) next = n + 1;
            }
            f.close(); f = root.openNextFile();
        }
        root.close();
    }
    snprintf(log_filename, sizeof(log_filename), "/D%04d.csv", next);
    log_file = SD_MMC.open(log_filename, FILE_APPEND);
    if (!log_file) { Serial.printf("Cannot open %s\n", log_filename); }
    else {
        Serial.printf("Log file: %s\n", log_filename);
        if (log_file.size() == 0) log_file.println("ms,time,S1,S2,S3,S4");
    }
}

static bool log_append(uint32_t ms, int16_t v0, int16_t v1, int16_t v2, int16_t v3) {
    if (!sd_ok || !log_file) return false;
    char ts[16];
    fmt_time(ts, sizeof(ts), ms);
    log_file.printf("%u,%s,%d,%d,%d,%d\n", ms, ts, v0, v1, v2, v3);
    return true;
}

static int read_csv_file(const char *path) {
    File f = SD_MMC.open(path, FILE_READ);
    if (!f) return 0;
    int cnt = 0;
    char line[LOG_LINE_MAX];
    while (f.available() && cnt < MAX_SD_ENTRIES) {
        int len = f.readBytesUntil('\n', line, sizeof(line)-1);
        if (len <= 0) break;
        line[len] = 0;
        if (line[0] == 'm' || line[0] == 'T') continue;
        unsigned long ms; int v0, v1, v2, v3;
        int ok = (sscanf(line, "%lu,%*[^,],%d,%d,%d,%d", &ms, &v0, &v1, &v2, &v3) >= 5)
              || (sscanf(line, "%lu,%d,%d,%d,%d",     &ms, &v0, &v1, &v2, &v3) == 5);
        if (ok) {
            sd_log[cnt].ms = ms; sd_log[cnt].val[0] = v0;
            sd_log[cnt].val[1] = v1; sd_log[cnt].val[2] = v2; sd_log[cnt].val[3] = v3;
            cnt++;
        }
    }
    f.close();
    return cnt;
}

static int read_latest_csv(void) {
    if (!sd_ok) return 0;
    int best = -1; char best_path[32] = "";
    File root = SD_MMC.open("/");
    if (root) {
        File f = root.openNextFile();
        while (f) {
            const char *name = f.name();
            if (name[0] == 'D' && strstr(name, ".csv")) {
                int n = atoi(name + 1);
                if (n > best) { best = n; strncpy(best_path, name, sizeof(best_path)-1); }
            }
            f.close(); f = root.openNextFile();
        }
        root.close();
    }
    if (best < 0) { latest_csv_path[0] = 0; return 0; }
    /* Prepend '/' to path for SD_MMC.open() */
    char full_path[32];
    snprintf(full_path, sizeof(full_path), "/%s", best_path);
    strncpy(latest_csv_path, full_path, sizeof(latest_csv_path)-1);
    Serial.printf("Loading latest: %s\n", full_path);
    return read_csv_file(full_path);
}

/* ========== Ring index ========== */
static int ring_idx(int i) {
    if (log_count < MAX_LOG_ENTRIES) return i;
    return (log_head + i) % MAX_LOG_ENTRIES;
}

/* ========== Fill replay chart from SD data ========== */
static void fill_replay_from(sample_t *src, int src_count, int start_idx) {
    int n = src_count - start_idx;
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
    lv_chart_refresh(chart_replay);
}

/* ========== Live data timer ========== */
static void data_timer_cb(lv_timer_t *tmr) {
    uint32_t now = millis();
    int16_t vals[SENSOR_COUNT];

    for (int s = 0; s < SENSOR_COUNT; s++) {
        vals[s] = (lv_coord_t)((rand() % 80) + 10);
        lv_chart_set_next_value(chart_combined, combined_series[s], vals[s]);
        lv_chart_set_next_value(chart_split[s], split_series[s], vals[s]);
    }

    sample_t *e = &log_ring[log_head];
    e->ms = now;
    for (int i = 0; i < SENSOR_COUNT; i++)
        e->val[i] = vals[i];
    log_head = (log_head + 1) % MAX_LOG_ENTRIES;
    if (log_count < MAX_LOG_ENTRIES) log_count++;

    if (sd_ok && now - last_flush >= 1000) {
        if (now - log_file_start >= LOG_ROTATE_MS) {
            open_next_log_file();
            log_file_start = now;
        }
        log_append(now, e->val[0], e->val[1], e->val[2], e->val[3]);
        log_file.flush();
        Serial.printf("Logged %u,%d,%d,%d,%d\n", now, e->val[0], e->val[1], e->val[2], e->val[3]);
        Serial.flush();
        last_flush = now;
    }
}

/* ========== Title ========== */
static void update_title(void) {
    char buf[64];
    if (!is_chart_view) {
        snprintf(buf, sizeof(buf), VERSION " %s - Text",
                 is_live_source ? "Live" : (latest_csv_path[0] ? latest_csv_path : "SD"));
    } else if (is_live_source) {
        snprintf(buf, sizeof(buf), VERSION " Live %s %s",
                 is_split_mode ? "Split" : "Combine",
                 is_line_mode  ? "Line" : "Bar");
    } else {
        snprintf(buf, sizeof(buf), VERSION " %s %s",
                 latest_csv_path[0] ? latest_csv_path : "SD",
                 is_line_mode ? "Line" : "Bar");
    }
    lv_label_set_text(title, buf);
}

/* ========== Text rebuild ========== */
static void rebuild_text(void) {
    int n = text_is_sd ? sd_log_count : log_count;
    if (n == 0) {
        lv_label_set_text(log_text, text_is_sd ? "No SD data." : "No live data yet.");
        lv_label_set_text(log_page_label, "0 / 0");
        return;
    }
    text_total_pages = (n + ENTRIES_PER_PAGE - 1) / ENTRIES_PER_PAGE;
    if (text_page >= text_total_pages) text_page = text_total_pages - 1;
    if (text_page < 0) text_page = 0;

    int start = text_page * ENTRIES_PER_PAGE;
    int end = start + ENTRIES_PER_PAGE;
    if (end > n) end = n;

    String body; char buf[72];
    for (int i = start; i < end; i++) {
        sample_t *s = text_is_sd ? &sd_log[i] : &log_ring[ring_idx(i)];
        char ts[16]; fmt_time(ts, sizeof(ts), s->ms);
        snprintf(buf, sizeof(buf), "%s  %3d  %3d  %3d  %3d\n",
                 ts, s->val[0], s->val[1], s->val[2], s->val[3]);
        body += buf;
    }
    lv_label_set_text(log_text, body.c_str());
    snprintf(buf, sizeof(buf), "Page %d/%d", text_page + 1, text_total_pages);
    lv_label_set_text(log_page_label, buf);
}

/* ========== Mode switching ========== */
static void apply_mode(void) {
    update_title();

    /* Hide everything first */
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
        if (is_live_source) {
            lv_obj_clear_flag(chart_combined, LV_OBJ_FLAG_HIDDEN);
            if (is_split_mode) {
                for (int i = 0; i < SENSOR_COUNT; i++)
                    lv_obj_clear_flag(chart_split[i], LV_OBJ_FLAG_HIDDEN);
            } else {
                for (int i = 0; i < SENSOR_COUNT; i++) {
                    lv_obj_clear_flag(legend_dots[i], LV_OBJ_FLAG_HIDDEN);
                    lv_obj_clear_flag(legend_labels[i], LV_OBJ_FLAG_HIDDEN);
                }
            }
        } else {
            /* SD chart mode – load latest CSV, show replay panel */
            sd_log_count = 0;
            if (sd_ok) sd_log_count = read_latest_csv();
            Serial.printf("SD load: %s count=%d\n", latest_csv_path, sd_log_count);
            Serial.flush();

            if (sd_log_count > 0) {
                fill_replay_from(sd_log, sd_log_count, 0);
            }
            lv_obj_clear_flag(chart_panel, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(chart_replay, LV_OBJ_FLAG_HIDDEN);

            int max_slider = sd_log_count > POINT_COUNT ? sd_log_count - POINT_COUNT : 0;
            lv_slider_set_range(replay_slider, 0, max_slider > 0 ? max_slider : 1);
            lv_slider_set_value(replay_slider, 0, LV_ANIM_OFF);
            char buf[64];
            snprintf(buf, sizeof(buf), "1-%d / %d",
                     sd_log_count > POINT_COUNT ? POINT_COUNT : sd_log_count,
                     sd_log_count);
            lv_label_set_text(replay_pos_label, buf);
            lv_label_set_text(replay_file_label, latest_csv_path[0] ? latest_csv_path : "(no file)");
        }
        } else {
            /* Text view */
            text_page = 0;
            text_is_sd = !is_live_source;
            if (text_is_sd && sd_ok) {
                sd_log_count = read_latest_csv();
                if (sd_log_count == 0) lv_label_set_text(replay_file_label, "(no file)");
            }
            lv_obj_clear_flag(log_panel, LV_OBJ_FLAG_HIDDEN);
            rebuild_text();
        }
}

/* ========== Callbacks ========== */
static void src_cb(lv_event_t *e) {
    is_live_source = !is_live_source;
    Serial.printf("src_cb: live=%d chart=%d split=%d\n", is_live_source, is_chart_view, is_split_mode);
    lv_label_set_text(btn_src_label, is_live_source ? "Src: Live" : "Src: SD");
    lv_obj_align(btn_src_label, LV_ALIGN_CENTER, 0, 0);
    apply_mode();
}

static void type_cb(lv_event_t *e) {
    is_line_mode = !is_line_mode;
    Serial.printf("type_cb: line=%d\n", is_line_mode);
    lv_chart_type_t mode = is_line_mode ? LV_CHART_TYPE_LINE : LV_CHART_TYPE_BAR;
    lv_chart_set_type(chart_combined, mode);
    lv_chart_set_type(chart_replay, mode);
    for (int i = 0; i < SENSOR_COUNT; i++) lv_chart_set_type(chart_split[i], mode);
    lv_label_set_text(btn_type_label, is_line_mode ? "Bar" : "Line");
    lv_obj_align(btn_type_label, LV_ALIGN_CENTER, 0, 0);
    update_title();
}

static void layout_cb(lv_event_t *e) {
    if (!is_live_source) return;
    is_split_mode = !is_split_mode;
    lv_label_set_text(btn_layout_label, is_split_mode ? "Combine" : "Split");
    apply_mode();
}

static void view_cb(lv_event_t *e) {
    is_chart_view = !is_chart_view;
    Serial.printf("view_cb: chart=%d\n", is_chart_view);
    lv_label_set_text(btn_view_label, is_chart_view ? "Text" : "Chart");
    lv_obj_align(btn_view_label, LV_ALIGN_CENTER, 0, 0);
    apply_mode();
}

/* Text pagination */
static void lprev_cb(lv_event_t *e) {
    if (text_page > 0) { text_page--; rebuild_text(); }
}
static void lnext_cb(lv_event_t *e) {
    if (text_page < text_total_pages - 1) { text_page++; rebuild_text(); }
}

/* Replay slider */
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

/* ========== Setup ========== */
void setup() {
    Serial.begin(115200);
    delay(100);
    Serial.println();
    Serial.print("SensorGraph Demo "); Serial.println(VERSION);
    Serial.flush();
    srand(esp_timer_get_time());

    Serial.print("SD init..."); Serial.flush();
    sd_ok = sd_init();
    Serial.println(sd_ok ? "OK" : "FAIL"); Serial.flush();
    if (sd_ok) {
        open_next_log_file();
        log_file_start = millis();
        last_flush = millis();
    }

    Serial.print("BSP display..."); Serial.flush();
    bsp_display_cfg_t cfg = {
        .lvgl_port_cfg = ESP_LVGL_PORT_INIT_CONFIG(),
        .buffer_size = EXAMPLE_LCD_QSPI_H_RES * EXAMPLE_LCD_QSPI_V_RES,
        .rotate = LV_DISP_ROT_90,
    };
    bsp_display_start_with_config(&cfg);
    Serial.println("BSP OK"); Serial.flush();
    bsp_display_backlight_on();
    bsp_display_lock(0);
    Serial.println("UI init..."); Serial.flush();

    lv_obj_set_style_bg_color(lv_scr_act(), lv_color_hex(0x111111), 0);

    title = lv_label_create(lv_scr_act());
    lv_obj_set_style_text_color(title, lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 5);

    /* === Combined chart (live) === */
    chart_combined = make_chart(lv_scr_act(), 5, 24, 470, 240);
    lv_chart_set_div_line_count(chart_combined, 4, 10);
    for (int i = 0; i < SENSOR_COUNT; i++) {
        combined_series[i] = lv_chart_add_series(chart_combined, sensor_colors[i], LV_CHART_AXIS_PRIMARY_Y);
    }

    /* === Split charts === */
    int cw = (480 - 15) / 2, ch = (268 - 8) / 2;
    int px[4] = { 5, 5 + cw + 5, 5, 5 + cw + 5 };
    int py[4] = { 24, 24, 24 + ch + 8, 24 + ch + 8 };
    for (int i = 0; i < SENSOR_COUNT; i++) {
        chart_split[i] = make_chart(lv_scr_act(), px[i], py[i], cw, ch);
        lv_chart_set_div_line_count(chart_split[i], 3, 6);
        lv_obj_add_flag(chart_split[i], LV_OBJ_FLAG_HIDDEN);
        split_series[i] = lv_chart_add_series(chart_split[i], sensor_colors[i], LV_CHART_AXIS_PRIMARY_Y);
        lv_obj_t *sl = lv_label_create(chart_split[i]);
        lv_label_set_text(sl, sensor_tags[i]);
        lv_obj_set_style_text_color(sl, sensor_colors[i], 0);
        lv_obj_align(sl, LV_ALIGN_TOP_LEFT, 4, 2);
    }

    /* === Bottom bar === */
    lv_obj_t *bb = lv_obj_create(lv_scr_act());
    lv_obj_set_size(bb, 480, 44);
    lv_obj_align(bb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_border_width(bb, 0, 0);
    lv_obj_set_style_bg_color(bb, lv_color_hex(0x16213E), 0);
    lv_obj_set_style_radius(bb, 0, 0);
    lv_obj_set_style_pad_all(bb, 0, 0);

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

    btn_src    = mkbtn(6, 78, "Src: Live", 0x1B6F20, src_cb);
    btn_src_label = lv_obj_get_child(btn_src, 0);
    btn_type   = mkbtn(90, 70, "Bar", 0x0F3460, type_cb);
    btn_type_label = lv_obj_get_child(btn_type, 0);
    btn_layout = mkbtn(166, 72, "Split", 0x533483, layout_cb);
    btn_layout_label = lv_obj_get_child(btn_layout, 0);
    btn_view   = mkbtn(244, 72, "Text", 0x8B4513, view_cb);
    btn_view_label = lv_obj_get_child(btn_view, 0);

    /* Legend */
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

    /* === Log text panel === */
    log_panel = lv_obj_create(lv_scr_act());
    lv_obj_set_size(log_panel, 470, 240);
    lv_obj_set_pos(log_panel, 5, 24);
    lv_obj_set_style_bg_color(log_panel, lv_color_hex(0x0D1117), 0);
    lv_obj_set_style_border_width(log_panel, 1, 0);
    lv_obj_set_style_border_color(log_panel, lv_color_hex(0x444466), 0);
    lv_obj_set_style_pad_all(log_panel, 6, 0);
    lv_obj_add_flag(log_panel, LV_OBJ_FLAG_HIDDEN);

    log_text = lv_label_create(log_panel);
    lv_label_set_text(log_text, "Press < Page > to navigate");
    lv_obj_set_style_text_color(log_text, lv_color_hex(0xE6E6E6), 0);
    lv_obj_set_width(log_text, 450);
    lv_obj_align(log_text, LV_ALIGN_TOP_LEFT, 4, 4);

    log_page_label = lv_label_create(log_panel);
    lv_label_set_text(log_page_label, "0 / 0");
    lv_obj_set_style_text_color(log_page_label, lv_color_hex(0xAAAAAA), 0);
    lv_obj_align(log_page_label, LV_ALIGN_BOTTOM_MID, 0, -30);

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
    lbtn(10, "< Page", lprev_cb);
    lbtn(78, "Page >", lnext_cb);

    /* === SD chart replay panel === */
    chart_panel = lv_obj_create(lv_scr_act());
    lv_obj_set_size(chart_panel, 470, 248);
    lv_obj_set_pos(chart_panel, 5, 24);
    lv_obj_set_style_bg_color(chart_panel, lv_color_hex(0x111111), 0);
    lv_obj_set_style_border_width(chart_panel, 0, 0);
    lv_obj_set_style_pad_all(chart_panel, 0, 0);
    lv_obj_add_flag(chart_panel, LV_OBJ_FLAG_HIDDEN);

    chart_replay = make_chart(chart_panel, 0, 18, 470, 170);
    lv_chart_set_div_line_count(chart_replay, 4, 10);
    for (int i = 0; i < SENSOR_COUNT; i++) {
        replay_series[i] = lv_chart_add_series(chart_replay, sensor_colors[i], LV_CHART_AXIS_PRIMARY_Y);
        lv_chart_set_ext_y_array(chart_replay, replay_series[i], replay_data[i]);
    }
    lv_obj_add_flag(chart_replay, LV_OBJ_FLAG_HIDDEN);

    replay_slider = lv_slider_create(chart_panel);
    lv_obj_set_size(replay_slider, 430, 16);
    lv_obj_align(replay_slider, LV_ALIGN_BOTTOM_MID, 0, -28);
    lv_obj_set_style_bg_color(replay_slider, lv_color_hex(0x333355), LV_PART_MAIN);
    lv_obj_set_style_bg_color(replay_slider, lv_color_hex(0x6666AA), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(replay_slider, lv_color_hex(0x8888CC), LV_PART_KNOB);
    lv_obj_add_event_cb(replay_slider, slider_cb, LV_EVENT_VALUE_CHANGED, NULL);

    replay_pos_label = lv_label_create(chart_panel);
    lv_label_set_text(replay_pos_label, "0 / 0");
    lv_obj_set_style_text_color(replay_pos_label, lv_color_hex(0xCCCCCC), 0);
    lv_obj_align(replay_pos_label, LV_ALIGN_TOP_MID, 0, 2);

    replay_file_label = lv_label_create(chart_panel);
    lv_label_set_text(replay_file_label, "");
    lv_obj_set_style_text_color(replay_file_label, lv_color_hex(0xAAAAAA), 0);
    lv_obj_align(replay_file_label, LV_ALIGN_TOP_LEFT, 6, 2);

    /* Final UI update */
    apply_mode();

    bsp_display_unlock();
    Serial.println("SensorGraph Demo ready");

    data_timer = lv_timer_create(data_timer_cb, 250, NULL);
    Serial.println("Timer started (250ms)");
}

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
