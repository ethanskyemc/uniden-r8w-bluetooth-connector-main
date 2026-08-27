#pragma once

// In-memory NVS fake for the host e2e harness — just enough of the ESP-IDF
// nvs.h surface for config_store.cpp. Storage is a process-global map, so
// a test can "reboot" the firmware (config_store_load again) and see what
// actually persisted. fake_nvs_reset() wipes the flash between scenarios;
// fake_nvs_fail_writes(true) simulates a full/failing partition.

#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

typedef int esp_err_t;
typedef uint32_t nvs_handle_t;

#define ESP_OK 0
#define ESP_FAIL (-1)
#define ESP_ERR_NVS_NOT_FOUND 0x1102

typedef enum { NVS_READONLY = 0, NVS_READWRITE = 1 } nvs_open_mode_t;

std::map<std::string, std::vector<uint8_t>>& fake_nvs_storage();
void fake_nvs_reset();
void fake_nvs_fail_writes(bool fail);

esp_err_t nvs_open(const char* ns, nvs_open_mode_t mode,
                   nvs_handle_t* handle);
void nvs_close(nvs_handle_t handle);
esp_err_t nvs_commit(nvs_handle_t handle);
esp_err_t nvs_get_u8(nvs_handle_t handle, const char* key, uint8_t* out);
esp_err_t nvs_set_u8(nvs_handle_t handle, const char* key, uint8_t value);
esp_err_t nvs_get_blob(nvs_handle_t handle, const char* key, void* out,
                       size_t* size);
esp_err_t nvs_set_blob(nvs_handle_t handle, const char* key, const void* data,
                       size_t size);
esp_err_t nvs_erase_key(nvs_handle_t handle, const char* key);
