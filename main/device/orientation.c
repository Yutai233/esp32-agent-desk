/*
 * Orientation filtering and stability thresholds adapted from CodexMeter:
 * https://github.com/waveshareteam/codex-meter/tree/7c6db73b923ce842ca4746ca735220ed9794d5e7/firmware/main
 * Copyright (c) 2026 CodexMeter contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#include "orientation.h"

#include <stddef.h>

#define ORIENTATION_GRAVITY_MIN_MG 650
#define ORIENTATION_GRAVITY_MAX_MG 1350
#define ORIENTATION_IN_PLANE_MIN_MG 650
#define ORIENTATION_DOMINANCE_MARGIN_MG 120
#define ORIENTATION_STABLE_MS 600u
#define ORIENTATION_MAX_SAMPLE_GAP_MS (3u * BUDDY_ORIENTATION_POLL_MS)
#define ORIENTATION_DIAGONAL_GRACE_MS 150u
#define ORIENTATION_MIN_SAMPLES 6u

typedef enum {
    ORIENTATION_UNCERTAIN,
    ORIENTATION_DIAGONAL,
    ORIENTATION_CARDINAL,
} orientation_class_t;

void buddy_orientation_policy_reset(buddy_orientation_policy_t *policy)
{
    *policy = (buddy_orientation_policy_t){0};
}

static bool gravity_magnitude(int32_t x, int32_t y, int32_t z)
{
    if (x < -ORIENTATION_GRAVITY_MAX_MG || x > ORIENTATION_GRAVITY_MAX_MG ||
        y < -ORIENTATION_GRAVITY_MAX_MG || y > ORIENTATION_GRAVITY_MAX_MG ||
        z < -ORIENTATION_GRAVITY_MAX_MG || z > ORIENTATION_GRAVITY_MAX_MG) {
        return false;
    }
    const int32_t magnitude_squared = x * x + y * y + z * z;
    return magnitude_squared >= ORIENTATION_GRAVITY_MIN_MG * ORIENTATION_GRAVITY_MIN_MG &&
           magnitude_squared <= ORIENTATION_GRAVITY_MAX_MG * ORIENTATION_GRAVITY_MAX_MG;
}

static orientation_class_t classify(int32_t x, int32_t y, uint16_t *degrees)
{
    const int32_t abs_x = x < 0 ? -x : x;
    const int32_t abs_y = y < 0 ? -y : y;
    const bool x_dominant = abs_x > abs_y;
    const int32_t dominant = x_dominant ? abs_x : abs_y;
    const int32_t secondary = x_dominant ? abs_y : abs_x;
    if (dominant < ORIENTATION_IN_PLANE_MIN_MG) return ORIENTATION_UNCERTAIN;
    if (dominant - secondary < ORIENTATION_DOMINANCE_MARGIN_MG) return ORIENTATION_DIAGONAL;

    /* CodexMeter's QMI-to-panel adjustment is +90 degrees. Buddy's unchanged
     * panel baseline (MADCTL A0) is CodexMeter's 90, so the adjustments cancel. */
    *degrees = x_dominant ? (x < 0 ? 90 : 270) : (y < 0 ? 180 : 0);
    return ORIENTATION_CARDINAL;
}

bool buddy_orientation_policy_sample(buddy_orientation_policy_t *policy,
                                     int32_t x_mg, int32_t y_mg, int32_t z_mg,
                                     uint32_t now_ms, uint16_t *degrees)
{
    if (!gravity_magnitude(x_mg, y_mg, z_mg)) {
        buddy_orientation_policy_reset(policy);
        return false;
    }
    if (policy->filter_valid) {
        const uint32_t gap_ms = now_ms - policy->last_sample_ms;
        if (gap_ms == 0) return false;
        if (gap_ms > ORIENTATION_MAX_SAMPLE_GAP_MS) buddy_orientation_policy_reset(policy);
    }
    if (policy->filter_valid) {
        policy->filtered_x_mg = (3 * policy->filtered_x_mg + x_mg) / 4;
        policy->filtered_y_mg = (3 * policy->filtered_y_mg + y_mg) / 4;
    } else {
        policy->filtered_x_mg = x_mg;
        policy->filtered_y_mg = y_mg;
        policy->filter_valid = true;
    }
    policy->last_sample_ms = now_ms;

    /* Require real-time support, not just a filter still tracking old gravity
     * when the UI finally becomes able to apply a deferred direction. */
    uint16_t raw_degrees = 0;
    const orientation_class_t raw = classify(x_mg, y_mg, &raw_degrees);
    if (raw == ORIENTATION_DIAGONAL) {
        if (now_ms - policy->last_supported_ms > ORIENTATION_DIAGONAL_GRACE_MS) {
            policy->candidate_samples = 0;
        }
        return false;
    }
    uint16_t filtered_degrees = 0;
    if (raw != ORIENTATION_CARDINAL ||
        classify(policy->filtered_x_mg, policy->filtered_y_mg, &filtered_degrees) != ORIENTATION_CARDINAL ||
        raw_degrees != filtered_degrees) {
        policy->candidate_samples = 0;
        return false;
    }
    if (!policy->candidate_samples || policy->candidate_degrees != raw_degrees ||
        now_ms - policy->last_supported_ms > ORIENTATION_DIAGONAL_GRACE_MS) {
        policy->candidate_degrees = raw_degrees;
        policy->candidate_since_ms = now_ms;
        policy->candidate_samples = 0;
    }
    policy->last_supported_ms = now_ms;
    if (policy->candidate_samples < ORIENTATION_MIN_SAMPLES) {
        ++policy->candidate_samples;
    }
    if (policy->candidate_samples < ORIENTATION_MIN_SAMPLES ||
        now_ms - policy->candidate_since_ms < ORIENTATION_STABLE_MS) return false;

    *degrees = raw_degrees;
    return true;
}

