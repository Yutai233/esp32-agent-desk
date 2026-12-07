#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "bridge_protocol.h"

typedef struct {
    ds_input_t inputs[16];
    size_t count;
} captured_t;

static void capture(void *ctx, const ds_input_t *input)
{
    captured_t *out = ctx;
    assert(out->count < sizeof(out->inputs) / sizeof(out->inputs[0]));
    out->inputs[out->count++] = *input;
}

static void feed(bridge_parser_t *parser, captured_t *out, const char *data, int64_t rx_us)
{
    bridge_parser_feed(parser, (const uint8_t *)data, strlen(data), rx_us, capture, out);
}

static void test_fragmentation_and_snapshot(void)
{
    static const char wire[] =
        " \t{\"state\":\"working\",\"t\":\"ds\",\"label\":\"\xe8\xbf\x90\xe8\xa1\x8c\""
        ",\"tool\":\"test\",\"sessions\":1,\"dn\":8,\"bi\":41209,\"ld\":1795268600,"
        "\"now\":1795268700,\"tz\":28800,\"phase\":\"compacting\"}\r\n";
    bridge_parser_t parser;
    captured_t out = {0};
    bridge_parser_init(&parser);
    for (size_t i = 0; i < sizeof(wire) - 2; ++i) {
        bridge_parser_feed(&parser, (const uint8_t *)&wire[i], 1, (int64_t)i, capture, &out);
        assert(out.count == 0);
    }
    feed(&parser, &out, "\n{\"t\":\"ping\",\"now\":1795268702,\"tz\":-18000}\n{\"t\":", 800);
    assert(out.count == 2);
    assert(out.inputs[0].kind == DS_FRAME_STATE && out.inputs[0].rx_us == 800);
    assert(out.inputs[0].state == DS_WORKING && out.inputs[0].phase == DS_PHASE_WORKING);
    assert(strcmp(out.inputs[0].label, "\xe8\xbf\x90\xe8\xa1\x8c") == 0);
    assert(out.inputs[0].has_host_time && out.inputs[0].now_s == 1795268700);
    assert(out.inputs[0].tz_offset_s == 28800);
    assert(out.inputs[0].has_done_counter && out.inputs[0].bridge_id == 41209);
    assert(out.inputs[0].done_counter == 8);
    assert(out.inputs[0].has_recent_completion && out.inputs[0].recent_completion_s == 1795268600);
    assert(out.inputs[1].kind == DS_FRAME_PING && out.inputs[1].rx_us == 800);
    assert(out.inputs[1].has_host_time && out.inputs[1].now_s == 1795268702);
    assert(out.inputs[1].tz_offset_s == -18000);
    assert(!out.inputs[1].has_done_counter && !out.inputs[1].has_recent_completion);
    feed(&parser, &out, "\"ds\",\"state\":\"waiting\"}\n", 900);
    assert(out.count == 3 && out.inputs[2].rx_us == 900);
    assert(out.inputs[2].state == DS_WAITING && out.inputs[2].label[0] == '\0');
    assert(!out.inputs[2].has_host_time && !out.inputs[2].has_done_counter);
    assert(parser.stats.accepted == 3 && parser.stats.invalid == 0 && parser.stats.oversized == 0);
}

static void test_states_and_ignored_fields(void)
{
    static const struct { const char *wire; ds_state_t state; ds_phase_t phase; } cases[] = {
        {"idle", DS_IDLE, DS_PHASE_UNKNOWN},
        {"sleep", DS_IDLE, DS_PHASE_UNKNOWN},
        {"working", DS_WORKING, DS_PHASE_WORKING},
        {"thinking", DS_WORKING, DS_PHASE_THINKING},
        {"compacting", DS_WORKING, DS_PHASE_COMPACTING},
        {"waiting", DS_WAITING, DS_PHASE_UNKNOWN},
        {"error", DS_ERROR, DS_PHASE_UNKNOWN},
        {"done", DS_DONE, DS_PHASE_UNKNOWN},
    };
    bridge_parser_t parser;
    captured_t out = {0};
    bridge_parser_init(&parser);
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        char wire[160];
        snprintf(wire, sizeof(wire), "{\"t\":\"ds\",\"state\":\"%s\",\"ld\":0,"
                 "\"ignored\":{\"state\":\"error\",\"x\":[[],{},null,false,true,-0.25e+4]}}\n", cases[i].wire);
        feed(&parser, &out, wire, 12);
        assert(out.count == i + 1 && out.inputs[i].kind == DS_FRAME_STATE);
        assert(out.inputs[i].state == cases[i].state && out.inputs[i].phase == cases[i].phase);
        assert(!out.inputs[i].has_recent_completion);
    }
    feed(&parser, &out, "{\"t\":\"ping\",\"state\":\"done\",\"label\":\"ignored\","
         "\"bi\":4294967295,\"dn\":4294967295,\"ld\":253402300799}\n", 13);
    assert(out.count == 9 && out.inputs[8].kind == DS_FRAME_PING);
    assert(!out.inputs[8].has_done_counter && !out.inputs[8].has_recent_completion);
    assert(out.inputs[8].state == DS_IDLE && out.inputs[8].label[0] == '\0');
    feed(&parser, &out, "{\"t\":\"ds\",\"state\":\"done\",\"bi\":4294967295,\"dn\":4294967295,"
         "\"now\":253402300799,\"tz\":0,\"ld\":253402300799}\n", 14);
    assert(out.count == 10);
    assert(out.inputs[9].bridge_id == UINT32_MAX && out.inputs[9].done_counter == UINT32_MAX);
    assert(out.inputs[9].has_host_time && out.inputs[9].now_s == INT64_C(253402300799));
    assert(out.inputs[9].has_recent_completion && out.inputs[9].recent_completion_s == INT64_C(253402300799));
    assert(parser.stats.invalid == 0);
}

