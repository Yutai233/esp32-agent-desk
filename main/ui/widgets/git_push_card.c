#include "widgets/git_push_card.h"

#include <stdio.h>
#include <string.h>
#include "fonts/pixel_font.h"
#include "widgets/primitives.h"

#include "git_push_art.inc"

#define SLOT_EDGE 0x2126
#define GIT_REPO_INK 0xAD78
#define GIT_BRANCH_INK 0x9495
#define ARROW_W 12
#define ARROW_H 48
#define MOTION_US INT64_C(1800000)
#define MOTION_STEPS 62
#define META_WIDTH 60
#define ASCII_ADVANCE 5

static struct {
    lv_obj_t *box, *logo, *arrow, *title, *repo, *detail;
    git_push_t shown;
    int64_t started_us;
    int phase;
    bool moving;
} card;

static void draw_logo(lv_event_t *event)
{
    lv_area_t area;
    lv_obj_get_coords(card.logo, &area);
    lv_layer_t *layer = lv_event_get_layer(event);
    const uint32_t color = card.shown.state == GIT_PUSH_OK ? Color_INK : Color_MUTED;
    for (int y = 0; y < 30; ++y) {
        const uint32_t row = git_mark_rows[y];
        for (int x = 0; x < 30;) {
            const int start = x;
            while (x < 30 && (row & (UINT32_C(1) << x))) ++x;
            if (x > start) ui_draw_box(layer, &area, start, y, x - start, 1, color);
            else ++x;
        }
    }
}

static void draw_arrow(lv_event_t *event)
{
    /* V3 silhouette; two chevrons on the same axis as the fixed V2 mark. */
    static const uint16_t rows[] = {0x060, 0x0F0, 0x1F8, 0x39C, 0x70E, 0xE07};
    static const uint16_t tones[] = {0x6968, 0x99EA, 0xD26C, 0xFB2E};
    lv_area_t area;
    lv_obj_get_coords(card.arrow, &area);
    lv_layer_t *layer = lv_event_get_layer(event);
    for (int i = 0; i < 2; ++i) {
        const int top = ARROW_H - 1 + 9 * i - card.phase;
        for (int y = 0; y < 6; ++y) {
            const int pos = top + y;
            if (pos < 0 || pos >= ARROW_H) continue;
            const int edge = LV_MIN(pos, ARROW_H - 1 - pos);
            for (int x = 0; x < ARROW_W;) {
                const int start = x;
                while (x < ARROW_W && (rows[y] & (1U << x))) ++x;
                if (x > start) ui_draw_box(layer, &area, start, pos, x - start, 1, tones[LV_MIN(3, edge / 2)]);
                else ++x;
            }
        }
    }
}

static lv_obj_t *art_layer(int x, int y, int w, int h, lv_event_cb_t draw)
{
    lv_obj_t *obj = ui_rect(card.box, x, y, w, h, Color_CARD);
    lv_obj_set_style_bg_opa(obj, LV_OPA_TRANSP, 0);
    lv_obj_add_event_cb(obj, draw, LV_EVENT_DRAW_MAIN, NULL);
    ui_visible(obj, false);
    return obj;
}

static lv_obj_t *meta_label(int y, uint32_t color)
{
    lv_obj_t *label = ui_label(card.box, 43, y, META_WIDTH, 12, LV_TEXT_ALIGN_LEFT, color, "");
    lv_obj_set_style_text_font(label, &buddy_git_meta_20, 0);
    ui_visible(label, false);
    return label;
}

static void short_ascii(char *out, const char *name, size_t limit)
{
    const bool clipped = strlen(name) > limit;
    const size_t n = clipped ? limit : strlen(name);
    memcpy(out, name, n);
    if (clipped && n) out[n - 1] = '~';
    out[n] = '\0';
}

void ui_git_push_card_create(lv_obj_t *parent, int x, int y)
{
    memset(&card, 0, sizeof(card));
    card.box = ui_rect(parent, x, y, 108, 56, Color_BG);
    lv_obj_set_style_border_width(card.box, UI_PX(1), 0);
    lv_obj_set_style_border_post(card.box, true, 0);
    ui_border_color(card.box, SLOT_EDGE);
    card.logo = art_layer(7, 13, 30, 30, draw_logo);
    card.arrow = art_layer(16, 4, ARROW_W, ARROW_H, draw_arrow);
    card.title = ui_label(card.box, 42, 8, 64, 16, LV_TEXT_ALIGN_LEFT, Color_INK, "");
    ui_visible(card.title, false);
    card.repo = meta_label(31, GIT_REPO_INK);
    card.detail = meta_label(42, GIT_BRANCH_INK);
}

void ui_git_push_card_update(const git_push_t *data, bool allow_motion, int64_t now_us)
{
    const bool pending = data->state == GIT_PUSH_OK && data->ahead > 0;
    const git_push_state_t state = data->state == GIT_PUSH_OK && !pending ? GIT_PUSH_DISABLED : data->state;
    const bool changed = card.shown.state != state || (pending &&
        (card.shown.ahead != data->ahead || strcmp(card.shown.repo, data->repo) || strcmp(card.shown.branch, data->branch)));
    if (changed) {
        card.shown = pending ? *data : (git_push_t){.state = state};
        const bool occupied = state != GIT_PUSH_DISABLED;
        ui_fill_color(card.box, occupied ? Color_CARD : Color_BG);
        ui_border_color(card.box, occupied ? Color_EDGE : SLOT_EDGE);
        ui_visible(card.logo, occupied);
        if (occupied) lv_obj_invalidate(card.logo);
        ui_visible(card.title, occupied);
        ui_visible(card.repo, pending);
        ui_visible(card.detail, pending);
        if (pending) {
            char repo[META_WIDTH / ASCII_ADVANCE + 1];
            char branch[sizeof(repo)], count[11], detail[24];
            short_ascii(repo, data->repo, sizeof(repo) - 1);
            snprintf(count, sizeof(count), "%u", (unsigned)data->ahead);
            /* Reserve two cells for 个 and three for spaces/dot. For extreme
             * counts retain the exact number even if the branch no longer fits. */
            const int space = META_WIDTH / ASCII_ADVANCE - (int)strlen(count) - 5;
            if (space > 0) {
                short_ascii(branch, data->branch, (size_t)space);
                snprintf(detail, sizeof(detail), "%s · %s个", branch, count);
            } else {
                snprintf(detail, sizeof(detail), "%s个", count);
            }
            ui_text(card.repo, repo);
            ui_text(card.detail, detail);
            lv_obj_set_y(card.title, UI_PX(8));
            lv_obj_set_style_text_font(card.title, &buddy_pixel_32, 0);
            ui_text_color(card.title, Color_INK);
            ui_text(card.title, "待推送");
        } else if (occupied) {
            lv_obj_set_y(card.title, UI_PX(22));
            lv_obj_set_style_text_font(card.title, &buddy_pixel_24, 0);
            ui_text_color(card.title, Color_MUTED);
            ui_text(card.title, state == GIT_PUSH_NO_UPSTREAM ? "未设上游" : "未同步");
        }
        card.moving = pending && allow_motion;
        card.started_us = now_us;
        card.phase = -1;
    }
    const int64_t elapsed = now_us - card.started_us;
    if (!allow_motion || elapsed < 0 || elapsed >= MOTION_US) card.moving = false;
    ui_visible(card.arrow, card.moving);
    if (card.moving) {
        const int phase = (int)(elapsed * MOTION_STEPS / MOTION_US);
        if (phase != card.phase) {
            card.phase = phase;
            lv_obj_invalidate(card.arrow);
        }
    }
}
