#include "bridge_protocol.h"

#include <string.h>

/* Small, bounded JSON reader for the wire schema. It validates even skipped
 * fields, but never builds a tree or allocates from untrusted input. */
#define JSON_MAX_NESTING 8
#define MAX_EPOCH_S INT64_C(253402300799) /* End of ISO year 9999. */
#define MAX_TZ_OFFSET_S 86400

typedef struct {
    const uint8_t *at;
    const uint8_t *end;
} json_t;

static void skip_space(json_t *j)
{
    while (j->at != j->end && (*j->at == ' ' || *j->at == '\t' ||
                               *j->at == '\r' || *j->at == '\n')) ++j->at;
}

static bool take(json_t *j, uint8_t c)
{
    if (j->at == j->end || *j->at != c) return false;
    ++j->at;
    return true;
}

static bool digit(const json_t *j)
{
    return j->at != j->end && *j->at >= '0' && *j->at <= '9';
}

static bool hex4(json_t *j, uint32_t *out)
{
    if (j->end - j->at < 4) return false;
    uint32_t code = 0;
    for (unsigned i = 0; i < 4; ++i) {
        const uint8_t c = *j->at++;
        uint32_t value;
        if (c >= '0' && c <= '9') value = c - '0';
        else if (c >= 'a' && c <= 'f') value = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') value = c - 'A' + 10;
        else return false;
        code = (code << 4) | value;
    }
    *out = code;
    return true;
}

static bool escaped_codepoint(json_t *j, uint32_t *out)
{
    if (j->at == j->end) return false;
    switch (*j->at++) {
    case '"': *out = '"'; return true;
    case '\\': *out = '\\'; return true;
    case '/': *out = '/'; return true;
    case 'b': *out = '\b'; return true;
    case 'f': *out = '\f'; return true;
    case 'n': *out = '\n'; return true;
    case 'r': *out = '\r'; return true;
    case 't': *out = '\t'; return true;
    case 'u':
        if (!hex4(j, out)) return false;
        if (*out >= 0xdc00 && *out <= 0xdfff) return false;
        if (*out >= 0xd800 && *out <= 0xdbff) {
            uint32_t low;
            if (!take(j, '\\') || !take(j, 'u') || !hex4(j, &low) ||
                low < 0xdc00 || low > 0xdfff) return false;
            *out = 0x10000 + ((*out - 0xd800) << 10) + (low - 0xdc00);
        }
        return true;
    default: return false;
    }
}

static bool raw_codepoint(json_t *j, uint32_t *out)
{
    const uint8_t lead = *j->at++;
    if (lead < 0x80) {
        *out = lead;
        return lead >= 0x20;
    }
    uint32_t code, min;
    unsigned extra;
    if (lead >= 0xc2 && lead <= 0xdf) {
        code = lead & 0x1f; min = 0x80; extra = 1;
    } else if (lead >= 0xe0 && lead <= 0xef) {
        code = lead & 0x0f; min = 0x800; extra = 2;
    } else if (lead >= 0xf0 && lead <= 0xf4) {
        code = lead & 0x07; min = 0x10000; extra = 3;
    } else return false;
    if (j->end - j->at < (ptrdiff_t)extra) return false;
    while (extra--) {
        const uint8_t next = *j->at++;
        if ((next & 0xc0) != 0x80) return false;
        code = (code << 6) | (next & 0x3f);
    }
    if (code < min || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff)) return false;
    *out = code;
    return true;
}

static size_t encode_utf8(uint32_t code, char bytes[4])
{
    if (code < 0x80) {
        bytes[0] = (char)code;
        return 1;
    }
    if (code < 0x800) {
        bytes[0] = (char)(0xc0 | (code >> 6));
        bytes[1] = (char)(0x80 | (code & 0x3f));
        return 2;
    }
    if (code < 0x10000) {
        bytes[0] = (char)(0xe0 | (code >> 12));
        bytes[1] = (char)(0x80 | ((code >> 6) & 0x3f));
        bytes[2] = (char)(0x80 | (code & 0x3f));
        return 3;
    }
    bytes[0] = (char)(0xf0 | (code >> 18));
    bytes[1] = (char)(0x80 | ((code >> 12) & 0x3f));
    bytes[2] = (char)(0x80 | ((code >> 6) & 0x3f));
    bytes[3] = (char)(0x80 | (code & 0x3f));
    return 4;
}