static void test_invalid_recovery(void)
{
    static const char *const bad[] = {
        "\n", "{}\n", "[]\n", "{\"t\":\"ping\",}\n", "{\"t\":\"ping\"}\t{}\n",
        "{\"t\":\"ping\"\n", "{\"t\":1}\n", "{\"t\":\"dsusage\"}\n", "{\"t\":\"ui\"}\n",
        "{\"t\":\"pair\"}\n", "{\"t\":\"ds\"}\n", "{\"t\":\"ds\",\"state\":\"unknown\"}\n",
        "{\"t\":\"ds\",\"state\":false}\n", "{\"t\":\"ds\",\"state\":\"idle\",\"label\":0}\n",
        "{\"t\":\"ping\",\"\\u0074\":\"ping\"}\n", "{\"t\":\"ping\\u0000\"}\n",
        "{\"t\\u0000\":\"ping\"}\n", "{\"t\":\"ping\",\"now\":1}\n", "{\"t\":\"ping\",\"tz\":0}\n",
        "{\"t\":\"ping\",\"now\":-1,\"tz\":0}\n", "{\"t\":\"ping\",\"now\":253402300800,\"tz\":0}\n",
        "{\"t\":\"ping\",\"now\":0,\"tz\":86401}\n", "{\"t\":\"ping\",\"now\":0,\"tz\":-86401}\n",
        "{\"t\":\"ping\",\"now\":1e3,\"tz\":0}\n", "{\"t\":\"ping\",\"now\":1.5,\"tz\":0}\n",
        "{\"t\":\"ping\",\"now\":01,\"tz\":0}\n", "{\"t\":\"ping\",\"now\":\"1\",\"tz\":0}\n",
        "{\"t\":\"ds\",\"state\":\"idle\",\"bi\":0}\n",
        "{\"t\":\"ds\",\"state\":\"idle\",\"dn\":0}\n",
        "{\"t\":\"ds\",\"state\":\"idle\",\"bi\":0,\"dn\":4294967296}\n",
        "{\"t\":\"ds\",\"state\":\"idle\",\"bi\":-1,\"dn\":0}\n",
        "{\"t\":\"ds\",\"state\":\"idle\",\"ld\":-1}\n",
        "{\"t\":\"ping\",\"x\":NaN}\n", "{\"t\":\"ping\",\"x\":1e}\n",
        "{\"t\":\"ping\",\"x\":[1,]}\n", "{\"t\":\"ping\",\"x\":{\"y\":2,}}\n",
        "{\"t\":\"ping\",\"x\":[[[[[[[[[1]]]]]]]]]}\n",
        "{\"t\":\"ping\",\"x\":\"\\uD800\"}\n", "{\"t\":\"ping\",\"x\":\"\\uDC00\"}\n",
        "{\"t\":\"ping\",\"x\":\"\\uD800\\uFFFF\"}\n", "{\"t\":\"ping\",\"x\":\"\\u00GG\"}\n",
        "{\"t\":\"ping\",\"x\":\"\xc0\x80\"}\n", "{\"t\":\"ping\",\"x\":\"\xed\xa0\x80\"}\n",
        "{\"t\":\"ping\",\"x\":\"\xf4\x90\x80\x80\"}\n", "{\"t\":\"ping\",\"x\":\"\xe8\xbf\"}\n",
        "{\"t\":\"ping\",\"x\":\"\t\"}\n",
    };
    bridge_parser_t parser;
    captured_t out = {0};
    bridge_parser_init(&parser);
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        feed(&parser, &out, bad[i], 100);
        assert(out.count == 0);
        assert(parser.stats.invalid == i + 1);
    }
    static const uint8_t nul_line[] = "{\"t\":\"ping\"}\0\n";
    bridge_parser_feed(&parser, nul_line, sizeof(nul_line) - 1, 100, capture, &out);
    assert(out.count == 0 && parser.stats.invalid == sizeof(bad) / sizeof(bad[0]) + 1);
    feed(&parser, &out, "{\"t\":\"ping\"}\n", 200);
    assert(out.count == 1 && out.inputs[0].rx_us == 200 && out.inputs[0].kind == DS_FRAME_PING);
}

