#include "settings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "connection.h"
#include "power.h"
#include "sdkconfig.h"
#include "ui_nav.h"
#include "widgets/header.h"
#include "widgets/primitives.h"

typedef enum {
    PREF_ACTIVE, PREF_STANDBY, PREF_IDLE, PREF_OFF,
    PREF_APPROVAL_VOLUME, PREF_FINISHED_VOLUME, PREF_TICK_VOLUME, PREF_COUNT,
} prefs_item_t;
typedef enum { SLIDER_TAP, SLIDER_HORIZONTAL, SLIDER_VERTICAL } slider_gesture_t;
typedef enum { TAB_DISPLAY, TAB_CONNECTION, TAB_VOLUME, TAB_CARDS, TAB_POWER, TAB_COUNT } settings_tab_t;

static const char *const tab_names[TAB_COUNT] = {"显示", "连接", "音量", "卡片", "电量"};
static const struct { const char *name, *description; } card_info[BUDDY_CARD_COUNT] = {
    [BUDDY_CARD_PC] = {"电脑状态", "GPU / CPU"},
    [BUDDY_CARD_HEADSET] = {"蓝牙耳机", "电量 / 音量"},
    [BUDDY_CARD_GIT] = {"待推送", "Git"},
    [BUDDY_CARD_BALANCE] = {"用户余额", "账户走势"},
    [BUDDY_CARD_TOKENS] = {"Token 用量", "近 7 日"},
    [BUDDY_CARD_AIR_QUALITY] = {"空气质量", "今日 / 明日"},
    [BUDDY_CARD_WOODEN_FISH] = {"电子木鱼", "今日功德"},
};
/* Keep air quality in the initially visible rows and preserve existing choice order. */
static const buddy_card_id_t choice_order[] = {
    BUDDY_CARD_PC, BUDDY_CARD_HEADSET, BUDDY_CARD_GIT,
    BUDDY_CARD_AIR_QUALITY, BUDDY_CARD_BALANCE, BUDDY_CARD_TOKENS,
    BUDDY_CARD_WOODEN_FISH,
};
_Static_assert(sizeof(choice_order) / sizeof(*choice_order) == BUDDY_CARD_COUNT, "List every card");

enum {
    ROW_H = 37, SETTINGS_BODY_Y = 82, SETTINGS_BODY_W = 224, SETTINGS_BODY_H = 150,
    SCROLL_BODY_H = 240 - SETTINGS_BODY_Y - UI_SCROLL_HINT_H,
    TAB_W = 66, TAB_H = 28, TAB_STEP = TAB_W + 4, TAB_LABEL_H = 16,
    ROTATE_Y = (PREF_OFF + 1) * ROW_H, ANGLES_Y = ROTATE_Y + ROW_H, RESET_Y = ANGLES_Y + 34,
    VOLUME_DETENTS = BUDDY_VOLUME_MAX / BUDDY_VOLUME_STEP + 1,
    STACK_CARD_MAX = 1 + BUDDY_STACK_EXTRA_MAX,
    STACK_BODY_Y = 42, STACK_ROW_Y = 35, STACK_ROW_H = 34, STACK_ROW_STEP = 40,
    STACK_PICK_MAX = BUDDY_CARD_COUNT - BUDDY_HOME_SLOT_COUNT,
    STACK_PICK_Y = 27, STACK_PICK_STEP = 37, STACK_PICK_H = 33,
};
_Static_assert(STACK_PICK_Y + (STACK_PICK_MAX - 1) * STACK_PICK_STEP + STACK_PICK_H <= 240 - STACK_BODY_Y,
               "All stack choices must fit without scrolling");
typedef enum { STACK_UP, STACK_DOWN, STACK_REMOVE, STACK_BACK, STACK_MARK } stack_action_t;
enum { STACK_ACTION_COUNT = STACK_REMOVE + 1 };
typedef struct {
    lv_obj_t *surface, *name, *controls[STACK_ACTION_COUNT];
} stack_row_t;

static const char *const angle_text[] = {"0°", "90°", "180°", "270°"};

static const uint16_t active_options[] = {10, 20, 30, 40, 50, 60, 70, 80, 90, 100};
static const uint16_t standby_options[] = {10, 20, 30, 40, 50};

#ifdef CONFIG_BUDDY_QUICK_SLEEP
static const uint16_t idle_options[] = {5, 30, 60, 90, 120};
static const uint16_t off_options[] = {10, 60, 180, 300, 600};
#else
static const uint16_t idle_options[] = {30, 60, 90, 120};
static const uint16_t off_options[] = {60, 180, 300, 600};
#endif

static const struct {
    const char *name;
    const uint16_t *options;
    size_t count;
} controls[PREF_COUNT] = {
    [PREF_ACTIVE] = {"屏幕亮度", active_options, sizeof(active_options) / sizeof(*active_options)},
    [PREF_STANDBY] = {"待机亮度", standby_options, sizeof(standby_options) / sizeof(*standby_options)},
    [PREF_IDLE] = {"进入待机", idle_options, sizeof(idle_options) / sizeof(*idle_options)},
    [PREF_OFF] = {"待机后熄屏", off_options, sizeof(off_options) / sizeof(*off_options)},
    [PREF_APPROVAL_VOLUME] = {"待确认", NULL, VOLUME_DETENTS},
    [PREF_FINISHED_VOLUME] = {"本轮结束", NULL, VOLUME_DETENTS},
    [PREF_TICK_VOLUME] = {"点击音", NULL, VOLUME_DETENTS},
};

static const buddy_sound_id_t sound_for_item[PREF_COUNT] = {
    [PREF_APPROVAL_VOLUME] = BUDDY_SOUND_APPROVAL,
    [PREF_FINISHED_VOLUME] = BUDDY_SOUND_FINISHED,
    [PREF_TICK_VOLUME] = BUDDY_SOUND_TICK,
};

