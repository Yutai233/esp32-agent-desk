#include "ui.h"
#include "audio/desk_audio.h"

#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "device.h"
#include "dsh_model.h"
#include "wooden_fish_counter.h"
#include "mock_source.h"
#include "sdkconfig.h"
#ifdef CONFIG_BUDDY_BRIDGE_RX_DIAGNOSTICS
#include "bridge_rx.h"
#endif
#include "pages/detail.h"
#include "pages/devices.h"
#include "pages/firmware.h"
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
    wooden_fish_counter_t wooden_fish;
    int64_t wooden_fish_next_tick_us;
    git_push_t git_push;
    int64_t git_rx_us;
    air_quality_t air_quality;
    int64_t air_rx_us;
    firmware_identity_t firmware_identity;
    firmware_build_t firmware_build;
    int64_t firmware_rx_us;
    bool firmware_seen;
    firmware_release_t release;
    int64_t release_rx_us;
    bool release_seen;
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
    lv_obj_t *firmware_panel, *firmware_shade;
    int32_t firmware_exposure;
    bool firmware_track, firmware_drag, firmware_block_click;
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

static int64_t wooden_fish_local_time(int64_t now_us)
{
    int64_t local_s;
    return !ui.model.clock_estimated && dsh_model_local_clock(&ui.model, now_us, &local_s)
        ? local_s : WOODEN_FISH_CLOCK_UNSET;
}

static bool wooden_fish_interactive(void)
{
    return ui.page == UI_PAGE_HOME && ui.requested == UI_PAGE_HOME && !ui.wake_requested &&
           !ui.firmware_exposure && !ui.firmware_drag;
}