static void test_labels(void)
{
    bridge_parser_t parser;
    captured_t out = {0};
    bridge_parser_init(&parser);
    feed(&parser, &out, "{\"\\u0074\":\"ds\",\"state\":\"\\u0077orking\","
         "\"label\":\"\\u8fd0\\ud83d\\ude00\\n\\u0000\\\"\\\\\\/\"}\n", 1);
    assert(out.count == 1 && out.inputs[0].phase == DS_PHASE_WORKING);
    assert(strcmp(out.inputs[0].label, "\xe8\xbf\x90\xf0\x9f\x98\x80  \"\\/") == 0);
    char prefix[DS_LABEL_CAPACITY];
    memset(prefix, 'a', sizeof(prefix) - 3);
    prefix[sizeof(prefix) - 3] = '\0';
    char wire[160];
    snprintf(wire, sizeof(wire), "{\"t\":\"ds\",\"state\":\"idle\",\"label\":\"%s\\u8fd0xyz\"}\n", prefix);
    feed(&parser, &out, wire, 2);
    assert(out.count == 2 && strcmp(out.inputs[1].label, prefix) == 0);
    snprintf(wire, sizeof(wire), "{\"t\":\"ds\",\"state\":\"idle\",\"label\":\"%s\\u8fd0\\q\"}\n", prefix);
    feed(&parser, &out, wire, 3);
    assert(out.count == 2 && parser.stats.invalid == 1);
}

static void test_line_bounds(void)
{
    bridge_parser_t parser;
    captured_t out = {0};
    bridge_parser_init(&parser);
    uint8_t wire[BRIDGE_MAX_LINE_BYTES + 3];
    memset(wire, ' ', sizeof(wire));
    memcpy(wire, "{\"t\":\"ping\"}", sizeof("{\"t\":\"ping\"}") - 1);
    wire[BRIDGE_MAX_LINE_BYTES] = '\n';
    bridge_parser_feed(&parser, wire, BRIDGE_MAX_LINE_BYTES + 1, 1, capture, &out);
    assert(out.count == 1);
    wire[BRIDGE_MAX_LINE_BYTES] = '\r';
    wire[BRIDGE_MAX_LINE_BYTES + 1] = '\n';
    bridge_parser_feed(&parser, wire, BRIDGE_MAX_LINE_BYTES + 1, 2, capture, &out);
    assert(out.count == 1);
    bridge_parser_feed(&parser, wire + BRIDGE_MAX_LINE_BYTES + 1, 1, 3, capture, &out);
    assert(out.count == 2 && out.inputs[1].rx_us == 3 && parser.stats.oversized == 0);
    wire[BRIDGE_MAX_LINE_BYTES + 1] = ' ';
    bridge_parser_feed(&parser, wire, sizeof(wire), 4, capture, &out);
    assert(out.count == 2 && parser.stats.oversized == 1);
    /* The apparent frame after the overflow is still within that same bad line. */
    feed(&parser, &out, "{\"t\":\"ping\"}\n{\"t\":\"ping\"}\r\n", 5);
    assert(out.count == 3 && out.inputs[2].rx_us == 5);
    assert(parser.stats.accepted == 3 && parser.stats.invalid == 0 && parser.stats.oversized == 1);
}

static void test_usage_metrics(void)
{
    bridge_parser_t parser;
    captured_t out = {0};
    bridge_parser_init(&parser);
    feed(&parser, &out, "{\"t\":\"ds\",\"state\":\"idle\",\"tok\":0,\"bm\":0,\"bc\":1}\n"
         "{\"t\":\"ds\",\"state\":\"idle\",\"tok\":9007199254740991,\"bm\":-99999999999,\"bc\":2}\n"
         "{\"t\":\"ping\",\"tok\":1,\"bm\":4,\"bc\":2}\n"
         "{\"t\":\"ds\",\"state\":\"idle\",\"tok\":9007199254740992}\n"
         "{\"t\":\"ds\",\"state\":\"idle\",\"bm\":-1}\n"
         "{\"t\":\"ds\",\"state\":\"idle\",\"tok\":1.2}\n"
         "{\"t\":\"ds\",\"state\":\"idle\",\"bm\":1,\"bc\":3}\n"
         "{\"t\":\"ds\",\"state\":\"idle\"}\n", 100);
    assert(out.count == 4 && parser.stats.invalid == 4);
    assert(out.inputs[0].metrics.has_tokens && out.inputs[0].metrics.tokens == 0);
    assert(out.inputs[0].metrics.currency == 1 && out.inputs[0].metrics.balance_minor == 0);
    assert(out.inputs[1].metrics.tokens == DS_METRIC_MAX_TOKENS);
    assert(out.inputs[1].metrics.currency == 2 && out.inputs[1].metrics.balance_minor == -DS_METRIC_MAX_MINOR);
    assert(!out.inputs[2].metrics.has_tokens && !out.inputs[2].metrics.currency);
    assert(!out.inputs[3].metrics.has_tokens && !out.inputs[3].metrics.currency);
}

