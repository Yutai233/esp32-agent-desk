#pragma once

#include "lvgl.h"

/* 逻辑坐标（240x240 设计稿）换算到物理像素（480x480） */
#define UI_PX(n) ((n) * 2)

/* ------------------------------------------------------------------
 * 全局色板
 *
 * 值是屏幕原生的 16 位 RGB565 打包值；注释里的 #RRGGBB 是设计稿
 * （tools/ui-prototype.html）的 24 位原值，改色时以它为准算出新值。
 * 565 只有 5/6/5 位，24 位原值差 1~2 阶会落到同一个值上（例如
 * Color_CARD 与 Color_HEADER_BG），这是面板精度，不是笔误。
 * ------------------------------------------------------------------ */
#define Color_BG 0x0862          // 页面底色 #0E0E12
#define Color_INK 0xEF5D         // 主要文字：标题与数值 #E8E8EF
#define Color_MUTED 0xAD57       // 次要文字、灰态、演示水印 #A8A8B8
#define Color_EDGE 0x31A8        // 分割线与卡片描边 #343441
#define Color_CARD 0x10A3        // 卡片填充 #16161E
#define Color_ACCENT 0xB55F      // 强调紫：USB 在线、可改的值、箭头 #B5ABFF
#define Color_HEADER_BG 0x10A3   // 顶栏底色（电量徽标同色） #16161C
#define Color_SELECTED 0x2927    // 选中浮起面：选中标签、返回键 #28243B
#define Color_OFF 0x0000         // 熄屏页底色：纯黑最省电 #000000
#define Color_STANDBY_BG 0x0841  // 待机页底色 #0B0B0E

#define Color_TREND_FILL 0x2908  // 趋势淡底 #282242
#define Color_TREND_LINE 0x943F  // 像素趋势线 #9084FF

/* 缺值占位符：这是文案不是颜色，只是各页面都要用它 */
#define UI_UNAVAILABLE "—"

/* RGB565 -> lv_color_t。lv_color_t 内部是 8 位通道，这里把 5/6/5 位
 * 用自身最高位补满，保证 LVGL 再量化回 565 时像素与设计值一致。
 * .c 里的颜色一律写成 Color_xxx 宏，经它交给 LVGL。 */
static inline lv_color_t ui_color(uint32_t rgb565)
{
    const uint8_t r5 = (uint8_t)((rgb565 >> 11) & 0x1F);
    const uint8_t g6 = (uint8_t)((rgb565 >> 5) & 0x3F);
    const uint8_t b5 = (uint8_t)(rgb565 & 0x1F);
    return lv_color_make((uint8_t)((r5 << 3) | (r5 >> 2)),
                         (uint8_t)((g6 << 2) | (g6 >> 4)),
                         (uint8_t)((b5 << 3) | (b5 >> 2)));
}
