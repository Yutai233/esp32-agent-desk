#pragma once

#include "dsh_model.h"
#include "ui_theme.h"
#include "widgets/header.h"

/* ------------------------------------------------------------------
 * DS 状态色：ui_ds_content() 是唯一的生产者，各页面只消费结果
 * ------------------------------------------------------------------ */
#define Color_DS_OFFLINE 0x9CD5   // 未连接 / 未同步（无数据的灰） #9999AA
#define Color_DS_WORKING 0x7C7F   // 思考中（DeepSeek 蓝） #7F8DFF
#define Color_DS_WAITING 0xF524   // 等待确认（琥珀，需要人回到电脑前） #F5A524
#define Color_DS_ERROR 0xFA8A     // 出错（红） #FF5050
#define Color_DS_DONE 0x7F54      // 完成（绿，只用于提示条描边） #79E9A7
#define Color_DS_WAIT_EDGE 0x72E8 // 等待确认时外框闪烁的暗琥珀 #735D43
#define Color_DS_TOAST_BG 0x18C4  // 底部提示条底色 #1A1A22

typedef struct {
    const char *title, *note, *link;
    uint32_t color, border;
    bool usb_online, waiting;
    ds_notice_t notice;
    int toast_slide;
} ui_ds_content_t;

typedef struct {
    lv_obj_t *lamp, *label;
} ui_ds_status_t;

typedef struct {
    lv_obj_t *panel, *text;
    bool drop_from_top;
} ui_ds_toast_t;

#define UI_DS_TOAST_SLIDE_PX 32  // 下拉提示条滑入的起始偏移（逻辑像素）

/* 提示条要显示的文案、描边色与滑入进度，供通知和 home 的气泡共用。 */
const char *ui_ds_toast_notice_text(ds_notice_t notice);
uint32_t ui_ds_toast_notice_color(ds_notice_t notice);
int ui_ds_toast_slide_px(int64_t elapsed_us);

const char *ui_ds_status_title(ds_state_t state, ds_phase_t phase);
ui_ds_content_t ui_ds_content(ds_validity_t validity, ds_state_t state, ds_phase_t phase, bool waiting,
                              int64_t wait_elapsed_us, ds_notice_t notice, int64_t notice_elapsed_us);
ui_ds_status_t ui_ds_status_create(lv_obj_t *parent, int x, int y, int w);
void ui_ds_status_update(const ui_ds_status_t *status, const ui_ds_content_t *content);
ui_ds_toast_t ui_ds_toast_create(lv_obj_t *page);
ui_ds_toast_t ui_ds_toast_create_drop(lv_obj_t *page, int x, int y, int w);
/* 显示任意文案（home 的鲸娘气泡）；通知仍走 ui_ds_toast_update()。 */
void ui_ds_toast_show(const ui_ds_toast_t *toast, const char *text, uint32_t border, int slide_px);
void ui_ds_toast_update(const ui_ds_toast_t *toast, const ui_ds_content_t *content);
void ui_ds_toast_hide(const ui_ds_toast_t *toast);
