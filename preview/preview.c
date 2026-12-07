#include "ui.h"
#include "bridge_connection.h"
#include "device.h"
#include "sdkconfig.h"

#include <SDL2/SDL.h>
#include <stdio.h>
#include <string.h>

#define SIDE 480
#define TITLE "ESP32 Agent Desk - LVGL Preview"

static lv_obj_t *shade;
static unsigned light = 100;
static bool panel_on = true;
static buddy_prefs_t prefs;
static unsigned prefs_saves;

/* Desktop-only sample; do not access a PMIC, radio, or NVS. */
buddy_connection_status_t buddy_connection_status(int64_t now_us)
{
    (void)now_us;
    return (buddy_connection_status_t){0};
}

bool buddy_connection_request(buddy_connection_action_t action)
{
    (void)action;
    return false;
}

buddy_power_t buddy_device_power(void) { return buddy_power_decode(0x28, 0x20, 78); }
firmware_identity_t buddy_device_firmware_identity(void) { return (firmware_identity_t){0}; }
buddy_prefs_t buddy_device_prefs(void) { return prefs; }
void buddy_device_save(buddy_prefs_t value)
{
    prefs = value;
    ++prefs_saves;
}

/* SDL previews the controls; it has no physical IMU or panel axis mapping. */
void buddy_device_orientation_enable(bool enabled) { (void)enabled; }
bool buddy_device_orientation_angle(uint16_t *degrees) { (void)degrees; return false; }
void buddy_device_dsh_cache_restore(dsh_model_t *model, int64_t now_us)
{
    (void)model; (void)now_us;
}
void buddy_device_dsh_cache_update(const dsh_model_t *model, bool new_host_time, bool final_checkpoint)
{
    (void)model; (void)new_host_time; (void)final_checkpoint;
}

esp_err_t buddy_board_set_rotation(buddy_board_t *board, unsigned degrees)
{
    if (lv_indev_get_state(board->touch) == LV_INDEV_STATE_PRESSED) return ESP_ERR_INVALID_STATE;
    board->rotation_degrees = degrees;
    return ESP_OK;
}

int64_t esp_timer_get_time(void)
{
    return (int64_t)SDL_GetTicks64() * 1000;
}

/* Approximate panel power on the desktop; the input device remains live. */
static void apply_panel(const buddy_board_t *board)
{
    const unsigned level = panel_on ? light : 0;
    lv_obj_set_style_bg_opa(shade, (100 - level) * LV_OPA_COVER / 100, 0);
    lv_obj_set_hidden(shade, level == 100);
    char title[96];
    if (panel_on) snprintf(title, sizeof(title), TITLE " [Brightness: %u%%]", light);
    else snprintf(title, sizeof(title), TITLE " [Display off - click to wake]");
    lv_sdl_window_set_title(board->display, title);
}

esp_err_t buddy_board_light(buddy_board_t *board, unsigned percent)
{
    light = percent > 100 ? 100 : percent;
    apply_panel(board);
    return ESP_OK;
}

esp_err_t buddy_board_screen(buddy_board_t *board, bool on)
{
    panel_on = on;
    apply_panel(board);
    return ESP_OK;
}

static void run_for(uint32_t ms)
{
    const uint64_t end = SDL_GetTicks64() + ms;
    while (lv_is_initialized() && lv_display_get_next(NULL) && SDL_GetTicks64() < end) {
        lv_timer_handler();
        SDL_Delay(5);
    }
}

#define TEST_MOUSE_ID UINT32_C(0x42445559)

static int SDLCALL test_event_filter(void *unused, SDL_Event *event)
{
    (void)unused;
    switch (event->type) {
    case SDL_MOUSEMOTION: return event->motion.which == TEST_MOUSE_ID;
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP: return event->button.which == TEST_MOUSE_ID;
    case SDL_FINGERDOWN:
    case SDL_FINGERUP:
    case SDL_FINGERMOTION: return 0;
    case SDL_WINDOWEVENT: return 0;
    default: return 1;
    }
}