static void test_usage_history(void)
{
    bridge_parser_t parser;
    captured_t out = {0};
    bridge_parser_init(&parser);
    feed(&parser, &out,
        "{\"t\":\"ds\",\"state\":\"idle\",\"tok\":40,\"th\":[0,null, 12, 1, null, 10, 40],\"bm\":-9,\"bc\":2,\"bh\":[-2, 0, -9]}\n"
        "{\"t\":\"ds\",\"state\":\"idle\",\"th\":[9,null,null,null,null,null,null]}\n"
        "{\"t\":\"ds\",\"state\":\"idle\",\"tok\":1,\"th\":[0,0,0,0,0,0,2]}\n"
        "{\"t\":\"ds\",\"state\":\"idle\",\"tok\":0,\"th\":[0,0,0,0,0,0]}\n"
        "{\"t\":\"ds\",\"state\":\"idle\",\"th\":[0,0,0,0,0,0,0]}\n"
        "{\"t\":\"ds\",\"state\":\"idle\",\"th\":[0,0,0,0,0,0,true]}\n"
        "{\"t\":\"ds\",\"state\":\"idle\",\"bm\":9,\"bc\":1,\"bh\":[9]}\n"
        "{\"t\":\"ds\",\"state\":\"idle\",\"bm\":9,\"bc\":1,\"bh\":[1,2]}\n"
        "{\"t\":\"ds\",\"state\":\"idle\",\"bh\":[1,2]}\n"
        "{\"t\":\"ds\",\"state\":\"idle\",\"bm\":0,\"bc\":1,\"bh\":[0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0]}\n"
        "{\"t\":\"ping\",\"th\":[0,0,0,0,0,0,0],\"bh\":[0,0]}\n", 100);
    assert(out.count == 3 && parser.stats.invalid == 8);
    const ds_metrics_t *first = &out.inputs[0].metrics;
    assert(first->token_history_mask == 0x6d && first->token_history[2] == 12 && first->token_history[6] == 40);
    assert(first->balance_history_count == 3 && first->balance_history[0] == -2 && first->balance_history[2] == -9);
    assert(!out.inputs[1].metrics.has_tokens && out.inputs[1].metrics.token_history_mask == 1);
    assert(out.inputs[2].kind == DS_FRAME_PING && !out.inputs[2].metrics.token_history_mask && !out.inputs[2].metrics.balance_history_count);
}

static void test_pc_metrics(void)
{
    bridge_parser_t parser;
    captured_t out = {0};
    bridge_parser_init(&parser);
    feed(&parser, &out, "{\"ram\":100,\"gpu_temp\":-40,\"cpu\":0,\"t\":\"pc\",\"extra\":[1]}\r\n"
                        "{\"t\":\"pc\",\"gpu_temp\": null }\n"
                        "{\"t\":\"pc\",\"temp\":91,\"gpu_temp\":52}\n"
                        "{\"t\":\"pc\",\"temp\":91,\"cpu\":24,\"ram\":61}\n", 123);
    assert(out.count == 4 && out.inputs[0].kind == DS_FRAME_PC && out.inputs[0].rx_us == 123);
    const pc_update_t first = out.inputs[0].pc, second = out.inputs[1].pc;
    assert(first.fields == 7 && first.valid == 7);
    assert(first.value[PC_TEMP] == -40 && first.value[PC_CPU] == 0 && first.value[PC_RAM] == 100);
    assert(second.fields == PC_METRIC_BIT(PC_TEMP) && !second.valid);
    assert(out.inputs[2].pc.valid == PC_METRIC_BIT(PC_TEMP) && out.inputs[2].pc.value[PC_TEMP] == 52);
    assert(out.inputs[3].pc.fields == (PC_METRIC_BIT(PC_CPU) | PC_METRIC_BIT(PC_RAM)));
    static const char *const bad[] = {
        "{\"t\":\"pc\"}\n", "{\"t\":\"pc\",\"cpu\":1,\"cpu\":2}\n",
        "{\"t\":\"pc\",\"cpu\":1e3}\n", "{\"t\":\"pc\",\"cpu\":1.5}\n",
        "{\"t\":\"pc\",\"ram\":101}\n", "{\"t\":\"pc\",\"cpu\":-1}\n",
        "{\"t\":\"pc\",\"gpu_temp\":151}\n", "{\"t\":\"pc\",\"gpu_temp\":-41}\n",
        "{\"t\":\"pc\",\"gpu_temp\":false}\n", "{\"t\":\"pc\",\"gpu_temp\":\"73\"}\n",
        "{\"t\":\"pc\",\"gpu_temp\":52,\"gpu_temp\":null}\n", "{\"t\":\"pc\",\"temp\":91}\n",
        "{\"t\":\"pc\",\"cpu\":20,\"state\":\"idle\"}\n",
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); ++i) feed(&parser, &out, bad[i], 124);
    assert(out.count == 4 && parser.stats.invalid == sizeof(bad) / sizeof(*bad));
    feed(&parser, &out, "{\"t\":\"ds\",\"state\":\"idle\",\"cpu\":[1.5]}\n", 125);
    assert(out.count == 5 && out.inputs[4].kind == DS_FRAME_STATE && !out.inputs[4].pc.fields);
}

