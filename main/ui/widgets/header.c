#include "header.h"
#include "primitives.h"
#include "pixel_font.h"
#include "ui_nav.h"

static void draw_header_icon(lv_event_t *event)
{
    const uint16_t *rows = lv_event_get_user_data(event);
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_target_obj(event), &area);
    lv_layer_t *layer = lv_event_get_layer(event);
    for (int y = 0; y < 13; ++y) {
        /* Emit each horizontal run as a single draw task. */
        int x = 0;
        while (x < 13) {
            if (!(rows[y] & (1u << (12 - x)))) { ++x; continue; }
            const int start = x++;
            while (x < 13 && (rows[y] & (1u << (12 - x)))) ++x;
            ui_draw_box(layer, &area, 6 + start, 5 + y, x - start, 1, Color_HEADER_ICON);
        }
    }
}

static void make_header_action(lv_obj_t *header, bool gear)
{
    lv_obj_t *action = ui_rect(header, 8, 6, 25, 24, Color_HEADER_BTN);
    lv_obj_set_style_border_width(action, UI_PX(1), 0);
    ui_border_color(action, Color_HEADER_BTN_EDGE);
    lv_obj_set_style_bg_color(action, ui_color(Color_HEADER_BTN_PRESS), LV_STATE_PRESSED);
    lv_obj_add_event_cb(action, draw_header_icon, LV_EVENT_DRAW_MAIN_END,
                        (void *)(gear ? buddy_gear_rows : buddy_home_rows));
    ui_nav_link(action, gear ? UI_PAGE_SETTINGS : UI_PAGE_HOME, 2);
}

static lv_obj_t *make_header(lv_obj_t *page)
{
    lv_obj_t *header = ui_rect(page, 0, 0, 240, UI_HEADER_H, Color_HEADER_BG);
    ui_rect(header, 0, UI_HEADER_H - 1, 240, 1, Color_HEADER_RULE);
    return header;
}

static ui_battery_badge_t make_badge(lv_obj_t *header)
{
    ui_battery_badge_t badge = ui_battery_badge_create(header);
    ui_nav_settings(badge.hitbox, UI_SETTINGS_SHORTCUT_POWER, 1);
    return badge;
}

enum { TAB_X = 38, TAB_W = 144, TAB_Y = 7, TAB_H = 23 };

static struct {
    lv_obj_t *ribbon, *active;
} primary[UI_PAGE_COUNT];
static int32_t primary_scroll_x;

bool ui_ds_header_tabs_contain(const lv_point_t *point)
{
    return point->x >= UI_PX(TAB_X) && point->x < UI_PX(TAB_X + TAB_W) &&
           point->y >= UI_PX(TAB_Y) && point->y < UI_PX(TAB_Y + TAB_H);
}

void ui_ds_header_switch(ui_page_id_t from, ui_page_id_t to)
{
    if (primary[from].ribbon) primary_scroll_x = lv_obj_get_scroll_x(primary[from].ribbon);
    if (!primary[to].ribbon) return;
    lv_obj_scroll_to_x(primary[to].ribbon, primary_scroll_x, LV_ANIM_OFF);
    lv_obj_scroll_to_view(primary[to].active, LV_ANIM_OFF);
}

void ui_ds_header_create(lv_obj_t *page, ui_ds_header_t *view, ui_page_id_t selected)
{
    static const struct {
        ui_page_id_t page;
        const char *title;
        int x, width;
    } tabs[] = {
        {UI_PAGE_HOME, "工位", 0, 40},
        {UI_PAGE_DETAIL, "DSH 详情", 42, 58},
        {UI_PAGE_DEVICES, "设备", 102, 51},
    };
    if (selected == UI_PAGE_HOME) primary_scroll_x = 0;
    lv_obj_t *header = make_header(page);
    make_header_action(header, selected == UI_PAGE_HOME);
    view->badge = make_badge(header);
    lv_obj_t *ribbon = ui_rect(header, TAB_X, TAB_Y, TAB_W, TAB_H, Color_HEADER_BG);
    lv_obj_set_clickable(ribbon, true);
    lv_obj_set_scrollable(ribbon, true);
    lv_obj_set_scroll_dir(ribbon, LV_DIR_HOR);
    lv_obj_set_scroll_elastic(ribbon, false);
    lv_obj_set_scrollbar_mode(ribbon, LV_SCROLLBAR_MODE_OFF);
    primary[selected].ribbon = ribbon;

    for (unsigned i = 0; i < sizeof(tabs) / sizeof(*tabs); ++i) {
        const bool active = selected == tabs[i].page;
        const int width = tabs[i].width;
        lv_obj_t *tab = ui_rect(ribbon, tabs[i].x, 1, width, 21,
                                active ? Color_SELECTED : Color_HEADER_BG);
        ui_label(tab, 0, 3, width, 12, LV_TEXT_ALIGN_CENTER,
                 active ? Color_INK : Color_MUTED, tabs[i].title);
        if (active) {
            primary[selected].active = tab;
            ui_rect(tab, 0, 19, width, 2, Color_HEADER_TAB_LINE);
        } else {
            ui_nav_link(tab, tabs[i].page, 0);
        }
    }
}

void ui_ds_header_update(const ui_ds_header_t *view, buddy_power_t power)
{
    ui_battery_badge_update(&view->badge, power);
}

void ui_settings_header_create(lv_obj_t *page, ui_battery_badge_t *badge)
{
    lv_obj_t *header = make_header(page);
    make_header_action(header, false);
    *badge = make_badge(header);
    ui_label(header, 78, 9, 84, 16, LV_TEXT_ALIGN_CENTER, Color_INK, "设置");
}
