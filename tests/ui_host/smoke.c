/* Keep checks enabled even if the host build has NDEBUG. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "ui.h"
#include "ui_nav.h"
#include "device.h"
#include "audio/desk_audio.h"
#include "bridge_connection.h"
#include "bridge_protocol.h"
#include "fonts/pixel_font.h"
#include "pages/firmware.h"
#include "pages/home.h"
#include "whale/whale_bubble_texts.h"
#include "widgets/header.h"

#define SIDE 480
static uint16_t framebuffer[SIDE][SIDE];
static uint16_t stripe[SIDE * 50];
static uint32_t now_ms;
static bool down;
static lv_point_t point;
static unsigned brightness = 100, flushes, off_calls, on_calls;
static int32_t flush_rightmost;
static bool display_on = true;
static buddy_power_t power = {.percent = -1};
static buddy_prefs_t saved;
static unsigned saves;
static bool live_replay, bridge_wake_test, rotation_test, cache_test, git_test, headset_test;
static ds_cache_t simulated_cache;
static unsigned cache_submissions, cache_checkpoints, cache_time_syncs;
static bool detecting_orientation, orientation_ready;
static uint16_t sensor_degrees;
static unsigned rotations;
static bridge_parser_t replay_parser;
static ds_input_t replay_fifo[16];
static size_t replay_read, replay_write;
static buddy_connection_status_t connection_status;
static unsigned connection_actions[3];
static unsigned sound_requests[BUDDY_SOUND_COUNT];
static uint8_t last_volume[BUDDY_SOUND_COUNT];

void desk_audio_play(buddy_sound_id_t sound, uint8_t volume)
{
    assert((unsigned)sound < BUDDY_SOUND_COUNT && volume > 0 && volume <= BUDDY_VOLUME_MAX);
    ++sound_requests[sound];
    last_volume[sound] = volume;
}

buddy_connection_status_t buddy_connection_status(int64_t now_us)
{
    (void)now_us;
    return connection_status;
}

bool buddy_connection_request(buddy_connection_action_t action)
{
    assert(connection_status.ble_available && !connection_status.pending);
    ++connection_actions[action];
    connection_status.pending = true;
    return true;
}

static void parsed(void *unused, const ds_input_t *input)
{
    (void)unused;
    assert(replay_write - replay_read < 16);
    replay_fifo[replay_write++ % 16] = *input;
}

static bool replay_poll(ds_input_t *out)
{
    if (replay_read == replay_write) return false;
    *out = replay_fifo[replay_read++ % 16];
    return true;
}

buddy_power_t buddy_device_power(void) { return power; }
firmware_identity_t buddy_device_firmware_identity(void)
{
    return (firmware_identity_t){.sha = {0xa3, 0x1f, 0x90, 0xc2, [31] = 0x01}, .has_sha = true,
                                 .mac = {0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff}, .has_mac = true, .version = "v0.2.0"};
}
buddy_prefs_t buddy_device_prefs(void)
{
    buddy_prefs_t prefs = buddy_prefs_default();
    if (rotation_test) {
        prefs.auto_rotate = false;
        prefs.rotation_degrees = 270;
    } else if (live_replay) {
        prefs.active_light = 70;
        prefs.auto_rotate = false;
        prefs.idle_seconds = git_test ? 15 : (cache_test || bridge_wake_test || headset_test) ? 5 : 120;
        prefs.off_seconds = (bridge_wake_test || git_test || headset_test) ? 10 : 300;
    }
    return prefs;
}
void buddy_device_save(buddy_prefs_t prefs) { assert(buddy_prefs_valid(prefs)); saved = prefs; ++saves; }
void buddy_device_orientation_enable(bool enabled) { detecting_orientation = enabled; }
bool buddy_device_orientation_angle(uint16_t *degrees)
{
    if (!detecting_orientation || !orientation_ready) return false;
    *degrees = sensor_degrees;
    return true;
}

void buddy_device_dsh_cache_restore(dsh_model_t *model, int64_t now_us)
{
    if (cache_test) assert(dsh_model_restore_cache(model, &simulated_cache, now_us, 0));
}

void buddy_device_dsh_cache_update(const dsh_model_t *model, bool new_host_time, bool final_checkpoint)
{
    if (!cache_test) return;
    dsh_model_export_cache(model, &simulated_cache);
    ++cache_submissions;
    cache_checkpoints += final_checkpoint;
    cache_time_syncs += new_host_time;
}

esp_err_t buddy_board_set_rotation(buddy_board_t *board, unsigned degrees)
{
    assert(display_on && degrees <= 270 && degrees % 90 == 0);
    if (down || lv_indev_get_state(board->touch) == LV_INDEV_STATE_PRESSED) return ESP_ERR_INVALID_STATE;
    board->rotation_degrees = degrees;
    ++rotations;
    return ESP_OK;
}

int64_t esp_timer_get_time(void) { return (int64_t)now_ms * 1000; }
esp_err_t buddy_board_light(buddy_board_t *board, unsigned percent)
{
    (void)board;
    brightness = percent;
    return ESP_OK;
}
esp_err_t buddy_board_screen(buddy_board_t *board, bool on)
{
    (void)board;
    assert(brightness == 0);
    display_on = on;
    if (on) ++on_calls;
    else ++off_calls;
    return ESP_OK;
}

static void flush(lv_display_t *disp, const lv_area_t *area, uint8_t *data)
{
    assert(area->x1 >= 0 && area->y1 >= 0 && area->x2 < SIDE && area->y2 < SIDE);
    const size_t bytes = (area->x2 - area->x1 + 1) * sizeof(uint16_t);
    const uint32_t stride = lv_draw_buf_width_to_stride(area->x2 - area->x1 + 1, LV_COLOR_FORMAT_RGB565);
    for (int y = area->y1; y <= area->y2; ++y, data += stride) {
        memcpy(&framebuffer[y][area->x1], data, bytes);
    }
    ++flushes;
    if (area->x2 > flush_rightmost) flush_rightmost = area->x2;
    lv_display_flush_ready(disp);
}

static void read_touch(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    data->point = point;
    data->state = down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static void advance(unsigned ms)
{
    for (; ms; ms -= 10) {
        now_ms += 10;
        lv_tick_inc(10);
        lv_timer_handler();
    }
}

static void touch(bool pressed, int x, int y, unsigned ms)
{
    down = pressed;
    point = (lv_point_t){x * 2, y * 2};
    advance(ms);
}

static void tap(int x, int y)
{
    touch(true, x, y, 80);
    touch(false, x, y, 100);
}

static void page_is(int index)
{
    lv_obj_t *screen = lv_screen_active();
    for (int i = 0; i < UI_PAGE_COUNT; ++i) {
        lv_obj_t *page = lv_obj_get_child(screen, i);
        const bool hidden = i != index && !(index == UI_PAGE_FIRMWARE && i == UI_PAGE_HOME);
        if (!page || lv_obj_is_hidden(page) != hidden)
            fprintf(stderr, "Expected page %d at %u ms; incorrect visibility of page %d\n", index, (unsigned)now_ms, i);
        assert(page && lv_obj_is_hidden(page) == hidden);
    }
}

static bool contains_text(lv_obj_t *obj, const char *text)
{
    if (!lv_obj_is_visible(obj)) return false;
    if (lv_obj_check_type(obj, &lv_label_class) && strcmp(lv_label_get_text(obj), text) == 0) return true;
    for (uint32_t i = 0; i < lv_obj_get_child_count(obj); ++i) {
        if (contains_text(lv_obj_get_child(obj, i), text)) return true;
    }
    return false;
}

static void dump_labels(lv_obj_t *obj, int depth)
{
    if (!lv_obj_is_visible(obj)) return;
    if (lv_obj_check_type(obj, &lv_label_class)) {
        fprintf(stderr, "[%*s] label '%s'\n", depth, "", lv_label_get_text(obj));
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(obj); ++i) dump_labels(lv_obj_get_child(obj, i), depth + 1);
}

static void expect_text(const char *text)
{
    if (!contains_text(lv_screen_active(), text)) {
        fprintf(stderr, "Missing text at %u ms: %s\n", (unsigned)now_ms, text);
        dump_labels(lv_screen_active(), 0);
        assert(false);
    }
}

static uint16_t pixel(int x, int y) { return framebuffer[y * 2][x * 2]; }
static uint16_t rgb(unsigned value) { return lv_color_to_u16(lv_color_hex(value)); }

static void expect_whale_raster(void)
{
    /* Physical coordinates of the unframed sprite and the fixed desk line. */
    enum { left = 32, top = 120, right = 216, desk = 280, bg565 = Color_BG };
    const lv_color_t bg = ui_color(Color_BG);
    uint8_t indices[WHALE_W * WHALE_H];
    assert(whale_decode_frame(whale_clips[WHALE_ANIM_IDLE].steps[0].frame_id, indices));
    unsigned sprite_pixels = 0, contact_pixels = 0;
    for (int py = top; py < desk; ++py) {
        for (int px = left; px < right; ++px) {
            /* Independent inverse mapping for nearest-neighbor expansion. */
            const int x = (px - left) * 3 / 8;
            const int y = (py - top) * 3 / 8;
            const uint8_t *rgba = whale_palette_rgba[indices[y * WHALE_W + x]];
            const unsigned a = rgba[3];
            const lv_color_t composited = {
                .red = (rgba[0] * a + bg.red * (255 - a) + 127) / 255,
                .green = (rgba[1] * a + bg.green * (255 - a) + 127) / 255,
                .blue = (rgba[2] * a + bg.blue * (255 - a) + 127) / 255,
            };
            const uint16_t expected = lv_color_to_u16(composited);
            const uint16_t actual = framebuffer[py][px];
            if (actual != expected) {
                fprintf(stderr, "whale pixel at (%d,%d) from source (%d,%d): %04x != %04x\n",
                        px, py, x, y, (unsigned)actual, (unsigned)expected);
            }
            assert(actual == expected);
            if (actual != bg565) {
                ++sprite_pixels;
                if (py == desk - 1) ++contact_pixels;
            }
        }
    }
    assert(sprite_pixels > 0 && contact_pixels > 0);
    assert(framebuffer[desk][left] == 0x2126);
    assert(framebuffer[desk + 1][right - 1] == 0x2126);
    assert(pixel(14, 48) == Color_BG); /* Former dot above the whale. */
    assert(pixel(14, 72) == Color_BG); /* Former dot to the left of its canvas. */
    assert(pixel(124, 44) == Color_EDGE); /* PC card in the first slot. */
    assert(pixel(124, 108) == Color_EDGE && pixel(124, 172) == 0x2126);
}

static void expect_nav_icon(bool gear)
{
    assert(pixel(8, 6) == rgb(0x413A58));
    assert(pixel(19, 11) == rgb(gear ? 0xB8B0F0 : 0x232235));
    assert(pixel(20, 11) == rgb(0xB8B0F0));
    assert(pixel(20, 17) == rgb(gear ? 0x232235 : 0xB8B0F0));
}

static void expect_badge(unsigned tone, unsigned filled)
{
    static const int cells[] = {187, 190, 194, 198};
    assert(pixel(185, 18) == rgb(tone)); /* frame */
    assert(pixel(203, 18) == rgb(tone)); /* terminal */
    assert(pixel(203, 15) == rgb(0x16161C));
    assert(pixel(189, 18) == rgb(0x16161C)); /* one-pixel separator */
    for (unsigned i = 0; i < 4; ++i) {
        assert(pixel(cells[i], 18) == rgb(i < filled ? tone : 0x34343E));
    }
    unsigned ink = 0;
    for (int y = 12; y < 24; ++y) {
        for (int x = 208; x < 232; ++x) ink += pixel(x, y) == rgb(0xD5D4DF);
    }
    assert(ink > 0);
}

/* An opt-in capture of the same framebuffer used for assertions. */
static void snapshot(bool enabled, const char *name)
{
    if (!enabled) return;
    FILE *out = fopen(name, "wb");
    assert(out);
    fprintf(out, "P6\n%d %d\n255\n", SIDE, SIDE);
    for (int y = 0; y < SIDE; ++y) {
        for (int x = 0; x < SIDE; ++x) {
            const uint16_t c = framebuffer[y][x];
            const unsigned char bytes[] = {
                (unsigned char)((c >> 11) * 255u / 31u),
                (unsigned char)(((c >> 5) & 63u) * 255u / 63u),
                (unsigned char)((c & 31u) * 255u / 31u)
            };
            assert(fwrite(bytes, 1, 3, out) == 3);
        }
    }
    assert(fclose(out) == 0);
}

static void feed_wire(const char *data)
{
    bridge_parser_feed(&replay_parser, (const uint8_t *)data, strlen(data), esp_timer_get_time(), parsed, NULL);
}

static void ds(const char *state, unsigned bi, unsigned dn)
{
    char json[192];
    const int n = snprintf(json, sizeof(json), "{\"t\":\"ds\",\"state\":\"%s\",\"bi\":%u,\"dn\":%u,"
                           "\"now\":1795268700,\"tz\":28800,\"ld\":1795268600}\n", state, bi, dn);
    assert(n > 0 && (size_t)n < sizeof(json));
    feed_wire(json);
}

static void swipe_at(int x, int to, int y)
{
    touch(true, x, y, 80);
    touch(true, (x + to) / 2, y, 40);
    touch(true, to, y, 60);
    touch(false, to, y, 80);
}

static unsigned scroll_arrow_row(void)
{
    for (unsigned y = 228; y < 240; ++y) {
        for (int x = 115; x < 125; ++x) {
            if (pixel(x, y) == Color_ACCENT) return y;
        }
    }
    return 0;
}

static void devices_scroll(int from_y, int to_y)
{
    touch(true, 116, from_y, 80);
    touch(true, 116, (from_y + to_y) / 2, 40);
    touch(true, 116, to_y, 220); /* Let the pointer settle before releasing, so the test stops between cards. */
    touch(false, 116, to_y, 880);
}