static struct {
    ui_prefs_changed_cb_t on_change;
    ui_light_preview_cb_t on_light_preview;
    buddy_prefs_t prefs;
    ui_battery_badge_t badge;
    ui_scroll_hint_t scroll_hint;
    lv_obj_t *page;
    lv_obj_t *tabs[TAB_COUNT], *views[TAB_COUNT], *sliders[PREF_COUNT], *values[PREF_COUNT];
    settings_tab_t tab;
    lv_obj_t *choices[BUDDY_CARD_COUNT], *choice_names[BUDDY_CARD_COUNT], *choice_badges[BUDDY_CARD_COUNT];
    lv_obj_t *slots[BUDDY_HOME_SLOT_COUNT], *slot_names[BUDDY_HOME_SLOT_COUNT], *slot_desc[BUDDY_HOME_SLOT_COUNT];
    lv_obj_t *slot_stack_marks[BUDDY_HOME_SLOT_COUNT], *cards_stack_hint;
    unsigned selected_slot;
    struct {
        lv_obj_t *surface, *title, *editor, *picker;
        lv_obj_t *slot_text, *count_text, *add;
        lv_obj_t *pick_rows[STACK_PICK_MAX], *pick_names[STACK_PICK_MAX];
        buddy_card_id_t pick_ids[STACK_PICK_MAX];
        stack_row_t rows[STACK_CARD_MAX];
        ui_battery_badge_t badge;
        unsigned slot;
        bool picking;
    } stack;
    lv_obj_t *rotation_mode, *rotation_mode_text, *rotation_actual, *angle_buttons[4], *angle_labels[4];
    unsigned active_degrees;
    lv_point_t slider_origin;
    slider_gesture_t slider_gesture;
    bool previewing_light;
} settings;

static void create_stack_editor(lv_obj_t *page);

static void close_stack(void)
{
    settings.stack.slot = BUDDY_STACK_NONE;
    settings.stack.picking = false;
    if (settings.stack.surface) ui_visible(settings.stack.surface, false);
}

static void select_tab(settings_tab_t tab)
{
    close_stack();
    if (settings.tab == TAB_CONNECTION && tab != TAB_CONNECTION) ui_connection_hide();
    settings.tab = tab;
    for (unsigned i = 0; i < TAB_COUNT; ++i) {
        ui_visible(settings.views[i], i == tab);
        ui_fill_color(settings.tabs[i], i == tab ? Color_SELECTED : Color_CARD);
        ui_border_color(settings.tabs[i], i == tab ? Color_ACCENT : Color_EDGE);
    }
}

static void settings_select(lv_event_t *event)
{
    const settings_tab_t tab = (settings_tab_t)(uintptr_t)lv_event_get_user_data(event);
    if (tab != settings.tab) ui_click_feedback();
    select_tab(tab);
    lv_obj_scroll_to_view(settings.tabs[tab], LV_ANIM_ON);
}

static void show_tab(settings_tab_t tab)
{
    select_tab(tab);
    lv_obj_scroll_to_view(settings.tabs[tab], LV_ANIM_OFF);
}

void ui_settings_show_power(void)
{
    show_tab(TAB_POWER);
}

void ui_settings_show_connection(void)
{
    show_tab(TAB_CONNECTION);
}

static uint16_t prefs_value(prefs_item_t item)
{
    switch (item) {
    case PREF_ACTIVE: return settings.prefs.active_light;
    case PREF_STANDBY: return settings.prefs.standby_light;
    case PREF_IDLE: return settings.prefs.idle_seconds;
    case PREF_OFF: return settings.prefs.off_seconds;
    default: return settings.prefs.sound_volume[sound_for_item[item]];
    }
}

static uint16_t detent_value(prefs_item_t item, size_t detent)
{
    return controls[item].options ? controls[item].options[detent] : (uint16_t)(detent * BUDDY_VOLUME_STEP);
}

static void show_value(prefs_item_t item, unsigned value)
{
    char text[24];
    if (item == PREF_ACTIVE || item == PREF_STANDBY || item >= PREF_APPROVAL_VOLUME) {
        snprintf(text, sizeof(text), "%u%%", value);
    } else if (value % 60 == 0) snprintf(text, sizeof(text), "%u 分钟", value / 60);
    else snprintf(text, sizeof(text), "%u 秒", value);
    ui_text(settings.values[item], text);
}

static void sync_slider(prefs_item_t item)
{
    const uint16_t value = prefs_value(item);
    size_t detent = 0;
    while (detent < controls[item].count && detent_value(item, detent) != value) ++detent;
    lv_slider_set_value(settings.sliders[item], detent < controls[item].count ? (int32_t)detent : 0, LV_ANIM_OFF);
    show_value(item, value);
}

static void classify_slider_gesture(lv_indev_t *indev, lv_obj_t *slider)
{
    if (settings.slider_gesture != SLIDER_TAP) return;
    lv_point_t point;
    lv_indev_get_point(indev, &point);
    const int32_t dx = abs(point.x - settings.slider_origin.x);
    const int32_t dy = abs(point.y - settings.slider_origin.y);
    /* Match the native input device's default scroll threshold and axis choice. */
    if (dx < LV_INDEV_DEF_SCROLL_LIMIT && dy < LV_INDEV_DEF_SCROLL_LIMIT) return;
    settings.slider_gesture = dx > dy ? SLIDER_HORIZONTAL : SLIDER_VERTICAL;
    if (settings.slider_gesture == SLIDER_HORIZONTAL) lv_obj_set_scroll_chain_ver(slider, false);
}

static void settings_slider_gesture(lv_event_t *event)
{
    lv_indev_t *indev = lv_event_get_indev(event);
    if (!indev || lv_indev_get_type(indev) != LV_INDEV_TYPE_POINTER) return;
    lv_obj_t *slider = lv_event_get_current_target_obj(event);
    if (lv_event_get_code(event) == LV_EVENT_PRESSED) {
        lv_indev_get_point(indev, &settings.slider_origin);
        settings.slider_gesture = SLIDER_TAP;
        lv_obj_set_scroll_chain_ver(slider, true);
        return;
    }
    classify_slider_gesture(indev, slider);
    /* Intercept before the slider class so diagonal swipes can scroll the Display view. */
    if (settings.slider_gesture == SLIDER_VERTICAL) lv_event_stop_processing(event);
}

