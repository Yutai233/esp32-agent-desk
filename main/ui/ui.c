#include "ui.h"
#include "audio/desk_audio.h"

#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "device.h"
#include "dsh_model.h"
#include "mock_source.h"
#include "sdkconfig.h"
#ifdef CONFIG_BUDDY_BRIDGE_RX_DIAGNOSTICS
#include "bridge_rx.h"
#endif
#include "pages/detail.h"
#include "pages/devices.h"
#include "pages/home.h"
#include "pages/settings.h"
#include "pages/standby.h"
#include "ui_clock.h"
#include "ui_nav.h"
#include "widgets/battery.h"
#include "widgets/git_push_card.h"
#include "widgets/header.h"
#include "widgets/primitives.h"

#define US_PER_SECOND INT64_C(1000000)
#define TICK_MS 50

static const char *TAG = "buddy_ui";

static struct {
    buddy_board_t *board;
    dsh_model_t model;
    pc_model_t pc;
    pc_history_t pc_history;
    headset_model_t headset;
    git_push_t git_push;
    int64_t git_rx_us;
    bool pc_hot_edge;
    buddy_ds_poll_fn real_source;
    bool has_bridge_clock;
    ds_validity_t last_validity;
    mock_source_t demo;
    bool ended_edge, failed_edge;
    lv_obj_t *pages[UI_PAGE_COUNT];
    ui_page_id_t page, requested;
    ui_settings_shortcut_t settings_shortcut;
    buddy_prefs_t prefs;
    bool rotation_boot_pending, first_frame_pending;
    uint32_t last_rotation_error_ms;
    bool rotation_error;
    buddy_power_t power;
    lv_point_t touch_origin;
    bool wake_requested, waiting;
    int64_t last_touch_us, standby_since_us, wait_since_us;
    ds_notice_t notice;
    int64_t notice_since_us;
} ui = {.page = UI_PAGE_HOME, .requested = UI_PAGE_HOME};

static bool page_has_ds_notice(ui_page_id_t page)
{
    return page == UI_PAGE_HOME || page == UI_PAGE_DETAIL;
}

static bool page_is_interactive(ui_page_id_t page)
{
    return page != UI_PAGE_STANDBY && page != UI_PAGE_OFF;
}

static void play_sound(buddy_sound_id_t sound)
{
    const uint8_t volume = ui.prefs.sound_volume[sound];
    if (volume) desk_audio_play(sound, volume);
}

void ui_click_feedback(void)
{
    if (page_is_interactive(ui.page) && !ui.wake_requested) play_sound(BUDDY_SOUND_TICK);
}

static void request_nav(lv_event_t *event)
{
    if (!page_is_interactive(ui.page) || ui.wake_requested) return;
    const ui_page_id_t target = (ui_page_id_t)(uintptr_t)lv_event_get_user_data(event);
    if (target != ui.requested) ui_click_feedback();
    ui.requested = target;
    ui.settings_shortcut = UI_SETTINGS_SHORTCUT_NONE;
}

static void request_settings(lv_event_t *event)
{
    if (!page_is_interactive(ui.page) || ui.wake_requested) return;
    const ui_settings_shortcut_t shortcut = (ui_settings_shortcut_t)(uintptr_t)lv_event_get_user_data(event);
    if (ui.requested != UI_PAGE_SETTINGS || ui.settings_shortcut != shortcut) ui_click_feedback();
    ui.requested = UI_PAGE_SETTINGS;
    ui.settings_shortcut = shortcut;
}

static void make_nav_button(lv_obj_t *obj, int hit_slop)
{
    lv_obj_set_clickable(obj, true);
    lv_obj_set_press_lock(obj, true);
    if (hit_slop) lv_obj_set_ext_click_area(obj, UI_PX(hit_slop));
}

void ui_nav_link(lv_obj_t *obj, ui_page_id_t target, int hit_slop)
{
    make_nav_button(obj, hit_slop);
    lv_obj_add_event_cb(obj, request_nav, LV_EVENT_SHORT_CLICKED, (void *)(uintptr_t)target);
}

void ui_nav_settings(lv_obj_t *obj, ui_settings_shortcut_t shortcut, int hit_slop)
{
    make_nav_button(obj, hit_slop);
    lv_obj_add_event_cb(obj, request_settings, LV_EVENT_SHORT_CLICKED, (void *)(uintptr_t)shortcut);
}