static void devices_case(bool snapshots)
{
    static const char conn[] = "{\"t\":\"headset.conn\",\"state\":\"connected\"}\n";
    page_is(UI_PAGE_HOME);
    power = buddy_power_decode(0x28, 0x20, 78);
    for (int i = 0; i < 18; ++i) {
        char frame[120];
        if (i != 10) { /* One empty bucket leaves a gap in all three plots. */
            snprintf(frame, sizeof(frame), "{\"t\":\"pc\",\"gpu_temp\":%d,\"cpu\":%d,\"ram\":%d}\n",
                     53 + (i * 7 % 22), 17 + (i * 13 % 58), 45 + i / 2);
            feed_wire(frame);
        }
        advance(5000);
    }
    feed_wire("{\"t\":\"pc\",\"gpu_temp\":68,\"cpu\":42,\"ram\":63}\n");
    feed_wire(conn);
    feed_wire("{\"t\":\"headset.battery\",\"pct\":76}\n");
    advance(100);
    snapshot(snapshots, "devices-home-tab.ppm");
    assert(pixel(72, 28) == Color_HEADER_TAB_LINE);
    const uint16_t badge_pixel = pixel(185, 18);
    swipe_at(165, 76, 18); /* Tab strip moves, but does not trigger Home's body gesture or select a tab. */
    page_is(UI_PAGE_HOME);
    assert(pixel(72, 28) != Color_HEADER_TAB_LINE && pixel(185, 18) == badge_pixel);
    swipe_at(80, 168, 18);
    page_is(UI_PAGE_HOME);
    assert(pixel(72, 28) == Color_HEADER_TAB_LINE);
    tap(166, 18); /* Devices is legible and tappable without scrolling first. */
    page_is(UI_PAGE_DEVICES);
    expect_text("GPU 温度");
    expect_text("CPU 占用");
    expect_text("68°C");
    expect_text("42%");
    assert(pixel(220, 77) == Color_TREND_LINE); /* The current GPU point. */
    assert(pixel(181, 77) == Color_TREND_LINE); /* Recorded before opening Devices. */
    for (int y = 66; y < 89; ++y) assert(pixel(196, y) == Color_CARD); /* Missing bucket. */
    assert(pixel(175, 28) == Color_HEADER_TAB_LINE);
    lv_obj_t *page = lv_obj_get_child(lv_screen_active(), UI_PAGE_DEVICES);
    lv_obj_t *ribbon = lv_obj_get_child(lv_obj_get_child(page, 0), -1);
    lv_obj_t *device_tab = lv_obj_get_child(ribbon, 2);
    lv_obj_t *device_title = lv_obj_get_child(device_tab, 0);
    assert(strcmp(lv_label_get_text(device_title), "设备") == 0);
    assert(lv_obj_get_style_text_align(device_title, 0) == LV_TEXT_ALIGN_CENTER);
    assert(lv_obj_get_x(device_title) == 0 && lv_obj_get_width(device_title) == lv_obj_get_width(device_tab));
    const unsigned first_arrow = scroll_arrow_row();
    advance(200);
    assert(first_arrow && scroll_arrow_row() && scroll_arrow_row() != first_arrow);
    snapshot(snapshots, "devices-trends.ppm");

    devices_scroll(215, 106);
    page_is(UI_PAGE_DEVICES);
    assert(pixel(175, 28) == Color_HEADER_TAB_LINE && !scroll_arrow_row());
    expect_text("内存占用");
    expect_text("63%");
    expect_text("5 分钟前");
    expect_text("蓝牙耳机");
    expect_text("已连接");
    expect_text("76%");
    lv_obj_t *devices_page = lv_obj_get_child(lv_screen_active(), UI_PAGE_DEVICES);
    lv_obj_t *body = lv_obj_get_child(devices_page, 1);
    lv_obj_t *track = lv_obj_get_child(lv_obj_get_child(body, -2), -1);
    lv_area_t bar;
    lv_obj_get_coords(track, &bar);
    const int bar_y = (bar.y1 + bar.y2) / 4;
    snapshot(snapshots, "devices-headset.ppm");
    if (pixel(30, bar_y) != 0x3EF0 || pixel(212, bar_y) != Color_EDGE)
        fprintf(stderr, "track bounds (%d,%d)-(%d,%d), center %d, scroll %d, pixels %04x %04x\n",
                (int)bar.x1, (int)bar.y1, (int)bar.x2, (int)bar.y2, bar_y,
                (int)lv_obj_get_scroll_y(body), (unsigned)pixel(30, bar_y), (unsigned)pixel(212, bar_y));
    assert(pixel(30, bar_y) == 0x3EF0 && pixel(212, bar_y) == Color_EDGE);
    feed_wire("{\"t\":\"headset.battery\",\"pct\":0}\n");
    advance(100);
    expect_text("0%");
    lv_obj_get_coords(track, &bar);
    assert(pixel(30, (bar.y1 + bar.y2) / 4) == Color_EDGE);
    feed_wire("{\"t\":\"headset.conn\",\"state\":\"disconnected\"}\n");
    advance(100);
    expect_text("未连接");
    expect_text("—");
    assert(!contains_text(lv_screen_active(), "0%"));
    feed_wire(conn);
    advance(100);
    expect_text("已连接");
    expect_text("—");
    advance(3000);
    expect_text("状态未知");

    assert(!contains_text(lv_screen_active(), "2.16 AMOLED"));
    devices_scroll(88, 215);
    assert(lv_obj_get_scroll_y(body) == 0 && scroll_arrow_row());
    tap(210, 19); /* The badge opens Power within the same Settings page. */
    page_is(UI_PAGE_SETTINGS);
    expect_text("电量");
    expect_text("外部供电");
    expect_text("78%");
    assert(!contains_text(lv_screen_active(), "GPU 温度"));
    tap(21, 18);
    page_is(UI_PAGE_HOME);
    tap(110, 18);
    page_is(UI_PAGE_DETAIL);
    assert(pixel(95, 28) == Color_HEADER_TAB_LINE);
    swipe_at(85, 170, 18); /* The tab strip never flips the page. */
    page_is(UI_PAGE_DETAIL);
    swipe_at(170, 85, 18);
    page_is(UI_PAGE_DETAIL);
    swipe_at(185, 70, 115); /* Left across the detail content opens the next page. */
    page_is(UI_PAGE_DEVICES);
    swipe_at(85, 170, 18);
    page_is(UI_PAGE_DEVICES);
    swipe_at(185, 70, 115); /* The last page does not wrap. */
    page_is(UI_PAGE_DEVICES);
    swipe_at(70, 185, 115); /* Right across the vertically scrolling body returns to Detail. */
    page_is(UI_PAGE_DETAIL);
    swipe_at(70, 185, 115);
    page_is(UI_PAGE_HOME);
    tap(166, 18);
    page_is(UI_PAGE_DEVICES);
    advance(6500);
    assert(!contains_text(lv_screen_active(), "68°C")); /* Stale current value, not stale history. */
    unsigned history_pixels = 0;
    for (int x = 41; x < 221; ++x) {
        for (int y = 65; y < 88; ++y) history_pixels += pixel(x, y) == Color_TREND_LINE;
    }
    assert(history_pixels > 30);
    tap(21, 18);
    page_is(UI_PAGE_HOME);
    advance(120050);
    page_is(UI_PAGE_STANDBY);
    feed_wire("{\"t\":\"pc\",\"cpu\":0}\n");
    feed_wire(conn);
    advance(100);
    page_is(UI_PAGE_STANDBY);
    tap(100, 110);
    page_is(UI_PAGE_HOME);
    tap(166, 18);
    page_is(UI_PAGE_DEVICES);
    expect_text("0%");
    assert(pixel(217, 145) == Color_TREND_LINE || pixel(220, 145) == Color_TREND_LINE);
    puts("PASS: primary tab scroll, device history, fixed tabs, scroll hint, power shortcut, and no telemetry wake");
}

static unsigned meter_ink(int x, uint16_t color)
{
    unsigned count = 0;
    for (int y = 54; y < 94; ++y) {
        for (int col = x; col < x + 40; ++col) count += pixel(col, y) == color;
    }
    return count;
}

static void pc_case(bool snapshots)
{
    static const char sample[] = "{\"t\":\"pc\",\"gpu_temp\":52,\"cpu\":24,\"ram\":61}\n";
    static const char sample_hot[] = "{\"t\":\"pc\",\"gpu_temp\":78,\"cpu\":24,\"ram\":61}\n";
    const uint16_t normal = 0x3EF0, warm = 0xF524, hot = 0xFA8A;
    assert(pixel(173, 94) == Color_ACCENT && pixel(180, 94) == Color_EDGE);
    assert(pixel(146, 69) == Color_MUTED); /* Invalid dash. */
    /* Three uninterrupted pixels at the top, clear bottom-center gap. */
    for (int y = 52; y < 55; ++y) assert(pixel(151, y) == Color_EDGE);
    assert(pixel(151, 55) == Color_CARD && pixel(151, 91) == Color_CARD);
    feed_wire(sample);
    advance(100);
    expect_text("未连接"); /* The PC frame does not touch the DSH model. */
    const unsigned cpu_band = meter_ink(184, Color_ACCENT);
    assert(meter_ink(132, normal) > 30 && !meter_ink(132, warm) && cpu_band > 30);
    snapshot(snapshots, "pc-home-temp-cpu.ppm");
    feed_wire("{\"t\":\"pc\",\"cpu\":27}\n");
    advance(100);
    assert(meter_ink(184, Color_ACCENT) == cpu_band); /* 24 and 27 both fill to 25%. */
    feed_wire("{\"t\":\"pc\",\"cpu\":28}\n");
    advance(100);
    assert(meter_ink(184, Color_ACCENT) > cpu_band);
    feed_wire(sample);
    advance(100);
    swipe_at(216, 148, 72);
    page_is(UI_PAGE_HOME);
    assert(pixel(173, 94) == Color_EDGE && pixel(180, 94) == Color_ACCENT);
    assert(meter_ink(132, Color_ACCENT) > 30 && meter_ink(184, 0x8DFF) > 30);
    snapshot(snapshots, "pc-home-cpu-ram.ppm");
    swipe_at(216, 111, 72); /* Outward swipe leaves the card but must stay on Home. */
    page_is(UI_PAGE_HOME);
    assert(pixel(180, 94) == Color_ACCENT);
    swipe_at(136, 211, 72);
    assert(pixel(173, 94) == Color_ACCENT);
    feed_wire("{\"t\":\"pc\",\"gpu_temp\":null}\n");
    advance(100);
    assert(!meter_ink(132, normal) && !meter_ink(132, warm) && !meter_ink(132, hot) &&
           meter_ink(184, Color_ACCENT) > 30);
    advance(9000);
    feed_wire("{\"t\":\"pc\",\"gpu_temp\":78}\n");
    advance(200);
    assert(meter_ink(132, normal) > 30 && !meter_ink(184, Color_ACCENT));
    snapshot(snapshots, "pc-home-cpu-stale.ppm");
    swipe_at(92, 25, 100); /* Outside the card remains the original navigation. */
    page_is(UI_PAGE_DETAIL);
    swipe_at(25, 92, 100);
    page_is(UI_PAGE_HOME);

    /* A held band change recolors the ring even when the temperature is unchanged. */
    feed_wire("{\"t\":\"pc\",\"gpu_temp\":null}\n");
    advance(100);
    for (int i = 0; i < 6; ++i) {
        feed_wire("{\"t\":\"pc\",\"gpu_temp\":68,\"cpu\":24}\n");
        advance(i < 4 ? 2000 : i == 4 ? 1900 : 200);
        assert(meter_ink(132, i == 5 ? warm : normal) > 30);
        assert(!meter_ink(132, i == 5 ? normal : warm));
    }
    snapshot(snapshots, "pc-home-warm.ppm");

    /* In a true idle session, 10 seconds of hot data queues one Drag, then Swim. */
    ds("idle", 19, 7);
    feed_wire("{\"t\":\"pc\",\"gpu_temp\":null}\n");
    advance(100);
    unsigned drag_entries = 0, swim_entries = 0;
    whale_anim_id_t before = ui_home_animation();
    for (unsigned ms = 0; ms < 55000; ms += 100) {
        if (ms % 2000 == 0) feed_wire(sample_hot);
        if (ms % 5000 == 0) ds("idle", 19, 7);
        advance(100);
        if (ms == 12000) {
            assert(meter_ink(132, hot) > 30 && !meter_ink(132, normal));
            snapshot(snapshots, "pc-home-hot.ppm");
        }
        whale_anim_id_t after = ui_home_animation();
        if (before != after && after == WHALE_ANIM_DRAG) {
            assert(ms >= 9900);
            ++drag_entries;
        }
        if (before != after && after == WHALE_ANIM_SWIM) ++swim_entries;
        before = after;
    }
    assert(drag_entries == 1 && swim_entries >= 1);
    ds("working", 19, 7);
    advance(100);
    assert(ui_home_animation() == WHALE_ANIM_TYPING);
    puts("PASS: PC carousel, independent validity, no DSH update, held-hot Drag once and Swim");
}

