#include "firmware.h"

#include <stdlib.h>
#include <string.h>
#include "ds_view.h"
#include "ui_nav.h"
#include "widgets/header.h"
#include "widgets/primitives.h"

typedef enum { TAB_LOCAL, TAB_ONLINE, TAB_COUNT } firmware_tab_t;

enum {
    FIRMWARE_INSET = 14,
    FIRMWARE_CONTENT_WIDTH = 151,
    FIRMWARE_TAB_GAP = 5,
    FIRMWARE_TAB_WIDTH = (FIRMWARE_CONTENT_WIDTH - FIRMWARE_TAB_GAP) / 2,
    FIRMWARE_TAP_SLOP = UI_PX(8),
    FIRMWARE_ROW_COUNT = 3,
};

static struct {
    struct {
        lv_obj_t *button, *title, *line, *body;
        lv_obj_t *values[FIRMWARE_ROW_COUNT];
        ui_ds_status_t status;
    } tabs[TAB_COUNT];
    firmware_tab_t selected;
    lv_point_t tap_origin;
    bool tap_armed;
} firmware;

static void select_tab(firmware_tab_t tab)
{
    firmware.selected = tab;
    firmware.tap_armed = false;
    for (unsigned i = 0; i < TAB_COUNT; ++i) {
        const bool active = i == tab;
        ui_fill_color(firmware.tabs[i].button, active ? Color_SELECTED : Color_HEADER_BG);
        ui_text_color(firmware.tabs[i].title, active ? Color_INK : Color_MUTED);
        ui_visible(firmware.tabs[i].line, active);
        ui_visible(firmware.tabs[i].body, active);
    }
}

void ui_firmware_select_online(void)
{
    select_tab(TAB_ONLINE);
}

static void tab_touch(lv_event_t *event)
{
    switch (lv_event_get_code(event)) {
    case LV_EVENT_PRESSED:
    case LV_EVENT_PRESSING:
    case LV_EVENT_SHORT_CLICKED: {
        const lv_event_code_t code = lv_event_get_code(event);
        lv_indev_t *indev = lv_event_get_indev(event);
        if (indev && lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER) {
            lv_point_t point;
            lv_indev_get_point(indev, &point);
            if (code == LV_EVENT_PRESSED) {
                firmware.tap_origin = point;
                firmware.tap_armed = true;
                break;
            }
            /* The drawer owns drag-to-close. Also reject movement that doesn't close it. */
            if (abs(point.x - firmware.tap_origin.x) > FIRMWARE_TAP_SLOP ||
                abs(point.y - firmware.tap_origin.y) > FIRMWARE_TAP_SLOP) firmware.tap_armed = false;
            if (!firmware.tap_armed) break;
        }
        if (code != LV_EVENT_SHORT_CLICKED) break;
        firmware.tap_armed = false;
        const firmware_tab_t tab = (firmware_tab_t)(uintptr_t)lv_event_get_user_data(event);
        if (tab != firmware.selected) {
            ui_click_feedback();
            select_tab(tab);
        }
        break;
    }
    case LV_EVENT_PRESS_LOST:
    case LV_EVENT_LONG_PRESSED:
    case LV_EVENT_GESTURE:
    case LV_EVENT_INDEV_RESET:
        firmware.tap_armed = false;
        break;
    default:
        break;
    }
}

static lv_obj_t *make_group(lv_obj_t *body, int y, const char *title)
{
    ui_label(body, FIRMWARE_INSET, y, FIRMWARE_CONTENT_WIDTH, 12, LV_TEXT_ALIGN_LEFT, Color_MUTED, title);
    lv_obj_t *value = ui_label(body, FIRMWARE_INSET, y + 15, FIRMWARE_CONTENT_WIDTH, 16,
                               LV_TEXT_ALIGN_LEFT, Color_MUTED, UI_UNAVAILABLE);
    /* The approved raster places the value 31 physical pixels below its caption. */
    lv_obj_set_y(value, UI_PX(y + 15) + 1);
    return value;
}

static void make_tab(lv_obj_t *page, lv_obj_t *header, firmware_tab_t id, const char *title,
                     const char *const rows[FIRMWARE_ROW_COUNT])
{
    const int x = FIRMWARE_INSET + id * (FIRMWARE_TAB_WIDTH + FIRMWARE_TAB_GAP);
    lv_obj_t *tab = ui_rect(header, x, 7, FIRMWARE_TAB_WIDTH, 22, Color_HEADER_BG);
    firmware.tabs[id].button = tab;
    firmware.tabs[id].title = ui_label(tab, 0, 3, FIRMWARE_TAB_WIDTH, 12, LV_TEXT_ALIGN_CENTER, Color_MUTED, title);
    firmware.tabs[id].line = ui_rect(tab, 0, 20, FIRMWARE_TAB_WIDTH, 2, Color_HEADER_TAB_LINE);
    lv_obj_set_clickable(tab, true);
    lv_obj_set_press_lock(tab, true);
    lv_obj_set_event_bubble(tab, false); /* Don't forward clicks to the dimming backdrop. */
    lv_obj_set_gesture_bubble(tab, false); /* The indev still sees drawer gestures. */
    lv_obj_add_event_cb(tab, tab_touch, LV_EVENT_ALL, (void *)(uintptr_t)id);

    lv_obj_t *body = ui_rect(page, 0, UI_HEADER_H, UI_FIRMWARE_WIDTH - 1, 240 - UI_HEADER_H, Color_BG);
    lv_obj_set_style_bg_opa(body, LV_OPA_TRANSP, 0);
    firmware.tabs[id].body = body;
    for (unsigned i = 0; i < FIRMWARE_ROW_COUNT; ++i) {
        firmware.tabs[id].values[i] = make_group(body, 51 + 47 * i - UI_HEADER_H, rows[i]);
    }
    firmware.tabs[id].status = ui_ds_status_create(body, FIRMWARE_INSET, 208 - UI_HEADER_H, FIRMWARE_CONTENT_WIDTH);
}