static void input_event(lv_event_t *event)
{
    lv_indev_t *indev = lv_event_get_target(event);
    switch (lv_event_get_code(event)) {
    case LV_EVENT_PRESSED:
        ui.last_touch_us = esp_timer_get_time();
        lv_indev_get_point(indev, &ui.touch_origin);
        if (!page_is_interactive(ui.page)) {
            ui.wake_requested = true;
            lv_indev_wait_release(indev);
        }
        break;
    case LV_EVENT_RELEASED:
        ui.last_touch_us = esp_timer_get_time();
        break;
    case LV_EVENT_LONG_PRESSED: {
        lv_obj_t *target = lv_event_get_param(event);
        if (ui.page == UI_PAGE_SETTINGS && target && lv_obj_check_type(target, &lv_slider_class)) break;
        lv_point_t point;
        lv_indev_get_point(indev, &point);
        if (page_is_interactive(ui.page) && ui.page != UI_PAGE_HOME &&
            abs(point.x - ui.touch_origin.x) <= UI_PX(10) && abs(point.y - ui.touch_origin.y) <= UI_PX(10)) {
            lv_indev_wait_release(indev);
            ui.requested = UI_PAGE_HOME;
            ui.settings_shortcut = UI_SETTINGS_SHORTCUT_NONE;
        }
        break;
    }
    case LV_EVENT_GESTURE: {
        const lv_dir_t dir = lv_indev_get_gesture_dir(indev);
        if (dir != LV_DIR_LEFT && dir != LV_DIR_RIGHT) break;
        if (ui_ds_header_tabs_contain(&ui.touch_origin)) break;
        if (ui.page == UI_PAGE_HOME && ui_home_pc_swipe(&ui.touch_origin, dir)) {
            lv_indev_wait_release(indev);
            break;
        }
        ui_page_id_t next = ui.page;
        switch (ui.page) {
        case UI_PAGE_HOME:
            if (dir == LV_DIR_LEFT) next = UI_PAGE_DETAIL;
            break;
        case UI_PAGE_DETAIL:
            next = dir == LV_DIR_LEFT ? UI_PAGE_DEVICES : UI_PAGE_HOME;
            break;
        case UI_PAGE_DEVICES:
            if (dir == LV_DIR_RIGHT) next = UI_PAGE_DETAIL;
            break;
        default:
            break;
        }
        if (next != ui.page) {
            if (ui.page == UI_PAGE_HOME) ui_home_cancel_touch();
            lv_indev_wait_release(indev);
            ui.requested = next;
        }
        break;
    }
    default:
        break;
    }
}

static void render(int64_t now, ds_validity_t validity)
{
    switch (ui.page) {
    case UI_PAGE_STANDBY: {
        int64_t seconds;
        struct tm time;
        const bool clock_ok = dsh_model_local_clock(&ui.model, now, &seconds) &&
                              ui_decode_local_seconds(seconds, &time);
        char clock[6];
        ui_format_clock(clock, clock_ok ? &time : NULL);
        const ui_standby_clock_mode_t mode = !ui.real_source ? UI_STANDBY_CLOCK_DEMO :
            !clock_ok ? UI_STANDBY_CLOCK_UNSET :
            ui.model.clock_estimated ? UI_STANDBY_CLOCK_ESTIMATED :
            ui.model.online && ui.has_bridge_clock ? UI_STANDBY_CLOCK_SYNCED : UI_STANDBY_CLOCK_HOLDOVER;
        ui_standby_update(clock, clock_ok ? &time : NULL, mode);
        break;
    }
    case UI_PAGE_HOME:
    case UI_PAGE_DETAIL: {
        const ui_ds_content_t content = ui_ds_content(validity, ui.model.state, ui.model.phase, ui.waiting,
            now - ui.wait_since_us, ui.notice, now - ui.notice_since_us);
        if (ui.page == UI_PAGE_HOME) {
            if (ui.ended_edge) ui_home_notice_edge(DS_NOTICE_DONE, now);
            if (ui.failed_edge) ui_home_notice_edge(DS_NOTICE_ERROR, now);
            ui_home_set_transport(ui.real_source ? buddy_connection_status(now).transport : BUDDY_TRANSPORT_OFFLINE);
            ui_home_update(&content, ui.power, validity, ui.model.state, ui.model.phase,
                           pc_model_read(&ui.pc, now), ui.pc.thermal, ui.pc_hot_edge, ui.headset.status,
                           &ui.model.metrics, ui.model.has_snapshot && validity != DS_FRESH, now);
        } else {
            ui_detail_update(&content, ui.power, &ui.model, validity);
        }
        break;
    }
    case UI_PAGE_DEVICES:
        ui_devices_update(ui.power, pc_model_read(&ui.pc, now), ui.pc.thermal,
                          &ui.pc_history, ui.headset.status, now);
        break;
    case UI_PAGE_SETTINGS:
        ui_settings_update(ui.prefs, ui.power, ui.board->rotation_degrees, now);
        break;
    case UI_PAGE_OFF:
    case UI_PAGE_COUNT:
        break;
    }
}