static void headset_case(bool snapshots)
{
    static const char conn[] = "{\"t\":\"headset.conn\",\"state\":\"connected\"}\n";
    static const char sound[] = "{\"t\":\"headset.audio\",\"level\":7}\n";
    const uint16_t green = 0x3EF0, amber = 0xF524, red = 0xFA8A;
    expect_text("状态未知");
    assert(pixel(179, 121) == Color_MUTED && pixel(179, 152) == Color_CARD);
    snapshot(snapshots, "headset-home-unknown.ppm");
    feed_wire("{\"t\":\"headset.conn\",\"state\":\"disconnected\"}\n");
    advance(100);
    snapshot(snapshots, "headset-home-disconnected.ppm");
    feed_wire(conn);
    advance(100);
    expect_text("已连接");
    expect_text("未连接"); /* The Agent is still offline. */
    assert(pixel(179, 121) == green && pixel(146, 133) == Color_MUTED);
    snapshot(snapshots, "headset-home-no-battery.ppm");
    feed_wire("{\"t\":\"headset.battery\",\"pct\":15}\n");
    advance(100);
    assert(pixel(148, 152) == 0 && pixel(148, 153) == red);
    feed_wire("{\"t\":\"headset.battery\",\"pct\":16}\n");
    advance(100);
    assert(pixel(148, 153) == amber);
    feed_wire("{\"t\":\"headset.battery\",\"pct\":59}\n");
    advance(100);
    assert(pixel(148, 153) == amber);
    feed_wire("{\"t\":\"headset.battery\",\"pct\":60}\n");
    advance(100);
    assert(pixel(148, 153) == green);
    ds("idle", 19, 7);
    feed_wire("{\"t\":\"pc\",\"gpu_temp\":52,\"cpu\":24,\"ram\":61}\n");
    feed_wire("{\"t\":\"headset.battery\",\"pct\":76}\n{\"t\":\"headset.audio\",\"level\":0}\n");
    advance(100);
    for (int i = 0; i < 5; ++i) {
        assert(pixel(179 + 9*i, 151) == Color_ACCENT && pixel(179 + 9*i, 152) == Color_ACCENT);
        assert(pixel(179 + 9*i, 150) == Color_CARD && pixel(179 + 9*i, 153) == Color_CARD);
    }
    snapshot(snapshots, "headset-home-quiet.ppm");
    for (int i = 0; i < 4; ++i) {
        feed_wire(sound);
        advance(100);
        assert((ui_home_animation() == WHALE_ANIM_MUSIC) == (i == 3));
    }
    for (int i = 0; i < 12; ++i) {
        for (int col = 0; col < 5; ++col) {
            assert(pixel(179 + 9*col, 152) == Color_ACCENT && pixel(179 + 9*col, 153) == Color_CARD);
        }
        if (snapshots) {
            char output[40];
            snprintf(output, sizeof(output), "headset-home-playing-%02d.ppm", i);
            snapshot(true, output);
        }
        if (i == 6) feed_wire(conn);
        feed_wire(sound);
        advance(100);
    }
    tap(41, 101);
    assert(ui_home_animation() == WHALE_ANIM_POKE_LEFT);
    ds("working", 19, 7);
    /* Let the full poke finish; repeated fresh audio cannot steal work animation. */
    const unsigned poke_ticks = (whale_clips[WHALE_ANIM_POKE_LEFT].total_ms + 199u) / 100u;
    for (unsigned i = 0; i < poke_ticks; ++i) { feed_wire(conn); feed_wire(sound); advance(100); }
    assert(ui_home_animation() == WHALE_ANIM_TYPING);
    ds("idle", 19, 7);
    advance(100);
    assert(ui_home_animation() == WHALE_ANIM_MUSIC);
    feed_wire("{\"t\":\"headset.audio\",\"level\":null}\n");
    advance(100);
    assert(ui_home_animation() == WHALE_ANIM_IDLE && pixel(179, 152) == Color_CARD);
    advance(5000);
    page_is(UI_PAGE_STANDBY);
    feed_wire(conn);
    for (int i = 0; i < 4; ++i) { feed_wire(sound); advance(100); }
    page_is(UI_PAGE_STANDBY);
    assert(ui_home_animation() == WHALE_ANIM_COUNT && brightness == 20);
    assert(saves == 0);
    puts("PASS: headset card, five anchored bars, music priority and no wake");
}

static int git_arrow_pixels(void)
{
    int count = 0;
    for (int y = 176; y < 224; ++y) {
        for (int x = 140; x < 152; ++x) {
            const uint16_t p = pixel(x, y);
            count += p == 0x6968 || p == 0x99EA || p == 0xD26C || p == 0xFB2E;
        }
    }
    return count;
}

static void git_case(bool snapshots)
{
    static const char pending[] = "{\"t\":\"git.push\",\"state\":\"ok\",\"ahead\":3,\"repo\":\"esp32-agent-desk\",\"branch\":\"main\"}\n";
    static const char more[] = "{\"t\":\"git.push\",\"state\":\"ok\",\"ahead\":4,\"repo\":\"esp32-agent-desk\",\"branch\":\"main\"}\n";
    static const char zero[] = "{\"t\":\"git.push\",\"state\":\"ok\",\"ahead\":0,\"repo\":\"esp32-agent-desk\",\"branch\":\"main\"}\n";
    assert(pixel(126, 174) == Color_BG && !git_arrow_pixels());
    feed_wire(pending);
    advance(850);
    expect_text("待推送");
    expect_text("esp32-agent-desk");
    expect_text("main · 3个");
    assert(git_arrow_pixels() > 0);
    snapshot(snapshots, "git-home-motion.ppm");
    advance(1100);
    assert(!git_arrow_pixels());
    snapshot(snapshots, "git-home-settled.ppm");
    feed_wire(pending);
    advance(750);
    assert(!git_arrow_pixels());
    feed_wire(more);
    advance(750);
    expect_text("main · 4个");
    assert(git_arrow_pixels() > 0);
    feed_wire("{\"t\":\"git.push\",\"state\":\"no_upstream\"}\n");
    advance(100);
    expect_text("未设上游");
    assert(!contains_text(lv_screen_active(), "main · 4个") && !git_arrow_pixels());
    feed_wire(zero);
    advance(100);
    assert(pixel(126, 174) == Color_BG && !contains_text(lv_screen_active(), "未设上游"));
    feed_wire(pending);
    advance(10100);
    page_is(UI_PAGE_HOME);
    expect_text("未同步");
    assert(!contains_text(lv_screen_active(), "main · 3个") && !git_arrow_pixels());
    advance(2500);
    page_is(UI_PAGE_STANDBY);
    feed_wire(more);
    advance(750);
    page_is(UI_PAGE_STANDBY);
    assert(brightness == 20 && !on_calls && !saves);
    tap(100, 100);
    page_is(UI_PAGE_HOME);
    expect_text("main · 4个");
    advance(800);
    assert(!git_arrow_pixels());
    feed_wire("{\"t\":\"git.push\",\"state\":\"disabled\"}\n");
    advance(100);
    assert(pixel(126, 174) == Color_BG && !contains_text(lv_screen_active(), "待推送"));
    advance(25500);
    page_is(UI_PAGE_OFF);
    feed_wire(pending);
    advance(650);
    page_is(UI_PAGE_OFF);
    assert(!display_on && !on_calls && !saves);
    puts("PASS: Git pending slot, one-shot animation, no stale count, no display wake or replay");
}

static void bridge_wake_case(void)
{
    static const char ping[] = "{\"t\":\"ping\",\"now\":1795268700,\"tz\":28800}\n";
    advance(5000);
    page_is(UI_PAGE_STANDBY);
    assert(display_on && brightness == 20);
    expect_text("等待校时");
    feed_wire("{\"t\":\"pc\",\"cpu\":100,\"gpu_temp\":90}\n");
    advance(100);
    page_is(UI_PAGE_STANDBY);
    feed_wire(ping);
    ds("idle", 19, 7); /* First snapshot is only a baseline. */
    advance(100);
    page_is(UI_PAGE_STANDBY);
    feed_wire("{\"t\":\"ds\",\"state\":\"idle\",\"bi\":19,\"dn\":7,\"tok\":123}\n");
    advance(100);
    page_is(UI_PAGE_STANDBY);

    ds("thinking", 19, 7);
    advance(100);
    page_is(UI_PAGE_HOME);
    expect_text("思考中");
    assert(display_on && brightness == 70 && on_calls == 0);
    advance(4800);
    page_is(UI_PAGE_HOME); /* Wake restarts the inactivity timer. */
    advance(200);
    page_is(UI_PAGE_STANDBY);
    for (unsigned i = 0; i < 2; ++i) {
        feed_wire(ping);
        ds("thinking", 19, 7);
        advance(5000);
    }
    page_is(UI_PAGE_OFF);
    assert(!display_on && brightness == 0 && off_calls == 1);
    feed_wire("{\"t\":\"pc\",\"cpu\":24,\"ram\":61}\n");
    advance(100);
    page_is(UI_PAGE_OFF);
    assert(!display_on && on_calls == 0);

    ds("working", 19, 7); /* Same DS_WORKING state, different phase. */
    advance(100);
    page_is(UI_PAGE_HOME);
    expect_text("工作中");
    assert(display_on && brightness == 70 && on_calls == 1);
    advance(5000);
    page_is(UI_PAGE_STANDBY);
    ds("done", 20, 42); /* A new bridge's first snapshot carries no live edge. */
    advance(100);
    page_is(UI_PAGE_STANDBY);
    ds("done", 20, 42);
    advance(100);
    page_is(UI_PAGE_STANDBY);
    ds("done", 20, 43); /* A new completion without a state/phase change. */
    advance(300);
    page_is(UI_PAGE_HOME);
    expect_text("本轮结束");
    assert(brightness == 70 && ui_home_animation() == WHALE_ANIM_HAPPY);

    /* Keep the completed snapshot fresh through standby and panel power-off. */
    advance(5000);
    page_is(UI_PAGE_STANDBY);
    for (unsigned i = 0; i < 2; ++i) {
        feed_wire(ping);
        ds("done", 20, 43);
        advance(5000);
    }
    page_is(UI_PAGE_OFF);
    assert(!display_on && brightness == 0 && on_calls == 1 && off_calls == 2);
    ds("done", 20, 43); /* A duplicate completion must leave the panel off. */
    advance(100);
    page_is(UI_PAGE_OFF);
    assert(!display_on && on_calls == 1);
    ds("done", 20, 44); /* Only the new completion counter changes. */
    advance(300);
    page_is(UI_PAGE_HOME);
    expect_text("本轮结束");
    assert(display_on && brightness == 70 && on_calls == 2);
    assert(ui_home_animation() == WHALE_ANIM_HAPPY);
    puts("PASS: live status, phase and completion wake (standby and off); no wake for baseline, restart, ping or duplicate");
}

static void replay_case(bool toast_snapshot)
{
    static const char ping[] = "{\"t\":\"ping\",\"now\":1795268700,\"tz\":28800}\r\n";
    expect_text("未连接");
    assert(!contains_text(lv_screen_active(), "演示数据"));
    assert(ui_home_animation() == WHALE_ANIM_IDLE);
    tap(40, 100);
    page_is(UI_PAGE_HOME);
    expect_text("未连接");
    assert(ui_home_animation() == WHALE_ANIM_POKE_LEFT);
    tap(80, 100);
    assert(ui_home_animation() == WHALE_ANIM_POKE_RIGHT);
    advance(2200);
    expect_text("未连接");
    assert(ui_home_animation() == WHALE_ANIM_IDLE);
    feed_wire("{\"t\":\"ui\",\"state\":\"working\"}\n{\"t\":");
    feed_wire(ping + strlen("{\"t\":"));
    advance(100);
    expect_text("未同步");
    assert(replay_parser.stats.invalid == 1);
    ds("done", 19, 7);
    advance(100);
    assert(ui_home_animation() == WHALE_ANIM_IDLE);
    assert(!contains_text(lv_screen_active(), "本轮结束"));
    for (unsigned i = 0; i < 7; ++i) feed_wire(ping);
    ds("thinking", 19, 7);
    ds("working", 19, 7);
    advance(50);
    assert(replay_write - replay_read == 1);
    expect_text("思考中");
    assert(ui_home_animation() == WHALE_ANIM_THINKING);
    advance(50);
    expect_text("工作中");
    assert(ui_home_animation() == WHALE_ANIM_TYPING);
    ds("compacting", 19, 7);
    advance(100);
    expect_text("压缩上下文");
    assert(ui_home_animation() == WHALE_ANIM_THINKING);
    ds("waiting", 19, 7);
    advance(120);
    lv_refr_now(lv_display_get_default());
    snapshot(toast_snapshot, "toast-entering.ppm");
    assert(pixel(8, 35) == Color_HEADER_RULE); /* Header remains in front of the drop. */
    assert(pixel(8, 38) == Color_DS_WAITING);
    assert(pixel(10, 66) == Color_BG); /* Only part of the notification has emerged. */
    advance(200);
    expect_text("等待确认");
    expect_text("等待你的确认");
    assert(pixel(8, 36) == Color_DS_WAITING && pixel(115, 67) == Color_DS_WAITING);
    assert(pixel(7, 45) == Color_BG && pixel(116, 45) == Color_BG);
    assert(pixel(124, 44) == Color_EDGE && pixel(124, 108) == Color_EDGE && pixel(124, 172) == 0x2126);
    assert(pixel(10, 220) != Color_DS_TOAST_BG); /* No bottom overlay on home. */
    snapshot(toast_snapshot, "toast-settled.ppm");
    assert(ui_home_animation() == WHALE_ANIM_NOTIFICATION);
    tap(40, 100);
    assert(ui_home_animation() == WHALE_ANIM_NOTIFICATION);
    ds("error", 19, 8);  /* failure and dn can arrive in the same state frame */
    advance(100);
    expect_text("出错");
    assert(ui_home_animation() == WHALE_ANIM_ERROR);
    ds("working", 19, 8);
    ds("done", 19, 9);
    ds("thinking", 19, 9); /* A new round starts before the same render tick. */
    advance(100);
    expect_text("思考中");
    assert(ui_home_animation() == WHALE_ANIM_HAPPY);
    advance(1550);
    ds("thinking", 19, 9); /* Repeated state does not restart the celebration. */
    advance(1500);
    assert(ui_home_animation() == WHALE_ANIM_HAPPY);
    /* Use the asset duration, with room for the next UI tick. */
    advance((whale_clips[WHALE_ANIM_HAPPY].total_ms * 3u + 200u) / 10u * 10u - 3050u);
    expect_text("思考中");
    assert(ui_home_animation() == WHALE_ANIM_THINKING);
    ds("idle", 19, 9);
    advance(100);
    assert(ui_home_animation() == WHALE_ANIM_IDLE);
    /* Far sides of the unframed sprite still accept touches. */
    tap(27, 100);
    page_is(UI_PAGE_HOME);
    assert(ui_home_animation() == WHALE_ANIM_POKE_LEFT);
    tap(95, 100);
    assert(ui_home_animation() == WHALE_ANIM_POKE_RIGHT);
    touch(true, 90, 100, 60);
    touch(true, 60, 100, 40);
    touch(true, 25, 100, 60);
    touch(false, 25, 100, 80);
    page_is(UI_PAGE_DETAIL);
    assert(ui_home_animation() == WHALE_ANIM_COUNT);
    expect_text("今日 Token");
    feed_wire("{\"t\":\"ds\",\"state\":\"idle\",\"bi\":19,\"dn\":9,\"tok\":0,\"bm\":0,\"bc\":1}\n");
    advance(100);
    expect_text("0");
    expect_text("¥0.00");
    feed_wire("{\"t\":\"ds\",\"state\":\"idle\",\"tok\":999950}\n");
    advance(100);
    expect_text("1M");
    feed_wire("{\"t\":\"ds\",\"state\":\"idle\",\"bi\":19,\"dn\":9,\"tok\":9007199254740991,\"bm\":-99999999999,\"bc\":2}\n");
    advance(100);
    expect_text("9P");
    expect_text("-$999999999.99");
    feed_wire(ping);
    advance(100);
    expect_text("-$999999999.99");
    ds("done", 19, 10);
    advance(100);
    assert(!contains_text(lv_screen_active(), "9P"));
    assert(!contains_text(lv_screen_active(), "-$999999999.99"));
    tap(65, 23);
    page_is(UI_PAGE_HOME);
    assert(ui_home_animation() == WHALE_ANIM_IDLE);
    ds("done", 20, 42);  /* bridge restart, not a new completion */
    advance(100);
    assert(!contains_text(lv_screen_active(), "本轮结束"));
    assert(ui_home_animation() == WHALE_ANIM_IDLE);
    for (unsigned i = 0; i < 3; ++i) { advance(6000); feed_wire(ping); advance(100); }
    expect_text("已过期");
    assert(ui_home_animation() == WHALE_ANIM_IDLE);
    const unsigned quiet = flushes;
    advance(300);
    assert(quiet == flushes);
    advance(10000);
    expect_text("未连接");
    feed_wire(ping);
    advance(100);
    expect_text("未同步");
    ds("done", 20, 49);
    advance(100);
    expect_text("空闲");
    assert(ui_home_animation() == WHALE_ANIM_IDLE);
    assert(!contains_text(lv_screen_active(), "本轮结束"));
    puts("PASS: JSONL -> FIFO (8/tick) -> LVGL status and whale clips, timeouts, restart, gestures");
}

