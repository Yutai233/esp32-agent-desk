#include "home.h"

#include <stdlib.h>
#include <string.h>
#include "ui_nav.h"
#include "whale/whale_player.h"
#include "whale/whale_bubble_texts.h"
#include "whale/whale_widget.h"
#include "widgets/primitives.h"
#include "widgets/detail_metrics.h"
#include "widgets/pc_card.h"
#include "widgets/headset_card.h"
#include "widgets/git_push_card.h"

#define Color_HOME_SLOT_EDGE 0x2126  // 预留卡仅用弱边框
#define HOME_TOP 44
#define HOME_COL_W 108
#define HOME_STATUS_CARD_H 32
#define HOME_LEFT 8
#define HOME_RIGHT 124
#define WHALE_AREA_H 96
#define WHALE_LEFT_OFFSET ((HOME_COL_W - UI_WHALE_W) / 2)
#define WHALE_TOP_OFFSET (WHALE_AREA_H - UI_WHALE_H)
#define IDLE_LOOPS_BEFORE_BONUS 3
#define TOUCH_SLOP UI_PX(8)
#define WHALE_BUBBLE_TTL_US (3 * INT64_C(1000000))

enum { HOME_CARD_ARROW_X = 87, LINK_ICON_SIZE = 13 };
#define Color_LINK_BLE_BLUE 0x03BF
#define Color_LINK_BLE_WHITE 0xFFFF
static const struct {
    const char *label;
    uint32_t color;
    uint16_t rows[LINK_ICON_SIZE];
} link_modes[] = {
    [BUDDY_TRANSPORT_OFFLINE] = {"连接设置", Color_ACCENT, {0}},
    [BUDDY_TRANSPORT_USB] = {"串口连接", Color_ACCENT, {0x0040, 0x00E0, 0x01F0, 0x0040, 0x0046, 0x0246, 0x0744,
                                                       0x0244, 0x0248, 0x0150, 0x00E0, 0x0040, 0x00E0}},
    [BUDDY_TRANSPORT_BLE] = {"蓝牙连接", Color_ACCENT, {0x0040, 0x0060, 0x0050, 0x0248, 0x0150, 0x00E0, 0x0040,
                                                       0x00E0, 0x0150, 0x0248, 0x0050, 0x0060, 0x0040}},
};

static struct {
    ui_ds_header_t header;
    ui_ds_status_t status;
    ui_ds_toast_t toast;
    lv_obj_t *mark, *status_card;
    lv_obj_t *link_card, *link_icon, *link_label, *link_arrow;
    buddy_transport_t transport;
    lv_obj_t *cards[BUDDY_CARD_COUNT];
    ui_metric_card_t balance, tokens;
    whale_player_t player;
    whale_anim_id_t pending_poke;
    int8_t bubble_index;
    int64_t bubble_since_us;
    lv_point_t press_origin;
    int64_t idle_bonus_at_us;
    unsigned idle_bonus_count, thermal_bonus_count;
    pc_thermal_t thermal;
    bool visible, touch_armed, done_edge, error_edge, pending_drag, bubble_pending, bubble_active;
} home;

void ui_home_set_cards(const uint8_t slots[BUDDY_HOME_SLOT_COUNT])
{
    unsigned placed = 0;
    for (unsigned i = 0; i < BUDDY_HOME_SLOT_COUNT; ++i) {
        const unsigned id = slots[i];
        lv_obj_set_y(home.cards[id], UI_PX(HOME_TOP + 64 * i));
        placed |= 1u << id;
    }
    for (unsigned id = 0; id < BUDDY_CARD_COUNT; ++id) {
        ui_visible(home.cards[id], (placed & (1u << id)) != 0);
    }
}

bool ui_home_pc_swipe(const lv_point_t *origin, lv_dir_t dir)
{
    return home.visible && !lv_obj_is_hidden(home.cards[BUDDY_CARD_PC]) && ui_pc_card_swipe(origin, dir);
}

void ui_home_git_update(const git_push_t *data, bool allow_motion, int64_t now_us)
{
    ui_git_push_card_update(data, allow_motion && !lv_obj_is_hidden(home.cards[BUDDY_CARD_GIT]), now_us);
}

