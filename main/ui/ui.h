#pragma once

#include "board.h"
#include "dsh_model.h"

/* Nonblocking source, called on the LVGL task. NULL explicitly selects demo. */
typedef bool (*buddy_ds_poll_fn)(ds_input_t *out);
void buddy_ui_start(buddy_board_t *board, buddy_ds_poll_fn real_source);