/* 气泡文案现在显示的是哪一条；不在表内时返回 NULL。 */
static const char *visible_bubble_text(void)
{
    for (unsigned i = 0; i < WHALE_BUBBLE_LINE_COUNT; ++i) {
        if (contains_text(lv_screen_active(), whale_bubble_lines[i].text)) return whale_bubble_lines[i].text;
    }
    return NULL;
}

static unsigned count_color(uint16_t color, int x0, int y0, int x1, int y1)
{
    unsigned count = 0;
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) count += framebuffer[y][x] == color;
    }
    return count;
}

static void expect_blank_standby_footer(void)
{
    const int top = UI_PX(180); /* Below both flip cards and their shadows. */
    assert(count_color(Color_STANDBY_BG, 0, top, SIDE, SIDE) == SIDE * (SIDE - top));
}

/* 下拉提示条的顶边（面板落在 y=36 逻辑 = 72 物理，描边宽 2 物理像素）。 */
static bool bubble_edge_is(uint32_t rgb565)
{
    return count_color((uint16_t)rgb565, 32, 72, 224, 74) > 100;
}

static void bubble_case(void)
{
    power = buddy_power_decode(0x28, 0x20, 78);
    ds("idle", 19, 7); /* 记下完成计数基线：之后 dn 8 才算一轮结束。 */
    advance(100);
    expect_text("空闲");
    assert(!visible_bubble_text());

    /* 1) 点鲸娘：弹出表内一条文案，描边用强调紫，落位后顶边整条可见。 */
    tap(40, 100);
    advance(300);
    const char *first = visible_bubble_text();
    assert(first);
    assert(bubble_edge_is(Color_ACCENT));
    assert(pixel(10, 66) == Color_DS_TOAST_BG); /* 面板已完全落到位。 */

    /* 2) 气泡显示中再点：换一条（抽取排除上一条），计时重新开始。 */
    tap(40, 100);
    advance(300);
    const char *second = visible_bubble_text();
    assert(second && strcmp(second, first) != 0);
    assert(bubble_edge_is(Color_ACCENT));

    /* 3) 3 秒后自己收起，不残留描边。 */
    advance(2400);
    assert(visible_bubble_text());
    advance(700);
    assert(!visible_bubble_text());
    assert(!bubble_edge_is(Color_ACCENT));

    /* 4) 本轮结束抢占气泡：通知文本与描边立刻替换，气泡不再恢复。 */
    tap(40, 100);
    advance(300);
    assert(visible_bubble_text());
    feed_wire("{\"t\":\"ping\"}\n");
    ds("working", 19, 8);
    advance(300); /* 滑入 200 ms 落下后再断言，避免文本还在裁剪区外。 */
    expect_text("本轮结束");
    assert(!visible_bubble_text());
    assert(bubble_edge_is(Color_DS_DONE));

    /* 5) 通知期间点鲸娘：只放动画，气泡被丢弃，不排队。 */
    tap(40, 100);
    advance(200);
    expect_text("本轮结束");
    assert(!visible_bubble_text());
    advance(3000);
    assert(!contains_text(lv_screen_active(), "本轮结束"));
    assert(!visible_bubble_text()); /* 通知过期后也不会补弹。 */
    assert(!bubble_edge_is(Color_ACCENT));
    puts("PASS: whale tap bubble (weighted text, accent edge, 3 s TTL) yields to DS completion notice");
}

/* Capture a natural minute change through the same clock path as the firmware. */
static void flip_case(bool snapshots)
{
    advance(54000 - now_ms);
    page_is(UI_PAGE_OFF);
    touch(true, 100, 100, 100);
    touch(false, 100, 100, 100);
    advance(59900 - now_ms);
    page_is(UI_PAGE_STANDBY);
    expect_blank_standby_footer();
    snapshot(snapshots, "flip-before.ppm");

    uint16_t old[180][200];
    for (int y = 0; y < 180; ++y) memcpy(old[y], &framebuffer[152 + y][260], sizeof(old[y]));
    advance(200); /* t=100 ms into the flip */
    snapshot(snapshots, "flip-close.ppm");
    unsigned changed = 0;
    for (int y = 0; y < 180; ++y) {
        assert(!memcmp(old[y], &framebuffer[152 + y][260], sizeof(old[y]) / 2));
        changed += memcmp(old[y] + 100, &framebuffer[152 + y][360], sizeof(old[y]) / 2) != 0;
    }
    assert(changed > 0);
    advance(100);
    snapshot(snapshots, "flip-seam.ppm");
    advance(100);
    snapshot(snapshots, "flip-open.ppm");
    advance(150);
    snapshot(snapshots, "flip-after.ppm");
    const unsigned quiet = flushes;
    advance(300);
    assert(quiet == flushes);
    puts("PASS: visible flip at real minute boundary; neighboring digit unchanged; idle stops repainting");
}

static void scroll_settings(bool to_bottom)
{
    const int start = to_bottom ? 219 : 96;
    const int step = to_bottom ? -38 : 38;
    touch(true, 220, start, 80);
    for (int i = 1; i <= 3; ++i) touch(true, 220, start + i * step, 70);
    touch(false, 220, start + 3 * step, 300);
}

static void test_rotation(buddy_board_t *board)
{
    assert(!detecting_orientation && board->rotation_degrees == 270 && rotations == 1);
    tap(21, 18);
    page_is(UI_PAGE_SETTINGS);
    scroll_settings(true);
    expect_text("屏幕方向");
    expect_text("当前 270°");
    expect_text("已锁定");
    tap(88, 183);
    assert(saves == 1 && !saved.auto_rotate && saved.rotation_degrees == 90);
    assert(board->rotation_degrees == 90 && !detecting_orientation);
    expect_text("当前 90°");
    tap(180, 148);
    expect_text("自动");
    assert(saves == 2 && saved.auto_rotate && detecting_orientation);
    tap(197, 183); /* Fixed-angle buttons are disabled in Auto. */
    assert(saves == 2 && board->rotation_degrees == 90);
    sensor_degrees = 180;
    orientation_ready = true;
    touch(true, 22, 148, 200);
    assert(board->rotation_degrees == 90);
    orientation_ready = false;
    touch(false, 22, 148, 100);
    assert(board->rotation_degrees == 90); /* Never apply a stale angle after touch. */
    orientation_ready = true;
    advance(100);
    assert(board->rotation_degrees == 180 && saves == 2);
    expect_text("当前 180°");
    tap(180, 148);
    expect_text("已锁定");
    assert(saves == 3 && !saved.auto_rotate && saved.rotation_degrees == 180 && !detecting_orientation);
    sensor_degrees = 270;
    advance(200);
    assert(board->rotation_degrees == 180);
    orientation_ready = false;
    tap(114, 215);
    assert(saves == 4 && saved.auto_rotate && saved.rotation_degrees == 0 && detecting_orientation);
    assert(board->rotation_degrees == 180); /* No valid sensor angle yet. */
    advance(16000);
    page_is(UI_PAGE_OFF);
    assert(!detecting_orientation && board->rotation_degrees == 180);
    tap(120, 90);
    page_is(UI_PAGE_HOME);
    assert(detecting_orientation && board->rotation_degrees == 180);
}

static void test_offline_cache(void)
{
    expect_text("未连接");
    assert(cache_submissions == 0); /* Restore is neither a frame nor a save request. */
    touch(true, 90, 100, 60);
    touch(true, 60, 100, 40);
    touch(true, 25, 100, 60);
    touch(false, 25, 100, 80);
    page_is(UI_PAGE_DETAIL);
    expect_text("上次状态：工作中");
    expect_text("桥接离线");
    expect_text("最近任务");
    expect_text("运行测试");
    expect_text("同步日 Token");
    expect_text("同步时近 7 日");
    expect_text("¥126.80");
    expect_text("11-21 23:59 同步");
    advance(5100);
    page_is(UI_PAGE_STANDBY);
    expect_text("估算时间，等待校时");
    expect_text("11月22日 周日"); /* Crosses midnight without any inbound frame. */
    feed_wire("{\"t\":\"ping\",\"now\":1795268700,\"tz\":28800}\n");
    advance(100);
    page_is(UI_PAGE_STANDBY);
    expect_text("11月21日 周六"); /* Corrects to the host's time, even backwards. */
    expect_blank_standby_footer();
    assert(cache_time_syncs == 1 && cache_checkpoints == 0);
    advance(10100);
    page_is(UI_PAGE_STANDBY);
    expect_blank_standby_footer();
    assert(cache_checkpoints == 1);
    assert(simulated_cache.state_local_s == INT64_C(1795268700) + 8 * 3600 + 8095);
    assert(simulated_cache.clock_epoch_s == INT64_C(1795268700));
    puts("PASS: cached offline detail, estimated clock crossed midnight, host recalibration and holdover");
}

static void air_quality_case(bool snapshots)
{
    power = buddy_power_decode(0x28, 0x20, 78);
    tap(21, 18);
    swipe_at(218, 64, 57);
    advance(350);
    tap(132, 57);
    expect_text("可选卡片");
    expect_text("空气质量");
    tap(175, 206);
    tap(60, 215);
    assert(saves == 1 && saved.home_cards[2] == BUDDY_CARD_AIR_QUALITY);
    tap(21, 18);
    page_is(UI_PAGE_HOME);
    expect_text("今日");
    expect_text("未选");
    expect_text("--");
    feed_wire("{\"t\":\"air.quality\",\"aq\":{\"selected\":true,\"ttl\":3,\"today\":[128,80,1],\"tomorrow\":[74,220,2]}}\n");
    advance(100);
    expect_text("敏感");
    expect_text("8");
    assert(pixel(173, 223) == Color_ACCENT);
    snapshot(snapshots, "home-air-quality-today.ppm");
    swipe_at(203, 139, 197);
    page_is(UI_PAGE_HOME);
    expect_text("明日");
    expect_text("中等");
    expect_text("22");
    assert(pixel(180, 223) == Color_ACCENT);
    snapshot(snapshots, "home-air-quality-tomorrow.ppm");
    swipe_at(203, 139, 197);
    page_is(UI_PAGE_HOME);
    expect_text("明日");
    swipe_at(139, 203, 197);
    page_is(UI_PAGE_HOME);
    expect_text("今日");
    advance(3100);
    expect_text("暂无");
    expect_text("--");
    feed_wire("{\"t\":\"air.quality\",\"aq\":{\"selected\":true,\"ttl\":60,\"today\":[999,9989,null],\"tomorrow\":[null,null,null]}}\n");
    advance(100);
    expect_text("危险");
    expect_text("998.9");
    snapshot(snapshots, "home-air-quality-wide.ppm");
    feed_wire("{\"t\":\"air.quality\",\"aq\":{\"selected\":false,\"ttl\":0,\"today\":[null,null,null],\"tomorrow\":[null,null,null]}}\n");
    advance(100);
    expect_text("未选");
    assert(!contains_text(lv_screen_active(), "998.9"));
    swipe_at(106, 40, 197);
    page_is(UI_PAGE_DETAIL);
    puts("PASS: AQI slot selection, today/tomorrow gestures, TTL expiry, and clearing");
}