void ui_home_cancel_touch(void)
{
    home.touch_armed = false;
    home.pending_poke = WHALE_ANIM_COUNT;
}

static void whale_touch(lv_event_t *event)
{
    const lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_PRESS_LOST || code == LV_EVENT_GESTURE || code == LV_EVENT_LONG_PRESSED) {
        home.touch_armed = false;
        return;
    }
    if (!home.visible || (code != LV_EVENT_PRESSED && code != LV_EVENT_PRESSING && code != LV_EVENT_SHORT_CLICKED)) return;
    lv_indev_t *indev = lv_event_get_indev(event);
    if (!indev || lv_indev_get_type(indev) != LV_INDEV_TYPE_POINTER) return;
    lv_point_t point;
    lv_indev_get_point(indev, &point);
    if (code == LV_EVENT_PRESSED) {
        home.press_origin = point;
        home.touch_armed = true;
        return;
    }
    if (abs(point.x - home.press_origin.x) > TOUCH_SLOP || abs(point.y - home.press_origin.y) > TOUCH_SLOP) {
        home.touch_armed = false;
    }
    if (code == LV_EVENT_SHORT_CLICKED && home.touch_armed) {
        lv_area_t area;
        lv_obj_get_coords(home.mark, &area);
        if (point.x >= area.x1 && point.x <= area.x2 && point.y >= area.y1 && point.y <= area.y2) {
            const int32_t middle = area.x1 + lv_area_get_width(&area) / 2;
            home.pending_poke = home.press_origin.x < middle ? WHALE_ANIM_POKE_LEFT : WHALE_ANIM_POKE_RIGHT;
            home.bubble_pending = true;
            ui_click_feedback();
        }
        home.touch_armed = false;
    }
}

static void draw_link_icon(lv_event_t *event)
{
    const uint16_t *rows = link_modes[home.transport].rows;
    const bool ble = home.transport == BUDDY_TRANSPORT_BLE;
    const uint32_t color = ble ? Color_LINK_BLE_WHITE : link_modes[home.transport].color;
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_target_obj(event), &area);
    lv_layer_t *layer = lv_event_get_layer(event);
    if (ble) {
        /* A rounded blue badge behind the white Bluetooth rune. */
        ui_draw_box(layer, &area, 0, 4, LINK_ICON_SIZE, 7, Color_LINK_BLE_BLUE);
        for (int i = 0; i < 4; ++i) {
            static const uint8_t inset[] = {4, 2, 1, 1};
            const int x = inset[i];
            ui_draw_box(layer, &area, x, i, LINK_ICON_SIZE - 2 * x, 1, Color_LINK_BLE_BLUE);
            ui_draw_box(layer, &area, x, LINK_ICON_SIZE + 1 - i, LINK_ICON_SIZE - 2 * x, 1, Color_LINK_BLE_BLUE);
        }
    }
    for (int y = 0; y < LINK_ICON_SIZE; ++y) {
        int x = 0;
        while (x < LINK_ICON_SIZE) {
            if (!(rows[y] & (1u << (LINK_ICON_SIZE - 1 - x)))) { ++x; continue; }
            const int start = x++;
            while (x < LINK_ICON_SIZE && (rows[y] & (1u << (LINK_ICON_SIZE - 1 - x)))) ++x;
            ui_draw_box(layer, &area, start, y + 1, x - start, 1, color);
        }
    }
}

static void update_link_card(void)
{
    const bool offline = home.transport == BUDDY_TRANSPORT_OFFLINE;
    lv_obj_set_clickable(home.link_card, offline);
    ui_visible(home.link_arrow, offline);
    ui_visible(home.link_icon, !offline);
    lv_obj_set_x(home.link_label, UI_PX(offline ? 8 : 22));
    ui_text(home.link_label, link_modes[home.transport].label);
    ui_text_color(home.link_label, link_modes[home.transport].color);
    lv_obj_invalidate(home.link_icon);
}