static void test_headset(void)
{
    bridge_parser_t parser;
    captured_t out = {0};
    bridge_parser_init(&parser);
    feed(&parser, &out, "{\"state\":\"connected\",\"t\":\"headset.conn\"}\n"
                        "{\"t\":\"headset.conn\",\"state\":\"disconnected\"}\n"
                        "{\"t\":\"headset.conn\",\"state\":\"unknown\"}\n"
                        "{\"pct\":100,\"t\":\"headset.battery\"}\n"
                        "{\"level\":0,\"t\":\"headset.audio\"}\n"
                        "{\"t\":\"headset.audio\",\"level\":null }\n"
                        "{\"t\":\"headset.battery\",\"pct\":null}\n", 123);
    static const headset_update_t expected[] = {
        {HEADSET_CONN, HEADSET_CONNECTED}, {HEADSET_CONN, HEADSET_DISCONNECTED},
        {HEADSET_CONN, HEADSET_UNKNOWN}, {HEADSET_BATTERY, 100}, {HEADSET_AUDIO, 0},
        {HEADSET_AUDIO, -1}, {HEADSET_BATTERY, -1},
    };
    const size_t count = sizeof(expected) / sizeof(*expected);
    assert(out.count == count);
    for (size_t i = 0; i < count; ++i) {
        assert(out.inputs[i].kind == DS_FRAME_HEADSET && out.inputs[i].rx_us == 123);
        assert(out.inputs[i].headset.kind == expected[i].kind && out.inputs[i].headset.value == expected[i].value);
    }
    static const char *const bad[] = {
        "{\"t\":\"headset.conn\"}\n", "{\"t\":\"headset.conn\",\"state\":\"idle\"}\n",
        "{\"t\":\"headset.conn\",\"state\":null}\n", "{\"t\":\"headset.battery\",\"pct\":101}\n",
        "{\"t\":\"headset.battery\",\"pct\":-1}\n", "{\"t\":\"headset.battery\",\"pct\":false}\n",
        "{\"t\":\"headset.audio\",\"level\":8}\n", "{\"t\":\"headset.audio\",\"level\":3.0}\n",
        "{\"t\":\"headset.audio\",\"level\":0,\"level\":3}\n", "{\"t\":\"headset.audio\",\"pct\":7}\n",
        "{\"t\":\"headset.audio\",\"level\":7,\"cpu\":20}\n",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) feed(&parser, &out, bad[i], 124);
    assert(out.count == count && parser.stats.invalid == sizeof(bad) / sizeof(*bad));
}