static void knock_wooden_fish(void)
{
    if (!wooden_fish_interactive() || ui.firmware_block_click) return;
    const int64_t now_us = esp_timer_get_time();
    const uint32_t count = wooden_fish_counter_knock(&ui.wooden_fish, now_us, wooden_fish_local_time(now_us));
    ui_home_wooden_fish_knock(count, now_us);
    ui_click_feedback();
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

enum {
    FIRMWARE_DRAG_START = UI_PX(12),
    FIRMWARE_DRAG_COMMIT = UI_PX(36),
    FIRMWARE_SNAP_MS = 120,
    FIRMWARE_DIM_OPA = 110, /* 43% black in the approved preview. */
};

static void firmware_expose(void *root, int32_t exposure)
{
    const int32_t width = UI_PX(UI_FIRMWARE_WIDTH);
    ui.firmware_exposure = exposure;
    lv_obj_set_x(ui.firmware_panel, exposure - width);
    ui_visible(root, exposure > 0);
}

static void firmware_snap_finished(lv_anim_t *anim)
{
    (void)anim;
    ui_visible(ui.firmware_shade, ui.firmware_exposure == UI_PX(UI_FIRMWARE_WIDTH));
}

static void firmware_snap(bool open, bool animate)
{
    lv_obj_t *root = ui.pages[UI_PAGE_FIRMWARE];
    const int32_t target = open ? UI_PX(UI_FIRMWARE_WIDTH) : 0;
    lv_anim_delete(root, firmware_expose);
    if (animate && ui.firmware_exposure != target) {
        ui_visible(ui.firmware_shade, false);
        lv_anim_t anim;
        lv_anim_init(&anim);
        lv_anim_set_var(&anim, root);
        lv_anim_set_exec_cb(&anim, firmware_expose);
        lv_anim_set_values(&anim, ui.firmware_exposure, target);
        lv_anim_set_duration(&anim, FIRMWARE_SNAP_MS);
        lv_anim_set_path_cb(&anim, lv_anim_path_ease_out);
        lv_anim_set_completed_cb(&anim, firmware_snap_finished);
        if (lv_anim_start(&anim)) return;
    }
    firmware_expose(root, target);
    ui_visible(ui.firmware_shade, open);
}

static void firmware_drag_update(lv_indev_t *indev, bool released)
{
    if (!ui.firmware_track || ui.requested != ui.page) return;
    lv_point_t point;
    lv_indev_get_point(indev, &point);
    const bool opening = ui.page == UI_PAGE_HOME;
    const int32_t dx = point.x - ui.touch_origin.x;
    const int32_t distance = opening ? dx : -dx;
    const int32_t dy = abs(point.y - ui.touch_origin.y);
    const int32_t horizontal = abs(dx);
    if (!ui.firmware_drag && opening && horizontal >= FIRMWARE_DRAG_START && 2 * horizontal >= 3 * dy &&
        ui_home_card_swipe(&ui.touch_origin, dx > 0 ? LV_DIR_RIGHT : LV_DIR_LEFT)) {
        /* Honor a paged card even when motion was too slow for LVGL's gesture. */
        ui.firmware_block_click = true;
        ui.firmware_track = false;
        if (!released) lv_indev_wait_release(indev);
        return;
    }
    if (!ui.firmware_drag && distance >= FIRMWARE_DRAG_START && 2 * distance >= 3 * dy) {
        ui.firmware_block_click = true;
        if (opening) {
            ui_home_cancel_touch();
            ui_firmware_select_online();
        }
        lv_anim_delete(ui.pages[UI_PAGE_FIRMWARE], firmware_expose);
        // No alpha blending or shade invalidation while the panel follows the finger.
        ui_visible(ui.firmware_shade, false);
        ui.firmware_drag = true;
    }
    if (ui.firmware_drag) {
        const int32_t width = UI_PX(UI_FIRMWARE_WIDTH);
        const int32_t exposure = LV_CLAMP(0, opening ? distance : width - distance, width);
        if (exposure != ui.firmware_exposure) firmware_expose(ui.pages[UI_PAGE_FIRMWARE], exposure);
    }
    if (!released) return;
    ui.firmware_track = false;
    if (!ui.firmware_drag) return;
    ui.firmware_drag = false;
    if (distance >= FIRMWARE_DRAG_COMMIT && 2 * distance >= 3 * dy) {
        ui.requested = opening ? UI_PAGE_FIRMWARE : UI_PAGE_HOME;
        ui.settings_shortcut = UI_SETTINGS_SHORTCUT_NONE;
    } else {
        firmware_snap(!opening, true);
    }
}

static void request_firmware_close(lv_event_t *event)
{
    lv_indev_t *indev = lv_event_get_indev(event);
    if (ui.page != UI_PAGE_FIRMWARE || !indev) return;
    lv_point_t point;
    lv_indev_get_point(indev, &point);
    if (abs(point.x - ui.touch_origin.x) > UI_PX(8) || abs(point.y - ui.touch_origin.y) > UI_PX(8)) return;
    ui_click_feedback();
    ui.requested = UI_PAGE_HOME;
}

static void input_event(lv_event_t *event)
{
    lv_indev_t *indev = lv_event_get_target(event);
    switch (lv_event_get_code(event)) {
    case LV_EVENT_PRESSED:
        ui.last_touch_us = esp_timer_get_time();
        lv_indev_get_point(indev, &ui.touch_origin);
        ui.firmware_block_click = false;
        ui.firmware_track = ui.requested == ui.page &&
            ((ui.page == UI_PAGE_FIRMWARE && ui.firmware_exposure == UI_PX(UI_FIRMWARE_WIDTH)) ||
             (ui.page == UI_PAGE_HOME && ui.firmware_exposure == 0 && !ui_ds_header_tabs_contain(&ui.touch_origin)));
        if (!page_is_interactive(ui.page)) {
            ui.wake_requested = true;
            lv_indev_wait_release(indev);
        }
        break;
    case LV_EVENT_RELEASED:
        ui.last_touch_us = esp_timer_get_time();
        firmware_drag_update(indev, true);
        break;
    case LV_EVENT_SHORT_CLICKED:
    case LV_EVENT_CLICKED:
        if (ui.firmware_block_click) lv_indev_stop_processing(indev);
        break;
    case LV_EVENT_INDEV_RESET:
        ui.firmware_track = false;
        if (ui.firmware_drag) firmware_snap(ui.page == UI_PAGE_FIRMWARE, false);
        ui.firmware_drag = false;
        break;
    case LV_EVENT_LONG_PRESSED: {
        lv_obj_t *target = lv_event_get_param(event);
        if (ui.page == UI_PAGE_SETTINGS && target &&
            (lv_obj_check_type(target, &lv_slider_class) || ui_settings_owns_long_press(target))) break;
        lv_point_t point;
        lv_indev_get_point(indev, &point);
        if (page_is_interactive(ui.page) && ui.page != UI_PAGE_HOME && ui.page != UI_PAGE_FIRMWARE &&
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
        if (ui.page == UI_PAGE_FIRMWARE || ui.firmware_exposure > 0 || ui.firmware_drag) break;
        if (ui_ds_header_tabs_contain(&ui.touch_origin)) break;
        if (ui.page == UI_PAGE_HOME && ui_home_card_swipe(&ui.touch_origin, dir)) {
            ui.firmware_track = false;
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
            ui.firmware_track = false;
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

static void firmware_short_id(char out[9], const uint8_t *sha)
{
    static const char hex[] = "0123456789abcdef";
    for (unsigned i = 0; i < 4; ++i) {
        out[i * 2] = hex[sha[i] >> 4];
        out[i * 2 + 1] = hex[sha[i] & 0xf];
    }
    out[8] = '\0';
}

static void render_release(int64_t now, const firmware_identity_t *running)
{
    const firmware_release_t *release = &ui.release;
    uint16_t current[FW_RELEASE_VERSION_PARTS];
    const bool official = firmware_version_parse(running->version, current);
    ui_firmware_online_status_t status = UI_FIRMWARE_ONLINE_OFFLINE;
    if (ui.release_seen && now >= ui.release_rx_us && now - ui.release_rx_us < FW_RELEASE_TTL_US) {
        switch (release->status) {
        case FW_RELEASE_CHECKING: status = UI_FIRMWARE_ONLINE_CHECKING; break;
        case FW_RELEASE_NONE: status = UI_FIRMWARE_ONLINE_NO_RELEASE; break;
        case FW_RELEASE_ERROR: status = UI_FIRMWARE_ONLINE_ERROR; break;
        case FW_RELEASE_OK: {
            uint16_t latest[FW_RELEASE_VERSION_PARTS];
            if (!firmware_version_parse(release->version, latest)) status = UI_FIRMWARE_ONLINE_ERROR;
            else if (!official) status = UI_FIRMWARE_ONLINE_DEVELOPMENT;
            else {
                status = UI_FIRMWARE_ONLINE_LATEST;
                for (unsigned i = 0; i < FW_RELEASE_VERSION_PARTS; ++i) {
                    if (current[i] == latest[i]) continue;
                    status = current[i] < latest[i] ? UI_FIRMWARE_ONLINE_UPDATE : UI_FIRMWARE_ONLINE_AHEAD;
                    break;
                }
            }
            break;
        }
        }
    }
    ui_firmware_online_update(official ? running->version : "开发版本", release->version, release->checked, status);
}

static void render_firmware(int64_t now)
{
    const firmware_identity_t *running = &ui.firmware_identity;
    const firmware_build_t *build = &ui.firmware_build;
    char build_id[9], running_id[9];
    firmware_short_id(build_id, build->sha);
    firmware_short_id(running_id, running->sha);
    const char *flash = "未记录";
    if (running->has_mac) {
        for (unsigned i = 0; i < build->flash_count; ++i) {
            if (memcmp(build->flashes[i].mac, running->mac, FW_MAC_BYTES) == 0) {
                flash = build->flashes[i].time;
                break;
            }
        }
    }
    ui_firmware_status_t status = UI_FIRMWARE_OFFLINE;
    if (ui.firmware_seen && now >= ui.firmware_rx_us && now - ui.firmware_rx_us < FW_BUILD_TTL_US) {
        status = !build->has_build || !running->has_sha ? UI_FIRMWARE_NO_BUILD :
                 memcmp(build->sha, running->sha, FW_SHA_BYTES) == 0 ? UI_FIRMWARE_MATCH : UI_FIRMWARE_MISMATCH;
    }
    ui_firmware_update(build->has_build ? build_id : "未记录", running->has_sha ? running_id : "—", flash, status);
    render_release(now, running);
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
            ui_home_air_quality_update(&ui.air_quality, !ui.real_source ||
                air_quality_fresh(&ui.air_quality, ui.air_rx_us, now));
            if (!lv_obj_is_hidden(ui.pages[UI_PAGE_FIRMWARE])) render_firmware(now);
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
    case UI_PAGE_FIRMWARE:
        render_firmware(now);
        break;
    case UI_PAGE_OFF:
    case UI_PAGE_COUNT:
        break;
    }
}

static void change_page(ui_page_id_t page, int64_t now, bool keep_notice)
{
    if (ui.page == page) return;
    ui.firmware_track = ui.firmware_drag = false;
    if ((ui.page == UI_PAGE_HOME && page == UI_PAGE_FIRMWARE) ||
        (ui.page == UI_PAGE_FIRMWARE && page == UI_PAGE_HOME)) {
        /* Firmware is layered over Home, not part of the primary tab strip. */
        ui.page = page;
        firmware_snap(page == UI_PAGE_FIRMWARE, true);
        return;
    }
    if (ui.page == UI_PAGE_HOME || ui.page == UI_PAGE_FIRMWARE) firmware_snap(false, false);
    const ui_page_id_t previous = ui.page == UI_PAGE_FIRMWARE ? UI_PAGE_HOME : ui.page;
    ui_visible(ui.pages[previous], false);
    if (previous == UI_PAGE_HOME) ui_home_set_visible(false, now);
    else if (previous == UI_PAGE_DETAIL) ui_detail_leave();
    else if (previous == UI_PAGE_SETTINGS) ui_settings_leave();
    else if (previous == UI_PAGE_STANDBY) ui_standby_leave();
    if (!keep_notice) {
        ui.notice = DS_NOTICE_NONE;
        ui.ended_edge = ui.failed_edge = false;
    }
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
    if (memcmp(prefs.home_cards, ui.prefs.home_cards, sizeof(prefs.home_cards)) != 0 ||
        prefs.stack_slot != ui.prefs.stack_slot || prefs.stack_count != ui.prefs.stack_count ||
        memcmp(prefs.stack_cards, ui.prefs.stack_cards, sizeof(prefs.stack_cards)) != 0) {
        ui_home_set_cards(&prefs);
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
        if (input.kind == DS_FRAME_AIR_QUALITY) {
            ui.air_quality = input.air_quality;
            ui.air_rx_us = input.rx_us;
            continue;
        }
        if (input.kind == DS_FRAME_GIT_PUSH) {
            ui.git_push = input.git_push;
            ui.git_rx_us = input.rx_us;
            continue;
        }
        if (input.kind == DS_FRAME_FIRMWARE_BUILD) {
            ui.firmware_build = input.firmware_build;
            ui.firmware_rx_us = input.rx_us;
            ui.firmware_seen = true;
            continue;
        }
        if (input.kind == DS_FRAME_FIRMWARE_RELEASE) {
            ui.release = input.firmware_release;
            ui.release_rx_us = input.rx_us;
            ui.release_seen = true;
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
    ui_home_reset_stack_page();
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
        /* LVGL forwards press/release to the indev, but not PRESSING. */
        firmware_drag_update(ui.board->touch, lv_indev_get_state(ui.board->touch) != LV_INDEV_STATE_PRESSED);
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
    if (now >= ui.wooden_fish_next_tick_us) {
        ui.wooden_fish_next_tick_us = now + US_PER_SECOND;
        wooden_fish_counter_tick(&ui.wooden_fish, now, wooden_fish_local_time(now));
    }
    ui_home_wooden_fish_update(wooden_fish_counter_count(&ui.wooden_fish), wooden_fish_interactive(), now);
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
        const uint32_t background = (i == UI_PAGE_OFF || i == UI_PAGE_FIRMWARE) ? Color_OFF :
                                    i == UI_PAGE_STANDBY ? Color_STANDBY_BG : Color_BG;
        ui.pages[i] = ui_rect(screen, 0, 0, 240, 240, background);
        /* A dedicated target is always available, even in blank display-off mode. */
        lv_obj_set_clickable(ui.pages[i], true);
        ui_visible(ui.pages[i], i == UI_PAGE_HOME);
    }
    wooden_fish_counter_init(&ui.wooden_fish);
    ui.wooden_fish_next_tick_us = 0;
    ui_home_create(ui.pages[UI_PAGE_HOME], demo, knock_wooden_fish);
    ui_home_set_cards(&ui.prefs);
    ui_detail_create(ui.pages[UI_PAGE_DETAIL], demo);
    ui_devices_create(ui.pages[UI_PAGE_DEVICES], demo);
    ui_settings_create(ui.pages[UI_PAGE_SETTINGS], save_prefs, preview_light, demo);
    ui_standby_create(ui.pages[UI_PAGE_STANDBY]);
    lv_obj_t *drawer = ui.pages[UI_PAGE_FIRMWARE];
    lv_obj_set_style_bg_opa(drawer, LV_OPA_TRANSP, 0);
    ui.firmware_shade = ui_rect(drawer, UI_FIRMWARE_WIDTH, 0, 240 - UI_FIRMWARE_WIDTH, 240, Color_OFF);
    lv_obj_set_style_bg_opa(ui.firmware_shade, FIRMWARE_DIM_OPA, 0);
    ui.firmware_panel = ui_rect(drawer, -UI_FIRMWARE_WIDTH, 0, UI_FIRMWARE_WIDTH, 240, Color_BG);
    lv_obj_set_clickable(ui.firmware_panel, true); /* Only the exposed area dismisses on tap. */
    lv_obj_add_event_cb(drawer, request_firmware_close, LV_EVENT_SHORT_CLICKED, NULL);
    ui_firmware_create(ui.firmware_panel);
    firmware_snap(false, false);
    lv_indev_set_long_press_time(board->touch, 1000);
    lv_indev_add_event_cb(board->touch, input_event, LV_EVENT_ALL, NULL);
    ui.last_touch_us = esp_timer_get_time();
    dsh_model_init(&ui.model);
    ui.pc = (pc_model_t){0};
    ui.pc_history = (pc_history_t){0};
    headset_model_init(&ui.headset);
    ui.git_push = (git_push_t){0};
    ui.git_rx_us = 0;
    ui.air_rx_us = 0;
    ui.air_quality = demo ? (air_quality_t){.selected = true, .days = {{128, 80, 1}, {74, 220, 2}}} :
                            (air_quality_t){0};
    ui.firmware_identity = buddy_device_firmware_identity();
    ui.firmware_build = (firmware_build_t){0};
    ui.firmware_seen = ui.release_seen = false;
    ui.release = (firmware_release_t){0};
    if (demo) mock_source_init(&ui.demo, ui.last_touch_us);
    else buddy_device_dsh_cache_restore(&ui.model, ui.last_touch_us);
    /* The adapter owns all rendering, including first paint. In particular,
     * app_main must not run LVGL's drawing stack while holding the adapter lock. */
    ui.first_frame_pending = true;
    lv_timer_t *timer = lv_timer_create(update_ui, TICK_MS, NULL);
    if (timer) lv_timer_ready(timer);
    else ESP_LOGE(TAG, "could not create UI timer");
}
