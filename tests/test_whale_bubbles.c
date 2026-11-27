#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "whale_bubble_texts.h"

#ifdef NDEBUG
#error "This test requires asserts"
#endif

/* 气泡的文本区：label 宽 78 逻辑像素（物理 156），而「DS」角标从物理 170
 * 开始，所以正文只能用掉 32..170 这 138 物理像素；像素字体 ASCII 每字 12、
 * 汉字/全角每字 24，五字正文 = 120 刚好留出边距。 */
#define MAX_WIDTH_PX 138
#define MAX_WIDE_CHARS 5

static unsigned width_px(const char *text)
{
    unsigned px = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p; ++p) {
        if (*p < 0x80) px += 12;                /* 半角字符。 */
        else if ((*p & 0xC0) != 0x80) px += 24; /* 一个多字节字符只数一次。 */
    }
    return px;
}

static unsigned wide_chars(const char *text)
{
    unsigned count = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p; ++p) {
        if (*p >= 0x80 && (*p & 0xC0) != 0x80) ++count;
    }
    return count;
}

static void verify_table(void)
{
    assert(sizeof(whale_bubble_lines) / sizeof(whale_bubble_lines[0]) == WHALE_BUBBLE_LINE_COUNT);
    unsigned total = 0;
    for (unsigned i = 0; i < WHALE_BUBBLE_LINE_COUNT; ++i) {
        const whale_bubble_line_t *line = &whale_bubble_lines[i];
        assert(line->weight > 0);
        assert(strlen(line->text) > 0);
        assert(width_px(line->text) <= MAX_WIDTH_PX);
        assert(wide_chars(line->text) <= MAX_WIDE_CHARS);
        total += line->weight;
    }
    assert(total == WHALE_BUBBLE_WEIGHT_TOTAL);
}

static void verify_distribution(void)
{
    /* 权重即抽中概率：遍历一遍 roll 空间，每个下标应恰好命中 weight 次。 */
    unsigned hits[WHALE_BUBBLE_LINE_COUNT] = {0};
    for (uint32_t roll = 0; roll < WHALE_BUBBLE_WEIGHT_TOTAL; ++roll) {
        const int8_t index = whale_bubble_pick(roll, -1);
        assert(index >= 0 && index < WHALE_BUBBLE_LINE_COUNT);
        ++hits[index];
    }
    for (unsigned i = 0; i < WHALE_BUBBLE_LINE_COUNT; ++i) {
        assert(hits[i] == whale_bubble_lines[i].weight);
    }
    assert(whale_bubble_pick(WHALE_BUBBLE_WEIGHT_TOTAL, -1) == -1);
    assert(whale_bubble_pick(UINT32_MAX, -1) == -1);
}

static void verify_no_repeat(void)
{
    /* 上一条永远被排除：每个可能的上一跳都不能再抽到自己。 */
    for (int8_t last = 0; last < WHALE_BUBBLE_LINE_COUNT; ++last) {
        for (uint32_t roll = 0; roll < WHALE_BUBBLE_WEIGHT_TOTAL; ++roll) {
            const int8_t index = whale_bubble_pick(roll, last);
            assert(index >= 0 && index != last);
        }
    }
    /* 连续抽 200 次也不能出现相邻重复。 */
    int8_t previous = -1;
    for (unsigned i = 0; i < 200; ++i) {
        const int8_t index = whale_bubble_pick((i * 37u + 11u) % WHALE_BUBBLE_WEIGHT_TOTAL, previous);
        assert(index >= 0);
        if (previous >= 0) assert(index != previous);
        previous = index;
    }
    /* 越界的 last 只表示“还没有上一条”，不打断抽取。 */
    assert(whale_bubble_pick(0, -1) >= 0);
    assert(whale_bubble_pick(0, 99) >= 0);
}

int main(void)
{
    verify_table();
    verify_distribution();
    verify_no_repeat();
    puts("Whale bubble text/weight tests passed");
    return 0;
}
