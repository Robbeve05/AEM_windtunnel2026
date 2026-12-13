#pragma once
/* Host-only subset of the ESP-IDF NVS API used by FanCalibration.c. */
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#define NVS_READONLY 0
#define NVS_READWRITE 1
/* ESP-IDF value: ESP_ERR_NVS_BASE (0x1100) + 0x02. */
#define ESP_ERR_NVS_NOT_FOUND 0x1102
typedef int nvs_handle_t;
int nvs_open(const char *, int, nvs_handle_t *);
void nvs_close(nvs_handle_t);
int nvs_get_blob(nvs_handle_t, const char *, void *, size_t *);
int nvs_set_blob(nvs_handle_t, const char *, const void *, size_t);
int nvs_get_u8(nvs_handle_t, const char *, uint8_t *);
int nvs_set_u8(nvs_handle_t, const char *, uint8_t);
int nvs_get_u32(nvs_handle_t, const char *, uint32_t *);
int nvs_set_u32(nvs_handle_t, const char *, uint32_t);
int nvs_erase_key(nvs_handle_t, const char *);
int nvs_commit(nvs_handle_t);
int nvs_erase_all(nvs_handle_t);