static void test_git_push(void)
{
    bridge_parser_t parser;
    captured_t out = {0};
    bridge_parser_init(&parser);
    feed(&parser, &out, "{\"branch\":\"topic/main\",\"ahead\":4294967295,\"repo\":\"R\\u0020D\",\"state\":\"ok\",\"t\":\"git.push\"}\n"
                        "{\"t\":\"git.push\",\"state\":\"ok\",\"ahead\":0,\"repo\":\"repo\",\"branch\":\"main\"}\n"
                        "{\"t\":\"git.push\",\"state\":\"no_upstream\"}\n"
                        "{\"t\":\"git.push\",\"state\":\"unknown\"}\n"
                        "{\"t\":\"git.push\",\"state\":\"disabled\"}\n", 987);
    assert(out.count == 5 && !parser.stats.invalid);
    const ds_input_t first = out.inputs[0];
    assert(first.kind == DS_FRAME_GIT_PUSH && first.rx_us == 987 && !first.has_host_time);
    assert(first.git_push.state == GIT_PUSH_OK && first.git_push.ahead == UINT32_MAX);
    assert(!strcmp(first.git_push.repo, "R D") && !strcmp(first.git_push.branch, "topic/main"));
    assert(out.inputs[1].git_push.state == GIT_PUSH_OK && !out.inputs[1].git_push.ahead);
    assert(out.inputs[2].git_push.state == GIT_PUSH_NO_UPSTREAM);
    assert(out.inputs[3].git_push.state == GIT_PUSH_UNKNOWN);
    assert(out.inputs[4].git_push.state == GIT_PUSH_DISABLED);
    static const char *const bad[] = {
        "{\"t\":\"git.push\"}\n",
        "{\"t\":\"git.push\",\"state\":\"ok\",\"ahead\":-1,\"repo\":\"ok\",\"branch\":\"main\"}\n",
        "{\"t\":\"git.push\",\"state\":\"ok\",\"ahead\":4294967296,\"repo\":\"ok\",\"branch\":\"main\"}\n",
        "{\"t\":\"git.push\",\"state\":\"ok\",\"ahead\":1,\"repo\":\"ok\",\"branch\":\"main\",\"ahead\":2}\n",
        "{\"t\":\"git.push\",\"state\":\"ok\",\"ahead\":1,\"repo\":\"abcdefghijklmnopqrstuvwxy\",\"branch\":\"main\"}\n",
        "{\"t\":\"git.push\",\"state\":\"ok\",\"ahead\":1,\"repo\":\"\\u4f60\",\"branch\":\"main\"}\n",
        "{\"t\":\"git.push\",\"state\":\"ok\",\"ahead\":1,\"repo\":\"\",\"branch\":\"main\"}\n",
        "{\"t\":\"git.push\",\"state\":\"unknown\",\"repo\":\"stale\"}\n",
        "{\"t\":\"git.push\",\"state\":\"disabled\",\"extra\":null}\n",
        "{\"t\":\"git.push\",\"state\":\"unknown\",\"cpu\":12}\n",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) feed(&parser, &out, bad[i], 988);
    assert(out.count == 5 && parser.stats.invalid == sizeof(bad) / sizeof(*bad));
    feed(&parser, &out, "{\"t\":\"ping\"}\n", 989);
    assert(out.count == 6 && out.inputs[5].kind == DS_FRAME_PING);
}

static void test_approval_cue(void)
{
    bridge_parser_t parser;
    captured_t out = {0};
    bridge_parser_init(&parser);
    /* Entire cue, including newline, fits a minimum-size BLE GATT write. */
    static const char cue[] = "{\"t\":\"ds.approval\"}\n";
    _Static_assert(sizeof(cue) - 1 == 20, "approval cue no longer fits BLE");
    feed(&parser, &out, "{\"t\":\"ds.appr", 200);
    assert(out.count == 0);
    feed(&parser, &out, "oval\"}\n", 210);
    assert(out.count == 1 && out.inputs[0].kind == DS_FRAME_APPROVAL && out.inputs[0].rx_us == 210);
    feed(&parser, &out, "{\"t\":\"ds.approval\",\"t\":\"ds.approval\"}\n"
                        "{\"t\":\"ds.approval\",\"state\":\"waiting\"}\n"
                        "{\"t\":\"ds.approval\",\"cpu\":0}\n"
                        "{\"t\":\"ds.approval\",\"ahead\":0}\n"
                        "{\"t\":\"ds.approval\",\"id\":\"private\"}\n", 220);
    assert(out.count == 1 && parser.stats.invalid == 5);
    feed(&parser, &out, cue, 230);
    assert(out.count == 2 && out.inputs[1].kind == DS_FRAME_APPROVAL && out.inputs[1].rx_us == 230);
}

static void test_firmware_build(void)
{
    static const char wire[] = "{\"flashes\":[[\"001122334455\",\"02-29 00:00\"],"
        "[\"aabbccddeeff\",\"11-30 21:08\"]],\"id\":\"a31f90c2000000000000000000000000"
        "00000000000000000000000000000001\",\"t\":\"fw.build\"}\n";
    static const char *const invalid[] = {
        "{\"t\":\"fw.build\",\"flashes\":[]}\n",
        "{\"t\":\"fw.build\",\"id\":null}\n",
        "{\"t\":\"fw.build\",\"id\":\"a31f90c2\",\"flashes\":[]}\n",
        "{\"t\":\"fw.build\",\"id\":null,\"id\":null,\"flashes\":[]}\n",
        "{\"t\":\"fw.build\",\"id\":null,\"flashes\":[],\"state\":\"waiting\"}\n",
        "{\"t\":\"fw.build\",\"id\":null,\"flashes\":null}\n",
        "{\"t\":\"fw.build\",\"id\":null,\"flashes\":[[\"AA1122334455\",\"11-30 21:08\"]]}\n",
        "{\"t\":\"fw.build\",\"id\":null,\"flashes\":[[\"001122334455\",\"11-31 21:08\"]]}\n",
        "{\"t\":\"fw.build\",\"id\":null,\"flashes\":[[\"001122334455\",\"11-30 24:00\"]]}\n",
        "{\"t\":\"fw.build\",\"id\":null,\"flashes\":[[\"001122334455\",\"11-30 21:08\"],"
         "[\"001122334455\",\"11-29 08:00\"]]}\n",
        "{\"t\":\"fw.build\",\"id\":null,\"flashes\":[[\"000000000001\",\"11-30 00:00\"],"
         "[\"000000000002\",\"11-30 00:00\"],[\"000000000003\",\"11-30 00:00\"],"
         "[\"000000000004\",\"11-30 00:00\"],[\"000000000005\",\"11-30 00:00\"]]}\n",
    };
    bridge_parser_t parser;
    captured_t out = {0};
    bridge_parser_init(&parser);
    for (size_t i = 0; i < sizeof(wire) - 1; ++i) {
        bridge_parser_feed(&parser, (const uint8_t *)&wire[i], 1, (int64_t)i, capture, &out);
    }
    assert(out.count == 1 && out.inputs[0].kind == DS_FRAME_FIRMWARE_BUILD && !out.inputs[0].has_host_time);
    const firmware_build_t *build = &out.inputs[0].firmware_build;
    assert(build->has_build && build->sha[0] == 0xa3 && build->sha[31] == 1);
    assert(build->flash_count == 2 && build->flashes[1].mac[0] == 0xaa && build->flashes[1].mac[5] == 0xff);
    assert(strcmp(build->flashes[1].time, "11-30 21:08") == 0);
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        feed(&parser, &out, invalid[i], 200);
        assert(out.count == 1 && parser.stats.invalid == i + 1);
    }
    feed(&parser, &out, "{\"t\":\"fw.build\",\"id\":null,\"flashes\":[]}\n", 300);
    assert(out.count == 2 && !out.inputs[1].firmware_build.has_build && !out.inputs[1].firmware_build.flash_count);
}