#ifdef ESP_PLATFORM

#include "bsp/esp-bsp.h"
#include "driver/i2c_master.h"
#include "esp_log.h"

/* QMI8658C register map; see https://www.waveshare.net/w/upload/5/5f/QMI8658C.pdf. */
#define QMI8658_ADDRESS_HIGH 0x6b
#define QMI8658_ADDRESS_LOW 0x6a
#define QMI8658_WHO_AM_I 0x00
#define QMI8658_DEVICE_ID 0x05
#define QMI8658_CTRL1 0x02
#define QMI8658_CTRL2 0x03
#define QMI8658_CTRL5 0x06
#define QMI8658_CTRL7 0x08
#define QMI8658_STATUS0 0x2e
#define QMI8658_AX_L 0x35
/* CTRL1.ADDR_AI (bit 6) enables burst reads; CTRL1.BE (bit 5) stays clear. */
#define QMI8658_CTRL1_LITTLE_ENDIAN_AUTOINC 0x40
#define QMI8658_CTRL2_2G_31_25HZ 0x08
#define QMI8658_CTRL5_ACCEL_LPF_MODE3 0x07
#define QMI8658_ACCEL_ENABLE 0x01
#define QMI8658_ACCEL_DATA_READY 0x01
#define QMI8658_2G_LSB_PER_G 16384
#define QMI8658_IO_TIMEOUT_MS 30
#define QMI8658_RETRY_MS 1000u
#define QMI8658_NO_DATA_MS 1000u
#define QMI8658_READ_RESTART_COUNT 3u

static const char *const TAG = "buddy_orientation";
static i2c_master_dev_handle_t imu;
static buddy_orientation_policy_t orientation_policy;
static bool auto_enabled;
static bool accel_running;
static bool setup_warned;
static bool waiting_to_retry;
static uint32_t retry_since_ms;
static uint32_t last_fresh_ms;
static uint8_t read_errors;

static esp_err_t register_write(uint8_t reg, uint8_t value)
{
    const uint8_t data[] = {reg, value};
    return i2c_master_transmit(imu, data, sizeof(data), QMI8658_IO_TIMEOUT_MS);
}

static esp_err_t register_read(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *out, size_t len)
{
    return i2c_master_transmit_receive(dev, &reg, 1, out, len, QMI8658_IO_TIMEOUT_MS);
}

static esp_err_t find_sensor(void)
{
    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    if (!bus) return ESP_ERR_INVALID_STATE;

    const uint8_t addresses[] = {QMI8658_ADDRESS_HIGH, QMI8658_ADDRESS_LOW};
    esp_err_t last_result = ESP_ERR_NOT_FOUND;
    for (size_t i = 0; i < sizeof(addresses); ++i) {
        const uint8_t address = addresses[i];
        esp_err_t result = i2c_master_probe(bus, address, QMI8658_IO_TIMEOUT_MS);
        if (result != ESP_OK) {
            if (result != ESP_ERR_NOT_FOUND) last_result = result;
            continue;
        }
        const i2c_device_config_t config = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = address,
            .scl_speed_hz = 400000,
        };
        i2c_master_dev_handle_t candidate;
        result = i2c_master_bus_add_device(bus, &config, &candidate);
        if (result == ESP_OK) {
            uint8_t id = 0;
            result = register_read(candidate, QMI8658_WHO_AM_I, &id, sizeof(id));
            if (result == ESP_OK && id == QMI8658_DEVICE_ID) {
                imu = candidate;
                ESP_LOGI(TAG, "QMI8658 found at 0x%02x", (unsigned)address);
                return ESP_OK;
            }
            i2c_master_bus_rm_device(candidate);
            if (result == ESP_OK) result = ESP_ERR_INVALID_RESPONSE;
        }
        last_result = result;
    }
    return last_result;
}