/* Decode and validate the whole string, copying only the longest prefix that
 * fits at a code-point boundary. Match field and enum tokens by byte count,
 * not C-string prefix (escaped NUL must not alias a recognized token). */
static bool string(json_t *j, char *out, size_t capacity, size_t *length, bool label)
{
    if (!take(j, '"')) return false;
    size_t used = 0;
    bool clipped = false;
    while (j->at != j->end && *j->at != '"') {
        uint32_t code;
        if (take(j, '\\')) {
            if (!escaped_codepoint(j, &code)) return false;
        } else if (!raw_codepoint(j, &code)) return false;
        if (out && !clipped) {
            if (label && (code < 0x20 || (code >= 0x7f && code <= 0x9f) ||
                          code == 0x2028 || code == 0x2029)) code = ' ';
            char bytes[4];
            const size_t n = encode_utf8(code, bytes);
            if (n < capacity - used) {
                memcpy(out + used, bytes, n);
                used += n;
            } else clipped = true;
        }
    }
    if (!take(j, '"')) return false;
    if (out) out[used] = '\0';
    if (length) *length = clipped ? capacity : used;
    return true;
}

static bool number(json_t *j, bool integer_only)
{
    (void)take(j, '-');
    if (!digit(j)) return false;
    if (*j->at++ != '0') while (digit(j)) ++j->at;
    if (!integer_only) {
        if (take(j, '.')) {
            if (!digit(j)) return false;
            do { ++j->at; } while (digit(j));
        }
        if (take(j, 'e') || take(j, 'E')) {
            if (!take(j, '+')) (void)take(j, '-');
            if (!digit(j)) return false;
            do { ++j->at; } while (digit(j));
        }
    }
    return true;
}

static bool integer(json_t *j, int64_t min, int64_t max, int64_t *out)
{
    const uint8_t *start = j->at;
    if (!number(j, true)) return false;
    const bool negative = *start == '-';
    if (negative && min == 0) return false;
    const uint64_t limit = (uint64_t)(negative ? -min : max);
    if (negative) ++start;
    uint64_t value = 0;
    for (; start != j->at; ++start) {
        const uint64_t d = *start - '0';
        if (value > limit / 10 || (value == limit / 10 && d > limit % 10)) return false;
        value = value * 10 + d;
    }
    *out = negative ? -(int64_t)value : (int64_t)value;
    return true;
}

static bool literal(json_t *j, const char *value)
{
    const size_t n = strlen(value);
    if ((size_t)(j->end - j->at) < n || memcmp(j->at, value, n) != 0) return false;
    j->at += n;
    return true;
}

static bool skip_value(json_t *j, unsigned depth);

static bool skip_container(json_t *j, unsigned depth, bool object)
{
    if (depth > JSON_MAX_NESTING) return false;
    const uint8_t close = object ? '}' : ']';
    skip_space(j);
    if (take(j, close)) return true;
    for (;;) {
        if (object) {
            if (!string(j, NULL, 0, NULL, false)) return false;
            skip_space(j);
            if (!take(j, ':')) return false;
            skip_space(j);
        }
        if (!skip_value(j, depth + 1)) return false;
        skip_space(j);
        if (take(j, close)) return true;
        if (!take(j, ',')) return false;
        skip_space(j);
    }
}

static bool skip_value(json_t *j, unsigned depth)
{
    if (j->at == j->end) return false;
    switch (*j->at) {
    case '{': ++j->at; return skip_container(j, depth, true);
    case '[': ++j->at; return skip_container(j, depth, false);
    case '"': return string(j, NULL, 0, NULL, false);
    case 't': return literal(j, "true");
    case 'f': return literal(j, "false");
    case 'n': return literal(j, "null");
    default: return number(j, false);
    }
}

static bool token_is(const char *token, size_t length, const char *value)
{
    return length == strlen(value) && memcmp(token, value, length) == 0;
}