static void test_firmware_release(void)
{
    bridge_parser_t parser;
    captured_t out = {0};
    bridge_parser_init(&parser);
    feed(&parser, &out, "{\"checked\":\"12-01 19:57\",\"version\":\"v0.10.0\",\"t\":\"fw.release\",\"status\":\"ok\"}\n", 100);
    feed(&parser, &out, "{\"t\":\"fw.release\",\"status\":\"checking\",\"version\":null,\"checked\":null}\n", 200);
    feed(&parser, &out, "{\"t\":\"fw.release\",\"status\":\"none\",\"version\":null,\"checked\":\"02-29 00:00\"}\n", 300);
    feed(&parser, &out, "{\"t\":\"fw.release\",\"status\":\"error\",\"version\":\"v999.999.999\",\"checked\":\"12-01 19:57\"}\n", 400);
    assert(out.count == 4 && out.inputs[0].kind == DS_FRAME_FIRMWARE_RELEASE && out.inputs[0].rx_us == 100);
    assert(out.inputs[0].firmware_release.status == FW_RELEASE_OK && !out.inputs[0].has_host_time);
    assert(strcmp(out.inputs[0].firmware_release.version, "v0.10.0") == 0);
    assert(strcmp(out.inputs[0].firmware_release.checked, "12-01 19:57") == 0);
    assert(out.inputs[1].firmware_release.status == FW_RELEASE_CHECKING && !out.inputs[1].firmware_release.checked[0]);
    assert(out.inputs[2].firmware_release.status == FW_RELEASE_NONE && !out.inputs[2].firmware_release.version[0]);
    assert(out.inputs[3].firmware_release.status == FW_RELEASE_ERROR);
    assert(strcmp(out.inputs[3].firmware_release.version, "v999.999.999") == 0);
    static const char *const invalid[] = {
        "{\"t\":\"fw.release\",\"status\":\"ok\",\"version\":null,\"checked\":\"12-01 19:57\"}\n",
        "{\"t\":\"fw.release\",\"status\":\"ok\",\"version\":\"v0.01.0\",\"checked\":\"12-01 19:57\"}\n",
        "{\"t\":\"fw.release\",\"status\":\"ok\",\"version\":\"v0.1.0-rc.1\",\"checked\":\"12-01 19:57\"}\n",
        "{\"t\":\"fw.release\",\"status\":\"none\",\"version\":null,\"checked\":null}\n",
        "{\"t\":\"fw.release\",\"status\":\"none\",\"version\":\"v0.1.0\",\"checked\":\"12-01 19:57\"}\n",
        "{\"t\":\"fw.release\",\"status\":\"error\",\"version\":\"v0.1.0\",\"checked\":null}\n",
        "{\"t\":\"fw.release\",\"status\":\"checking\",\"version\":null,\"checked\":\"12-01 19:60\"}\n",
        "{\"t\":\"fw.release\",\"status\":\"checking\",\"status\":\"ok\",\"version\":null,\"checked\":null}\n",
        "{\"t\":\"fw.release\",\"status\":\"checking\",\"version\":null}\n",
        "{\"t\":\"fw.release\",\"status\":\"checking\",\"version\":null,\"checked\":null,\"id\":null}\n",
        "{\"t\":\"fw.build\",\"id\":null,\"flashes\":[],\"status\":\"ok\"}\n",
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        feed(&parser, &out, invalid[i], 500);
        assert(out.count == 4 && parser.stats.invalid == i + 1);
    }
}