static void restore_active_light(void)
{
    if (!settings.previewing_light) return;
    settings.previewing_light = false;
    settings.on_light_preview(settings.prefs.active_light);
}

static void settings_slider_event(lv_event_t *event)
{
    const prefs_item_t item = (prefs_item_t)(uintptr_t)lv_event_get_user_data(event);
    lv_obj_t *slider = settings.sliders[item];
    const lv_event_code_t code = lv_event_get_code(event);
    lv_indev_t *indev = code == LV_EVENT_VALUE_CHANGED ? lv_indev_active() : lv_event_get_indev(event);
    const bool scrolling = indev && lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER &&
                           (settings.slider_gesture == SLIDER_VERTICAL || lv_indev_get_scroll_obj(indev));
    if (code == LV_EVENT_PRESS_LOST || (code == LV_EVENT_RELEASED && scrolling)) {
        sync_slider(item);
        restore_active_light();
        return;
    }
    if (scrolling) return;

    const uint16_t value = detent_value(item, lv_slider_get_value(slider));
    show_value(item, value);
    if (code == LV_EVENT_VALUE_CHANGED) {
        if (item == PREF_ACTIVE || item == PREF_STANDBY) {
            settings.previewing_light = true;
            settings.on_light_preview((uint8_t)value);
        }
        return;
    }
    if (item == PREF_STANDBY) restore_active_light();
    if (item == PREF_ACTIVE) settings.previewing_light = false;
    if (value == prefs_value(item)) return;
    switch (item) {
    case PREF_ACTIVE: settings.prefs.active_light = (uint8_t)value; break;
    case PREF_STANDBY: settings.prefs.standby_light = (uint8_t)value; break;
    case PREF_IDLE: settings.prefs.idle_seconds = value; break;
    case PREF_OFF: settings.prefs.off_seconds = value; break;
    default: settings.prefs.sound_volume[sound_for_item[item]] = (uint8_t)value; break;
    }
    settings.on_change(settings.prefs);
}

static void sync_rotation(void)
{
    const bool automatic = settings.prefs.auto_rotate;
    char text[40];
    snprintf(text, sizeof(text), "当前 %s", angle_text[settings.active_degrees / 90]);
    ui_text(settings.rotation_actual, text);
    ui_text(settings.rotation_mode_text, automatic ? "自动" : "已锁定");
    ui_fill_color(settings.rotation_mode, automatic ? Color_SELECTED : Color_CARD);
    ui_border_color(settings.rotation_mode, automatic ? Color_ACCENT : Color_EDGE);
    for (unsigned i = 0; i < 4; ++i) {
        const bool selected = !automatic && settings.prefs.rotation_degrees == i * 90;
        lv_obj_set_clickable(settings.angle_buttons[i], !automatic);
        ui_fill_color(settings.angle_buttons[i], selected ? Color_SELECTED : Color_CARD);
        ui_border_color(settings.angle_buttons[i], selected ? Color_ACCENT : Color_EDGE);
        ui_text_color(settings.angle_labels[i], selected ? Color_ACCENT : automatic ? Color_MUTED : Color_INK);
    }
}

static void settings_toggle_rotation(lv_event_t *event)
{
    (void)event;
    settings.prefs.auto_rotate = !settings.prefs.auto_rotate;
    if (!settings.prefs.auto_rotate) settings.prefs.rotation_degrees = (uint16_t)settings.active_degrees;
    sync_rotation();
    settings.on_change(settings.prefs);
    ui_click_feedback();
}

static void settings_choose_angle(lv_event_t *event)
{
    if (settings.prefs.auto_rotate) return;
    const uint16_t degrees = (uint16_t)(uintptr_t)lv_event_get_user_data(event);
    if (degrees == settings.prefs.rotation_degrees) return;
    settings.prefs.rotation_degrees = degrees;
    sync_rotation();
    settings.on_change(settings.prefs);
    ui_click_feedback();
}

static void settings_rotation_rows(lv_obj_t *parent)
{
    lv_obj_t *row = ui_rect(parent, 0, ROTATE_Y, 224, ROW_H, Color_CARD);
    ui_label(row, 8, 2, 120, 16, LV_TEXT_ALIGN_LEFT, Color_INK, "屏幕方向");
    settings.rotation_actual = ui_label(row, 8, 20, 120, 12, LV_TEXT_ALIGN_LEFT, Color_MUTED, "");
    settings.rotation_mode = ui_panel(row, 132, 3, 82, 28);
    settings.rotation_mode_text = ui_label(settings.rotation_mode, 0, 6, 82, 16, LV_TEXT_ALIGN_CENTER, Color_ACCENT, "");
    lv_obj_set_clickable(settings.rotation_mode, true);
    lv_obj_add_event_cb(settings.rotation_mode, settings_toggle_rotation, LV_EVENT_SHORT_CLICKED, NULL);
    for (unsigned i = 0; i < 4; ++i) {
        settings.angle_buttons[i] = ui_panel(parent, 2 + (int)i * 55, ANGLES_Y + 2, 52, 27);
        settings.angle_labels[i] = ui_label(settings.angle_buttons[i], 0, 6, 52, 16, LV_TEXT_ALIGN_CENTER, Color_INK, angle_text[i]);
        lv_obj_add_event_cb(settings.angle_buttons[i], settings_choose_angle, LV_EVENT_SHORT_CLICKED, (void *)(uintptr_t)(i * 90));
    }
    sync_rotation();
}

typedef struct { unsigned slot_number; bool is_extra; } card_location_t;

static void locate_cards(card_location_t locations[BUDDY_CARD_COUNT])
{
    for (unsigned slot = 0; slot < BUDDY_HOME_SLOT_COUNT; ++slot) {
        const unsigned count = buddy_home_slot_count(&settings.prefs, slot);
        for (unsigned i = 0; i < count; ++i) {
            const buddy_card_id_t id = buddy_home_slot_card(&settings.prefs, slot, i);
            locations[id] = (card_location_t){slot + 1, i != 0};
        }
    }
}