static void cards_case(bool snapshots)
{
    const buddy_prefs_t defaults = buddy_prefs_default();
    buddy_prefs_t invalid = defaults;
    invalid.home_cards[1] = invalid.home_cards[0];
    assert(!buddy_prefs_valid(invalid));
    invalid.home_cards[1] = BUDDY_CARD_COUNT;
    assert(!buddy_prefs_valid(invalid));

    page_is(UI_PAGE_HOME);
    assert(pixel(124, 44) == Color_EDGE && pixel(124, 172) == 0x2126);
    tap(21, 18);
    page_is(UI_PAGE_SETTINGS);
    expect_text("屏幕亮度");
    assert(pixel(218, 44) == Color_EDGE && pixel(231, 44) == Color_EDGE && pixel(232, 44) == Color_BG);
    for (int x = 219; x < 232; ++x) assert(pixel(x, 56) == Color_CARD); /* Only the tab surface peeks in. */
    snapshot(snapshots, "cards-tabs.ppm");
    swipe_at(218, 64, 57);
    advance(350);
    snapshot(snapshots, "cards-tabs-scrolled.ppm");
    lv_obj_t *settings_page = lv_obj_get_child(lv_screen_active(), UI_PAGE_SETTINGS);
    lv_obj_t *ribbon = lv_obj_get_child(settings_page, 1);
    assert(lv_obj_get_scroll_x(ribbon) > 0);
    expect_text("屏幕亮度"); /* Scrolling the ribbon does not activate a tab. */
    tap(132, 57);
    expect_text("可选卡片");
    expect_text("主页卡片");
    snapshot(snapshots, "cards-settings-default.ppm");

    touch(true, 58, 218, 80);
    touch(true, 58, 183, 40);
    touch(true, 58, 148, 220); /* Settle at this offset instead of flinging to the last row. */
    touch(false, 58, 148, 300);
    assert(saves == 0); /* Scrolling the choices is not a selection. */
    tap(174, 115);
    tap(58, 183);
    assert(saves == 1 && saved.home_cards[0] == BUDDY_CARD_BALANCE);
    tap(174, 159);
    tap(58, 183);
    assert(saves == 2 && saved.home_cards[0] == BUDDY_CARD_HEADSET && saved.home_cards[1] == BUDDY_CARD_BALANCE);
    tap(58, 183);
    assert(saves == 2); /* Selecting the same card is a no-op. */
    tap(174, 206);
    tap(58, 216);
    assert(saves == 3 && saved.home_cards[2] == BUDDY_CARD_TOKENS);
    snapshot(snapshots, "cards-settings.ppm");

    feed_wire("{\"t\":\"ds\",\"state\":\"idle\",\"now\":1795268700,\"tz\":28800,\"tok\":1862754,\"bm\":12680,\"bc\":1,\"th\":[720000,1440000,0,3030000,1240000,2550000,1862754],\"bh\":[13000,12920,12845,12760,12700,12680]}\n");
    advance(100);
    tap(21, 18);
    page_is(UI_PAGE_HOME);
    assert(pixel(124, 172) == Color_EDGE); /* Tokens replaced the empty Git card in slot 3. */
    expect_text("用户余额");
    expect_text("¥126.80");
    expect_text("今日 Token");
    expect_text("1.9M");
    snapshot(snapshots, "cards-home.ppm");
    assert(pixel(132, 149) == Color_TREND_LINE);
    assert(pixel(214, 221) == Color_ACCENT);

    swipe_at(188, 124, 135); /* A metric card does not intercept home-to-detail navigation. */
    page_is(UI_PAGE_DETAIL);
    expect_text("账户余额");
    expect_text("¥126.80");
    tap(65, 23);
    page_is(UI_PAGE_HOME);
    advance(25000);
    expect_text("上次余额");
    expect_text("同步日 Token");
    expect_text("¥126.80");
    expect_text("1.9M");
    ds("idle", 0, 0);
    advance(100);
    assert(!contains_text(lv_screen_active(), "¥126.80") && !contains_text(lv_screen_active(), "1.9M"));
    expect_text(UI_UNAVAILABLE);
    feed_wire("{\"t\":\"ds\",\"state\":\"idle\",\"tok\":0,\"bm\":0,\"bc\":2}\n");
    advance(100);
    expect_text("$0.00");
    expect_text("0");

    tap(21, 18);
    swipe_at(60, 216, 57);
    advance(300);
    tap(30, 57);
    touch(true, 180, 109, 80);
    touch(true, 162, 83, 70);
    touch(true, 150, 62, 70);
    touch(false, 150, 62, 250);
    tap(114, 215);
    assert(saves == 4 && saved.active_light == defaults.active_light);
    assert(saved.home_cards[0] == BUDDY_CARD_HEADSET && saved.home_cards[1] == BUDDY_CARD_BALANCE &&
           saved.home_cards[2] == BUDDY_CARD_TOKENS);
    puts("PASS: scrollable card settings, slot swaps, immediate home updates and cached/zero metrics");
}

static void hold_stack_slot(int y)
{
    touch(true, 175, y, 1100);
    touch(false, 175, y, 100);
    page_is(UI_PAGE_SETTINGS);
    expect_text("堆叠卡片");
}

static void stack_case(bool snapshots)
{
    page_is(UI_PAGE_HOME);
    tap(21, 18);
    swipe_at(218, 64, 57);
    advance(350);
    tap(132, 57);
    expect_text("长按可设置堆叠卡片");
    hold_stack_slot(128);
    expect_text("主页槽位 1");
    expect_text("1 / 3 张");
    assert(saves == 0);
    tap(120, 132);
    expect_text("选择未分配的卡片");
    assert(!contains_text(lv_screen_active(), "堆叠卡片"));
    tap(20, 18);
    expect_text("堆叠卡片");
    tap(120, 132);
    tap(100, 83); /* AQI, first globally unassigned card. */
    assert(saves == 1 && saved.stack_slot == 0 && saved.stack_count == 1);
    assert(buddy_home_slot_card(&saved, 0, 1) == BUDDY_CARD_AIR_QUALITY);
    tap(120, 172);
    tap(100, 122); /* Token, second remaining choice. */
    assert(saves == 2 && saved.stack_count == 2);
    assert(buddy_home_slot_card(&saved, 0, 2) == BUDDY_CARD_TOKENS);
    assert(!contains_text(lv_screen_active(), "+ 添加卡片"));
    tap(157, 133); /* Move AQI to first. */
    assert(saves == 3 && saved.home_cards[0] == BUDDY_CARD_AIR_QUALITY);
    expect_text("默认显示");
    snapshot(snapshots, "stack-editor.ppm");
    tap(201, 218);
    expect_text("堆叠 · 3 张");
    expect_text("已设置堆叠卡片");
    assert(!contains_text(lv_screen_active(), "长按可设置堆叠卡片"));
    snapshot(snapshots, "stack-settings.ppm");
    const unsigned ticks_before_blocked_hold = sound_requests[BUDDY_SOUND_TICK];
    for (int y = 170; y <= 212; y += 42) {
        touch(true, 175, y, 1100);
        touch(false, 175, y, 100);
        page_is(UI_PAGE_SETTINGS);
        expect_text("已设置堆叠卡片");
        assert(!contains_text(lv_screen_active(), "堆叠卡片"));
        assert(saves == 3 && sound_requests[BUDDY_SOUND_TICK] == ticks_before_blocked_hold);
    }
    tap(175, 170); /* A normal short tap can still select another slot. */
    assert(saves == 3 && sound_requests[BUDDY_SOUND_TICK] == ticks_before_blocked_hold + 1);
    tap(21, 18);
    page_is(UI_PAGE_HOME);
    expect_text("今日");
    expect_text("未选"); /* Missing AQI data still occupies both of its pages. */
    assert(pixel(162, 97) == Color_ACCENT);
    snapshot(snapshots, "stack-home-today.ppm");
    swipe_at(207, 145, 70);
    expect_text("明日");
    assert(pixel(169, 97) == Color_ACCENT);
    tap(21, 18);
    tap(21, 18);
    page_is(UI_PAGE_HOME);
    expect_text("明日");
    swipe_at(207, 145, 70);
    assert(!contains_text(lv_screen_active(), "明日"));
    assert(pixel(176, 97) == Color_ACCENT);
    assert(pixel(173, 94) != Color_ACCENT); /* Standalone PC pager suppressed. */
    swipe_at(207, 145, 70);
    assert(pixel(183, 97) == Color_ACCENT);
    swipe_at(207, 145, 70);
    expect_text("今日 Token");
    assert(pixel(190, 97) == Color_ACCENT);
    swipe_at(207, 145, 70);
    page_is(UI_PAGE_HOME);
    expect_text("今日 Token");
    swipe_at(106, 40, 197);
    page_is(UI_PAGE_DETAIL);
    tap(65, 23);
    page_is(UI_PAGE_HOME);
    expect_text("今日 Token");
    advance(buddy_device_prefs().idle_seconds * 1000 + 200);
    page_is(UI_PAGE_STANDBY);
    tap(110, 120);
    page_is(UI_PAGE_HOME);
    expect_text("今日");
    swipe_at(145, 207, 70);
    page_is(UI_PAGE_HOME);
    expect_text("今日");
    tap(21, 18);
    expect_text("主页卡片");
    hold_stack_slot(128);
    tap(213, 173); /* Remove Token. */
    tap(213, 133); /* Remove PC. */
    assert(saves == 5 && saved.stack_slot == BUDDY_STACK_NONE && saved.stack_count == 0);
    assert(saved.home_cards[0] == BUDDY_CARD_AIR_QUALITY);
    tap(213, 93); /* Last card cannot be removed. */
    assert(saves == 5);
    tap(201, 218);
    expect_text("长按可设置堆叠卡片");
    assert(!contains_text(lv_screen_active(), "已设置堆叠卡片"));
    hold_stack_slot(170);
    expect_text("主页槽位 2");
    tap(201, 218);
    tap(21, 18);
    expect_text("今日");
    assert(pixel(173, 95) == Color_ACCENT); /* AQI's standalone pager is restored. */
    puts("PASS: stack editor, global uniqueness, five-page order, local gestures, standby reset, and collapse");
}

enum { FISH_X = 124, FISH_Y = 44 + 64 * 2, FISH_BG = 0x10A3, FISH_GOLD = 0xFEB1 };

static void expect_fish_count(unsigned count)
{
    /* The number is custom-drawn: compare its RGB565 glyph, not a label/model value. */
    assert(count < 10);
    for (int y = 0; y < 14; ++y) {
        for (int x = 0; x < 10; ++x) {
            const uint16_t expected = buddy_digit_rows[count][y / 2] & (1u << (4 - x / 2)) ? Color_INK : FISH_BG;
            const uint16_t actual = pixel(FISH_X + 9 + x, FISH_Y + 28 + y);
            if (actual != expected) {
                fprintf(stderr, "Wooden fish count %u at %u ms: pixel (%d,%d) is %04x, expected %04x\n",
                        count, (unsigned)now_ms, x, y, (unsigned)actual, (unsigned)expected);
                assert(actual == expected);
            }
        }
    }
}

static int fish_plus_y(int lane_x)
{
    /* Match the + and the 1 in one color, even after the sprite starts fading. */
    for (int y = 3; y <= 10; ++y) {
        const uint16_t ink = pixel(FISH_X + lane_x + 2, FISH_Y + y + 3);
        if (ink == FISH_BG) continue;
        bool matches = true;
        for (int row = 0; row < 7; ++row) {
            for (int col = 0; col < 5; ++col) {
                if ((row == 3 || (col == 2 && row >= 1 && row <= 5)) &&
                    pixel(FISH_X + lane_x + col, FISH_Y + y + row) != ink) matches = false;
                if ((buddy_digit_rows[1][row] & (1u << (4 - col))) &&
                    pixel(FISH_X + lane_x + 6 + col, FISH_Y + y + row) != ink) matches = false;
            }
        }
        if (matches) return y;
    }
    return -1;
}

static void expect_fish_no_tap(unsigned count)
{
    enum { icon_x = FISH_X + 81, icon_y = FISH_Y + 28 };
    const unsigned ticks = sound_requests[BUDDY_SOUND_TICK];
    tap(FISH_X + 22, FISH_Y + 17); /* The title is not a hit target. */
    expect_fish_count(count);
    touch(true, icon_x, icon_y, 1100);
    touch(false, icon_x, icon_y, 100);
    expect_fish_count(count);
    /* Moving beyond the slop must cancel even if the finger returns to the icon. */
    touch(true, icon_x, icon_y, 80);
    touch(true, icon_x, icon_y - 25, 80);
    touch(true, icon_x, icon_y, 80);
    touch(false, icon_x, icon_y, 100);
    page_is(UI_PAGE_HOME);
    expect_fish_count(count);
    assert(fish_plus_y(91) < 0 && fish_plus_y(60) < 0);
    assert(sound_requests[BUDDY_SOUND_TICK] == ticks);
}

