// radio_test_view.c
// On-device front end for managers/radio_test.c.

#include "managers/views/radio_test_view.h"
#include "managers/display_manager.h"
#include "managers/radio_test.h"
#include "managers/settings_manager.h"
#include "gui/accessibility_fonts.h"
#include "gui/design_tokens.h"
#include "gui/lvgl_safe.h"
#include "gui/screen_layout.h"
#include "gui/theme_palette_api.h"
#include "gui/touch_bar.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The PN532 path alone puts two 256-byte frames on the stack, on top of I2C
 * bus setup, logging and formatting. */
#define RT_VIEW_TASK_STACK 8192
#define RT_COLOR_PASS 0x3DDC84
#define RT_COLOR_FAIL 0xFF5555

static lv_obj_t *s_root;
static lv_obj_t *s_rows[RADIO_TEST_COUNT];
static lv_obj_t *s_detail;   /* full text of one tapped row */
static lv_obj_t *s_run_btn;
static lv_obj_t *s_run_label;
static lv_obj_t *s_back_btn;
static lv_timer_t *s_timer;
static lv_color_t s_text_color;
static lv_color_t s_muted_color;

/* Results live on the heap only while the screen (or a still running worker)
 * needs them. The probes block for seconds, so they run in a worker task and
 * the LVGL timer below copies finished results onto the screen. */
static radio_test_result_t *s_results;
static volatile uint32_t s_done_mask;
static volatile bool s_running;
static uint32_t s_shown_mask;
static bool s_was_running;

static void rt_view_on_result(radio_test_id_t id, const radio_test_result_t *res, void *ctx) {
    (void)res;
    /* Only publish into the screen that started this run. */
    if (ctx == (void *)s_results) s_done_mask |= (1u << id);
}

static void rt_view_task(void *arg) {
    radio_test_result_t *results = (radio_test_result_t *)arg;
    radio_test_run_set((1u << RADIO_TEST_COUNT) - 1, results, rt_view_on_result, results);

    /* If the screen was closed meanwhile, this task is the last owner. */
    vTaskSuspendAll();
    bool orphaned = (results != s_results);
    s_running = false;
    xTaskResumeAll();
    if (orphaned) free(results);
    vTaskDelete(NULL);
}

static void rt_view_set_row(int id, const char *state, const char *detail, lv_color_t color) {
    if (!s_rows[id]) return;
    lv_label_set_text_fmt(s_rows[id], "%s: %s%s%s", radio_test_label((radio_test_id_t)id), state,
                          detail ? "  " : "", detail ? detail : "");
    lv_obj_set_style_text_color(s_rows[id], color, 0);
}

static void rt_view_start(void) {
    if (s_running || !s_results) return;
    s_done_mask = 0;
    s_shown_mask = 0;
    for (int i = 0; i < RADIO_TEST_COUNT; i++) rt_view_set_row(i, "testing...", NULL, s_muted_color);
    if (s_detail) lv_obj_add_flag(s_detail, LV_OBJ_FLAG_HIDDEN);

    s_running = true;
    if (xTaskCreate(rt_view_task, "radiotest", RT_VIEW_TASK_STACK, s_results, 5, NULL) != pdPASS) {
        s_running = false;
        for (int i = 0; i < RADIO_TEST_COUNT; i++) rt_view_set_row(i, "could not start", NULL, s_muted_color);
        return;
    }
    s_was_running = true;
    if (s_run_label) lv_label_set_text(s_run_label, "Running");
}

static void rt_view_timer_cb(lv_timer_t *t) {
    (void)t;
    if (!s_results) return;
    /* Sample "running" before the mask. The worker publishes its last result
     * and only then clears s_running, so if it is seen idle here the mask read
     * below is complete; the other order could miss the final result and
     * label it n/a. */
    bool running = s_running;
    uint32_t fresh = s_done_mask & ~s_shown_mask;
    for (int i = 0; i < RADIO_TEST_COUNT; i++) {
        if (!(fresh & (1u << i))) continue;
        const radio_test_result_t *r = &s_results[i];
        lv_color_t c = (r->status == RADIO_TEST_PASS) ? lv_color_hex(RT_COLOR_PASS)
                     : (r->status == RADIO_TEST_FAIL) ? lv_color_hex(RT_COLOR_FAIL) : s_muted_color;
        rt_view_set_row(i, radio_test_status_str(r->status), r->detail, c);
    }
    s_shown_mask |= fresh;

    if (s_was_running && !running) {
        s_was_running = false;
        /* Tests that were not reported (the hat row without a hat). */
        for (int i = 0; i < RADIO_TEST_COUNT; i++) {
            if (!(s_shown_mask & (1u << i))) rt_view_set_row(i, "n/a", NULL, s_muted_color);
        }
        if (s_run_label) lv_label_set_text(s_run_label, "Run");
    }
}