static void change_page(ui_page_id_t page, int64_t now, bool keep_notice)
{
    if (ui.page == page) return;
    ui_visible(ui.pages[ui.page], false);
    if (ui.page == UI_PAGE_HOME) ui_home_set_visible(false, now);
    else if (ui.page == UI_PAGE_DETAIL) ui_detail_leave();
    else if (ui.page == UI_PAGE_SETTINGS) ui_settings_leave();
    else if (ui.page == UI_PAGE_STANDBY) ui_standby_leave();
    if (!keep_notice) {
        ui.notice = DS_NOTICE_NONE;
        ui.ended_edge = ui.failed_edge = false;
    }
    const ui_page_id_t previous = ui.page;
    ui.page = page;
    if (page == UI_PAGE_HOME) ui_home_set_visible(true, now);
    ui_visible(ui.pages[ui.page], true);
    ui_ds_header_switch(previous, page);
}

static void warn_power(esp_err_t error, const char *op)
{
    if (error != ESP_OK) ESP_LOGE(TAG, "%s: %s", op, esp_err_to_name(error));
}

static void preview_light(uint8_t percent)
{
    warn_power(buddy_board_light(ui.board, percent), "set settings brightness");
}

static void save_prefs(buddy_prefs_t prefs)
{
    const bool active_light_changed = prefs.active_light != ui.prefs.active_light;
    if (!prefs.auto_rotate && ui.prefs.auto_rotate) {
        prefs.rotation_degrees = (uint16_t)ui.board->rotation_degrees;
        buddy_device_orientation_enable(false);
    }
    if (prefs.auto_rotate != ui.prefs.auto_rotate || prefs.rotation_degrees != ui.prefs.rotation_degrees) {
        ui.rotation_boot_pending = false;
        ui.rotation_error = false;
    }
    if (memcmp(prefs.home_cards, ui.prefs.home_cards, sizeof(prefs.home_cards)) != 0) {
        ui_home_set_cards(prefs.home_cards);
    }
    ui.prefs = prefs;
    if (active_light_changed && page_is_interactive(ui.page)) {
        warn_power(buddy_board_light(ui.board, prefs.active_light), "set active brightness");
    }
    buddy_device_save(prefs);
}

static bool poll_source(int64_t now, ds_input_t *input)
{
    return ui.real_source ? ui.real_source(input) : mock_source_poll(&ui.demo, now, input);
}

