#include "battery.h"
#include "primitives.h"

#include <stdio.h>
#include <string.h>

enum { CHARGE_WIPE_MS = 600 };
static bool charging;
static uint32_t charge_started_ms;

void ui_battery_track_power(buddy_power_t power)
{
    const bool active = power.valid && power.present && power.charging;
    if (active && !charging) charge_started_ms = lv_tick_get();
    charging = active;
}

static void draw_bolt(lv_event_t *event)
{
    /* Six-pixel-wide monochrome lightning on the same integer grid as the shell. */
    static const uint8_t start[] = {3, 2, 1, 0, 2, 1, 1};
    static const uint8_t width[] = {2, 2, 3, 6, 3, 3, 1};
    const int scale = (int)(uintptr_t)lv_event_get_user_data(event);
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_target_obj(event), &area);
    lv_layer_t *layer = lv_event_get_layer(event);
    for (int row = 0; row < 7; ++row) {
        ui_draw_box(layer, &area, start[row] * scale, row * scale, width[row] * scale,
                    scale, Color_HEADER_BG);
    }
}

ui_battery_t ui_battery_create(lv_obj_t *parent, int x, int y, int scale, uint32_t rgb565)
{
    /* 18×9 shell with four cells (or a solid charge fill) and a 2×5 terminal. */
    lv_obj_t *icon = ui_rect(parent, x, y, 20 * scale, 9 * scale, rgb565);
    lv_obj_set_style_bg_opa(icon, LV_OPA_TRANSP, 0);
    ui_battery_t view;
    view.body = ui_rect(icon, 0, 0, 18 * scale, 9 * scale, rgb565);
    lv_obj_set_style_border_width(view.body, UI_PX(scale), 0);
    view.tip = ui_rect(icon, 18 * scale, 2 * scale, 2 * scale, 5 * scale, Color_MUTED);
    const int inside = 11 * scale;
    for (int i = 0; i < 4; ++i) {
        const int start = i * inside / 4, end = (i + 1) * inside / 4;
        view.bars[i] = ui_rect(icon, (2 + i) * scale + start, 2 * scale,
                               end - start, 5 * scale, Color_BATTERY_TRACK);
    }
    /* The art stays anchored to the right as its viewport expands left. */
    view.charge_clip = ui_rect(icon, 0, 0, 20 * scale, 9 * scale, rgb565);
    lv_obj_set_style_bg_opa(view.charge_clip, LV_OPA_TRANSP, 0);
    lv_obj_align(view.charge_clip, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_t *art = ui_rect(view.charge_clip, 0, 0, 20 * scale, 9 * scale, rgb565);
    lv_obj_set_style_bg_opa(art, LV_OPA_TRANSP, 0);
    lv_obj_align(art, LV_ALIGN_RIGHT_MID, 0, 0);
    ui_rect(art, 0, 0, 18 * scale, 9 * scale, Color_BATTERY_HIGH);
    ui_rect(art, 18 * scale, 2 * scale, 2 * scale, 5 * scale, Color_BATTERY_HIGH);
    lv_obj_t *bolt = ui_rect(art, 6 * scale, scale, 6 * scale, 7 * scale, Color_HEADER_BG);
    lv_obj_set_style_bg_opa(bolt, LV_OPA_TRANSP, 0);
    lv_obj_add_event_cb(bolt, draw_bolt, LV_EVENT_DRAW_MAIN_END, (void *)(uintptr_t)scale);
    ui_visible(view.charge_clip, false);
    return view;
}

uint32_t ui_battery_color(buddy_power_t power)
{
    if (power.valid && power.present && power.charging) return Color_BATTERY_HIGH;
    if (!power.valid || power.percent < 0) return Color_MUTED;
    return power.percent >= 60 ? Color_BATTERY_HIGH :
           power.percent >= 20 ? Color_BATTERY_MID : Color_BATTERY_LOW;
}

void ui_battery_percent(char out[12], buddy_power_t power)
{
    if (power.valid && power.percent >= 0 && power.percent <= 100) {
        snprintf(out, 12, "%u%%", (unsigned)power.percent);
    } else strcpy(out, UI_UNAVAILABLE);
}

void ui_battery_update(const ui_battery_t *view, buddy_power_t power)
{
    power.charging = false; /* The normal icon remains underneath the charging artwork. */
    const uint32_t rgb = ui_battery_color(power);
    const int bars = power.valid && power.percent >= 0 ? (power.percent + 24) / 25 : 0;
    ui_border_color(view->body, rgb);
    ui_fill_color(view->tip, rgb);
    for (int i = 0; i < 4; ++i) {
        ui_fill_color(view->bars[i], i < bars ? rgb : Color_BATTERY_TRACK);
    }
    const uint32_t elapsed = charging ? lv_tick_elaps(charge_started_ms) : 0;
    const int32_t full = lv_obj_get_style_width(lv_obj_get_parent(view->charge_clip), 0);
    const int32_t width = elapsed >= CHARGE_WIPE_MS ? full : full * (int32_t)elapsed / CHARGE_WIPE_MS;
    if (width > 0 && lv_obj_get_style_width(view->charge_clip, 0) != width) {
        lv_obj_set_width(view->charge_clip, width);
    }
    ui_visible(view->charge_clip, width > 0);
}

ui_battery_badge_t ui_battery_badge_create(lv_obj_t *header)
{
    /* 徽标底必须和顶栏同色，否则电池外壳在 hitbox 上会透出另一种底。 */
    lv_obj_t *hitbox = ui_rect(header, 183, 6, 57, 24, Color_HEADER_BG);
    lv_obj_set_style_bg_opa(hitbox, LV_OPA_TRANSP, 0);
    return (ui_battery_badge_t){
        .hitbox = hitbox,
        .battery = ui_battery_create(hitbox, 2, 8, 1, Color_HEADER_BG),
        .percent = ui_label(hitbox, 25, 6, 24, 12, LV_TEXT_ALIGN_RIGHT, Color_BATTERY_TEXT, UI_UNAVAILABLE),
    };
}

void ui_battery_badge_update(const ui_battery_badge_t *badge, buddy_power_t power)
{
    char pct[12];
    ui_battery_percent(pct, power);
    ui_battery_update(&badge->battery, power);
    ui_text(badge->percent, pct);
}