static void sync_cards(void)
{
    static const char *const badges[BUDDY_HOME_SLOT_COUNT] = {"1", "2", "3"};
    card_location_t locations[BUDDY_CARD_COUNT] = {0};
    locate_cards(locations);
    ui_text(settings.cards_stack_hint, settings.prefs.stack_count ? "已设置堆叠卡片" : "长按可设置堆叠卡片");
    for (unsigned slot = 0; slot < BUDDY_HOME_SLOT_COUNT; ++slot) {
        const buddy_card_id_t id = buddy_home_slot_card(&settings.prefs, slot, 0);
        const unsigned count = buddy_home_slot_count(&settings.prefs, slot);
        const bool selected = slot == settings.selected_slot;
        ui_fill_color(settings.slots[slot], selected ? Color_SELECTED : Color_CARD);
        ui_border_color(settings.slots[slot], selected ? Color_ACCENT : Color_EDGE);
        ui_text(settings.slot_names[slot], card_info[id].name);
        if (count > 1) {
            char description[32];
            snprintf(description, sizeof(description), "堆叠 · %u 张", count);
            ui_text(settings.slot_desc[slot], description);
        } else {
            ui_text(settings.slot_desc[slot], card_info[id].description);
        }
        ui_visible(settings.slot_stack_marks[slot], count > 1);
    }
    for (unsigned i = 0; i < BUDDY_CARD_COUNT; ++i) {
        const card_location_t location = locations[i];
        const bool current = !location.is_extra && location.slot_number == settings.selected_slot + 1;
        lv_obj_set_clickable(settings.choices[i], !location.is_extra);
        ui_border_color(settings.choices[i], current ? Color_ACCENT : Color_EDGE);
        ui_text_color(settings.choice_names[i], location.is_extra ? Color_MUTED : Color_INK);
        ui_text(settings.choice_badges[i], location.slot_number ? badges[location.slot_number - 1] : "+");
        ui_text_color(settings.choice_badges[i], location.slot_number ? Color_ACCENT : Color_MUTED);
    }
}

bool ui_settings_owns_long_press(lv_obj_t *target)
{
    if (settings.tab != TAB_CARDS) return false;
    for (lv_obj_t *obj = target; obj; obj = lv_obj_get_parent(obj)) {
        if (settings.stack.slot != BUDDY_STACK_NONE) {
            if (obj == settings.stack.surface) return true;
        } else {
            for (unsigned i = 0; i < BUDDY_HOME_SLOT_COUNT; ++i) {
                /* Even blocked slots consume the hold instead of going Home. */
                if (obj == settings.slots[i]) return true;
            }
        }
    }
    return false;
}

static bool can_edit_stack(unsigned slot)
{
    return slot < BUDDY_HOME_SLOT_COUNT &&
           (!settings.prefs.stack_count || settings.prefs.stack_slot == slot);
}

static void stack_control_enable(lv_obj_t *button, bool enabled)
{
    if (lv_obj_is_clickable(button) == enabled) return;
    lv_obj_set_clickable(button, enabled);
    lv_obj_invalidate(button); /* The chevron/cross color follows clickability. */
}

static void sync_stack(void)
{
    const unsigned slot = settings.stack.slot;
    if (slot == BUDDY_STACK_NONE) return;
    if (!can_edit_stack(slot)) {
        close_stack();
        return;
    }
    const unsigned count = buddy_home_slot_count(&settings.prefs, slot);
    if (count == STACK_CARD_MAX) settings.stack.picking = false;
    ui_visible(settings.stack.editor, !settings.stack.picking);
    ui_visible(settings.stack.picker, settings.stack.picking);
    ui_text(settings.stack.title, settings.stack.picking ? "添加卡片" : "堆叠卡片");

    if (settings.stack.picking) {
        card_location_t locations[BUDDY_CARD_COUNT] = {0};
        locate_cards(locations);
        unsigned row = 0;
        for (unsigned i = 0; i < BUDDY_CARD_COUNT; ++i) {
            const buddy_card_id_t id = choice_order[i];
            if (locations[id].slot_number) continue;
            settings.stack.pick_ids[row] = id;
            ui_text(settings.stack.pick_names[row], card_info[id].name);
            ui_visible(settings.stack.pick_rows[row++], true);
        }
        for (; row < STACK_PICK_MAX; ++row) ui_visible(settings.stack.pick_rows[row], false);
        return;
    }

    char text[64];
    snprintf(text, sizeof(text), "主页槽位 %u", slot + 1);
    ui_text(settings.stack.slot_text, text);
    snprintf(text, sizeof(text), "%u / %u 张", count, (unsigned)STACK_CARD_MAX);
    ui_text(settings.stack.count_text, text);
    for (unsigned i = 0; i < STACK_CARD_MAX; ++i) {
        const stack_row_t *row = &settings.stack.rows[i];
        ui_visible(row->surface, i < count);
        if (i >= count) continue;
        ui_text(row->name, card_info[buddy_home_slot_card(&settings.prefs, slot, i)].name);
        stack_control_enable(row->controls[STACK_UP], i > 0);
        stack_control_enable(row->controls[STACK_DOWN], i + 1 < count);
        stack_control_enable(row->controls[STACK_REMOVE], count > 1);
    }
    ui_visible(settings.stack.add, count < STACK_CARD_MAX);
    if (count < STACK_CARD_MAX) {
        lv_obj_set_y(settings.stack.add, UI_PX(STACK_ROW_Y + (int)count * STACK_ROW_STEP));
    }
}

static void save_cards(void)
{
    sync_cards();
    sync_stack();
    settings.on_change(settings.prefs);
    ui_click_feedback();
}

static void choose_slot(lv_event_t *event)
{
    const unsigned slot = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    if (settings.stack.slot != BUDDY_STACK_NONE || slot == settings.selected_slot) return;
    settings.selected_slot = slot;
    sync_cards();
    ui_click_feedback();
}