static ds_validity_t update_model(int64_t *tick_us, bool *bridge_wake)
{
    int64_t now = *tick_us;
    const bool was_active = page_has_ds_notice(ui.page) && ui.requested == ui.page && !ui.wake_requested;
    const bool can_bridge_wake = ui.real_source && !page_is_interactive(ui.page);
    const bool was_idle_at_home = ui.page == UI_PAGE_HOME && ui.requested == ui.page && !ui.wake_requested &&
        dsh_model_validity(&ui.model, now) == DS_FRESH && ui.model.state == DS_IDLE;
    *bridge_wake = false;
    if (ui.notice != DS_NOTICE_NONE && now - ui.notice_since_us >= 3 * US_PER_SECOND) ui.notice = DS_NOTICE_NONE;
    ds_input_t input;
    bool reset = false, cache_changed = false, new_host_time = false;
    /* Consume arrivals in FIFO order; render the final state once on this task. */
    for (unsigned i = 0; i < 8 && poll_source(now, &input); ++i) {
        if (input.rx_us > now) now = esp_timer_get_time();
        if (input.kind == DS_FRAME_APPROVAL) {
            /* A live cue, never a status snapshot or a reconnect replay. */
            if (now - input.rx_us < 500000) play_sound(BUDDY_SOUND_APPROVAL);
            continue;
        }
        if (input.kind == DS_FRAME_PC) {
            pc_model_ingest(&ui.pc, &input.pc, input.rx_us);
            pc_history_ingest(&ui.pc_history, &input.pc, input.rx_us);
            continue;
        }
        if (input.kind == DS_FRAME_HEADSET) {
            headset_model_ingest(&ui.headset, &input.headset, input.rx_us);
            continue;
        }
        if (input.kind == DS_FRAME_GIT_PUSH) {
            ui.git_push = input.git_push;
            ui.git_rx_us = input.rx_us;
            continue;
        }
        const ds_model_events_t events = dsh_model_ingest(&ui.model, &input);
        if (events.accepted) {
            new_host_time |= input.has_host_time;
            cache_changed |= input.has_host_time || input.kind == DS_FRAME_STATE;
        }
        if (events.reset) {
            reset = true;
            *bridge_wake = false;
            ui.notice = DS_NOTICE_NONE;
            ui.ended_edge = ui.failed_edge = false;
        }
        if (now - input.rx_us >= 3 * US_PER_SECOND) continue;
        if (events.ended && ui.real_source) play_sound(BUDDY_SOUND_FINISHED);
        if (can_bridge_wake && (events.status_changed || events.ended)) *bridge_wake = true;
        if (!was_active && !*bridge_wake) continue;
        if (ui.page == UI_PAGE_HOME || *bridge_wake) {
            ui.ended_edge |= events.ended;
            ui.failed_edge |= events.failed;
        }
        if (events.notice != DS_NOTICE_NONE && events.notice >= ui.notice) {
            ui.notice_since_us = now;
            ui.notice = events.notice;
        }
    }
    if (!ui.real_source && (!ui.pc.readings.valid || now - ui.pc.last_us[PC_TEMP] >= 2 * US_PER_SECOND)) {
        const pc_update_t demo = {.fields = 7, .valid = 7, .value = {[PC_TEMP] = 78, [PC_CPU] = 24, [PC_RAM] = 61}};
        pc_model_ingest(&ui.pc, &demo, now);
        pc_history_ingest(&ui.pc_history, &demo, now);
    }
    headset_model_tick(&ui.headset, now);
    dsh_model_tick(&ui.model, now);
    const ds_validity_t validity = dsh_model_validity(&ui.model, now);
    const bool hot_edge = pc_model_tick(&ui.pc, now);
    ui.pc_hot_edge = hot_edge && was_idle_at_home && !reset &&
        validity == DS_FRESH && ui.model.state == DS_IDLE;
    if (ui.real_source) {
        const bool checkpoint = (ui.last_validity == DS_FRESH && validity != DS_FRESH) ||
                                (ui.last_validity != DS_OFFLINE && validity == DS_OFFLINE);
        ui.has_bridge_clock = (ui.has_bridge_clock || new_host_time) && ui.model.online &&
                              now - ui.model.clock_rx_us < DSH_LINK_TTL_US;
        if (cache_changed || checkpoint) buddy_device_dsh_cache_update(&ui.model, new_host_time, checkpoint);
        ui.last_validity = validity;
    }
    if (validity != DS_FRESH) {
        *bridge_wake = false;
        ui.notice = DS_NOTICE_NONE;
        ui.ended_edge = ui.failed_edge = false;
    }
    if (reset && ui.page == UI_PAGE_HOME) {
        ui_home_set_visible(false, now);
        ui_home_set_visible(true, now);
    }
    const bool waiting = validity == DS_FRESH && ui.model.state == DS_WAITING;
    if (waiting && (!ui.waiting || reset)) ui.wait_since_us = now;
    ui.waiting = waiting;
    *tick_us = now;
    return validity;
}