static void wooden_fish_case(void)
{
    enum { icon_x = FISH_X + 81, icon_y = FISH_Y + 28 };
    page_is(UI_PAGE_HOME);
    tap(21, 18);
    page_is(UI_PAGE_SETTINGS);
    swipe_at(218, 64, 57);
    advance(350);
    tap(132, 57);
    expect_text("可选卡片");
    tap(175, 206); /* Slot 3. */
    touch(true, 58, 222, 80);
    touch(true, 58, 182, 60);
    touch(true, 58, 142, 60);
    touch(true, 58, 102, 220);
    touch(false, 58, 102, 150);
    expect_text("电子木鱼");
    assert(saves == 0); /* Scrolling to the last choice did not select a card. */
    tap(58, 216);
    assert(saves == 1 && saved.home_cards[2] == BUDDY_CARD_WOODEN_FISH);
    tap(21, 18);
    page_is(UI_PAGE_HOME);
    expect_text("今日功德");
    assert(pixel(icon_x, icon_y) != FISH_BG);
    expect_fish_count(0);

    unsigned ticks = sound_requests[BUDDY_SOUND_TICK];
    touch(true, icon_x, icon_y, 80);
    expect_fish_count(0);
    assert(sound_requests[BUDDY_SOUND_TICK] == ticks);
    touch(false, icon_x, icon_y, 60);
    expect_fish_count(1);
    assert(sound_requests[BUDDY_SOUND_TICK] == ticks + 1);
    assert(last_volume[BUDDY_SOUND_TICK] == buddy_device_prefs().sound_volume[BUDDY_SOUND_TICK]);
    const int first_y = fish_plus_y(91);
    assert(first_y >= 7 && pixel(FISH_X + 93, FISH_Y + first_y + 3) == FISH_GOLD);
    advance(220);
    const int raised_y = fish_plus_y(91);
    assert(raised_y >= 3 && raised_y < first_y);
    const uint16_t faded = pixel(FISH_X + 93, FISH_Y + raised_y + 3);
    assert((faded >> 11) > (FISH_BG >> 11) && (faded >> 11) < (FISH_GOLD >> 11));
    advance(230);
    assert(fish_plus_y(91) < 0 && fish_plus_y(60) < 0);
    expect_fish_count(1);

    expect_fish_no_tap(1);
    swipe_at(207, 145, icon_y); /* Standalone fish does not take over Home navigation. */
    page_is(UI_PAGE_DETAIL);
    tap(65, 23);
    page_is(UI_PAGE_HOME);
    expect_fish_count(1);
    ticks = sound_requests[BUDDY_SOUND_TICK];
    for (unsigned i = 0; i < 2; ++i) {
        touch(true, icon_x, icon_y, 40);
        touch(false, icon_x, icon_y, 40);
        expect_fish_count(2 + i);
        assert(sound_requests[BUDDY_SOUND_TICK] == ticks + 1 + i);
    }
    assert(fish_plus_y(91) >= 3 && fish_plus_y(60) >= 3);
    advance(500);
    assert(fish_plus_y(91) < 0 && fish_plus_y(60) < 0);

    /* Replace the standalone card, then add fish from the stack picker's final row. */
    tap(21, 18);
    page_is(UI_PAGE_SETTINGS);
    expect_text("可选卡片");
    tap(58, 181); /* Token, immediately above fish in the scrolled list. */
    assert(saves == 2 && saved.home_cards[2] == BUDDY_CARD_TOKENS);
    hold_stack_slot(211);
    tap(120, 132);
    expect_text("选择未分配的卡片");
    expect_text("电子木鱼");
    tap(100, 194);
    assert(saves == 3 && saved.stack_slot == 2 && saved.stack_count == 1);
    assert(buddy_home_slot_card(&saved, 2, 1) == BUDDY_CARD_WOODEN_FISH);
    tap(201, 218);
    tap(21, 18);
    page_is(UI_PAGE_HOME);
    expect_text("今日 Token");
    swipe_at(207, 145, icon_y);
    page_is(UI_PAGE_HOME);
    expect_fish_count(3);
    expect_fish_no_tap(3);
    swipe_at(207, 145, icon_y); /* At the last page, left swipe is still local to the stack. */
    page_is(UI_PAGE_HOME);
    expect_fish_count(3);
    swipe_at(190, 232, icon_y); /* Swipe back starting over the fish. */
    page_is(UI_PAGE_HOME);
    expect_text("今日 Token");
    swipe_at(207, 145, icon_y);
    page_is(UI_PAGE_HOME);
    expect_fish_count(3);
    ticks = sound_requests[BUDDY_SOUND_TICK];
    tap(icon_x, icon_y);
    expect_fish_count(4);
    assert(sound_requests[BUDDY_SOUND_TICK] == ticks + 1);
    assert(fish_plus_y(91) >= 3 && saves == 3); /* Knocks are not layout saves. */
    puts("PASS: wooden fish selection, standalone and stacked taps/gestures, rapid +1 lanes and fade");
}

static void expect_home_transport(buddy_transport_t transport)
{
    const bool usb = transport == BUDDY_TRANSPORT_USB;
    const bool ble = transport == BUDDY_TRANSPORT_BLE;
    const bool offline = !usb && !ble;
    expect_text(usb ? "串口连接" : ble ? "蓝牙连接" : "连接设置");
    if (!usb) assert(!contains_text(lv_screen_active(), "串口连接"));
    if (!ble) assert(!contains_text(lv_screen_active(), "蓝牙连接"));
    if (!offline) assert(!contains_text(lv_screen_active(), "连接设置"));
    /* The two cards share the right and bottom edge coordinates (relative to each top). */
    assert(pixel(115, 160) == Color_EDGE && pixel(115, 200) == Color_EDGE);
    assert(pixel(118, 160) == Color_BG && pixel(118, 200) == Color_BG);
    assert(pixel(104, 179) == Color_EDGE && pixel(104, 219) == Color_EDGE);
    assert(pixel(104, 182) == Color_BG && pixel(104, 222) == Color_BG);
    if (!offline) {
        const uint16_t blue = 0x03BF;
        assert(pixel(21, 197) == (ble ? blue : Color_CARD)); /* Rounded blue backing */
        assert(pixel(20, 199) == (usb ? Color_ACCENT : blue)); /* USB arrow */
        assert(pixel(18, 201) == (ble ? 0xFFFF : Color_CARD)); /* White Bluetooth rune */
    }
    assert((count_color(Color_ACCENT, 194, 390, 218, 426) > 0) == offline); /* Settings chevron */
    const int label_x = offline ? 16 : 30;
    for (int glyph = 0; glyph < 4; ++glyph) {
        const int x = (label_x + 16 * glyph) * 2;
        assert(count_color(Color_ACCENT, x, 390, x + 32, 422) > 0);
    }
}

static void connection_case(bool snapshots)
{
    page_is(UI_PAGE_HOME);
    snapshot(snapshots, "home-link-offline.ppm");
    expect_home_transport(BUDDY_TRANSPORT_OFFLINE);
    connection_status.transport = BUDDY_TRANSPORT_USB;
    feed_wire("{\"t\":\"ds\",\"state\":\"idle\"}\n");
    advance(100);
    snapshot(snapshots, "home-link-usb.ppm");
    expect_home_transport(BUDDY_TRANSPORT_USB);
    tap(92, 203);
    page_is(UI_PAGE_HOME);
    connection_status.transport = BUDDY_TRANSPORT_BLE;
    advance(100);
    snapshot(snapshots, "home-link-ble.ppm");
    expect_home_transport(BUDDY_TRANSPORT_BLE);
    tap(92, 203);
    page_is(UI_PAGE_HOME);
    connection_status.transport = BUDDY_TRANSPORT_OFFLINE;
    advance(100);
    expect_home_transport(BUDDY_TRANSPORT_OFFLINE);
    tap(103, 203);
    page_is(UI_PAGE_SETTINGS);
    expect_text("连接");
    expect_text("数据通道");
    expect_text("未连接");
    assert(!contains_text(lv_screen_active(), "分辨率"));
    expect_text("BLE 未启用");
    assert(!scroll_arrow_row());
    tap(55, 211);
    tap(174, 211);
    assert(!connection_actions[BUDDY_CONNECTION_PAIR] && !connection_actions[BUDDY_CONNECTION_CLEAR_BONDS]);

    connection_status = (buddy_connection_status_t){.transport = BUDDY_TRANSPORT_USB, .ble_available = true,
                                                    .device_name = "Agent Desk ABCD"};
    advance(100);
    expect_text("USB");
    expect_text("Agent Desk ABCD");
    const unsigned arrow = scroll_arrow_row();
    advance(200);
    assert(arrow && scroll_arrow_row() && arrow != scroll_arrow_row());
    devices_scroll(219, 119);
    expect_text("配对清单");
    expect_text("配对记录不可用");
    assert(!scroll_arrow_row());

    connection_status.bonds_ready = true;
    connection_status.bond_count = 3;
    strcpy(connection_status.bond_addresses[0], "10:11:12:13:14:15");
    strcpy(connection_status.bond_addresses[1], "20:21:22:23:24:25");
    strcpy(connection_status.bond_addresses[2], "30:31:32:33:34:35");
    advance(100);
    assert(scroll_arrow_row());
    devices_scroll(219, 100);
    expect_text("3 / 3");
    expect_text("10:11:12:13:14:15");
    expect_text("20:21:22:23:24:25");
    expect_text("30:31:32:33:34:35");
    assert(!scroll_arrow_row());
    snapshot(snapshots, "connection-bonds.ppm");

    connection_status.bond_count = 1;
    advance(100);
    expect_text("1 / 3");
    expect_text("10:11:12:13:14:15");
    assert(!contains_text(lv_screen_active(), "20:21:22:23:24:25") && !scroll_arrow_row());
    devices_scroll(91, 218);
    assert(scroll_arrow_row());
    connection_status.transport = BUDDY_TRANSPORT_BLE;
    advance(100);
    expect_text("BLE");
    tap(55, 211);
    expect_text("正在处理");
    assert(connection_actions[BUDDY_CONNECTION_PAIR] == 1);
    tap(55, 211);
    assert(connection_actions[BUDDY_CONNECTION_PAIR] == 1);
    connection_status.pending = false;
    connection_status.pairing_seconds = 60;
    connection_status.pairing_pin = 427105;
    advance(100);
    expect_text("427105");
    expect_text("60 秒");
    tap(174, 211);
    assert(!connection_actions[BUDDY_CONNECTION_CLEAR_BONDS]);
    tap(55, 211);
    assert(connection_actions[BUDDY_CONNECTION_CANCEL_PAIR] == 1);
    connection_status.pending = false;
    connection_status.pairing_seconds = connection_status.pairing_pin = 0;
    advance(100);
    assert(!contains_text(lv_screen_active(), "427105"));
    tap(174, 211);
    expect_text("确认清除");
    assert(!connection_actions[BUDDY_CONNECTION_CLEAR_BONDS]);
    tap(55, 211);
    assert(!contains_text(lv_screen_active(), "确认清除"));

    tap(174, 211);
    tap(21, 18);
    page_is(UI_PAGE_HOME);
    tap(21, 18);
    page_is(UI_PAGE_SETTINGS);
    assert(!contains_text(lv_screen_active(), "确认清除"));
    tap(174, 211);
    expect_text("清除所有配对？");
    tap(174, 211);
    assert(connection_actions[BUDDY_CONNECTION_CLEAR_BONDS] == 1);
    connection_status.pending = false;
    connection_status.transport = BUDDY_TRANSPORT_OFFLINE;
    connection_status.result = BUDDY_CONNECTION_RESULT_OK;
    connection_status.bond_count = 0;
    advance(100);
    expect_text("未连接");
    expect_text("可配对新电脑");
    devices_scroll(219, 119);
    expect_text("0 / 3");
    expect_text("暂无配对");
    assert(!contains_text(lv_screen_active(), "10:11:12:13:14:15") && !scroll_arrow_row());
    puts("PASS: connection status, animated scroll hint, saved bonds, PIN, cancel and confirmed deletion");
}

static void audio_case(void)
{
    static const char approval[] = "{\"t\":\"ds.approval\"}\n";
    assert(!sound_requests[BUDDY_SOUND_TICK] && !sound_requests[BUDDY_SOUND_FINISHED]);
    tap(109, 223); /* Blank background. */
    assert(sound_requests[BUDDY_SOUND_TICK] == 0);
    tap(21, 18); /* Settings gear. */
    page_is(UI_PAGE_SETTINGS);
    assert(sound_requests[BUDDY_SOUND_TICK] == 1 && last_volume[BUDDY_SOUND_TICK] == 30);
    tap(181, 57); /* Volume tab. */
    expect_text("点击音");
    tap(181, 57); /* Already selected. */
    assert(sound_requests[BUDDY_SOUND_TICK] == 2);
    touch(true, 139, 146, 80);
    touch(true, 216, 146, 80);
    touch(false, 216, 146, 100);
    assert(sound_requests[BUDDY_SOUND_TICK] == 2 && saved.sound_volume[BUDDY_SOUND_FINISHED] == 100);

    feed_wire(approval);
    advance(100);
    assert(sound_requests[BUDDY_SOUND_APPROVAL] == 1 && last_volume[BUDDY_SOUND_APPROVAL] == 60);
    bridge_parser_feed(&replay_parser, (const uint8_t *)approval, sizeof(approval) - 1,
                       esp_timer_get_time() - 600000, parsed, NULL);
    advance(100);
    assert(sound_requests[BUDDY_SOUND_APPROVAL] == 1);
    ds("waiting", 10, 4); /* Initial sync or a plain question has no audio event. */
    advance(100);
    assert(sound_requests[BUDDY_SOUND_APPROVAL] == 1 && sound_requests[BUDDY_SOUND_FINISHED] == 0);
    ds("idle", 10, 5);
    advance(100);
    assert(sound_requests[BUDDY_SOUND_FINISHED] == 1 && last_volume[BUDDY_SOUND_FINISHED] == 100);
    ds("idle", 10, 5); /* Duplicate. */
    ds("waiting", 11, 20); /* Host restart, don't play its old counter. */
    advance(100);
    assert(sound_requests[BUDDY_SOUND_APPROVAL] == 1 && sound_requests[BUDDY_SOUND_FINISHED] == 1);

    tap(22, 109);
    tap(22, 146);
    tap(22, 183);
    for (unsigned i = 0; i < BUDDY_SOUND_COUNT; ++i) assert(saved.sound_volume[i] == 0);
    feed_wire(approval);
    ds("idle", 11, 21);
    advance(100);
    tap(21, 18);
    page_is(UI_PAGE_HOME);
    assert(sound_requests[BUDDY_SOUND_TICK] == 2 && sound_requests[BUDDY_SOUND_APPROVAL] == 1 &&
           sound_requests[BUDDY_SOUND_FINISHED] == 1);
    puts("PASS: click feedback, live approval only, completion edges, and independent mute/volume");
}

static void firmware_frame(const char *sha_start, const char *sha_end, const char *records)
{
    char wire[256];
    const int n = snprintf(wire, sizeof(wire),
        "{\"t\":\"fw.build\",\"id\":\"%s%054d%s\",\"flashes\":%s}\n", sha_start, 0, sha_end, records);
    assert(n > 0 && (size_t)n < sizeof(wire));
    feed_wire(wire);
    advance(100);
}