/* Exercise the actual SDL mouse -> LVGL -> firmware UI path. */
static bool send_mouse(uint32_t window, uint32_t kind, int x, int y)
{
    SDL_Event event = {0};
    if (kind == SDL_MOUSEMOTION) {
        event.motion.type = kind;
        event.motion.windowID = window;
        event.motion.which = TEST_MOUSE_ID;
        event.motion.state = SDL_BUTTON_LMASK;
        event.motion.x = x;
        event.motion.y = y;
    } else {
        event.button.type = kind;
        event.button.windowID = window;
        event.button.which = TEST_MOUSE_ID;
        event.button.button = SDL_BUTTON_LEFT;
        event.button.state = kind == SDL_MOUSEBUTTONDOWN ? SDL_PRESSED : SDL_RELEASED;
        event.button.x = x;
        event.button.y = y;
    }
    return SDL_PushEvent(&event) == 1;
}

/* Assert what the user can see after SDL input, not the page creation order. */
static bool has_visible_text(lv_obj_t *obj, const char *text)
{
    if (!lv_obj_is_visible(obj)) return false;
    if (lv_obj_check_type(obj, &lv_label_class) && strcmp(lv_label_get_text(obj), text) == 0) return true;
    const uint32_t count = lv_obj_get_child_count(obj);
    for (uint32_t i = 0; i < count; ++i) {
        if (has_visible_text(lv_obj_get_child(obj, i), text)) return true;
    }
    return false;
}

static bool expect_text(const buddy_board_t *board, const char *text)
{
    if (has_visible_text(lv_display_get_screen_active(board->display), text)) return true;
    fprintf(stderr, "Expected visible text: %s\n", text);
    return false;
}

static bool click_expect(const buddy_board_t *board, uint32_t window, int x, int y, const char *text)
{
    if (!send_mouse(window, SDL_MOUSEBUTTONDOWN, x, y)) return false;
    run_for(100);
    if (!send_mouse(window, SDL_MOUSEBUTTONUP, x, y)) return false;
    run_for(150);
    if (expect_text(board, text)) return true;
    fprintf(stderr, "Unexpected UI after click at (%d,%d)\n", x, y);
    return false;
}

static bool drag(uint32_t window, int x1, int y1, int x2, int y2)
{
    if (!send_mouse(window, SDL_MOUSEBUTTONDOWN, x1, y1)) return false;
    run_for(80);
    for (int i = 1; i <= 3; ++i) {
        if (!send_mouse(window, SDL_MOUSEMOTION,
                        x1 + (x2 - x1) * i / 3, y1 + (y2 - y1) * i / 3)) return false;
        run_for(65);
    }
    if (!send_mouse(window, SDL_MOUSEBUTTONUP, x2, y2)) return false;
    run_for(350);
    return true;
}

static bool swipe_vertical(uint32_t window, int x, int start_y, int end_y)
{
    return drag(window, x, start_y, x, end_y);
}

static bool expect_prefs(unsigned saves, unsigned light_pct, unsigned idle_seconds, unsigned off_seconds)
{
    if (prefs_saves == saves && prefs.standby_light == light_pct &&
        prefs.idle_seconds == idle_seconds && prefs.off_seconds == off_seconds) return true;
    fprintf(stderr, "Expected %u saves and prefs %u%%/%us/%us; got %u saves and %u%%/%us/%us\n",
            saves, light_pct, idle_seconds, off_seconds, prefs_saves, (unsigned)prefs.standby_light,
            (unsigned)prefs.idle_seconds, (unsigned)prefs.off_seconds);
    return false;
}

