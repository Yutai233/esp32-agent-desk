#include "connection.h"

#include <stdio.h>
#include "ui_nav.h"
#include "widgets/primitives.h"

enum { BONDS_Y = 152, BOND_ROWS_Y = 22, BOND_ROW_H = 25, BOND_ROW_STEP = 29 };

typedef struct {
    lv_obj_t *view;
    lv_obj_t *transport, *name, *title, *hint, *pin, *countdown;
    lv_obj_t *pair, *clear, *pair_text, *clear_text;
    lv_obj_t *bonds, *bond_count, *bond_rows[BUDDY_CONNECTION_MAX_BONDS];
    lv_obj_t *bond_labels[BUDDY_CONNECTION_MAX_BONDS];
    buddy_connection_status_t status;
    bool demo, confirm, request_rejected;
} connection_view_t;

static connection_view_t connection;

static void set_action(lv_obj_t *button, lv_obj_t *label, const char *text, bool enabled, bool accent)
{
    lv_obj_set_clickable(button, enabled);
    ui_fill_color(button, enabled && accent ? Color_SELECTED : Color_CARD);
    ui_border_color(button, enabled && accent ? Color_ACCENT : Color_EDGE);
    ui_text_color(label, enabled ? (accent ? Color_ACCENT : Color_INK) : Color_MUTED);
    ui_text(label, text);
}

static void render_bonds(const buddy_connection_status_t *state)
{
    const bool show = state->ble_available && !connection.demo;
    const bool ready = show && state->bonds_ready;
    unsigned count = ready ? state->bond_count : 0;
    if (count > BUDDY_CONNECTION_MAX_BONDS) count = BUDDY_CONNECTION_MAX_BONDS;
    const unsigned rows = count ? count : 1;
    const int height = UI_PX(BOND_ROWS_Y + (int)(rows - 1) * BOND_ROW_STEP + BOND_ROW_H + 4);
    const bool resize = lv_obj_get_style_height(connection.bonds, 0) != height;
    const bool visibility_changed = lv_obj_is_hidden(connection.bonds) == show;
    ui_visible(connection.bonds, show);
    if (resize) lv_obj_set_height(connection.bonds, height);

    char capacity[16] = "";
    if (ready) snprintf(capacity, sizeof(capacity), "%u / %u", count, (unsigned)BUDDY_CONNECTION_MAX_BONDS);
    ui_text(connection.bond_count, capacity);
    for (unsigned i = 0; i < BUDDY_CONNECTION_MAX_BONDS; ++i) {
        const char *text = i < count ? state->bond_addresses[i] : i != 0 ? "" :
                           ready ? "暂无配对" : "配对记录不可用";
        ui_text(connection.bond_labels[i], text);
        ui_text_color(connection.bond_labels[i], i < count ? Color_INK : Color_MUTED);
        ui_visible(connection.bond_rows[i], i < rows);
    }
    if (resize || visibility_changed) {
        lv_obj_update_layout(connection.view);
        lv_obj_readjust_scroll(connection.view, LV_ANIM_OFF);
    }
}

static void render(void)
{
    const buddy_connection_status_t *state = &connection.status;
    const bool pairing = state->pairing_seconds != 0;
    const bool enabled = state->ble_available && !state->pending && !connection.demo;
    const char *transport = connection.demo ? "演示" : state->transport == BUDDY_TRANSPORT_USB ? "USB" :
                            state->transport == BUDDY_TRANSPORT_BLE ? "BLE" : "未连接";
    ui_text(connection.transport, transport);
    ui_text_color(connection.transport, state->transport != BUDDY_TRANSPORT_OFFLINE ? Color_ACCENT : Color_MUTED);
    ui_text(connection.name, state->device_name[0] ? state->device_name : "");

    const bool show_pin = pairing && !connection.confirm;
    if (show_pin) {
        char pin[12], countdown[24];
        snprintf(pin, sizeof(pin), "%06u", state->pairing_pin);
        snprintf(countdown, sizeof(countdown), "%u 秒", state->pairing_seconds);
        ui_text(connection.pin, pin);
        ui_text(connection.countdown, countdown);
    } else {
        ui_text(connection.pin, "");
        ui_text(connection.countdown, "");
    }
    ui_visible(connection.pin, show_pin);
    ui_visible(connection.countdown, show_pin);

    const char *title = "蓝牙配对";
    const char *hint = "换电脑前先退出旧桥接";
    if (connection.demo) {
        title = "演示模式";
        hint = "需在真机上操作";
    } else if (!state->ble_available) {
        title = "BLE 未启用";
        hint = "仍可使用 USB 桥接";
    } else if (state->pending) {
        title = "正在处理";
        hint = "";
    } else if (connection.confirm) {
        title = "清除所有配对？";
        hint = "旧电脑需重新配对";
    } else if (pairing) {
        title = "在 Windows 输入配对码";
        hint = "";
    } else if (connection.request_rejected || state->result == BUDDY_CONNECTION_RESULT_ERROR) {
        title = "操作失败";
        hint = "请稍后重试";
    } else if (state->result == BUDDY_CONNECTION_RESULT_OK) {
        hint = "可配对新电脑";
    }
    ui_text(connection.title, title);
    ui_text(connection.hint, hint);
    set_action(connection.pair, connection.pair_text, connection.confirm ? "取消" :
               pairing ? "停止配对" : "配对新电脑", enabled, !connection.confirm);
    set_action(connection.clear, connection.clear_text, connection.confirm ? "确认清除" : "清除配对",
               enabled && !pairing, connection.confirm);
    render_bonds(state);
}

