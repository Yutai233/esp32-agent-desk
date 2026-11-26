#pragma once

#include "git_push.h"
#include "lvgl.h"

void ui_git_push_card_create(lv_obj_t *parent, int x, int y);
/* Consume changes even while hidden, but never start/replay hidden animations. */
void ui_git_push_card_update(const git_push_t *data, bool allow_motion, int64_t now_us);