static bool state(json_t *j, ds_input_t *input)
{
    static const struct {
        const char *name;
        ds_state_t state;
        ds_phase_t phase;
    } states[] = {
        {"idle",       DS_IDLE,    DS_PHASE_UNKNOWN},
        {"sleep",      DS_IDLE,    DS_PHASE_UNKNOWN},
        {"working",    DS_WORKING, DS_PHASE_WORKING},
        {"thinking",   DS_WORKING, DS_PHASE_THINKING},
        {"compacting", DS_WORKING, DS_PHASE_COMPACTING},
        {"waiting",    DS_WAITING, DS_PHASE_UNKNOWN},
        {"error",      DS_ERROR,   DS_PHASE_UNKNOWN},
        {"done",       DS_DONE,    DS_PHASE_UNKNOWN},
    };
    char value[16];
    size_t length;
    if (!string(j, value, sizeof(value), &length, false)) return false;
    for (size_t i = 0; i < sizeof(states) / sizeof(states[0]); ++i) {
        if (token_is(value, length, states[i].name)) {
            input->state = states[i].state;
            input->phase = states[i].phase;
            return true;
        }
    }
    return false;
}

static bool token_history(json_t *j, ds_metrics_t *metrics)
{
    if (!take(j, '[')) return false;
    for (unsigned i = 0; i < DS_TOKEN_HISTORY_DAYS; ++i) {
        if (i && !take(j, ',')) return false;
        skip_space(j);
        if (j->at != j->end && *j->at == 'n') {
            if (!literal(j, "null")) return false;
        } else {
            if (!integer(j, 0, DS_METRIC_MAX_TOKENS, &metrics->token_history[i])) return false;
            metrics->token_history_mask |= (uint8_t)(1U << i);
        }
        skip_space(j);
    }
    return take(j, ']');
}

static bool balance_history(json_t *j, ds_metrics_t *metrics)
{
    if (!take(j, '[')) return false;
    for (unsigned i = 0; i < DS_BALANCE_HISTORY_MAX; ++i) {
        skip_space(j);
        if (!integer(j, -DS_METRIC_MAX_MINOR, DS_METRIC_MAX_MINOR, &metrics->balance_history[i])) return false;
        skip_space(j);
        if (take(j, ']')) {
            metrics->balance_history_count = (uint8_t)(i + 1);
            return i > 0;
        }
        if (!take(j, ',')) return false;
    }
    return false;
}

typedef enum {
    KEY_TYPE, KEY_STATE, KEY_LABEL, KEY_NOW, KEY_TZ, KEY_BI, KEY_DN, KEY_LD,
    KEY_TOK, KEY_BM, KEY_BC, KEY_TH, KEY_BH, KEY_PC_CPU, KEY_PC_RAM, KEY_PC_TEMP,
    KEY_HEADSET_PCT, KEY_HEADSET_LEVEL, KEY_GIT_AHEAD, KEY_GIT_REPO, KEY_GIT_BRANCH, KEY_UNKNOWN
} json_key_t;

static json_key_t field(const char *token, size_t length)
{
    static const char *const keys[KEY_UNKNOWN] = {
        [KEY_TYPE] = "t", [KEY_STATE] = "state", [KEY_LABEL] = "label", [KEY_NOW] = "now",
        [KEY_TZ] = "tz", [KEY_BI] = "bi", [KEY_DN] = "dn", [KEY_LD] = "ld",
        [KEY_TOK] = "tok", [KEY_BM] = "bm", [KEY_BC] = "bc", [KEY_TH] = "th", [KEY_BH] = "bh",
        /* Do not interpret the legacy CPU-only "temp" field as GPU temperature. */
        [KEY_PC_CPU] = "cpu", [KEY_PC_RAM] = "ram", [KEY_PC_TEMP] = "gpu_temp",
        [KEY_HEADSET_PCT] = "pct", [KEY_HEADSET_LEVEL] = "level",
        [KEY_GIT_AHEAD] = "ahead", [KEY_GIT_REPO] = "repo", [KEY_GIT_BRANCH] = "branch",
    };
    for (unsigned i = 0; i < KEY_UNKNOWN; ++i) {
        if (token_is(token, length, keys[i])) return (json_key_t)i;
    }
    return KEY_UNKNOWN;
}

static bool pc_value(json_t *j, pc_metric_t metric, pc_update_t *pc)
{
    const uint8_t bit = PC_METRIC_BIT(metric);
    pc->fields |= bit;
    if (j->at != j->end && *j->at == 'n') return literal(j, "null");
    int64_t value;
    if (!integer(j, metric == PC_TEMP ? PC_TEMP_MIN_C : 0,
                 metric == PC_TEMP ? PC_TEMP_MAX_C : 100, &value)) return false;
    pc->value[metric] = (int16_t)value;
    pc->valid |= bit;
    return true;
}