static void edit_slot(lv_event_t *event)
{
    const unsigned slot = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    if (settings.stack.slot != BUDDY_STACK_NONE || !can_edit_stack(slot)) return;
    /* The stack editor is sizeable. Leave RAM for boot and the first redraw. */
    if (!settings.stack.surface) create_stack_editor(settings.page);
    settings.stack.slot = slot;
    settings.stack.picking = false;
    sync_stack();
    ui_visible(settings.stack.surface, true);
    lv_indev_t *indev = lv_event_get_indev(event);
    if (indev) lv_indev_wait_release(indev);
    ui_click_feedback();
}

static void choose_card(lv_event_t *event)
{
    const buddy_card_id_t id = (buddy_card_id_t)(uintptr_t)lv_event_get_user_data(event);
    if (buddy_home_card_assign(&settings.prefs, settings.selected_slot, id)) save_cards();
}

static void draw_stack_action(lv_event_t *event)
{
    const stack_action_t action = (stack_action_t)(uintptr_t)lv_event_get_user_data(event);
    lv_obj_t *obj = lv_event_get_target_obj(event);
    lv_area_t area;
    lv_obj_get_coords(obj, &area);
    lv_layer_t *layer = lv_event_get_layer(event);
    const int x = (lv_area_get_width(&area) / UI_PX(1) - 9) / 2;
    const int y = (lv_area_get_height(&area) / UI_PX(1) - 9) / 2;
    const uint32_t color = action == STACK_BACK || action == STACK_MARK || lv_obj_is_clickable(obj)
        ? Color_ACCENT : Color_MUTED;
    switch (action) {
    case STACK_UP:
    case STACK_DOWN:
        for (int i = 0; i < 9; ++i) {
            const int diff = abs(i - 4);
            ui_draw_box(layer, &area, x + i, y + 2 + (action == STACK_UP ? diff : 4 - diff), 1, 1, color);
        }
        break;
    case STACK_REMOVE:
        for (int i = 0; i < 9; ++i) {
            ui_draw_box(layer, &area, x + i, y + i, 1, 1, color);
            if (i != 4) ui_draw_box(layer, &area, x + i, y + 8 - i, 1, 1, color);
        }
        break;
    case STACK_BACK:
        for (int i = 0; i < 9; ++i) ui_draw_box(layer, &area, x + 2 + abs(i - 4), y + i, 1, 1, color);
        break;
    case STACK_MARK:
        ui_draw_box(layer, &area, x + 2, y + 1, 7, 1, color);
        ui_draw_box(layer, &area, x + 8, y + 2, 1, 5, color);
        ui_draw_box(layer, &area, x + 7, y + 6, 1, 1, color);
        ui_draw_box(layer, &area, x, y + 3, 7, 1, color);
        ui_draw_box(layer, &area, x, y + 7, 7, 1, color);
        ui_draw_box(layer, &area, x, y + 4, 1, 3, color);
        ui_draw_box(layer, &area, x + 6, y + 4, 1, 3, color);
        break;
    }
}

