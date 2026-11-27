#include "whale_bubble_texts.h"

/* 权重合计 100：三条招牌台词各 10，新增 10 条各 6，三个小彩蛋 3/3/3，一个 1。 */
const whale_bubble_line_t whale_bubble_lines[WHALE_BUBBLE_LINE_COUNT] = {
    {"好模型...↓", 10},
    {"好女孩...↓", 10},
    {"哦鲸鲸...", 10},
    {"token 来!", 3},
    {"嘻嘻嘻", 3},
    {"黎曼定理!", 3},
    {"用户怒了!", 1},
    {"摸鱼中", 6},
    {"咕噜咕噜", 6},
    {"求投喂", 6},
    {"余额告急", 6},
    {"缓冲中", 6},
    {"别戳啦", 6},
    {"满血复活", 6},
    {"想下班", 6},
    {"算力不足", 6},
    {"冒个泡", 6},
};

_Static_assert(sizeof(whale_bubble_lines) / sizeof(whale_bubble_lines[0]) == WHALE_BUBBLE_LINE_COUNT,
               "whale bubble table size changed without updating the pick test");

static int8_t line_for_roll(uint32_t roll)
{
    uint32_t accum = 0;
    for (unsigned i = 0; i < WHALE_BUBBLE_LINE_COUNT; ++i) {
        accum += whale_bubble_lines[i].weight;
        if (roll < accum) return (int8_t)i;
    }
    return -1;
}

int8_t whale_bubble_pick(uint32_t roll, int8_t last)
{
    if (roll >= WHALE_BUBBLE_WEIGHT_TOTAL) return -1;
    unsigned total = 0;
    for (unsigned i = 0; i < WHALE_BUBBLE_LINE_COUNT; ++i) total += whale_bubble_lines[i].weight;
    if (total != WHALE_BUBBLE_WEIGHT_TOTAL) return -1;

    /* 命中上一条时把 roll 顺移一位重算：只会影响到相邻权重，分布保持均匀。 */
    for (unsigned attempt = 0; attempt < WHALE_BUBBLE_WEIGHT_TOTAL; ++attempt) {
        const int8_t index = line_for_roll(roll);
        if (index < 0) return -1;
        if (index != last) return index;
        roll = (roll + 1) % WHALE_BUBBLE_WEIGHT_TOTAL;
    }
    return -1;
}