static void create_link_card(lv_obj_t *page)
{
    home.link_card = ui_panel(page, HOME_LEFT, 188, HOME_COL_W, HOME_STATUS_CARD_H);
    ui_nav_settings(home.link_card, UI_SETTINGS_SHORTCUT_CONNECTION, 0);
    home.link_icon = ui_rect(home.link_card, 6, 8, LINK_ICON_SIZE, LINK_ICON_SIZE + 2, Color_CARD);
    lv_obj_add_event_cb(home.link_icon, draw_link_icon, LV_EVENT_DRAW_MAIN_END, NULL);
    home.link_label = ui_label(home.link_card, 8, 7, HOME_CARD_ARROW_X - 22, 16, LV_TEXT_ALIGN_LEFT,
                               Color_ACCENT, "");
    home.link_arrow = ui_label(home.link_card, HOME_CARD_ARROW_X, 6, 16, 16, LV_TEXT_ALIGN_CENTER,
                               Color_ACCENT, ">");
    update_link_card();
}

void ui_home_set_transport(buddy_transport_t transport)
{
    if (home.transport == transport) return;
    home.transport = transport;
    update_link_card();
}

void ui_home_create(lv_obj_t *page, bool demo)
{
    memset(&home, 0, sizeof(home));
    home.visible = true;
    home.bubble_index = -1;
    ui_home_cancel_touch();
    ui_ds_header_create(page, &home.header, UI_PAGE_HOME);
    const int desk_y = HOME_TOP + WHALE_AREA_H;
    home.mark = ui_rect(page, HOME_LEFT + WHALE_LEFT_OFFSET,
                        HOME_TOP + WHALE_TOP_OFFSET, UI_WHALE_W, UI_WHALE_H, Color_BG);
        lv_obj_set_clickable(home.mark, true);
        lv_obj_set_press_lock(home.mark, true);
        lv_obj_add_event_cb(home.mark, whale_touch, LV_EVENT_ALL, NULL);
        ui_whale_create(home.mark, Color_BG);
        
    ui_rect(page, HOME_LEFT, desk_y, HOME_COL_W, 1, Color_HOME_SLOT_EDGE);

    home.status_card = ui_panel(page, HOME_LEFT, 148, HOME_COL_W, HOME_STATUS_CARD_H);
    home.status = ui_ds_status_create(home.status_card, 8, 7, HOME_COL_W - 14);
    ui_nav_link(home.status_card, UI_PAGE_DETAIL, 0);
    ui_label(home.status_card, HOME_CARD_ARROW_X, 6, 16, 16, LV_TEXT_ALIGN_CENTER, Color_ACCENT, ">");

    create_link_card(page);

    for (unsigned i = 0; i < BUDDY_CARD_COUNT; ++i) {
        home.cards[i] = ui_rect(page, HOME_RIGHT, HOME_TOP, HOME_COL_W, 56, Color_BG);
    }
    ui_pc_card_create(home.cards[BUDDY_CARD_PC], 0, 0);
    ui_headset_card_create(home.cards[BUDDY_CARD_HEADSET], 0, 0);
    ui_git_push_card_create(home.cards[BUDDY_CARD_GIT], 0, 0);
    ui_metric_card_create(home.cards[BUDDY_CARD_BALANCE], 0, 0, &home.balance, UI_METRIC_BALANCE, true);
    ui_metric_card_create(home.cards[BUDDY_CARD_TOKENS], 0, 0, &home.tokens, UI_METRIC_TOKENS, true);
    ui_home_set_cards(buddy_prefs_default().home_cards);

    home.toast = ui_ds_toast_create_drop(page, HOME_LEFT, UI_HEADER_H, HOME_COL_W);
}

void ui_home_set_visible(bool visible, int64_t now_us)
{
    if (home.visible == visible) return;
    home.visible = visible;
    ui_home_cancel_touch();
    home.done_edge = home.error_edge = home.pending_drag = false;
    home.idle_bonus_at_us = now_us;
    home.idle_bonus_count = home.thermal_bonus_count = 0;
    home.thermal = PC_THERMAL_UNKNOWN;
    whale_player_stop(&home.player);
    home.bubble_pending = home.bubble_active = false;
    if (!visible) ui_ds_toast_hide(&home.toast);
}

void ui_home_notice_edge(ds_notice_t notice, int64_t now_us)
{
    /* The controller age-checks arrivals and submits these only for this render tick. */
    (void)now_us;
    if (!home.visible) return;
    if (notice == DS_NOTICE_DONE) home.done_edge = true;
    if (notice == DS_NOTICE_ERROR) home.error_edge = true;
}