static bool parse_field(json_t *j, json_key_t key, ds_input_t *input)
{
    int64_t value;
    switch (key) {
    case KEY_TYPE: {
        char type[16];
        size_t length;
        if (!string(j, type, sizeof(type), &length, false)) return false;
        if (token_is(type, length, "ping")) input->kind = DS_FRAME_PING;
        else if (token_is(type, length, "ds")) input->kind = DS_FRAME_STATE;
        else if (token_is(type, length, "ds.approval")) input->kind = DS_FRAME_APPROVAL;
        else if (token_is(type, length, "pc")) input->kind = DS_FRAME_PC;
        else if (token_is(type, length, "headset.conn")) {
            input->kind = DS_FRAME_HEADSET;
            input->headset.kind = HEADSET_CONN;
        } else if (token_is(type, length, "headset.battery")) {
            input->kind = DS_FRAME_HEADSET;
            input->headset.kind = HEADSET_BATTERY;
        } else if (token_is(type, length, "headset.audio")) {
            input->kind = DS_FRAME_HEADSET;
            input->headset.kind = HEADSET_AUDIO;
        } else if (token_is(type, length, "git.push")) input->kind = DS_FRAME_GIT_PUSH;
        else return false;
        return true;
    }
    case KEY_LABEL:
        return string(j, input->label, sizeof(input->label), NULL, true);
    case KEY_NOW:
        return integer(j, 0, MAX_EPOCH_S, &input->now_s);
    case KEY_TZ:
        if (!integer(j, -MAX_TZ_OFFSET_S, MAX_TZ_OFFSET_S, &value)) return false;
        input->tz_offset_s = (int32_t)value;
        return true;
    case KEY_BI:
        if (!integer(j, 0, UINT32_MAX, &value)) return false;
        input->bridge_id = (uint32_t)value;
        return true;
    case KEY_DN:
        if (!integer(j, 0, UINT32_MAX, &value)) return false;
        input->done_counter = (uint32_t)value;
        return true;
    case KEY_LD:
        return integer(j, 0, MAX_EPOCH_S, &input->recent_completion_s);
    case KEY_TOK:
        return integer(j, 0, DS_METRIC_MAX_TOKENS, &input->metrics.tokens);
    case KEY_BM:
        return integer(j, -DS_METRIC_MAX_MINOR, DS_METRIC_MAX_MINOR, &input->metrics.balance_minor);
    case KEY_BC:
        if (!integer(j, 1, 2, &value)) return false;
        input->metrics.currency = (uint8_t)value;
        return true;
    case KEY_TH:
        return token_history(j, &input->metrics);
    case KEY_BH:
        return balance_history(j, &input->metrics);
    case KEY_PC_CPU:
    case KEY_PC_RAM:
    case KEY_PC_TEMP:
    case KEY_STATE:
    case KEY_HEADSET_PCT:
    case KEY_HEADSET_LEVEL:
    case KEY_GIT_AHEAD:
    case KEY_GIT_REPO:
    case KEY_GIT_BRANCH:
    case KEY_UNKNOWN:
        return skip_value(j, 1);
    }
    return false;
}

static bool headset_value(json_t j, headset_update_t *out)
{
    if (!j.at) return false;
    if (out->kind == HEADSET_CONN) {
        char value[16];
        size_t n;
        if (!string(&j, value, sizeof(value), &n, false)) return false;
        if (token_is(value, n, "connected")) out->value = HEADSET_CONNECTED;
        else if (token_is(value, n, "disconnected")) out->value = HEADSET_DISCONNECTED;
        else if (token_is(value, n, "unknown")) out->value = HEADSET_UNKNOWN;
        else return false;
    } else if (literal(&j, "null")) {
        out->value = HEADSET_UNKNOWN_VALUE;
    } else {
        int64_t value;
        if (!integer(&j, 0, out->kind == HEADSET_BATTERY ? HEADSET_MAX_BATTERY : HEADSET_MAX_AUDIO, &value)) return false;
        out->value = (int8_t)value;
    }
    return j.at == j.end;
}

#define SEEN(key) (1U << (key))