static void test_air_quality(void)
{
    bridge_parser_t parser;
    captured_t out = {0};
    bridge_parser_init(&parser);
    feed(&parser, &out, "{\"aq\": {\"tomorrow\":[74,220,2],\"selected\":true,", 19);
    feed(&parser, &out, "\"today\": [128, 80, 1],\"ttl\":900}, \"t\":\"air.quality\"}\n", 20);
    assert(out.count == 1 && out.inputs[0].kind == DS_FRAME_AIR_QUALITY);
    const air_quality_t *air = &out.inputs[0].air_quality;
    assert(air->selected && air->ttl_s == 900 && out.inputs[0].rx_us == 20);
    assert(air->days[0].aqi == 128 && air->days[0].pm25_tenths == 80 && air->days[0].pm25_band == 1);
    assert(air->days[1].aqi == 74 && air->days[1].pm25_tenths == 220 && air->days[1].pm25_band == 2);
    assert(!air_quality_fresh(air, 20, 19));
    assert(air_quality_fresh(air, 20, 900000019));
    assert(!air_quality_fresh(air, 20, 900000020));
    assert(air_aqi_band(-1) == 0 && air_aqi_band(0) == 1 && air_aqi_band(50) == 1 && air_aqi_band(51) == 2);
    assert(air_aqi_band(100) == 2 && air_aqi_band(101) == 3 && air_aqi_band(150) == 3 && air_aqi_band(151) == 4);
    assert(air_aqi_band(200) == 4 && air_aqi_band(201) == 5 && air_aqi_band(300) == 5 && air_aqi_band(301) == 6);
    feed(&parser, &out, "{\"t\":\"air.quality\",\"aq\":{\"selected\":false,\"ttl\":0,\"today\":[null,null,null],\"tomorrow\":[null,null,null]}}\n", 21);
    feed(&parser, &out, "{\"t\":\"air.quality\",\"aq\":{\"selected\":true,\"ttl\":3600,\"today\":[0,null,null],\"tomorrow\":[999,9990,null]}}\n", 22);
    assert(out.count == 3 && !out.inputs[1].air_quality.selected);
    assert(out.inputs[1].air_quality.days[0].aqi == AIR_MISSING);
    assert(out.inputs[2].air_quality.days[1].pm25_band == 0);
    static const char *const invalid[] = {
        "{\"t\":\"air.quality\"}",
        "{\"t\":\"air.quality\",\"aq\":{\"selected\":true,\"ttl\":1,\"today\":[1,null,1],\"tomorrow\":[null,null,null]}}",
        "{\"t\":\"air.quality\",\"aq\":{\"selected\":true,\"ttl\":1,\"today\":[1,0,0],\"tomorrow\":[null,null,null]}}",
        "{\"t\":\"air.quality\",\"aq\":{\"selected\":true,\"ttl\":1,\"today\":[1,0,-1],\"tomorrow\":[null,null,null]}}",
        "{\"t\":\"air.quality\",\"aq\":{\"selected\":true,\"ttl\":1,\"today\":[1000,0,1],\"tomorrow\":[null,null,null]}}",
        "{\"t\":\"air.quality\",\"aq\":{\"selected\":true,\"ttl\":3601,\"today\":[1,0,1],\"tomorrow\":[null,null,null]}}",
        "{\"t\":\"air.quality\",\"aq\":{\"selected\":true,\"ttl\":0,\"today\":[1,0,1],\"tomorrow\":[null,null,null]}}",
        "{\"t\":\"air.quality\",\"aq\":{\"selected\":false,\"ttl\":1,\"today\":[1,0,1],\"tomorrow\":[null,null,null]}}",
        "{\"t\":\"air.quality\",\"aq\":{\"selected\":true,\"ttl\":1,\"ttl\":2,\"today\":[1,0,1],\"tomorrow\":[null,null,null]}}",
        "{\"t\":\"air.quality\",\"aq\":{\"selected\":true,\"ttl\":1,\"today\":[1,9991,1],\"tomorrow\":[null,null,null]}}",
        "{\"t\":\"air.quality\",\"aq\":{\"selected\":true,\"ttl\":1,\"today\":[1,0,1,0],\"tomorrow\":[null,null,null]}}",
        "{\"t\":\"ping\",\"aq\":{}}",
    };
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        feed(&parser, &out, invalid[i], 23);
        feed(&parser, &out, "\n", 23);
        assert(out.count == 3 && parser.stats.invalid == i + 1);
    }
}

int main(void)
{
    test_air_quality();
    test_approval_cue();
    test_firmware_build();
    test_firmware_release();
    test_git_push();
    test_headset();
    test_pc_metrics();
    test_usage_metrics();
    test_usage_history();
    test_fragmentation_and_snapshot();
    test_states_and_ignored_fields();
    test_invalid_recovery();
    test_labels();
    test_line_bounds();
    puts("bridge protocol tests passed");
    return 0;
}
