#pragma once

#include <stdint.h>

typedef int esp_err_t;
typedef unsigned int nvs_handle_t;
typedef enum { NVS_READWRITE = 1 } nvs_open_mode_t;
enum { ESP_OK = 0, ESP_ERR_NVS_NOT_FOUND = 1 };

esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *out);
esp_err_t nvs_get_u64(nvs_handle_t handle, const char *key, uint64_t *value);
esp_err_t nvs_get_u32(nvs_handle_t handle, const char *key, uint32_t *value);
esp_err_t nvs_set_u64(nvs_handle_t handle, const char *key, uint64_t value);
esp_err_t nvs_commit(nvs_handle_t handle);