static void request(buddy_connection_action_t action)
{
    connection.confirm = false;
    connection.request_rejected = !buddy_connection_request(action);
    if (!connection.request_rejected) connection.status.pending = true;
}

static void tap_action(lv_event_t *event)
{
    if (connection.demo || !connection.status.ble_available || connection.status.pending) return;
    connection.request_rejected = false;
    const bool clear = lv_event_get_current_target_obj(event) == connection.clear;
    if (clear) {
        if (connection.status.pairing_seconds) return;
        if (connection.confirm) request(BUDDY_CONNECTION_CLEAR_BONDS);
        else connection.confirm = true;
    } else if (connection.confirm) {
        connection.confirm = false;
    } else {
        request(connection.status.pairing_seconds ? BUDDY_CONNECTION_CANCEL_PAIR : BUDDY_CONNECTION_PAIR);
    }
    if (!connection.request_rejected) ui_click_feedback();
    render();
}

void ui_connection_create(lv_obj_t *view, bool demo)
{
    connection = (connection_view_t){.view = view, .demo = demo};
    lv_obj_t *top = ui_panel(view, 0, 0, 222, 42);
    ui_label(top, 8, 5, 100, 16, LV_TEXT_ALIGN_LEFT, Color_INK, "数据通道");
    connection.transport = ui_label(top, 110, 5, 104, 16, LV_TEXT_ALIGN_RIGHT, Color_MUTED, "");
    connection.name = ui_label(top, 8, 24, 206, 12, LV_TEXT_ALIGN_LEFT, Color_MUTED, "");

    lv_obj_t *card = ui_panel(view, 0, 49, 222, 61);
    connection.title = ui_label(card, 8, 8, 206, 16, LV_TEXT_ALIGN_LEFT, Color_INK, "");
    connection.hint = ui_label(card, 8, 33, 206, 12, LV_TEXT_ALIGN_LEFT, Color_MUTED, "");
    connection.pin = ui_label(card, 8, 34, 116, 16, LV_TEXT_ALIGN_LEFT, Color_ACCENT, "");
    connection.countdown = ui_label(card, 132, 36, 82, 12, LV_TEXT_ALIGN_RIGHT, Color_MUTED, "");

    connection.pair = ui_panel(view, 0, 114, 107, 29);
    connection.clear = ui_panel(view, 115, 114, 107, 29);
    connection.pair_text = ui_label(connection.pair, 0, 6, 107, 16, LV_TEXT_ALIGN_CENTER, Color_ACCENT, "");
    connection.clear_text = ui_label(connection.clear, 0, 6, 107, 16, LV_TEXT_ALIGN_CENTER, Color_INK, "");
    lv_obj_add_event_cb(connection.pair, tap_action, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(connection.clear, tap_action, LV_EVENT_SHORT_CLICKED, NULL);

    connection.bonds = ui_rect(view, 0, BONDS_Y, 224, BOND_ROWS_Y + BOND_ROW_H + 4, Color_BG);
    ui_label(connection.bonds, 8, 1, 142, 16, LV_TEXT_ALIGN_LEFT, Color_INK, "配对清单");
    connection.bond_count = ui_label(connection.bonds, 154, 3, 60, 12, LV_TEXT_ALIGN_RIGHT, Color_MUTED, "");
    for (unsigned i = 0; i < BUDDY_CONNECTION_MAX_BONDS; ++i) {
        lv_obj_t *row = ui_rect(connection.bonds, 0, BOND_ROWS_Y + (int)i * BOND_ROW_STEP,
                                224, BOND_ROW_H + 2, Color_BG);
        connection.bond_rows[i] = row;
        lv_obj_t *panel = ui_panel(row, 0, 0, 222, BOND_ROW_H);
        connection.bond_labels[i] = ui_label(panel, 8, 6, 206, 12, LV_TEXT_ALIGN_LEFT, Color_INK, "");
    }
    render();
}

void ui_connection_update(int64_t now_us)
{
    connection.status = connection.demo ? (buddy_connection_status_t){0} : buddy_connection_status(now_us);
    if (!connection.status.ble_available || connection.status.pairing_seconds) connection.confirm = false;
    render();
}

void ui_connection_hide(void)
{
    connection.confirm = connection.request_rejected = false;
    connection.status.pairing_seconds = connection.status.pairing_pin = 0;
    ui_text(connection.pin, "");
    ui_visible(connection.pin, false);
}