static bool test_settings_sliders(const buddy_board_t *board, uint32_t window)
{
#ifdef CONFIG_BUDDY_QUICK_SLEEP
    const unsigned idle_min = 5, off_min = 10;
    const char *idle_min_text = "5 秒", *off_min_text = "10 秒";
    const char *idle_default_text = "5 秒", *off_default_text = "10 秒";
#else
    const unsigned idle_min = 30, off_min = 60;
    const char *idle_min_text = "30 秒", *off_min_text = "1 分钟";
    const char *idle_default_text = "90 秒", *off_default_text = "5 分钟";
#endif
    enum { LEFT_X = 44, CENTER_X = 240, RIGHT_X = 434, ACTIVE_Y = 218, LIGHT_Y = 292, IDLE_Y = 366, OFF_Y = 440 };
    const buddy_prefs_t defaults = buddy_prefs_default();
    const unsigned saves = prefs_saves;
    if (has_visible_text(lv_screen_active(), "恢复默认") ||
        !click_expect(board, window, 260, ACTIVE_Y, "60%") || light != 60 || prefs.active_light != 60 ||
        !expect_prefs(saves + 1, 20, defaults.idle_seconds, defaults.off_seconds) ||
        !click_expect(board, window, CENTER_X, LIGHT_Y, "30%") ||
        !expect_prefs(saves + 2, 30, defaults.idle_seconds, defaults.off_seconds)) return false;

    /* Hold past the global back gesture's threshold, then move through two detents. */
    if (!send_mouse(window, SDL_MOUSEBUTTONDOWN, CENTER_X, LIGHT_Y)) return false;
    run_for(1250);
    if (!expect_text(board, "待机亮度") || !send_mouse(window, SDL_MOUSEMOTION, 338, LIGHT_Y)) return false;
    run_for(100);
    if (!expect_text(board, "40%") || light != 40 ||
        !expect_prefs(saves + 2, 30, defaults.idle_seconds, defaults.off_seconds) ||
        !send_mouse(window, SDL_MOUSEMOTION, RIGHT_X, LIGHT_Y)) return false;
    run_for(100);
    if (!expect_text(board, "50%") || light != 50 ||
        !expect_prefs(saves + 2, 30, defaults.idle_seconds, defaults.off_seconds) ||
        !send_mouse(window, SDL_MOUSEBUTTONUP, RIGHT_X, LIGHT_Y)) return false;
    run_for(150);

    return light == 60 && expect_prefs(saves + 3, 50, defaults.idle_seconds, defaults.off_seconds) &&
           click_expect(board, window, RIGHT_X, IDLE_Y, "2 分钟") &&
           expect_prefs(saves + 4, 50, 120, defaults.off_seconds) &&
           click_expect(board, window, LEFT_X, IDLE_Y, idle_min_text) &&
           expect_prefs(saves + 5, 50, idle_min, defaults.off_seconds) &&
           click_expect(board, window, RIGHT_X, OFF_Y, "10 分钟") &&
           expect_prefs(saves + 6, 50, idle_min, 600) &&
           click_expect(board, window, LEFT_X, OFF_Y, off_min_text) &&
           expect_prefs(saves + 7, 50, idle_min, off_min) &&
           swipe_vertical(window, LEFT_X, OFF_Y, 200) && expect_text(board, "恢复默认") &&
           expect_prefs(saves + 7, 50, idle_min, off_min) &&
           click_expect(board, window, 228, 430, off_default_text) &&
           expect_prefs(saves + 8, defaults.standby_light, defaults.idle_seconds, defaults.off_seconds) &&
           prefs.active_light == 100 && light == 100 &&
           swipe_vertical(window, 170, 195, 425) && expect_text(board, "屏幕亮度") &&
           expect_text(board, idle_default_text);
}

