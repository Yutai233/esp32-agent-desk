#include "primitives.h"

#include <string.h>
#include "pixel_font.h"

lv_obj_t *ui_rect(lv_obj_t *parent, int x, int y, int w, int h, uint32_t rgb565)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);

    lv_obj_set_scrollable(obj, false);
    lv_obj_set_clickable(obj, false);

    lv_obj_set_pos(obj, UI_PX(x), UI_PX(y));
    lv_obj_set_size(obj, UI_PX(w), UI_PX(h));

    lv_obj_set_style_bg_color(obj, ui_color(rgb565), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    return obj;
}   //造了个实心纯色、无装饰、无子控件的矩形对象

void ui_border_color(lv_obj_t *obj, uint32_t rgb565)
{
    const lv_color_t color = ui_color(rgb565);
    if (!lv_color_eq(lv_obj_get_style_border_color(obj, 0), color)) {
        lv_obj_set_style_border_color(obj, color, 0);
    }
}

lv_obj_t *ui_panel(lv_obj_t *parent, int x, int y, int w, int h)
{
    ui_rect(parent, x + 2, y + 2, w, h, Color_SHADOW);
    lv_obj_t *obj = ui_rect(parent, x, y, w, h, Color_CARD);
    lv_obj_set_style_border_width(obj, UI_PX(1), 0);
    /* Post border: rectangle coordinates for children remain independent of it. */
    lv_obj_set_style_border_post(obj, true, 0);
    lv_obj_set_style_border_color(obj, ui_color(Color_EDGE), 0);
    return obj;
}

lv_obj_t *ui_label(lv_obj_t *parent, int x, int y, int width, int size,
                   lv_text_align_t align, uint32_t rgb565, const char *text)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_clickable(obj, false);
    lv_obj_set_scrollable(obj, false);

    lv_obj_set_pos(obj, UI_PX(x), UI_PX(y));
    lv_obj_set_width(obj, UI_PX(width));
    
    lv_label_set_long_mode(obj, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(obj, size == 16 ? &buddy_pixel_32 : &buddy_pixel_24, 0);
    lv_obj_set_style_text_align(obj, align, 0);
    lv_obj_set_style_text_color(obj, ui_color(rgb565), 0);
    lv_label_set_text(obj, text);
    return obj;
}

void ui_text(lv_obj_t *obj, const char *value)
{
    if (strcmp(lv_label_get_text(obj), value) != 0) lv_label_set_text(obj, value);
}

void ui_text_color(lv_obj_t *obj, uint32_t rgb565)
{
    const lv_color_t color = ui_color(rgb565);
    if (!lv_color_eq(lv_obj_get_style_text_color(obj, 0), color)) {
        lv_obj_set_style_text_color(obj, color, 0);
    }
}

void ui_fill_color(lv_obj_t *obj, uint32_t rgb565)
{
    const lv_color_t color = ui_color(rgb565);
    if (!lv_color_eq(lv_obj_get_style_bg_color(obj, 0), color)) {
        lv_obj_set_style_bg_color(obj, color, 0);
    }
}

void ui_visible(lv_obj_t *obj, bool show)
{
    if (lv_obj_is_hidden(obj) == show) lv_obj_set_hidden(obj, !show);
}

void ui_draw_box(lv_layer_t *layer, const lv_area_t *obj, int x, int y, int w, int h, uint32_t rgb565)
{
    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.bg_color = ui_color(rgb565);
    const lv_area_t area = {obj->x1 + UI_PX(x), obj->y1 + UI_PX(y),
                            obj->x1 + UI_PX(x + w) - 1, obj->y1 + UI_PX(y + h) - 1};
    const lv_area_t *clip = &layer->_clip_area;
    if (area.x1 <= clip->x2 && area.x2 >= clip->x1 && area.y1 <= clip->y2 && area.y2 >= clip->y1) {
        lv_draw_rect(layer, &dsc, &area);
    }
}

static void draw_scroll_hint(lv_event_t *event)
{
    const ui_scroll_hint_t *hint = lv_event_get_user_data(event);
    lv_area_t area;
    lv_obj_get_coords(hint->obj, &area);
    lv_layer_t *layer = lv_event_get_layer(event);
    static const uint8_t bounce[] = {0, 1, 2, 3, 2, 1};
    const int y = 2 + bounce[hint->phase];
    for (int step = 0; step < 4; ++step) {
        ui_draw_box(layer, &area, step, y + step, 2, 2, Color_ACCENT);
        ui_draw_box(layer, &area, 8 - step, y + step, 2, 2, Color_ACCENT);
    }
}

void ui_scroll_hint_create(ui_scroll_hint_t *hint, lv_obj_t *page, int y)
{
    hint->phase = 0;
    hint->obj = ui_rect(page, 115, y, 10, UI_SCROLL_HINT_H, Color_BG);
    lv_obj_add_event_cb(hint->obj, draw_scroll_hint, LV_EVENT_DRAW_MAIN_END, hint);
    ui_visible(hint->obj, false);
}

void ui_scroll_hint_update(ui_scroll_hint_t *hint, lv_obj_t *scroll, int64_t now_us)
{
    const bool more = scroll && lv_obj_get_scroll_bottom(scroll) > 0;
    ui_visible(hint->obj, more);
    if (more) {
        const unsigned phase = (unsigned)((now_us / INT64_C(200000)) % 6);
        if (hint->phase != phase) {
            hint->phase = phase;
            lv_obj_invalidate(hint->obj);
        }
    }
}