static bool git_name(json_t j, char *out, size_t capacity)
{
    size_t n;
    if (!j.at || !string(&j, out, capacity, &n, false) || j.at != j.end || !n || n >= capacity) return false;
    for (size_t i = 0; i < n; ++i) {
        const uint8_t c = (uint8_t)out[i];
        if (c < 0x20 || c > 0x7e) return false;
    }
    return true;
}

static bool git_push(json_t state, json_t *fields, unsigned seen, git_push_t *out)
{
    const unsigned common = SEEN(KEY_TYPE) | SEEN(KEY_STATE);
    char value[16];
    size_t n;
    if (!state.at || !string(&state, value, sizeof(value), &n, false) || state.at != state.end) return false;
    if (token_is(value, n, "ok")) {
        if (seen != (common | SEEN(KEY_GIT_AHEAD) | SEEN(KEY_GIT_REPO) | SEEN(KEY_GIT_BRANCH))) return false;
        json_t ahead = fields[0];
        int64_t count;
        if (!integer(&ahead, 0, UINT32_MAX, &count) || ahead.at != ahead.end ||
            !git_name(fields[1], out->repo, sizeof(out->repo)) ||
            !git_name(fields[2], out->branch, sizeof(out->branch))) return false;
        out->state = GIT_PUSH_OK;
        out->ahead = (uint32_t)count;
        return true;
    }
    if (seen != common) return false;
    if (token_is(value, n, "disabled")) out->state = GIT_PUSH_DISABLED;
    else if (token_is(value, n, "unknown")) out->state = GIT_PUSH_UNKNOWN;
    else if (token_is(value, n, "no_upstream")) out->state = GIT_PUSH_NO_UPSTREAM;
    else return false;
    return true;
}

