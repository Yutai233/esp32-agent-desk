#pragma once
#include <stdio.h>
#define ESP_LOGE(tag, ...) do { (void)(tag); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } while (0)
#define ESP_LOGW(tag, ...) ESP_LOGE(tag, __VA_ARGS__)
#define ESP_LOGI(tag, ...) do { (void)(tag); fprintf(stdout, __VA_ARGS__); fputc('\n', stdout); } while (0)
static inline const char *esp_err_to_name(int error) { (void)error; return "host error"; }