static bool is_poke(whale_anim_id_t anim)
{
    return anim == WHALE_ANIM_POKE_LEFT || anim == WHALE_ANIM_POKE_RIGHT;
}

static void start_once(whale_anim_id_t anim, int64_t now_us)
{
    whale_player_stop(&home.player);  /* A new edge may explicitly restart this clip. */
    whale_player_select(&home.player, anim, WHALE_ONCE, now_us);
}

static whale_anim_id_t next_idle_bonus(bool thermal_allowed)
{
    if (thermal_allowed && home.pending_drag) {
        home.pending_drag = false;
        return WHALE_ANIM_DRAG;
    }
    if (thermal_allowed && home.thermal >= PC_THERMAL_WARM) {
        home.thermal_bonus_count = (home.thermal_bonus_count + 1) % 3;
        if (home.thermal_bonus_count != 0) {
            return home.thermal == PC_THERMAL_HOT ? WHALE_ANIM_SWIM : WHALE_ANIM_IDLE_SPOUT;
        }
        return WHALE_ANIM_IDLE_LOOK;
    }
    home.idle_bonus_count = (home.idle_bonus_count + 1) % 3;
    return home.idle_bonus_count == 0 ? WHALE_ANIM_IDLE_SPOUT : WHALE_ANIM_IDLE_LOOK;
}

static void select_idle(bool thermal_allowed, int64_t now_us, bool playing_finite)
{
    if (playing_finite && (home.player.anim == WHALE_ANIM_IDLE_LOOK || home.player.anim == WHALE_ANIM_IDLE_SPOUT ||
        (thermal_allowed && (home.player.anim == WHALE_ANIM_DRAG || home.player.anim == WHALE_ANIM_SWIM)))) return;
    if (home.player.anim != WHALE_ANIM_IDLE || home.player.mode != WHALE_LOOP) {
        home.idle_bonus_at_us = now_us + whale_clips[WHALE_ANIM_IDLE].total_ms * INT64_C(1000) * IDLE_LOOPS_BEFORE_BONUS;
        whale_player_select(&home.player, WHALE_ANIM_IDLE, WHALE_LOOP, now_us);
    } else if (!home.touch_armed && now_us >= home.idle_bonus_at_us) {
        start_once(next_idle_bonus(thermal_allowed), now_us);
    }
}

static void select_whale(ds_validity_t validity, ds_state_t state, ds_phase_t phase, bool music, int64_t now_us)
{
    const bool done_edge = home.done_edge, error_edge = home.error_edge;
    const whale_anim_id_t poke = home.pending_poke;
    home.done_edge = home.error_edge = false;
    home.pending_poke = WHALE_ANIM_COUNT;

    whale_sample_t prior;
    const bool playing_finite = (home.player.mode == WHALE_ONCE || home.player.mode == WHALE_THRICE) &&
        whale_player_sample(&home.player, now_us, &prior) && !prior.finished;
    if (validity != DS_FRESH) {
        /* Pokes are local input, not a claim about the linked DSH state. */
        home.idle_bonus_count = 0;
        if (is_poke(poke)) start_once(poke, now_us);
        else if (!playing_finite || !is_poke(home.player.anim)) {
            whale_player_select(&home.player, WHALE_ANIM_IDLE, WHALE_STATIC_FIRST, now_us);
        }
        return;
    }
    if (state == DS_ERROR) {
        if (error_edge) start_once(WHALE_ANIM_ERROR, now_us);
        else if (!playing_finite || home.player.anim != WHALE_ANIM_ERROR) {
            whale_player_select(&home.player, WHALE_ANIM_ERROR, WHALE_STATIC_LAST, now_us);
        }
        return;
    }
    if (state == DS_WAITING) {
        whale_player_select(&home.player, WHALE_ANIM_NOTIFICATION, WHALE_LOOP, now_us);
        return;
    }
    const bool typing = state == DS_WORKING && phase == DS_PHASE_WORKING;
    /* Play all three Happy cycles before switching to the thinking loop. */
    if (!typing) {
        if (playing_finite && home.player.anim == WHALE_ANIM_HAPPY) return;
        if (done_edge) {
            whale_player_stop(&home.player);
            whale_player_select(&home.player, WHALE_ANIM_HAPPY, WHALE_THRICE, now_us);
            return;
        }
    }
    if (is_poke(poke)) {
        start_once(poke, now_us);
        return;
    }
    if (playing_finite && is_poke(home.player.anim)) return;
    if (state == DS_IDLE && music) {
        whale_player_select(&home.player, WHALE_ANIM_MUSIC, WHALE_LOOP, now_us);
        return;
    }
    if (state == DS_IDLE || state == DS_DONE) select_idle(state == DS_IDLE, now_us, playing_finite);
    else whale_player_select(&home.player, typing ? WHALE_ANIM_TYPING : WHALE_ANIM_THINKING,
                             WHALE_LOOP, now_us);
}