static void firmware_case(bool snapshots)
{
    const char *const records = "[[\"010203040506\",\"12-01 00:30\"],[\"aabbccddeeff\",\"11-30 21:08\"]]";
    const uint16_t home_top = pixel(223, 7);
    swipe_at(53, 160, 17);  /* Header ribbon takes priority. */
    swipe_at(145, 230, 70); /* PC carousel takes priority. */
    page_is(UI_PAGE_HOME);
    touch(true, 32, 77, 80);
    touch(true, 95, 77, 80);
    lv_obj_t *drawer = lv_obj_get_child(lv_screen_active(), UI_PAGE_FIRMWARE);
    assert(!lv_obj_is_hidden(drawer));
    assert(pixel(223, 7) == home_top);
    const unsigned drag_flushes = flushes;
    flush_rightmost = -1;
    touch(true, 112, 77, 80);
    assert(pixel(79, 200) == Color_EDGE && pixel(223, 7) == home_top);
    assert(flushes > drag_flushes && flush_rightmost < UI_PX(UI_FIRMWARE_WIDTH));
    touch(true, 32, 77, 80);
    touch(false, 32, 77, 300);
    page_is(UI_PAGE_HOME);
    touch(true, 27, 72, 80);
    touch(true, 155, 72, 80);
    touch(false, 155, 72, 70);
    assert(pixel(223, 7) == home_top); /* The opening snap is still undimmed. */
    advance(300);
    page_is(UI_PAGE_FIRMWARE);
    expect_text("本地固件");
    expect_text("线上固件");
    expect_text("实机版本");
    expect_text("线上最新版");
    expect_text("上次成功检查");
    expect_text("v0.2.0");
    expect_text("离线");
    assert(!contains_text(drawer, "电脑最近编译"));
    feed_wire("{\"t\":\"fw.release\",\"status\":\"checking\",\"version\":null,\"checked\":null}\n");
    advance(100);
    expect_text("检查中");
    feed_wire("{\"t\":\"fw.release\",\"status\":\"none\",\"version\":null,\"checked\":\"12-01 19:54\"}\n");
    advance(100);
    expect_text("暂无发布");
    feed_wire("{\"t\":\"fw.release\",\"status\":\"ok\",\"version\":\"v0.2.0\",\"checked\":\"12-01 19:55\"}\n");
    advance(100);
    expect_text("已是最新版");
    assert(pixel(14, 213) == 0x7F54);
    feed_wire("{\"t\":\"fw.release\",\"status\":\"ok\",\"version\":\"v0.1.9\",\"checked\":\"12-01 19:56\"}\n");
    advance(100);
    expect_text("高于线上");
    feed_wire("{\"t\":\"fw.release\",\"status\":\"ok\",\"version\":\"v0.10.0\",\"checked\":\"12-01 19:57\"}\n");
    advance(100);
    expect_text("有新版本");
    assert(pixel(14, 213) == 0xF524);
    snapshot(snapshots, "firmware-online-update.ppm");
    feed_wire("{\"t\":\"fw.release\",\"status\":\"error\",\"version\":\"v0.10.0\",\"checked\":\"12-01 19:57\"}\n");
    advance(100);
    expect_text("检查失败");
    expect_text("v0.10.0");
    expect_text("12-01 19:57");
    swipe_at(50, 132, 18); /* Dragging outward from the local tab must not select it. */
    expect_text("线上最新版");
    tap(50, 18);
    assert(!contains_text(drawer, "线上最新版"));
    expect_text("电脑最近编译");
    expect_text("实机当前运行");
    expect_text("最近烧录");
    expect_text("离线");
    expect_text("a31f90c2");
    assert(pixel(179, 200) == Color_EDGE && pixel(223, 7) != home_top);

    /* Two full hashes can differ even with the same visible prefix. */
    firmware_frame("a31f90c2", "02", records);
    expect_text("不一致");
    expect_text("11-30 21:08");
    assert(!contains_text(drawer, "12-01 00:30"));
    assert(pixel(14, 213) == 0xF524);
    firmware_frame("8b2de774", "01", records);
    expect_text("8b2de774");
    expect_text("不一致");
    snapshot(snapshots, "firmware-mismatch.ppm");
    firmware_frame("a31f90c2", "01", records);
    expect_text("一致");
    assert(pixel(14, 213) == 0x7F54);
    snapshot(snapshots, "firmware-match.ppm");

    feed_wire("{\"t\":\"fw.build\",\"id\":null,\"flashes\":[[\"010203040506\",\"12-01 00:30\"]]}\n");
    advance(100);
    expect_text("未记录");
    assert(!contains_text(drawer, "11-30 21:08"));
    assert(pixel(14, 213) == Color_MUTED);
    firmware_frame("a31f90c2", "01", records);
    advance((unsigned)(FW_BUILD_TTL_US / 1000));
    expect_text("离线");
    expect_text("11-30 21:08"); /* Last known, not marked current. */

    tap(204, 162);
    advance(300);
    page_is(UI_PAGE_HOME);
    assert(pixel(223, 7) == home_top);
    swipe_at(27, 155, 72);
    advance(300);
    page_is(UI_PAGE_FIRMWARE);
    expect_text("线上最新版"); /* Reopening resets selection to online. */
    expect_text("离线");
    expect_text("v0.10.0"); /* Last-known release remains visible. */
    tap(50, 18);
    expect_text("电脑最近编译");
    tap(128, 18);
    expect_text("线上最新版");
    touch(true, 136, 90, 80);
    touch(true, 112, 90, 80);
    assert(pixel(223, 7) == home_top); /* Closing drag immediately undims Home. */
    touch(false, 112, 90, 300);
    page_is(UI_PAGE_FIRMWARE);
    assert(pixel(223, 7) != home_top); /* A canceled close restores the shade. */
    swipe_at(136, 35, 90);
    advance(300);
    page_is(UI_PAGE_HOME);
    assert(pixel(223, 7) == home_top);
    swipe_at(105, 36, 79);
    page_is(UI_PAGE_DETAIL);
    swipe_at(105, 36, 79);
    page_is(UI_PAGE_DEVICES);
    puts("PASS: firmware drawer, full ID compare, per-board flash, freshness, and navigation priority");
}