static void warn_setup(esp_err_t result)
{
    if (!setup_warned) {
        ESP_LOGW(TAG, "QMI8658 setup failed: %s", esp_err_to_name(result));
        setup_warned = true;
    }
}

void buddy_orientation_set_enabled(bool enabled)
{
    if (auto_enabled == enabled) return;
    auto_enabled = enabled;
    buddy_orientation_policy_reset(&orientation_policy);
    waiting_to_retry = false;
    accel_running = false;
    read_errors = 0;
    if (!enabled && imu) {
        const esp_err_t result = register_write(QMI8658_CTRL7, 0);
        if (result != ESP_OK) {
            ESP_LOGW(TAG, "QMI8658 power-down failed; polling stopped: %s", esp_err_to_name(result));
        }
    }
}

static esp_err_t start_accel(void)
{
    esp_err_t result = imu ? ESP_OK : find_sensor();
    if (result == ESP_OK) result = register_write(QMI8658_CTRL7, 0);
    if (result == ESP_OK) result = register_write(QMI8658_CTRL1, QMI8658_CTRL1_LITTLE_ENDIAN_AUTOINC);
    if (result == ESP_OK) result = register_write(QMI8658_CTRL2, QMI8658_CTRL2_2G_31_25HZ);
    if (result == ESP_OK) result = register_write(QMI8658_CTRL5, QMI8658_CTRL5_ACCEL_LPF_MODE3);
    if (result == ESP_OK) result = register_write(QMI8658_CTRL7, QMI8658_ACCEL_ENABLE);
    return result;
}

static void schedule_retry(uint32_t now_ms)
{
    accel_running = false;
    waiting_to_retry = true;
    retry_since_ms = now_ms;
    buddy_orientation_policy_reset(&orientation_policy);
}

static int32_t decode_mg(const uint8_t bytes[2])
{
    const uint16_t raw = bytes[0] | (uint16_t)bytes[1] << 8;
    const int32_t signed_raw = raw & 0x8000 ? (int32_t)raw - 65536 : raw;
    return signed_raw * 1000 / QMI8658_2G_LSB_PER_G;
}

bool buddy_orientation_poll(uint32_t now_ms, uint16_t *stable_degrees)
{
    if (!auto_enabled || !stable_degrees) return false;
    if (!accel_running) {
        if (waiting_to_retry && now_ms - retry_since_ms < QMI8658_RETRY_MS) return false;
        const esp_err_t result = start_accel();
        if (result != ESP_OK) {
            warn_setup(result);
            schedule_retry(now_ms);
        } else {
            accel_running = true;
            waiting_to_retry = false;
            setup_warned = false;
            last_fresh_ms = now_ms;
            read_errors = 0;
        }
        return false;
    }

    /* Asynchronous mode: STATUS0.aDA is a freshness flag, not a latch.
     * Read all three axes in one burst and require stability across polls. */
    uint8_t status = 0;
    uint8_t data[6];
    esp_err_t result = register_read(imu, QMI8658_STATUS0, &status, sizeof(status));
    if (result == ESP_OK && (status & QMI8658_ACCEL_DATA_READY)) {
        result = register_read(imu, QMI8658_AX_L, data, sizeof(data));
        if (result == ESP_OK) {
            last_fresh_ms = now_ms;
            read_errors = 0;
            return buddy_orientation_policy_sample(&orientation_policy, decode_mg(&data[0]),
                                                   decode_mg(&data[2]), decode_mg(&data[4]),
                                                   now_ms, stable_degrees);
        }
    }
    if (result != ESP_OK) {
        buddy_orientation_policy_reset(&orientation_policy);
        if (++read_errors == 1) {
            ESP_LOGW(TAG, "QMI8658 sampling failed: %s", esp_err_to_name(result));
        }
        if (read_errors >= QMI8658_READ_RESTART_COUNT) schedule_retry(now_ms);
    } else if (now_ms - last_fresh_ms >= QMI8658_NO_DATA_MS) {
        ESP_LOGW(TAG, "QMI8658 has no fresh samples; reinitializing");
        schedule_retry(now_ms);
    }
    return false;
}

#endif
