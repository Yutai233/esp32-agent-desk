#include "power.h"

#include "widgets/battery.h"
#include "widgets/primitives.h"

static struct {
    ui_battery_t battery;
    lv_obj_t *value, *status, *source;
} power_view;

void ui_power_create(lv_obj_t *parent)
{
    lv_obj_t *card = ui_panel(parent, 0, 0, 224, 96);
    power_view.value = ui_label(card, 8, 7, 208, 16, LV_TEXT_ALIGN_CENTER, Color_MUTED, UI_UNAVAILABLE);
    power_view.battery = ui_battery_create(card, 72, 30, 4, Color_CARD);
    power_view.status = ui_label(card, 8, 73, 208, 12, LV_TEXT_ALIGN_CENTER, Color_MUTED, "");

    lv_obj_t *source = ui_panel(parent, 0, 103, 224, 30);
    ui_label(source, 8, 9, 90, 12, LV_TEXT_ALIGN_LEFT, Color_MUTED, "外部供电");
    power_view.source = ui_label(source, 99, 9, 117, 12, LV_TEXT_ALIGN_RIGHT, Color_INK, UI_UNAVAILABLE);
    ui_label(parent, 0, 137, 224, 12, LV_TEXT_ALIGN_CENTER, Color_MUTED, "AXP2101");
}

void ui_power_update(buddy_power_t power)
{
    char pct[12];
    ui_battery_percent(pct, power);
    ui_battery_update(&power_view.battery, power);
    ui_text(power_view.value, pct);
    ui_text_color(power_view.value, ui_battery_color(power));
    const char *status = !power.valid ? "电量读取失败" : !power.present ? "未接电池" :
                         power.charging ? "充电中" : power.percent < 0 ? "电量未知" : "已接电池";
    ui_text(power_view.status, status);
    ui_text(power_view.source, !power.valid ? UI_UNAVAILABLE : power.usb ? "USB 已连接" : "未连接");
}