static void create_cards_view(lv_obj_t *view)
{
    ui_label(view, 0, 0, 106, 12, LV_TEXT_ALIGN_LEFT, Color_MUTED, "可选卡片");
    ui_label(view, 118, 0, 106, 12, LV_TEXT_ALIGN_LEFT, Color_MUTED, "主页卡片");
    settings.cards_stack_hint = ui_label(view, 116, 12, 108, 12, LV_TEXT_ALIGN_LEFT, Color_MUTED, "");
    lv_obj_t *list = ui_rect(view, 0, 18, 108, 132, Color_BG);
    lv_obj_set_clickable(list, true);
    lv_obj_set_scrollable(list, true);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scroll_elastic(list, false);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_ON);
    lv_obj_set_style_width(list, UI_PX(1), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(list, ui_color(Color_MUTED), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(list, LV_OPA_50, LV_PART_SCROLLBAR);
    for (unsigned row = 0; row < sizeof(choice_order) / sizeof(*choice_order); ++row) {
        const buddy_card_id_t i = choice_order[row];
        lv_obj_t *card = settings.choices[i] = ui_panel(list, 0, (int)row * 34, 103, 30);
        lv_obj_set_clickable(card, true);
        lv_obj_add_event_cb(card, choose_card, LV_EVENT_SHORT_CLICKED, (void *)(uintptr_t)i);
        settings.choice_names[i] = ui_label(card, 7, 8, 76, 12, LV_TEXT_ALIGN_LEFT, Color_INK, card_info[i].name);
        settings.choice_badges[i] = ui_label(card, 83, 8, 13, 12, LV_TEXT_ALIGN_CENTER, Color_MUTED, "+");
    }
    for (unsigned i = 0; i < BUDDY_HOME_SLOT_COUNT; ++i) {
        lv_obj_t *card = settings.slots[i] = ui_panel(view, 118, 28 + (int)i * 42, 104, 35);
        lv_obj_set_clickable(card, true);
        lv_obj_add_event_cb(card, choose_slot, LV_EVENT_SHORT_CLICKED, (void *)(uintptr_t)i);
        lv_obj_add_event_cb(card, edit_slot, LV_EVENT_LONG_PRESSED, (void *)(uintptr_t)i);
        char index[] = {(char)('1' + i), '\0'};
        lv_obj_t *badge = ui_rect(card, 6, 10, 14, 14, Color_BG);
        ui_label(badge, 0, 1, 14, 12, LV_TEXT_ALIGN_CENTER, Color_ACCENT, index);
        settings.slot_names[i] = ui_label(card, 26, 4, 75, 12, LV_TEXT_ALIGN_LEFT, Color_INK, "");
        settings.slot_desc[i] = ui_label(card, 26, 18, 75, 12, LV_TEXT_ALIGN_LEFT, Color_MUTED, "");
        lv_obj_t *mark = settings.slot_stack_marks[i] = ui_rect(card, 89, 4, 10, 10, Color_BG);
        lv_obj_set_style_bg_opa(mark, LV_OPA_TRANSP, 0);
        lv_obj_add_event_cb(mark, draw_stack_action, LV_EVENT_DRAW_MAIN_END, (void *)(uintptr_t)STACK_MARK);
    }
    sync_cards();
}

static void stack_back(lv_event_t *event)
{
    (void)event;
    if (settings.stack.picking) {
        settings.stack.picking = false;
        sync_stack();
    } else {
        close_stack();
    }
    ui_click_feedback();
}

static void open_stack_picker(lv_event_t *event)
{
    (void)event;
    settings.stack.picking = true;
    sync_stack();
    ui_click_feedback();
}

static void pick_stack_card(lv_event_t *event)
{
    const unsigned row = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    if (buddy_home_stack_add(&settings.prefs, settings.stack.slot, settings.stack.pick_ids[row])) {
        settings.stack.picking = false;
        save_cards();
    }
}

static void change_stack_row(lv_event_t *event)
{
    const uintptr_t button_id = (uintptr_t)lv_event_get_user_data(event);
    const unsigned row = button_id / STACK_ACTION_COUNT;
    const stack_action_t action = button_id % STACK_ACTION_COUNT;
    const unsigned slot = settings.stack.slot;
    const bool changed = action == STACK_REMOVE ? buddy_home_stack_remove(&settings.prefs, slot, row)
        : buddy_home_stack_move(&settings.prefs, slot, row, action == STACK_UP ? -1 : 1);
    if (changed) save_cards();
}

static void create_stack_editor(lv_obj_t *page)
{
    /* Keep this surface above the normal settings controls. Its blank space also
     * takes pointer events so long-press cannot reach the global Home shortcut. */
    lv_obj_t *surface = settings.stack.surface = ui_rect(page, 0, 0, 240, 240, Color_BG);
    lv_obj_set_clickable(surface, true);
    lv_obj_t *header = ui_rect(surface, 0, 0, 240, UI_HEADER_H, Color_HEADER_BG);
    ui_rect(header, 0, UI_HEADER_H - 1, 240, 1, Color_HEADER_RULE);
    settings.stack.badge = ui_battery_badge_create(header);
    settings.stack.title = ui_label(header, 78, 9, 84, 16, LV_TEXT_ALIGN_CENTER, Color_INK, "堆叠卡片");
    lv_obj_t *back = ui_rect(header, 8, 6, 25, 24, Color_HEADER_BTN);
    lv_obj_set_style_border_width(back, UI_PX(1), 0);
    ui_border_color(back, Color_HEADER_BTN_EDGE);
    lv_obj_set_style_bg_color(back, ui_color(Color_HEADER_BTN_PRESS), LV_STATE_PRESSED);
    lv_obj_set_clickable(back, true);
    lv_obj_add_event_cb(back, draw_stack_action, LV_EVENT_DRAW_MAIN_END, (void *)(uintptr_t)STACK_BACK);
    lv_obj_add_event_cb(back, stack_back, LV_EVENT_SHORT_CLICKED, NULL);

    lv_obj_t *editor = settings.stack.editor = ui_rect(surface, 8, STACK_BODY_Y, SETTINGS_BODY_W,
                                                       240 - STACK_BODY_Y, Color_BG);
    settings.stack.slot_text = ui_label(editor, 0, 0, 112, 12, LV_TEXT_ALIGN_LEFT, Color_ACCENT, "");
    settings.stack.count_text = ui_label(editor, 112, 0, 112, 12, LV_TEXT_ALIGN_RIGHT, Color_MUTED, "");
    ui_label(editor, 0, 18, 224, 12, LV_TEXT_ALIGN_LEFT, Color_MUTED, "第一张默认显示，其余卡片按顺序翻看");
    for (unsigned i = 0; i < STACK_CARD_MAX; ++i) {
        stack_row_t *row = &settings.stack.rows[i];
        row->surface = ui_rect(editor, 0, STACK_ROW_Y + (int)i * STACK_ROW_STEP, 224, STACK_ROW_H + 2, Color_BG);
        lv_obj_t *panel = ui_panel(row->surface, 0, 0, 224, STACK_ROW_H);
        if (i == 0) {
            ui_fill_color(panel, Color_SELECTED);
            ui_border_color(panel, Color_ACCENT);
            ui_label(panel, 30, 20, 104, 12, LV_TEXT_ALIGN_LEFT, Color_ACCENT, "默认显示");
        }
        lv_obj_t *badge = ui_rect(panel, 7, 9, 16, 16, Color_BG);
        char index[] = {(char)('1' + i), '\0'};
        ui_label(badge, 0, 2, 16, 12, LV_TEXT_ALIGN_CENTER, Color_ACCENT, index);
        row->name = ui_label(panel, 30, i == 0 ? 3 : 9, 104, 16, LV_TEXT_ALIGN_LEFT, Color_INK, "");
        for (unsigned action = 0; action < STACK_ACTION_COUNT; ++action) {
            lv_obj_t *button = row->controls[action] = ui_rect(panel, 138 + (int)action * 28, 5, 23, 23, Color_BG);
            lv_obj_set_style_border_width(button, UI_PX(1), 0);
            lv_obj_set_style_border_post(button, true, 0);
            ui_border_color(button, Color_EDGE);
            lv_obj_set_style_bg_color(button, ui_color(Color_HEADER_BTN_PRESS), LV_STATE_PRESSED);
            lv_obj_add_event_cb(button, draw_stack_action, LV_EVENT_DRAW_MAIN_END, (void *)(uintptr_t)action);
            lv_obj_add_event_cb(button, change_stack_row, LV_EVENT_SHORT_CLICKED,
                                (void *)(uintptr_t)(i * STACK_ACTION_COUNT + action));
        }
    }

    settings.stack.add = ui_rect(editor, 0, 0, 224, 33, Color_BG);
    lv_obj_t *add_panel = ui_panel(settings.stack.add, 0, 0, 224, 31);
    ui_label(add_panel, 0, 8, 224, 12, LV_TEXT_ALIGN_CENTER, Color_ACCENT, "+ 添加卡片");
    lv_obj_set_clickable(settings.stack.add, true);
    lv_obj_add_event_cb(settings.stack.add, open_stack_picker, LV_EVENT_SHORT_CLICKED, NULL);
    ui_label(editor, 0, 172, 146, 12, LV_TEXT_ALIGN_LEFT, Color_MUTED, "修改自动保存");
    lv_obj_t *done = ui_panel(editor, 162, 163, 62, 26);
    ui_fill_color(done, Color_SELECTED);
    ui_border_color(done, Color_ACCENT);
    ui_label(done, 0, 5, 62, 16, LV_TEXT_ALIGN_CENTER, Color_INK, "完成");
    lv_obj_set_clickable(done, true);
    lv_obj_add_event_cb(done, stack_back, LV_EVENT_SHORT_CLICKED, NULL);

    lv_obj_t *picker = settings.stack.picker = ui_rect(surface, 8, STACK_BODY_Y, SETTINGS_BODY_W,
                                                       240 - STACK_BODY_Y, Color_BG);
    ui_label(picker, 0, 4, 224, 12, LV_TEXT_ALIGN_LEFT, Color_MUTED, "选择未分配的卡片");
    for (unsigned i = 0; i < STACK_PICK_MAX; ++i) {
        lv_obj_t *row = settings.stack.pick_rows[i] = ui_rect(picker, 0, STACK_PICK_Y + (int)i * STACK_PICK_STEP,
                                                             SETTINGS_BODY_W, STACK_PICK_H, Color_BG);
        lv_obj_t *panel = ui_panel(row, 0, 0, 224, 31);
        settings.stack.pick_names[i] = ui_label(panel, 10, 7, 188, 16, LV_TEXT_ALIGN_LEFT, Color_INK, "");
        ui_label(panel, 201, 8, 13, 12, LV_TEXT_ALIGN_CENTER, Color_ACCENT, "+");
        lv_obj_set_clickable(panel, true);
        lv_obj_add_event_cb(panel, pick_stack_card, LV_EVENT_SHORT_CLICKED, (void *)(uintptr_t)i);
    }
    close_stack();
}

static void settings_reset(lv_event_t *event)
{
    (void)event;
    buddy_prefs_t defaults = buddy_prefs_default();
    const bool changed = defaults.active_light != settings.prefs.active_light ||
                         defaults.standby_light != settings.prefs.standby_light ||
                         defaults.idle_seconds != settings.prefs.idle_seconds ||
                         defaults.off_seconds != settings.prefs.off_seconds ||
                         defaults.auto_rotate != settings.prefs.auto_rotate ||
                         defaults.rotation_degrees != settings.prefs.rotation_degrees;
    /* This action belongs to Display; keep preferences from other tabs. */
    memcpy(defaults.home_cards, settings.prefs.home_cards, sizeof(defaults.home_cards));
    defaults.stack_slot = settings.prefs.stack_slot;
    defaults.stack_count = settings.prefs.stack_count;
    memcpy(defaults.stack_cards, settings.prefs.stack_cards, sizeof(defaults.stack_cards));
    memcpy(defaults.sound_volume, settings.prefs.sound_volume, sizeof(defaults.sound_volume));
    settings.prefs = defaults;
    for (prefs_item_t item = PREF_ACTIVE; item <= PREF_OFF; ++item) sync_slider(item);
    sync_rotation();
    settings.on_change(settings.prefs);
    if (changed) ui_click_feedback();
}

static void settings_slider_row(lv_obj_t *parent, prefs_item_t item, int y, bool separator)
{
    lv_obj_t *row = ui_rect(parent, 0, y, 224, ROW_H, Color_CARD);
    ui_label(row, 8, 4, 128, 16, LV_TEXT_ALIGN_LEFT, Color_MUTED, controls[item].name);
    settings.values[item] = ui_label(row, 148, 6, 68, 12, LV_TEXT_ALIGN_RIGHT, Color_ACCENT, "");

    /* LVGL indexes equally spaced detents, not raw seconds/brightness. */
    lv_obj_t *slider = lv_slider_create(row);
    settings.sliders[item] = slider;
    lv_obj_remove_style_all(slider);
    lv_obj_set_pos(slider, UI_PX(14), UI_PX(25));
    lv_obj_set_size(slider, UI_PX(196), UI_PX(5));
    lv_slider_set_range(slider, 0, (int32_t)controls[item].count - 1);
    lv_obj_set_adv_hittest(slider, false); /* Allow tapping anywhere along the track. */
    lv_obj_set_press_lock(slider, true);
    lv_obj_set_gesture_bubble(slider, false);
    lv_obj_set_scroll_chain_ver(slider, true);
    lv_obj_set_ext_click_area(slider, UI_PX(7));
    lv_obj_set_style_bg_color(slider, ui_color(Color_MUTED), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(slider, LV_OPA_70, LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, ui_color(Color_ACCENT), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_pad_all(slider, UI_PX(3), LV_PART_KNOB);
    lv_obj_set_style_bg_color(slider, ui_color(Color_ACCENT), LV_PART_KNOB);
    lv_obj_set_style_bg_color(slider, ui_color(Color_INK), LV_PART_KNOB | LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_add_event_cb(slider, settings_slider_gesture, LV_EVENT_PRESSED | LV_EVENT_PREPROCESS, NULL);
    lv_obj_add_event_cb(slider, settings_slider_gesture, LV_EVENT_PRESSING | LV_EVENT_PREPROCESS, NULL);
    lv_obj_add_event_cb(slider, settings_slider_event, LV_EVENT_VALUE_CHANGED, (void *)(uintptr_t)item);
    lv_obj_add_event_cb(slider, settings_slider_event, LV_EVENT_RELEASED, (void *)(uintptr_t)item);
    lv_obj_add_event_cb(slider, settings_slider_event, LV_EVENT_PRESS_LOST, (void *)(uintptr_t)item);
    if (separator) ui_rect(parent, 8, y + ROW_H - 1, 208, 1, Color_EDGE);
    sync_slider(item);
}

static void create_volume_view(lv_obj_t *view)
{
    for (prefs_item_t item = PREF_APPROVAL_VOLUME; item < PREF_COUNT; ++item) {
        settings_slider_row(view, item, (item - PREF_APPROVAL_VOLUME) * ROW_H, item != PREF_TICK_VOLUME);
    }
    ui_label(view, 8, (PREF_COUNT - PREF_APPROVAL_VOLUME) * ROW_H + 8,
             208, 12, LV_TEXT_ALIGN_LEFT, Color_MUTED, "0% 静音");
}

void ui_settings_leave(void)
{
    close_stack();
    ui_connection_hide();
}

static bool scrollable_tab(settings_tab_t tab)
{
    return tab == TAB_DISPLAY || tab == TAB_CONNECTION;
}

static void setup_scroll(lv_obj_t *view)
{
    lv_obj_set_scrollable(view, true);
    lv_obj_set_clickable(view, true); /* Also accept swipes starting between controls. */
    lv_obj_set_scroll_dir(view, LV_DIR_VER);
    lv_obj_set_scroll_elastic(view, false);
    lv_obj_set_scrollbar_mode(view, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_width(view, UI_PX(1), LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(view, UI_PX(1), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(view, ui_color(Color_MUTED), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(view, LV_OPA_50, LV_PART_SCROLLBAR);
}

void ui_settings_create(lv_obj_t *page, ui_prefs_changed_cb_t on_change,
                        ui_light_preview_cb_t on_light_preview, bool demo)
{
    settings.page = page;
    settings.on_change = on_change;
    settings.on_light_preview = on_light_preview;
    settings.prefs = buddy_prefs_default();
    settings.selected_slot = 0;
    ui_settings_header_create(page, &settings.badge);
    /* Let the next tab peek into the viewport; the label stays centered. */
    lv_obj_t *ribbon = ui_rect(page, 8, 44, SETTINGS_BODY_W, TAB_H + 2, Color_BG);
    lv_obj_set_clickable(ribbon, true);
    lv_obj_set_scrollable(ribbon, true);
    lv_obj_set_scroll_dir(ribbon, LV_DIR_HOR);
    lv_obj_set_scroll_elastic(ribbon, false);
    lv_obj_set_scrollbar_mode(ribbon, LV_SCROLLBAR_MODE_OFF);
    for (unsigned i = 0; i < TAB_COUNT; ++i) {
        settings.tabs[i] = ui_panel(ribbon, (int)i * TAB_STEP, 0, TAB_W, TAB_H);
        ui_label(settings.tabs[i], 0, (TAB_H - TAB_LABEL_H) / 2, TAB_W, TAB_LABEL_H,
                 LV_TEXT_ALIGN_CENTER, Color_INK, tab_names[i]);
        lv_obj_set_clickable(settings.tabs[i], true);
        lv_obj_add_event_cb(settings.tabs[i], settings_select, LV_EVENT_SHORT_CLICKED, (void *)(uintptr_t)i);
        const bool scrollable = scrollable_tab((settings_tab_t)i);
        settings.views[i] = ui_rect(page, 8, SETTINGS_BODY_Y, SETTINGS_BODY_W,
                                   scrollable ? SCROLL_BODY_H : SETTINGS_BODY_H, Color_BG);
        if (scrollable) setup_scroll(settings.views[i]);
    }
    lv_obj_t *display = settings.views[TAB_DISPLAY];
    for (prefs_item_t item = PREF_ACTIVE; item <= PREF_OFF; ++item) {
        settings_slider_row(display, item, item * ROW_H, item != PREF_OFF);
    }
    settings_rotation_rows(display);
    lv_obj_t *reset = ui_panel(display, 0, RESET_Y, 222, 28);
    ui_label(reset, 8, 6, 206, 16, LV_TEXT_ALIGN_CENTER, Color_ACCENT, "恢复默认");
    lv_obj_set_clickable(reset, true);
    lv_obj_add_event_cb(reset, settings_reset, LV_EVENT_SHORT_CLICKED, NULL);
    ui_connection_create(settings.views[TAB_CONNECTION], demo);
    create_volume_view(settings.views[TAB_VOLUME]);
    create_cards_view(settings.views[TAB_CARDS]);
    ui_power_create(settings.views[TAB_POWER]);
    ui_scroll_hint_create(&settings.scroll_hint, page, SETTINGS_BODY_Y + SCROLL_BODY_H);
    select_tab(TAB_DISPLAY);
}

void ui_settings_update(buddy_prefs_t prefs, buddy_power_t power, unsigned active_degrees, int64_t now_us)
{
    const bool rotation_changed = settings.prefs.auto_rotate != prefs.auto_rotate ||
                                  settings.prefs.rotation_degrees != prefs.rotation_degrees ||
                                  settings.active_degrees != active_degrees;
    const bool cards_changed = memcmp(settings.prefs.home_cards, prefs.home_cards, sizeof(prefs.home_cards)) != 0 ||
                               settings.prefs.stack_slot != prefs.stack_slot ||
                               settings.prefs.stack_count != prefs.stack_count ||
                               memcmp(settings.prefs.stack_cards, prefs.stack_cards, sizeof(prefs.stack_cards)) != 0;
    settings.prefs = prefs;
    settings.active_degrees = active_degrees;
    if (rotation_changed) sync_rotation();
    if (cards_changed) {
        sync_cards();
        sync_stack();
    }
    ui_battery_badge_update(&settings.badge, power);
    if (settings.stack.slot != BUDDY_STACK_NONE) ui_battery_badge_update(&settings.stack.badge, power);
    if (settings.tab == TAB_POWER) ui_power_update(power);
    else if (settings.tab == TAB_CONNECTION) ui_connection_update(now_us);
    ui_scroll_hint_update(&settings.scroll_hint,
                          scrollable_tab(settings.tab) ? settings.views[settings.tab] : NULL, now_us);
    for (prefs_item_t item = PREF_ACTIVE; item < PREF_COUNT; ++item) {
        if (!lv_slider_is_dragged(settings.sliders[item])) sync_slider(item);
    }
}