void ui_firmware_create(lv_obj_t *page)
{
    static const char *const local_rows[FIRMWARE_ROW_COUNT] = {"电脑最近编译", "实机当前运行", "最近烧录"};
    static const char *const online_rows[FIRMWARE_ROW_COUNT] = {"实机版本", "线上最新版", "上次成功检查"};
    lv_obj_t *header = ui_rect(page, 0, 0, UI_FIRMWARE_WIDTH, UI_HEADER_H, Color_HEADER_BG);
    ui_rect(header, 0, UI_HEADER_H - 1, UI_FIRMWARE_WIDTH, 1, Color_HEADER_RULE);
    ui_rect(page, UI_FIRMWARE_WIDTH - 1, 0, 1, 240, Color_EDGE);
    make_tab(page, header, TAB_LOCAL, "本地固件", local_rows);
    make_tab(page, header, TAB_ONLINE, "线上固件", online_rows);
    ui_rect(page, FIRMWARE_INSET, 198, FIRMWARE_CONTENT_WIDTH, 1, Color_EDGE);
    ui_firmware_update(NULL, NULL, NULL, UI_FIRMWARE_NO_BUILD);
    ui_firmware_online_update(NULL, NULL, NULL, UI_FIRMWARE_ONLINE_OFFLINE);
    ui_firmware_select_online();
}

static void set_value(lv_obj_t *label, const char *value)
{
    if (!value || !*value) value = UI_UNAVAILABLE;
    const bool unavailable = strcmp(value, UI_UNAVAILABLE) == 0 || strcmp(value, "未记录") == 0;
    ui_text(label, value);
    ui_text_color(label, unavailable ? Color_MUTED : Color_INK);
}

void ui_firmware_update(const char *build, const char *running, const char *flash, ui_firmware_status_t status)
{
    lv_obj_t *const *values = firmware.tabs[TAB_LOCAL].values;
    set_value(values[0], build);
    set_value(values[1], running);
    set_value(values[2], flash);

    ui_ds_content_t content = {.title = "未记录", .color = Color_MUTED};
    switch (status) {
    case UI_FIRMWARE_MATCH:
        content.title = "一致";
        content.color = Color_DS_DONE;
        break;
    case UI_FIRMWARE_MISMATCH:
        content.title = "不一致";
        content.color = Color_DS_WAITING;
        break;
    case UI_FIRMWARE_OFFLINE:
        content.title = "离线";
        break;
    case UI_FIRMWARE_NO_BUILD:
        break;
    }
    ui_ds_status_update(&firmware.tabs[TAB_LOCAL].status, &content);
}

void ui_firmware_online_update(const char *running, const char *latest, const char *checked,
                               ui_firmware_online_status_t status)
{
    lv_obj_t *const *values = firmware.tabs[TAB_ONLINE].values;
    set_value(values[0], running);
    set_value(values[1], latest);
    set_value(values[2], checked);

    ui_ds_content_t content = {.title = "离线", .color = Color_MUTED};
    switch (status) {
    case UI_FIRMWARE_ONLINE_CHECKING:
        content.title = "检查中";
        break;
    case UI_FIRMWARE_ONLINE_LATEST:
        content.title = "已是最新版";
        content.color = Color_DS_DONE;
        break;
    case UI_FIRMWARE_ONLINE_UPDATE:
        content.title = "有新版本";
        content.color = Color_DS_WAITING;
        break;
    case UI_FIRMWARE_ONLINE_DEVELOPMENT:
        content.title = "开发版本";
        break;
    case UI_FIRMWARE_ONLINE_NO_RELEASE:
        content.title = "暂无发布";
        break;
    case UI_FIRMWARE_ONLINE_ERROR:
        content.title = "检查失败";
        content.color = Color_DS_ERROR;
        break;
    case UI_FIRMWARE_ONLINE_OFFLINE:
        break;
    case UI_FIRMWARE_ONLINE_AHEAD:
        content.title = "高于线上";
        break;
    }
    ui_ds_status_update(&firmware.tabs[TAB_ONLINE].status, &content);
}