whale_anim_id_t ui_home_animation(void)
{
    return home.visible && home.player.mode != WHALE_STOPPED ? home.player.anim : WHALE_ANIM_COUNT;
}

/* 提示条只有一条：DS 通知 > 鲸娘气泡，通知到达即打断气泡且不排队、不恢复。 */
static void update_bubble(const ui_ds_content_t *content, int64_t now_us)
{
    if (content->notice != DS_NOTICE_NONE) {
        home.bubble_pending = home.bubble_active = false;
        ui_ds_toast_show(&home.toast, ui_ds_toast_notice_text(content->notice),
                         ui_ds_toast_notice_color(content->notice), content->toast_slide);
        return;
    }
    if (home.bubble_pending) {
        home.bubble_pending = false;
        const int8_t picked = whale_bubble_pick(lv_rand(0, WHALE_BUBBLE_WEIGHT_TOTAL - 1), home.bubble_index);
        home.bubble_index = picked;
        home.bubble_active = picked >= 0;
        home.bubble_since_us = now_us;
        if (!home.bubble_active) {
            ui_ds_toast_hide(&home.toast);
            return;
        }
        ui_ds_toast_show(&home.toast, whale_bubble_lines[picked].text, Color_ACCENT, UI_DS_TOAST_SLIDE_PX);
        return;
    }
    if (home.bubble_active && now_us - home.bubble_since_us < WHALE_BUBBLE_TTL_US) {
        ui_ds_toast_show(&home.toast, whale_bubble_lines[home.bubble_index].text, Color_ACCENT,
                         ui_ds_toast_slide_px(now_us - home.bubble_since_us));
        return;
    }
    home.bubble_active = false;
    ui_ds_toast_hide(&home.toast);
}

void ui_home_update(const ui_ds_content_t *content, buddy_power_t power,
                    ds_validity_t validity, ds_state_t state, ds_phase_t phase,
                    pc_readings_t pc, pc_thermal_t thermal, bool hot_edge,
                     headset_status_t headset, const ds_metrics_t *metrics, bool cached, int64_t now_us)
{
    if (!home.visible) return;
    if (!lv_obj_is_hidden(home.cards[BUDDY_CARD_PC])) ui_pc_card_update(pc, thermal);
    if (!lv_obj_is_hidden(home.cards[BUDDY_CARD_HEADSET])) ui_headset_card_update(headset, now_us);
    if (!lv_obj_is_hidden(home.cards[BUDDY_CARD_BALANCE])) ui_metric_card_update(&home.balance, metrics, cached);
    if (!lv_obj_is_hidden(home.cards[BUDDY_CARD_TOKENS])) ui_metric_card_update(&home.tokens, metrics, cached);
    if (home.thermal != thermal) {
        home.thermal = thermal;
        home.thermal_bonus_count = 0;
    }
    if (thermal != PC_THERMAL_HOT || validity != DS_FRESH || state != DS_IDLE) home.pending_drag = false;
    else if (hot_edge) home.pending_drag = true;
    ui_ds_header_update(&home.header, power);
    ui_ds_status_update(&home.status, content);
    ui_border_color(home.status_card, content->waiting ? content->border : Color_EDGE);
    update_bubble(content, now_us);

    select_whale(validity, state, phase, headset.music, now_us);
    whale_sample_t sample;
    if (whale_player_sample(&home.player, now_us, &sample)) ui_whale_show(sample.frame_id);
}