static bool parse_line(const uint8_t *line, size_t length, ds_input_t *input)
{
    json_t j = {line, line + length};
    unsigned seen = 0, dup_pc = 0, seen_git = 0;
    bool extra = false, dup_git = false, seen_pc = false;
    json_t pc_value_span[PC_METRIC_COUNT] = {0}, git_fields[3] = {0};
    json_t state_span = {0}, pct_span = {0}, level_span = {0};
    skip_space(&j);
    if (!take(&j, '{')) return false;
    do {
        char name[16];
        size_t name_len;
        skip_space(&j);
        if (!string(&j, name, sizeof(name), &name_len, false)) return false;
        const json_key_t key = field(name, name_len);
        skip_space(&j);
        if (!take(&j, ':')) return false;
        skip_space(&j);
        if (key >= KEY_GIT_AHEAD && key <= KEY_GIT_BRANCH) {
            const uint8_t *start = j.at;
            if (!skip_value(&j, 1)) return false;
            dup_git |= (seen_git & SEEN(key)) != 0;
            seen_git |= SEEN(key);
            git_fields[key - KEY_GIT_AHEAD] = (json_t){start, j.at};
        } else if (key >= KEY_PC_CPU && key <= KEY_PC_TEMP) {
            seen_pc = true;
            const pc_metric_t metric = key == KEY_PC_CPU ? PC_CPU : key == KEY_PC_RAM ? PC_RAM : PC_TEMP;
            if (pc_value_span[metric].at) dup_pc |= PC_METRIC_BIT(metric);
            const uint8_t *start = j.at;
            if (!skip_value(&j, 1)) return false;
            pc_value_span[metric] = (json_t){start, j.at};
        } else {
            if (key != KEY_UNKNOWN) {
                if (seen & SEEN(key)) return false;
                seen |= SEEN(key);
            } else extra = true;
            const uint8_t *start = j.at;
            if (!parse_field(&j, key, input)) return false;
            if (key == KEY_STATE) state_span = (json_t){start, j.at};
            if (key == KEY_HEADSET_PCT) pct_span = (json_t){start, j.at};
            if (key == KEY_HEADSET_LEVEL) level_span = (json_t){start, j.at};
        }
        skip_space(&j);
    } while (take(&j, ','));
    if (!take(&j, '}')) return false;
    skip_space(&j);
    if (j.at != j.end || !(seen & SEEN(KEY_TYPE))) return false;
    if (input->kind == DS_FRAME_APPROVAL) {
        return seen == SEEN(KEY_TYPE) && !extra && !seen_git && !seen_pc;
    }
    if (input->kind == DS_FRAME_GIT_PUSH) {
        return !extra && !dup_git && !seen_pc && git_push(state_span, git_fields, seen | seen_git, &input->git_push);
    }
    if (input->kind == DS_FRAME_PC) {
        if (dup_pc || seen != SEEN(KEY_TYPE)) return false;
        for (unsigned i = 0; i < PC_METRIC_COUNT; ++i) {
            json_t value = pc_value_span[i];
            if (!value.at) continue;
            if (!pc_value(&value, (pc_metric_t)i, &input->pc) || value.at != value.end) return false;
        }
        return input->pc.fields != 0;
    }
    if (input->kind == DS_FRAME_HEADSET) {
        if (dup_pc || pc_value_span[PC_CPU].at || pc_value_span[PC_RAM].at || pc_value_span[PC_TEMP].at) return false;
        switch (input->headset.kind) {
        case HEADSET_CONN:
            return seen == (SEEN(KEY_TYPE) | SEEN(KEY_STATE)) && headset_value(state_span, &input->headset);
        case HEADSET_BATTERY:
            return seen == (SEEN(KEY_TYPE) | SEEN(KEY_HEADSET_PCT)) && headset_value(pct_span, &input->headset);
        case HEADSET_AUDIO:
            return seen == (SEEN(KEY_TYPE) | SEEN(KEY_HEADSET_LEVEL)) && headset_value(level_span, &input->headset);
        }
        return false;
    }
    if (state_span.at && (!state(&state_span, input) || state_span.at != state_span.end)) return false;
    if (!!(seen & SEEN(KEY_NOW)) != !!(seen & SEEN(KEY_TZ))) return false;
    if (!!(seen & SEEN(KEY_BI)) != !!(seen & SEEN(KEY_DN))) return false;
    input->has_host_time = (seen & SEEN(KEY_NOW)) != 0;
    if (input->kind == DS_FRAME_STATE) {
        if (!(seen & SEEN(KEY_STATE))) return false;
        if (!!(seen & SEEN(KEY_BM)) != !!(seen & SEEN(KEY_BC))) return false;
        input->metrics.has_tokens = (seen & SEEN(KEY_TOK)) != 0;
        if (seen & SEEN(KEY_TH)) {
            const unsigned today = DS_TOKEN_HISTORY_DAYS - 1;
            const bool known = (input->metrics.token_history_mask & (1U << today)) != 0;
            if (known != input->metrics.has_tokens || (known && input->metrics.token_history[today] != input->metrics.tokens)) return false;
        }
        if (seen & SEEN(KEY_BH)) {
            const uint8_t count = input->metrics.balance_history_count;
            if (!(seen & SEEN(KEY_BM)) || input->metrics.balance_history[count - 1] != input->metrics.balance_minor) return false;
        }
        input->has_done_counter = (seen & SEEN(KEY_BI)) != 0;
        input->has_recent_completion = input->recent_completion_s != 0;
    } else {
        /* Never carry business fields through a heartbeat. */
        *input = (ds_input_t){.kind = DS_FRAME_PING, .has_host_time = input->has_host_time,
                              .now_s = input->now_s, .tz_offset_s = input->tz_offset_s};
    }
    return true;
}

void bridge_parser_init(bridge_parser_t *parser)
{
    *parser = (bridge_parser_t){0};
}

void bridge_parser_feed(bridge_parser_t *parser, const uint8_t *data, size_t length,
                        int64_t rx_us, bridge_emit_fn emit, void *ctx)
{
    for (size_t i = 0; i < length; ++i) {
        const uint8_t c = data[i];
        if (c == '\n') {
            if (!parser->discarding) {
                size_t used = parser->used;
                if (used && parser->line[used - 1] == '\r') --used;
                ds_input_t input = {0};
                if (parse_line(parser->line, used, &input)) {
                    ++parser->stats.accepted;
                    input.rx_us = rx_us;
                    if (emit) emit(ctx, &input);
                } else ++parser->stats.invalid;
            }
            parser->used = 0;
            parser->discarding = false;
        } else if (!parser->discarding) {
            if (parser->used < BRIDGE_MAX_LINE_BYTES ||
                (parser->used == BRIDGE_MAX_LINE_BYTES && c == '\r')) {
                parser->line[parser->used++] = c;
            } else {
                ++parser->stats.oversized;
                parser->discarding = true;
            }
        }
    }
}
