#pragma once

#include <stdint.h>

/* ------------------------------------------------------------------
 * 点鲸娘气泡的台词表：17 条，权重合计 100。
 * 前 7 条来自 DSH 小肥鱼插件（docs/whale-bubble-texts.md），其后 10 条是
 * 为桌面伙伴写的短句；两者按统一权重抽取，权重大的更常出现。
 * ------------------------------------------------------------------ */
#define WHALE_BUBBLE_LINE_COUNT 17
#define WHALE_BUBBLE_WEIGHT_TOTAL 100

typedef struct {
    const char *text;
    uint8_t weight;
} whale_bubble_line_t;

extern const whale_bubble_line_t whale_bubble_lines[WHALE_BUBBLE_LINE_COUNT];

/* 把 [0, WHALE_BUBBLE_WEIGHT_TOTAL) 的 roll 映射到一条文案；last 是上一次
 * 命中的下标，保证不连续弹同一条。返回文案下标，表非法或 roll 越界时 -1。
 * 纯函数，随机源由调用方提供，host 测试可固定 roll 复现分布。 */
int8_t whale_bubble_pick(uint32_t roll, int8_t last);