static bool self_test(const buddy_board_t *board)
{
    const uint32_t window = SDL_GetWindowID(lv_sdl_window_get_window(board->display));
    run_for(100);
    if (!send_mouse(window, SDL_MOUSEBUTTONDOWN, 240, 180)) return false;
    run_for(100);
    if (lv_indev_get_state(board->touch) != LV_INDEV_STATE_PRESSED) {
        fputs("SDL press was not read by LVGL\n", stderr);
        return false;
    }
    if (!send_mouse(window, SDL_MOUSEBUTTONUP, 240, 180)) return false;
    run_for(150);
    if (!expect_text(board, "Agent状态") || !click_expect(board, window, 124, 328, "当前任务")) return false;
    /* Long-press on a known clickable target; releasing must not click it. */
    if (!send_mouse(window, SDL_MOUSEBUTTONDOWN, 42, 36)) return false;
    const char *home = "Agent状态";
    const uint64_t deadline = SDL_GetTicks64() + 2300;
    bool returned;
    do {
        run_for(20);
        if (!lv_is_initialized() || !lv_display_get_next(NULL)) return false;
        returned = has_visible_text(lv_display_get_screen_active(board->display), home);
    } while (!returned && SDL_GetTicks64() < deadline);
    if (!returned) fputs("Stationary SDL long-press did not return home\n", stderr);
    if (!send_mouse(window, SDL_MOUSEBUTTONUP, 42, 36)) return false;
    run_for(120);
    return returned && expect_text(board, home) &&
           drag(window, 330, 36, 128, 36) && expect_text(board, home) &&
           click_expect(board, window, 310, 36, "GPU 温度") &&
           drag(window, 220, 418, 220, 212) && expect_text(board, "蓝牙耳机") &&
           drag(window, 155, 36, 345, 36) && expect_text(board, "蓝牙耳机") &&
           drag(window, 140, 230, 380, 230) && expect_text(board, "当前任务") &&
           drag(window, 380, 230, 140, 230) && expect_text(board, "蓝牙耳机") &&
           click_expect(board, window, 216, 36, "当前任务") &&
           click_expect(board, window, 42, 36, home) &&
           click_expect(board, window, 42, 36, "屏幕亮度") &&
           test_settings_sliders(board, window) &&
           click_expect(board, window, 224, 114, "2.16 AMOLED") &&
           click_expect(board, window, 386, 36, "AXP2101") &&
           expect_text(board, "78%") &&
           click_expect(board, window, 42, 36, home) &&
           click_expect(board, window, 386, 36, "AXP2101") &&
           click_expect(board, window, 42, 36, home);
}

int main(int argc, char **argv)
{
    const bool test = argc == 2 && strcmp(argv[1], "--self-test") == 0;
    /* We supply main() rather than SDL2main. */
    SDL_SetMainReady();
    lv_init();
    buddy_board_t board = {.display = lv_sdl_window_create(SIDE, SIDE)};
    if (!board.display) {
        fprintf(stderr, "Could not open SDL preview: %s\n", SDL_GetError());
        return 1;
    }
    lv_sdl_window_set_title(board.display, TITLE);
    lv_sdl_window_set_resizeable(board.display, false);
    board.touch = lv_sdl_mouse_create();
    if (!board.touch) return 1;
    lv_indev_set_display(board.touch, board.display);
    /* Poll while held still, just as the touch controller does on the board. */
    lv_indev_set_mode(board.touch, LV_INDEV_MODE_TIMER);
    shade = lv_obj_create(lv_display_get_layer_top(board.display));
    lv_obj_remove_style_all(shade);
    lv_obj_set_size(shade, SIDE, SIDE);
    lv_obj_set_clickable(shade, false);
    lv_obj_set_scrollable(shade, false);
    lv_obj_set_style_bg_color(shade, lv_color_black(), 0);
    apply_panel(&board);
    prefs = buddy_prefs_default();
    buddy_ui_start(&board, NULL);
    int status = 0;
    if (test) {
        SDL_SetEventFilter(test_event_filter, NULL);
        const bool rgb565 = lv_display_get_color_format(board.display) == LV_COLOR_FORMAT_RGB565;
        if (!rgb565) fputs("Expected RGB565 display format\n", stderr);
        const bool ok = rgb565 && self_test(&board);
        SDL_SetEventFilter(NULL, NULL);
        puts(ok ? "SDL RGB565, DS navigation/long-press, settings and power: PASS" : "SDL interaction: FAIL");
        status = !ok;
    } else {
        while (lv_is_initialized() && lv_display_get_next(NULL)) run_for(100);
    }
    if (lv_is_initialized()) lv_deinit();
    lv_sdl_quit();
    return status;
}