static bool rt_view_hit(lv_obj_t *obj, lv_coord_t x, lv_coord_t y) {
    if (!obj || !lv_obj_is_valid(obj) || lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN)) return false;
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    return x >= a.x1 && x <= a.x2 && y >= a.y1 && y <= a.y2;
}

static void rt_view_touch(lv_coord_t x, lv_coord_t y) {
    if (rt_view_hit(s_run_btn, x, y)) {
        rt_view_start();
        return;
    }
    if (rt_view_hit(s_back_btn, x, y)) {
        display_manager_go_back();
        return;
    }
    /* The detail overlay covers the rows: any tap on it closes it. */
    if (rt_view_hit(s_detail, x, y)) {
        lv_obj_add_flag(s_detail, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    for (int i = 0; i < RADIO_TEST_COUNT; i++) {
        if (!rt_view_hit(s_rows[i], x, y)) continue;
        if (!s_results || !(s_shown_mask & (1u << i)) || !s_detail) return;
        lv_label_set_text_fmt(s_detail, "%s: %s\n%s\n\n(tap to close)", radio_test_label((radio_test_id_t)i),
                              radio_test_status_str(s_results[i].status), s_results[i].detail);
        lv_obj_clear_flag(s_detail, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_detail);
        return;
    }
}

static void rt_view_event_handler(InputEvent *event) {
    if (!event) return;

    if (event->type == INPUT_TYPE_TOUCH) {
        if (event->data.touch_data.state == LV_INDEV_STATE_REL) {
            rt_view_touch(event->data.touch_data.point.x, event->data.touch_data.point.y);
        }
    } else if (event->type == INPUT_TYPE_JOYSTICK) {
        if (!event->data.joystick_pressed) return;
        if (event->data.joystick_index == 1) {
            rt_view_start();
        } else {
            display_manager_go_back();
        }
    } else if (event->type == INPUT_TYPE_KEYBOARD) {
        if (event->is_touch_move) return; // ignore key release
        uint8_t key = event->data.key_value;
        if (key == LV_KEY_ENTER || key == '\n' || key == '\r' || key == ' ') {
            rt_view_start();
        } else {
            display_manager_go_back();
        }
    } else if (event->type == INPUT_TYPE_ENCODER) {
        if (event->data.encoder.button || event->data.encoder.direction > 0) {
            rt_view_start();
        } else if (event->data.encoder.direction < 0) {
            display_manager_go_back();
        }
    } else if (event->type == INPUT_TYPE_EXIT_BUTTON) {
        display_manager_go_back();
    }
}

static lv_obj_t *rt_view_button(lv_obj_t *parent, const char *text, lv_coord_t x, lv_coord_t y, lv_coord_t w,
                                lv_coord_t h, lv_color_t bg, lv_color_t fg, lv_obj_t **out_label) {
    lv_obj_t *btn = lv_btn_create(parent);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_size(btn, w, h);
    lv_obj_set_style_bg_color(btn, bg, 0);
    lv_obj_set_style_radius(btn, 6, 0);
    lv_obj_t *label = lv_label_create(btn);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_color(label, fg, 0);
    lv_obj_set_style_text_font(label, accessibility_get_font_body(), 0);
    lv_obj_center(label);
    if (out_label) *out_label = label;
    return btn;
}

void radio_test_view_create(void) {
    uint8_t theme = settings_get_menu_theme(&G_Settings);
    lv_color_t bg = lv_color_hex(theme_palette_get_background(theme));
    s_text_color = lv_color_hex(theme_palette_get_text(theme));
    s_muted_color = lv_color_hex(theme_palette_get_text_muted(theme));

    display_manager_fill_screen(bg);
    s_root = gui_screen_create_root(NULL, "Radio Test", bg, LV_OPA_COVER);
    radio_test_view.root = s_root;

    /* Everything is sized from the live display so the same code serves
     * 240x320 portrait and 320x240 landscape. */
    lv_coord_t bottom_reserved = GUI_HOME_SAFE_H + gui_touch_bar_height();
    lv_coord_t w = lv_disp_get_hor_res(NULL);
    lv_coord_t h = lv_disp_get_ver_res(NULL) - GUI_STATUS_BAR_HEIGHT - bottom_reserved;
    if (h < 60) h = 60;

    lv_obj_t *box = lv_obj_create(s_root);
    lv_obj_remove_style_all(box);
    lv_obj_set_pos(box, 0, GUI_STATUS_BAR_HEIGHT);
    lv_obj_set_size(box, w, h);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);

    const lv_font_t *small = accessibility_get_font_small();
    lv_coord_t pad = 4;
    lv_coord_t btn_h = (h >= 240) ? 36 : 28;
    lv_coord_t rows_h = h - btn_h - 3 * pad;
    lv_coord_t row_h = rows_h / RADIO_TEST_COUNT;
    lv_coord_t line_h = lv_font_get_line_height(small);
    if (row_h < line_h) row_h = line_h;

    for (int i = 0; i < RADIO_TEST_COUNT; i++) {
        lv_obj_t *row = lv_label_create(box);
        lv_obj_set_style_text_font(row, small, 0);
        /* Tall rows (portrait) wrap onto extra lines, short rows end in dots. */
        lv_label_set_long_mode(row, (row_h >= 2 * line_h) ? LV_LABEL_LONG_WRAP : LV_LABEL_LONG_DOT);
        lv_obj_set_pos(row, pad, pad + i * row_h);
        lv_obj_set_size(row, w - 2 * pad, (row_h / line_h) * line_h);
        s_rows[i] = row;
        rt_view_set_row(i, "not run", NULL, s_muted_color);
    }

    s_detail = lv_label_create(box);
    lv_obj_set_style_text_font(s_detail, small, 0);
    lv_obj_set_style_text_color(s_detail, s_text_color, 0);
    lv_obj_set_style_bg_color(s_detail, bg, 0);
    lv_obj_set_style_bg_opa(s_detail, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_detail, pad, 0);
    lv_label_set_long_mode(s_detail, LV_LABEL_LONG_WRAP);
    lv_obj_set_pos(s_detail, 0, 0);
    lv_obj_set_size(s_detail, w, rows_h + pad);
    lv_label_set_text(s_detail, "");
    lv_obj_add_flag(s_detail, LV_OBJ_FLAG_HIDDEN);

    lv_color_t accent = lv_color_hex(theme_palette_get_accent(theme));
    lv_color_t on_accent = lv_color_hex(theme_palette_get_on_accent(theme));
    lv_color_t surface = lv_color_hex(theme_palette_get_surface(theme));
    lv_coord_t btn_w = (w - 3 * pad) / 2;
    lv_coord_t btn_y = h - btn_h - pad;
    s_run_btn = rt_view_button(box, s_running ? "Running" : "Run", pad, btn_y, btn_w, btn_h, accent, on_accent,
                               &s_run_label);
    s_back_btn = rt_view_button(box, "Back", 2 * pad + btn_w, btn_y, btn_w, btn_h, surface, s_text_color, NULL);

    s_results = calloc(RADIO_TEST_COUNT, sizeof(*s_results));
    s_done_mask = 0;
    s_shown_mask = 0;
    /* A worker left over from a previous visit still owns the radios. */
    s_was_running = s_running;
    s_timer = lv_timer_create(rt_view_timer_cb, 200, NULL);
}

void radio_test_view_destroy(void) {
    lvgl_timer_del_safe(&s_timer);

    /* A running worker keeps the buffer and frees it itself when it ends. */
    vTaskSuspendAll();
    radio_test_result_t *results = s_results;
    bool worker_owns = s_running;
    s_results = NULL;
    xTaskResumeAll();
    if (!worker_owns) free(results);

    if (s_root) {
        lv_obj_clean(s_root);
        lvgl_obj_del_safe(&s_root);
        radio_test_view.root = NULL;
    }
    for (int i = 0; i < RADIO_TEST_COUNT; i++) s_rows[i] = NULL;
    s_detail = NULL;
    s_run_btn = NULL;
    s_run_label = NULL;
    s_back_btn = NULL;
}

static void radio_test_view_get_callback(void **callback) {
    if (callback) *callback = (void *)rt_view_event_handler;
}

View radio_test_view = {
    .root = NULL,
    .create = radio_test_view_create,
    .destroy = radio_test_view_destroy,
    .input_callback = rt_view_event_handler,
    .name = "Radio Test",
    .get_hardwareinput_callback = radio_test_view_get_callback
};
