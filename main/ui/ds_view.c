#include "ds_view.h"
#include "widgets/primitives.h"

const char *ui_ds_status_title(ds_state_t state, ds_phase_t phase)
{
    switch (state) {
    case DS_WORKING:
        return phase == DS_PHASE_WORKING ? "工作中" :
               phase == DS_PHASE_COMPACTING ? "压缩上下文" : "思考中";
    case DS_WAITING: return "等待确认";
    case DS_ERROR: return "出错";
    case DS_DONE:
    case DS_IDLE: return "空闲";
    }
    return "未同步";
}

ui_ds_content_t ui_ds_content(ds_validity_t validity, ds_state_t state, ds_phase_t phase, bool waiting,
                              int64_t wait_elapsed_us, ds_notice_t notice, int64_t notice_elapsed_us)
{
    ui_ds_content_t content = {
        .title = "未连接", 
        .note = "等待桥接连接", 
        .link = "桥接离线",
        .color = Color_DS_OFFLINE, 
        .usb_online = validity != DS_OFFLINE, 
        .waiting = waiting,
        .notice = notice,
    };

    if (validity == DS_UNSYNCED) {
        content.title = "未同步";
        content.note = "已连接，等待状态";
        content.link = "等待同步";
    } else if (validity == DS_STALE) {
        content.title = "已过期";
        content.note = "桥接在线，状态暂未更新";
        content.link = "状态已过期";
    } else if (validity == DS_FRESH) {
        content.title = ui_ds_status_title(state, phase);
        content.link = "桥接在线";

        switch (state) {
        case DS_WORKING:
            content.note = "正在运行任务";
            content.color = Color_DS_WORKING;
            break;
        case DS_WAITING:
            content.note = "请回电脑继续操作";
            content.color = Color_DS_WAITING;
            break;
        case DS_ERROR:
            content.note = "请回电脑查看运行结果";
            content.color = Color_DS_ERROR;
            break;
        case DS_DONE:
        case DS_IDLE:
            content.note = "当前没有运行中的任务";
            break;
        }
    }
    content.border = waiting && wait_elapsed_us / 400000 % 2 ? Color_DS_WAIT_EDGE : content.color;
    if (notice != DS_NOTICE_NONE) content.toast_slide = ui_ds_toast_slide_px(notice_elapsed_us);
    return content;
}

int ui_ds_toast_slide_px(int64_t elapsed_us)
{
    /* 5 步 × 40ms：刚出现时 32（逻辑像素），之后逐步缩短，200ms 后完全落下。 */
    const int64_t offset = elapsed_us / 40000;
    return offset < 5 ? (int)(5 - offset) * UI_DS_TOAST_SLIDE_PX / 5 : 0;
}

const char *ui_ds_toast_notice_text(ds_notice_t notice)
{
    static const char *const messages[] = {"", "本轮结束", "任务运行出错", "等待你的确认"};
    return (unsigned)notice < sizeof(messages) / sizeof(messages[0]) ? messages[notice] : "";
}

uint32_t ui_ds_toast_notice_color(ds_notice_t notice)
{
    static const uint32_t colors[] = {Color_EDGE, Color_DS_DONE, Color_DS_ERROR, Color_DS_WAITING};
    return (unsigned)notice < sizeof(colors) / sizeof(colors[0]) ? colors[notice] : Color_EDGE;
}

ui_ds_status_t ui_ds_status_create(lv_obj_t *parent, int x, int y, int w)
{
    ui_ds_status_t status;
    status.lamp = ui_rect(parent, x, y + 5, 7, 7, Color_MUTED);
    status.label = ui_label(parent, x + 13, y, w - 13, 16, LV_TEXT_ALIGN_LEFT, Color_MUTED, "未连接");
    return status;
}

void ui_ds_status_update(const ui_ds_status_t *status, const ui_ds_content_t *content)
{
    ui_text(status->label, content->title);
    ui_text_color(status->label, content->color);
    ui_fill_color(status->lamp, content->color);
}

ui_ds_toast_t ui_ds_toast_create(lv_obj_t *page)
{
    ui_ds_toast_t toast = {0};
    toast.panel = ui_panel(page, 8, 208, 224, 28);
    /* A transient overlay must not leave its shadow visible when hidden. */
    lv_obj_set_hidden(lv_obj_get_sibling(toast.panel, -1), true);
    ui_fill_color(toast.panel, Color_DS_TOAST_BG);
    toast.text = ui_label(toast.panel, 8, 7, 183, 12, LV_TEXT_ALIGN_LEFT, Color_INK, "");
    ui_label(toast.panel, 196, 7, 20, 12, LV_TEXT_ALIGN_CENTER, Color_ACCENT, "DS");
    ui_ds_toast_hide(&toast);
    return toast;
}

ui_ds_toast_t ui_ds_toast_create_drop(lv_obj_t *page, int x, int y, int w)
{
    enum { HEIGHT = 32 };
    /* This transparent viewport clips the moving card at the header rule. */
    lv_obj_t *clip = ui_rect(page, x, y, w, HEIGHT, Color_BG);
    lv_obj_set_style_bg_opa(clip, LV_OPA_TRANSP, 0);
    lv_obj_t *panel = ui_rect(clip, 0, -HEIGHT, w, HEIGHT, Color_DS_TOAST_BG);
    lv_obj_set_style_border_width(panel, UI_PX(1), 0);
    lv_obj_set_style_border_post(panel, true, 0);
    lv_obj_t *text = ui_label(panel, 8, 0, w - 30, 12, LV_TEXT_ALIGN_LEFT, Color_INK, "");
    lv_label_set_long_mode(text, LV_LABEL_LONG_WRAP);
    lv_obj_align(text, LV_ALIGN_LEFT_MID, UI_PX(8), 0);
    ui_label(panel, w - 23, 9, 18, 12, LV_TEXT_ALIGN_CENTER, Color_ACCENT, "DS");
    const ui_ds_toast_t toast = {.panel = panel, .text = text, .drop_from_top = true};
    ui_ds_toast_hide(&toast);
    return toast;
}

void ui_ds_toast_show(const ui_ds_toast_t *toast, const char *text, uint32_t border, int slide_px)
{
    ui_text(toast->text, text);
    ui_border_color(toast->panel, border);
    lv_obj_set_y(toast->panel, UI_PX(toast->drop_from_top ? -slide_px : 208 + slide_px));
    ui_visible(toast->panel, true);
}

void ui_ds_toast_update(const ui_ds_toast_t *toast, const ui_ds_content_t *content)
{
    if (content->notice == DS_NOTICE_NONE) {
        ui_ds_toast_hide(toast);
        return;
    }
    ui_ds_toast_show(toast, ui_ds_toast_notice_text(content->notice),
                     ui_ds_toast_notice_color(content->notice), content->toast_slide);
}

void ui_ds_toast_hide(const ui_ds_toast_t *toast)
{
    ui_visible(toast->panel, false);
}