int main(int argc, char **argv)
{
    const bool snapshots = argc == 2 && strcmp(argv[1], "--snapshots") == 0;
    const bool offline_snapshot = argc == 2 && strcmp(argv[1], "--offline-snapshot") == 0;
    const bool flip_snapshots = argc == 2 && strcmp(argv[1], "--flip-snapshots") == 0;
    const bool flip_test = flip_snapshots || (argc == 2 && strcmp(argv[1], "--flip-test") == 0);
    const bool toast_snapshot = argc == 2 && strcmp(argv[1], "--toast-snapshots") == 0;
    const bool usage_snapshots = argc == 2 && strcmp(argv[1], "--usage-snapshots") == 0;
    const bool usage_test = usage_snapshots || (argc == 2 && strcmp(argv[1], "--usage-test") == 0);
    rotation_test = argc == 2 && strcmp(argv[1], "--rotation-test") == 0;
    bridge_wake_test = argc == 2 && strcmp(argv[1], "--bridge-wake") == 0;
    cache_test = argc == 2 && strcmp(argv[1], "--offline-cache") == 0;
    const bool pc_snapshots = argc == 2 && strcmp(argv[1], "--pc-snapshots") == 0;
    const bool pc_test = pc_snapshots || (argc == 2 && strcmp(argv[1], "--pc-test") == 0);
    const bool headset_snapshots = argc == 2 && strcmp(argv[1], "--headset-snapshots") == 0;
    headset_test = headset_snapshots || (argc == 2 && strcmp(argv[1], "--headset-test") == 0);
    const bool git_snapshots = argc == 2 && strcmp(argv[1], "--git-snapshots") == 0;
    git_test = git_snapshots || (argc == 2 && strcmp(argv[1], "--git-test") == 0);
    const bool firmware_snapshots = argc == 2 && strcmp(argv[1], "--firmware-snapshots") == 0;
    const bool firmware_test = firmware_snapshots || (argc == 2 && strcmp(argv[1], "--firmware-test") == 0);
    const bool devices_snapshots = argc == 2 && strcmp(argv[1], "--devices-snapshots") == 0;
    const bool devices_test = devices_snapshots || (argc == 2 && strcmp(argv[1], "--devices-test") == 0);
    const bool cards_snapshots = argc == 2 && strcmp(argv[1], "--cards-snapshots") == 0;
    const bool cards_test = cards_snapshots || (argc == 2 && strcmp(argv[1], "--cards-test") == 0);
    const bool stack_snapshots = argc == 2 && strcmp(argv[1], "--stack-snapshots") == 0;
    const bool stack_test = stack_snapshots || (argc == 2 && strcmp(argv[1], "--stack-test") == 0);
    const bool wooden_fish_test = argc == 2 && strcmp(argv[1], "--wooden-fish-test") == 0;
    const bool air_snapshots = argc == 2 && strcmp(argv[1], "--aqi-snapshots") == 0;
    const bool air_test = air_snapshots || (argc == 2 && strcmp(argv[1], "--aqi-test") == 0);
    const bool connection_snapshots = argc == 2 && strcmp(argv[1], "--connection-snapshots") == 0;
    const bool connection_test = connection_snapshots || (argc == 2 && strcmp(argv[1], "--connection-test") == 0);
    const bool bubble_test = argc == 2 && strcmp(argv[1], "--bubble-test") == 0;
    const bool audio_test = argc == 2 && strcmp(argv[1], "--audio-test") == 0;
    live_replay = cache_test || bridge_wake_test || usage_test || toast_snapshot || pc_test || headset_test || git_test ||
                  devices_test || cards_test || stack_test || wooden_fish_test || air_test || connection_test ||
                  bubble_test || audio_test || firmware_test ||
                  (argc == 2 && strcmp(argv[1], "--usb-replay") == 0);
    if (cache_test) {
        dsh_model_t model;
        dsh_model_init(&model);
        const ds_input_t last = {
            .kind = DS_FRAME_STATE, .state = DS_WORKING, .phase = DS_PHASE_WORKING, .label = "运行测试",
            .has_host_time = true, .now_s = INT64_C(1795268700) + 8095, .tz_offset_s = 28800,
            .metrics = {.has_tokens = true, .tokens = 1862754, .currency = 1, .balance_minor = 12680},
        };
        assert(dsh_model_ingest(&model, &last).accepted);
        dsh_model_export_cache(&model, &simulated_cache);
    }
    lv_init();
    buddy_board_t board = {.display = lv_display_create(SIDE, SIDE), .touch = lv_indev_create()};
    lv_display_set_color_format(board.display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(board.display, stripe, NULL, sizeof(stripe), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(board.display, flush);
    lv_indev_set_type(board.touch, LV_INDEV_TYPE_POINTER);
    lv_indev_set_display(board.touch, board.display);
    lv_indev_set_read_cb(board.touch, read_touch);
    if (live_replay) bridge_parser_init(&replay_parser);
    if (offline_snapshot) power = buddy_power_decode(0x28, 0x20, 78);
    const unsigned boot_brightness = brightness, boot_flushes = flushes;
    buddy_ui_start(&board, live_replay || offline_snapshot ? replay_poll : NULL);
    assert(brightness == boot_brightness && flushes == boot_flushes);
    advance(100);
    assert(flushes > boot_flushes && brightness == buddy_device_prefs().active_light);
    if (audio_test) {
        audio_case();
        return 0;
    }
    if (connection_test) {
        connection_case(connection_snapshots);
        return 0;
    }
    if (cache_test) {
        test_offline_cache();
        return 0;
    }
    if (rotation_test) {
        test_rotation(&board);
        return 0;
    }
    if (offline_snapshot) {
        advance(550);
        expect_text("未连接");
        assert(!contains_text(lv_screen_active(), "等待桥接连接"));
        snapshot(true, "home-offline-charging.ppm");
        return 0;
    }
    if (git_test) {
        git_case(git_snapshots);
        return 0;
    }
    if (firmware_test) {
        firmware_case(firmware_snapshots);
        return 0;
    }
    if (headset_test) {
        headset_case(headset_snapshots);
        return 0;
    }
    if (devices_test) {
        devices_case(devices_snapshots);
        return 0;
    }
    if (air_test) {
        air_quality_case(air_snapshots);
        return 0;
    }
    if (cards_test) {
        cards_case(cards_snapshots);
        return 0;
    }
    if (stack_test) {
        stack_case(stack_snapshots);
        return 0;
    }
    if (wooden_fish_test) {
        wooden_fish_case();
        return 0;
    }
    if (bubble_test) {
        bubble_case();
        return 0;
    }
    if (pc_test) {
        pc_case(pc_snapshots);
        return 0;
    }
    if (usage_test) {
        power = buddy_power_decode(0x28, 0x20, 78);
        feed_wire("{\"t\":\"ping\",\"now\":1795268700,\"tz\":28800}\n");
        feed_wire("{\"t\":\"ds\",\"state\":\"working\",\"bi\":19,\"dn\":8,\"ld\":1795268680,\"label\":\"运行测试\",\"tok\":1862754,\"bm\":12680,\"bc\":1,\"th\":[720000,1440000,0,3030000,1240000,2550000,1862754],\"bh\":[13000,13000,12920,12845,12845,12798,12760,12760,12720,12700,12700,12680]}\n");
        advance(100);
        expect_text("工作中");
        assert(ui_home_animation() == WHALE_ANIM_TYPING);
        snapshot(usage_snapshots, "home-working.ppm");
        touch(true, 90, 100, 60);
        touch(true, 60, 100, 40);
        touch(true, 25, 100, 60);
        touch(false, 25, 100, 80);
        page_is(UI_PAGE_DETAIL);
        expect_text("1.9M");
        expect_text("¥126.80");
        expect_text("近 7 日");
        assert(pixel(20, 122) == 0x943F); /* First balance sample at the top. */
        assert(pixel(164, 202) == 0x83FF); /* Known zero tick. */
        assert(pixel(164, 201) == Color_CARD);
        assert(pixel(140, 201) == 0x83FF); /* First day. */
        assert(pixel(212, 201) == Color_ACCENT); /* Today. */
        snapshot(usage_snapshots, "detail-usage-sample.ppm");
        for (unsigned i = 0; i < 3; ++i) {
            advance(6000);
            feed_wire("{\"t\":\"ping\"}\n");
            advance(100);
        }
        expect_text("状态已过期");
        expect_text("上次状态：工作中");
        expect_text("¥126.80");
        advance(10000);
        expect_text("桥接离线");
        expect_text("上次状态：工作中");
        expect_text("11-21 21:45 同步");
        expect_text("最近任务");
        expect_text("运行测试");
        expect_text("¥126.80");
        expect_text("1.9M");
        assert(pixel(20, 122) == 0x943F && pixel(212, 201) == Color_ACCENT);
        snapshot(usage_snapshots, "detail-usage-offline.ppm");
        feed_wire("{\"t\":\"ping\"}\n");
        advance(100);
        expect_text("等待同步");
        expect_text("上次状态：工作中");
        expect_text("¥126.80");
        ds("idle", 19, 8);
        advance(100);
        assert(!contains_text(lv_screen_active(), "¥126.80"));
        assert(pixel(140, 201) == Color_CARD);
        assert(pixel(20, 122) == Color_CARD);
        snapshot(usage_snapshots, "detail-usage-unavailable.ppm");
        return 0;
    }
    if (live_replay) {
        assert(brightness == 70);
        if (bridge_wake_test) bridge_wake_case();
        else replay_case(toast_snapshot);
        return 0;
    }
    if (flip_test) {
        flip_case(flip_snapshots);
        return 0;
    }
    page_is(UI_PAGE_HOME);
    expect_nav_icon(true);
    expect_badge(0xA8A8B8, 0);
    expect_whale_raster();
    /* Verify that Chinese status glyphs actually reached the RGB565 surface. */
    unsigned status_ink = 0;
    for (int y = 155; y < 171; ++y) {
        for (int x = 29; x < 77; ++x) status_ink += pixel(x, y) == rgb(0x9999AA);
    }
    assert(status_ink > 30);
    assert(!contains_text(lv_screen_active(), "等待桥接连接"));
    assert(!contains_text(lv_screen_active(), "已连接，等待状态"));
    tap(170, 62);
    page_is(UI_PAGE_HOME);
    if (snapshots) {
        power = buddy_power_decode(0x28, 0x20, 78);
        advance(650);
        snapshot(true, "home-charging.ppm");
        power = buddy_power_decode(0x08, 0, 78);
        advance(100);
        snapshot(true, "home-discharging.ppm");
        power = (buddy_power_t){.percent = -1};
        advance(100);
    }
    const unsigned quiet = flushes;
    advance(300);
    assert(quiet == flushes);
    tap(120, 90);
    page_is(UI_PAGE_HOME);
    tap(108, 24);
    page_is(UI_PAGE_DETAIL);
    tap(65, 23);
    page_is(UI_PAGE_HOME);
    tap(62, 164);
    page_is(UI_PAGE_DETAIL);
    touch(true, 194, 169, 1200);
    page_is(UI_PAGE_HOME);
    touch(false, 194, 169, 80);
    page_is(UI_PAGE_HOME);

    /* Enter detail while active; wait-border toggles and the toast paints. */
    touch(true, 200, 167, 60);
    touch(true, 170, 167, 40);
    touch(true, 135, 167, 60);
    touch(false, 135, 167, 80);
    page_is(UI_PAGE_DETAIL);
    touch(true, 40, 167, 60);
    touch(true, 70, 167, 40);
    touch(true, 105, 167, 60);
    touch(false, 105, 167, 80);
    page_is(UI_PAGE_HOME);
    advance(4050 - now_ms);
    if (snapshots) { power = buddy_power_decode(0x28, 0x20, 78); advance(100); }
    snapshot(snapshots, "home.ppm");
    tap(108, 24);
    page_is(UI_PAGE_DETAIL);
    advance(6250 - now_ms);
    const uint16_t first_border = pixel(8, 60);
    assert(first_border == rgb(0xF5A524) || first_border == rgb(0x735D43));
    assert(pixel(9, 220) == rgb(0x1A1A22));
    snapshot(snapshots, "detail.ppm");
    advance(400);
    assert(pixel(8, 60) != first_border);
    advance(9100 - now_ms);
    assert(pixel(9, 220) != rgb(0x1A1A22));
    advance(9400 - now_ms);
    page_is(UI_PAGE_STANDBY);
    assert(brightness == 20 && display_on);
    snapshot(snapshots, "standby.ppm");
    touch(true, 120, 90, 100);
    page_is(UI_PAGE_HOME);
    assert(brightness == 100 && display_on && on_calls == 0);
    touch(false, 120, 90, 100);
    page_is(UI_PAGE_HOME);
    tap(120, 90);
    page_is(UI_PAGE_HOME);
    tap(62, 164);
    page_is(UI_PAGE_DETAIL);
    advance(15500);
    page_is(UI_PAGE_OFF);
    assert(!display_on && brightness == 0 && off_calls == 1);
    touch(true, 62, 206, 300);
    page_is(UI_PAGE_HOME);
    assert(display_on && brightness == 100 && on_calls == 1);
    assert(pixel(9, 220) != rgb(0x1A1A22));
    touch(false, 62, 206, 100);
    page_is(UI_PAGE_HOME);
    tap(62, 164);
    page_is(UI_PAGE_DETAIL);
    expect_nav_icon(false);
    tap(21, 18);
    page_is(UI_PAGE_HOME);
    expect_nav_icon(true);
    tap(21, 18);
    page_is(UI_PAGE_SETTINGS);
    expect_nav_icon(false);
    const unsigned first_settings_arrow = scroll_arrow_row();
    advance(200);
    assert(first_settings_arrow && scroll_arrow_row() && scroll_arrow_row() != first_settings_arrow);
    snapshot(snapshots, "settings-top.ppm");
    expect_text("屏幕亮度");
    expect_text("100%");
    assert(!contains_text(lv_screen_active(), "恢复默认"));
    touch(true, 217, 109, 80);
    assert(brightness == 100 && saves == 0);
    touch(true, 130, 109, 80);
    assert(brightness == 60 && saves == 0);
    touch(true, 174, 109, 80);
    assert(brightness == 80 && saves == 0);
    snapshot(snapshots, "settings-active-80.ppm");
    touch(true, 130, 109, 80);
    assert(brightness == 60 && saves == 0);
    snapshot(snapshots, "settings-active-60.ppm");
    touch(false, 130, 109, 100);
    expect_text("60%");
    assert(saves == 1 && saved.active_light == 60 && saved.standby_light == 20 && brightness == 60);
    touch(true, 71, 146, 80);
    touch(true, 120, 146, 80);
    assert(brightness == 30 && saves == 1);
    snapshot(snapshots, "settings-standby-30.ppm");
    touch(false, 120, 146, 100);
    expect_text("30%");
    assert(saves == 2 && saved.standby_light == 30 && brightness == 60);
    tap(71, 183);
    expect_text("30 秒");
    assert(saves == 3 && saved.idle_seconds == 30);
    tap(71, 220);
    expect_text("1 分钟");
    assert(saves == 4 && saved.off_seconds == 60);
    /* Swipe straight up from the last slider, then return from the bottom. */
    touch(true, 71, 220, 80);
    touch(true, 71, 188, 70);
    touch(true, 71, 151, 70);
    touch(false, 71, 151, 250);
    page_is(UI_PAGE_SETTINGS);
    expect_text("屏幕方向");
    assert(brightness == 60 && saves == 4);
    scroll_settings(true);
    expect_text("恢复默认");
    assert(!scroll_arrow_row());
    snapshot(snapshots, "settings-bottom.ppm");
    scroll_settings(false);
    assert(scroll_arrow_row());
    expect_text("屏幕亮度");
    assert(!contains_text(lv_screen_active(), "恢复默认") && saves == 4);

    advance(30500);
    page_is(UI_PAGE_STANDBY);
    assert(brightness == 30 && display_on);
    tap(120, 90);
    page_is(UI_PAGE_HOME);
    assert(brightness == 60);
    advance(90500);
    page_is(UI_PAGE_OFF);
    assert(!display_on && brightness == 0);
    tap(120, 90);
    page_is(UI_PAGE_HOME);
    assert(display_on && brightness == 60);
    tap(21, 18);
    page_is(UI_PAGE_SETTINGS);
    touch(true, 180, 109, 80);
    touch(true, 162, 83, 70);
    touch(true, 150, 62, 70);
    touch(false, 150, 62, 250);
    expect_text("恢复默认");
    assert(brightness == 60 && saves == 4);
    tap(114, 215);
    assert(saves == 5 && saved.active_light == 100 && saved.standby_light == 20 && brightness == 100);
    assert(saved.idle_seconds == 5 && saved.off_seconds == 10);
    tap(111, 57);
    assert(!scroll_arrow_row());
    expect_text("数据通道");
    expect_text("演示模式");
    expect_text("需在真机上操作");
    assert(!contains_text(lv_screen_active(), "2.16 AMOLED"));
    tap(181, 57);
    expect_text("待确认");
    expect_text("本轮结束");
    expect_text("点击音");
    expect_text("60%");
    expect_text("30%");
    expect_text("0% 静音");
    assert(!scroll_arrow_row());
    snapshot(snapshots, "settings-volume.ppm");
    tap(22, 109);
    assert(saves == 6 && saved.sound_volume[BUDDY_SOUND_APPROVAL] == 0 &&
           saved.sound_volume[BUDDY_SOUND_FINISHED] == 60 && saved.sound_volume[BUDDY_SOUND_TICK] == 30);
    expect_text("0%");
    touch(true, 139, 146, 80);
    touch(true, 216, 146, 80);
    expect_text("100%");
    assert(saves == 6);
    touch(false, 216, 146, 100);
    assert(saves == 7 && saved.sound_volume[BUDDY_SOUND_APPROVAL] == 0 &&
           saved.sound_volume[BUDDY_SOUND_FINISHED] == 100 && saved.sound_volume[BUDDY_SOUND_TICK] == 30);
    tap(120, 183);
    expect_text("50%");
    assert(saves == 8 && saved.sound_volume[BUDDY_SOUND_APPROVAL] == 0 &&
           saved.sound_volume[BUDDY_SOUND_FINISHED] == 100 && saved.sound_volume[BUDDY_SOUND_TICK] == 50);
    tap(120, 183);
    assert(saves == 8);
    tap(41, 57);
    tap(114, 215); /* Display's reset does not change audio preferences. */
    assert(saves == 9 && saved.sound_volume[BUDDY_SOUND_APPROVAL] == 0 &&
           saved.sound_volume[BUDDY_SOUND_FINISHED] == 100 && saved.sound_volume[BUDDY_SOUND_TICK] == 50);
    swipe_at(218, 64, 57);
    advance(350);
    tap(197, 57);
    advance(350);
    page_is(UI_PAGE_SETTINGS);
    expect_text("设置");
    expect_text("外部供电");
    assert(!contains_text(lv_screen_active(), "GPU 温度"));
    power = (buddy_power_t){.percent = -1};
    advance(100);
    expect_text("电量读取失败");
    power = buddy_power_decode(0x20, 0, 78);
    advance(100);
    expect_text("未接电池");
    expect_text("USB 已连接");
    assert(power.percent == -1);
    power = buddy_power_decode(0x28, 0x28, 255);
    advance(100);
    assert(power.present && power.charging && !power.usb && power.percent == -1);
    power = buddy_power_decode(0x08, 0x40, 0);
    advance(100);
    expect_text("0%");
    expect_text("未连接");
    power = buddy_power_decode(0x08, 0x40, 45);
    advance(100);
    assert(pixel(82, 126) == rgb(0xF2BF54));
    snapshot(snapshots, "charge-00.ppm");
    power = buddy_power_decode(0x28, 0x20, 45);
    for (unsigned i = 1; i <= 13; ++i) {
        advance(50);
        if (i == 6) {
            assert(pixel(130, 126) == rgb(0x78DFA0));
            assert(pixel(100, 126) == Color_CARD);
            assert(pixel(82, 126) == rgb(0xF2BF54));
        }
        char name[20];
        snprintf(name, sizeof(name), "charge-%02u.ppm", i);
        snapshot(snapshots, name);
    }
    expect_text("45%");
    expect_text("充电中");
    assert(pixel(82, 126) == rgb(0x78DFA0));
    assert(pixel(112, 128) == rgb(0x16161C)); /* Middle of dark charging bolt */
    power = buddy_power_decode(0x28, 0x20, 78);
    advance(100);
    assert(pixel(112, 128) == rgb(0x16161C)); /* Gauge updates do not restart the wipe. */
    snapshot(snapshots, "power.ppm");
    swipe_at(60, 216, 57);
    advance(350);
    tap(111, 57);
    page_is(UI_PAGE_SETTINGS);
    expect_text("数据通道");
    expect_text("演示模式");
    expect_nav_icon(false);
    assert(pixel(189, 18) == rgb(0x78DFA0)); /* Normal separator is filled */
    assert(pixel(193, 18) == rgb(0x16161C)); /* Charging lightning */
    tap(193, 18);
    page_is(UI_PAGE_SETTINGS);
    expect_text("外部供电");
    tap(21, 18);
    page_is(UI_PAGE_HOME);
    expect_nav_icon(true);
    expect_text("78%");
    const struct { int pct; unsigned color, filled; } levels[] = {
        {0, 0xFF6767, 0}, {19, 0xFF6767, 1}, {20, 0xF2BF54, 1},
        {45, 0xF2BF54, 2}, {59, 0xF2BF54, 3}, {60, 0x78DFA0, 3}, {100, 0x78DFA0, 4},
    };
    for (unsigned i = 0; i < sizeof(levels) / sizeof(*levels); ++i) {
        power = buddy_power_decode(0x08, 0, levels[i].pct);
        advance(100);
        expect_badge(levels[i].color, levels[i].filled);
    }
    expect_text("100%");
    power = buddy_power_decode(0x28, 0x20, 100); /* USB attached, PMIC charging */
    advance(650);
    expect_text("100%");
    assert(pixel(189, 18) == rgb(0x78DFA0));
    assert(pixel(193, 18) == rgb(0x16161C));
    power = buddy_power_decode(0x28, 0x80, 100); /* USB still attached, charge done */
    assert(power.usb && !power.charging);
    advance(100);
    expect_badge(0x78DFA0, 4);
    expect_text("100%");
    tap(108, 24);
    page_is(UI_PAGE_DETAIL);
    tap(212, 24); /* Shortcut from DSH Detail. */
    page_is(UI_PAGE_SETTINGS);
    expect_text("已接电池");
    expect_text("USB 已连接");
    tap(21, 18);
    page_is(UI_PAGE_HOME);
    buddy_prefs_t invalid = buddy_prefs_default();
    invalid.active_light = 0;
    assert(!buddy_prefs_valid(invalid));
    invalid.active_light = 55;
    assert(!buddy_prefs_valid(invalid));
    puts("PASS: RGB565/Chinese glyphs, navigation, toast, wake, settings and power states");
    return 0;
}
