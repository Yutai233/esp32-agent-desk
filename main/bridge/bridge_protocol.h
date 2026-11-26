#pragma once

#include <stddef.h>
#include "dsh_model.h"

/* Payload bytes, excluding the LF or CRLF terminator. */
#define BRIDGE_MAX_LINE_BYTES 2048

typedef struct {
    uint32_t accepted;
    uint32_t invalid;
    uint32_t oversized;
} bridge_parser_stats_t;

typedef struct {
    uint8_t line[BRIDGE_MAX_LINE_BYTES + 1]; /* One extra byte for a final CR. */
    size_t used;
    bool discarding;
    bridge_parser_stats_t stats;
} bridge_parser_t;

/* The callback must copy input if it needs it after returning. */
typedef void (*bridge_emit_fn)(void *ctx, const ds_input_t *input);

void bridge_parser_init(bridge_parser_t *parser);
/* rx_us is the local monotonic time of this read. A frame takes the time of
 * the chunk containing its terminating LF; no partial line emits input. */
void bridge_parser_feed(bridge_parser_t *parser, const uint8_t *data, size_t length,
                        int64_t rx_us, bridge_emit_fn emit, void *ctx);
