#pragma once

#include "bridge_connection.h"
#include "ds_view.h"
#include "headset_model.h"
#include "ui_theme.h"
#include "whale/whale_assets.h"

void ui_home_create(lv_obj_t *page, bool demo, void (*knock)(void));
void ui_home_wooden_fish_update(uint32_t count, bool interactive, int64_t now_us);
void ui_home_wooden_fish_knock(uint32_t count, int64_t now_us);
void ui_home_set_transport(buddy_transport_t transport);
void ui_home_set_cards(const buddy_prefs_t *prefs);
void ui_home_reset_stack_page(void);
void ui_home_git_update(const git_push_t *data, bool allow_motion, int64_t now_us);
void ui_home_set_visible(bool visible, int64_t now_us);
void ui_home_notice_edge(ds_notice_t notice, int64_t now_us);
void ui_home_cancel_touch(void);
bool ui_home_card_swipe(const lv_point_t *origin, lv_dir_t dir);
void ui_home_air_quality_update(const air_quality_t *data, bool fresh);
whale_anim_id_t ui_home_animation(void);
void ui_home_update(const ui_ds_content_t *content, buddy_power_t power,
                    ds_validity_t validity, ds_state_t state, ds_phase_t phase,
                    pc_readings_t pc, pc_thermal_t thermal, bool hot_edge,
                    headset_status_t headset, const ds_metrics_t *metrics, bool cached, int64_t now_us);