static void wake_home(int64_t now, ds_validity_t validity, bool bridge_wake)
{
    const bool off = ui.page == UI_PAGE_OFF;
    ui.wake_requested = false;
    ui.settings_shortcut = UI_SETTINGS_SHORTCUT_NONE;
    ui.requested = UI_PAGE_HOME;
    ui.last_touch_us = now;
    warn_power(buddy_board_light(ui.board, 0), "wake blanking");
    change_page(UI_PAGE_HOME, now, bridge_wake);
    render(now, validity);
    lv_refr_now(ui.board->display);
    if (off) warn_power(buddy_board_screen(ui.board, true), "display on");
    warn_power(buddy_board_light(ui.board, ui.prefs.active_light), "restore brightness");
    ESP_LOGI(TAG, "wake: home, %s", bridge_wake ? "bridge status changed" : "first press consumed");
}

static void update_display_state(int64_t now)
{
    if (page_is_interactive(ui.page)) {
        if (ui.requested != ui.page) change_page(ui.requested, now, false);
        if (ui.page == UI_PAGE_SETTINGS) {
            switch (ui.settings_shortcut) {
            case UI_SETTINGS_SHORTCUT_POWER: ui_settings_show_power(); break;
            case UI_SETTINGS_SHORTCUT_CONNECTION: ui_settings_show_connection(); break;
            case UI_SETTINGS_SHORTCUT_NONE: break;
            }
        }
        ui.settings_shortcut = UI_SETTINGS_SHORTCUT_NONE;
        if (lv_indev_get_state(ui.board->touch) == LV_INDEV_STATE_PRESSED) ui.last_touch_us = now;
        if (now - ui.last_touch_us >= ui.prefs.idle_seconds * US_PER_SECOND) {
            change_page(UI_PAGE_STANDBY, now, false);
            ui.standby_since_us = now;
            warn_power(buddy_board_light(ui.board, ui.prefs.standby_light), "standby brightness");
            ESP_LOGI(TAG, "standby: %u%%", (unsigned)ui.prefs.standby_light);
        }
    } else if (ui.page == UI_PAGE_STANDBY && now - ui.standby_since_us >= ui.prefs.off_seconds * US_PER_SECOND &&
               lv_indev_get_state(ui.board->touch) != LV_INDEV_STATE_PRESSED) {
        change_page(UI_PAGE_OFF, now, false);
        warn_power(buddy_board_light(ui.board, 0), "brightness zero");
        lv_refr_now(ui.board->display);
        warn_power(buddy_board_screen(ui.board, false), "display off");
        ESP_LOGI(TAG, "display off; touch remains on");
    }
}

#ifdef CONFIG_BUDDY_BRIDGE_RX_DIAGNOSTICS
static void trace_view(int64_t now, ds_validity_t validity)
{
    static bool seen;
    static bridge_view_trace_t previous;
    const whale_anim_id_t animation = ui_home_animation();
    const bridge_view_trace_t current = {
        .at_us = now, .validity = validity, .state = ui.model.state, .phase = ui.model.phase,
        .clip = animation == WHALE_ANIM_COUNT ? -1 : (int)animation, .done_counter = ui.model.done_counter,
    };
    if (seen && current.validity == previous.validity && current.state == previous.state &&
        current.phase == previous.phase && current.clip == previous.clip &&
        current.done_counter == previous.done_counter) return;
    bridge_rx_trace_view(&current);
    previous = current;
    seen = true;
}
#endif

static void update_orientation(int64_t now)
{
    const bool screen_on = ui.page != UI_PAGE_OFF;
    buddy_device_orientation_enable(screen_on && ui.prefs.auto_rotate);
    if (!screen_on) return;

    uint16_t degrees = ui.prefs.rotation_degrees;
    if (ui.prefs.auto_rotate && !ui.rotation_boot_pending && !buddy_device_orientation_angle(&degrees)) return;
    if (degrees == ui.board->rotation_degrees) {
        ui.rotation_boot_pending = false;
        ui.rotation_error = false;
        return;
    }

    const uint32_t now_ms = (uint32_t)(now / 1000);
    if (ui.rotation_error && now_ms - ui.last_rotation_error_ms < 1000) return;
    const esp_err_t err = buddy_board_set_rotation(ui.board, degrees);
    if (err == ESP_ERR_INVALID_STATE) return; /* An active/pending touch owns this frame. */
    if (err != ESP_OK) {
        ui.rotation_error = true;
        ui.last_rotation_error_ms = now_ms;
        ESP_LOGW(TAG, "rotate to %u: %s", (unsigned)degrees, esp_err_to_name(err));
        return;
    }
    ui.rotation_boot_pending = false;
    ui.rotation_error = false;
}

