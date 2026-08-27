// Implementation of the in-memory NVS fake (see fakes/nvs.h). Keys are
// stored as "namespace/key"; handles are ignored beyond open-mode checks
// because config_store opens and closes around every operation.

#include "nvs.h"

namespace {
bool g_fail_writes = false;
std::string g_open_namespace;
}  // namespace

std::map<std::string, std::vector<uint8_t>>& fake_nvs_storage() {
    static std::map<std::string, std::vector<uint8_t>> storage;
    return storage;
}

void fake_nvs_reset() {
    fake_nvs_storage().clear();
    g_fail_writes = false;
}

void fake_nvs_fail_writes(bool fail) { g_fail_writes = fail; }

esp_err_t nvs_open(const char* ns, nvs_open_mode_t /*mode*/,
                   nvs_handle_t* handle) {
    g_open_namespace = ns;
    *handle = 1;
    return ESP_OK;
}

void nvs_close(nvs_handle_t /*handle*/) {}

esp_err_t nvs_commit(nvs_handle_t /*handle*/) {
    return g_fail_writes ? ESP_FAIL : ESP_OK;
}

static std::string full_key(const char* key) {
    return g_open_namespace + "/" + key;
}

esp_err_t nvs_get_u8(nvs_handle_t /*handle*/, const char* key, uint8_t* out) {
    auto& storage = fake_nvs_storage();
    auto found = storage.find(full_key(key));
    if (found == storage.end() || found->second.size() != 1) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    *out = found->second[0];
    return ESP_OK;
}

esp_err_t nvs_set_u8(nvs_handle_t /*handle*/, const char* key, uint8_t value) {
    if (g_fail_writes) return ESP_FAIL;
    fake_nvs_storage()[full_key(key)] = {value};
    return ESP_OK;
}

esp_err_t nvs_get_blob(nvs_handle_t /*handle*/, const char* key, void* out,
                       size_t* size) {
    auto& storage = fake_nvs_storage();
    auto found = storage.find(full_key(key));
    if (found == storage.end()) return ESP_ERR_NVS_NOT_FOUND;
    if (*size < found->second.size()) return ESP_FAIL;
    memcpy(out, found->second.data(), found->second.size());
    *size = found->second.size();
    return ESP_OK;
}

esp_err_t nvs_set_blob(nvs_handle_t /*handle*/, const char* key,
                       const void* data, size_t size) {
    if (g_fail_writes) return ESP_FAIL;
    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    fake_nvs_storage()[full_key(key)] = std::vector<uint8_t>(bytes, bytes + size);
    return ESP_OK;
}

esp_err_t nvs_erase_key(nvs_handle_t /*handle*/, const char* key) {
    if (g_fail_writes) return ESP_FAIL;
    fake_nvs_storage().erase(full_key(key));
    return ESP_OK;
}