static void update_ui(lv_timer_t *timer)
{
    (void)timer;
    int64_t now = esp_timer_get_time();
    ui.power = buddy_device_power();
    ui_battery_track_power(ui.power);
    bool bridge_wake;
    const ds_validity_t validity = update_model(&now, &bridge_wake);
    const bool was_home = ui.page == UI_PAGE_HOME;
    const git_push_t git = ui.git_push.state != GIT_PUSH_DISABLED && now - ui.git_rx_us > GIT_PUSH_TTL_US
        ? (git_push_t){.state = GIT_PUSH_UNKNOWN} : ui.git_push;
    if (ui.wake_requested || bridge_wake) {
        ui_home_git_update(&git, false, now);
        wake_home(now, validity, bridge_wake);
        update_orientation(now);
    } else {
        update_display_state(now);
        ui_home_git_update(&git, was_home && ui.page == UI_PAGE_HOME, now);
        update_orientation(now);
        render(now, validity);
    }
    if (ui.first_frame_pending) {
        ui.first_frame_pending = false;
        lv_refr_now(ui.board->display);
        warn_power(buddy_board_light(ui.board, ui.prefs.active_light), "initial active brightness");
    }
    /* Notice text may linger, but animation edges are consumed by one render. */
    ui.ended_edge = ui.failed_edge = false;
#ifdef CONFIG_BUDDY_BRIDGE_RX_DIAGNOSTICS
    if (ui.real_source) trace_view(now, validity);
#endif
}

void buddy_ui_start(buddy_board_t *board, buddy_ds_poll_fn real_source)
{
    ui.board = board;
    ui.real_source = real_source;
    const bool demo = real_source == NULL;
    ui.prefs = buddy_device_prefs();
    ui.rotation_boot_pending = true;
    lv_obj_t *screen = lv_display_get_screen_active(board->display);
    lv_obj_remove_style_all(screen);
    lv_obj_set_scrollable(screen, false);
    for (int i = 0; i < UI_PAGE_COUNT; ++i) {
        const uint32_t background = i == UI_PAGE_OFF ? Color_OFF :
                                    i == UI_PAGE_STANDBY ? Color_STANDBY_BG : Color_BG;
        ui.pages[i] = ui_rect(screen, 0, 0, 240, 240, background);
        /* A dedicated target is always available, even in blank display-off mode. */
        lv_obj_set_clickable(ui.pages[i], true);
        ui_visible(ui.pages[i], i == UI_PAGE_HOME);
    }
    ui_home_create(ui.pages[UI_PAGE_HOME], demo);
    ui_home_set_cards(ui.prefs.home_cards);
    ui_detail_create(ui.pages[UI_PAGE_DETAIL], demo);
    ui_devices_create(ui.pages[UI_PAGE_DEVICES], demo);
    ui_settings_create(ui.pages[UI_PAGE_SETTINGS], save_prefs, preview_light, demo);
    ui_standby_create(ui.pages[UI_PAGE_STANDBY]);
    lv_indev_set_long_press_time(board->touch, 1000);
    lv_indev_add_event_cb(board->touch, input_event, LV_EVENT_ALL, NULL);
    ui.last_touch_us = esp_timer_get_time();
    dsh_model_init(&ui.model);
    ui.pc = (pc_model_t){0};
    ui.pc_history = (pc_history_t){0};
    headset_model_init(&ui.headset);
    ui.git_push = (git_push_t){0};
    ui.git_rx_us = 0;
    if (demo) mock_source_init(&ui.demo, ui.last_touch_us);
    else buddy_device_dsh_cache_restore(&ui.model, ui.last_touch_us);
    /* The adapter owns all rendering, including first paint. In particular,
     * app_main must not run LVGL's drawing stack while holding the adapter lock. */
    ui.first_frame_pending = true;
    lv_timer_t *timer = lv_timer_create(update_ui, TICK_MS, NULL);
    if (timer) lv_timer_ready(timer);
    else ESP_LOGE(TAG, "could not create UI timer");
}
