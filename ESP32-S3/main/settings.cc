#include "settings.h"

#include <esp_log.h>
#include <nvs_flash.h>

#define TAG "Settings"

// NVS 读写失败一律降级为“记日志 + 继续运行”，不使用 ESP_ERROR_CHECK。
// 这里的键值有一部分来自服务端下发（mqtt/websocket 配置），键名超长、值超长或
// 分区写满都会让 nvs_set_* 返回错误；若直接 abort，设备重启后会拿到同一份数据
// 再次 abort，形成无法自愈的重启循环。
Settings::Settings(const std::string& ns, bool read_write) : ns_(ns), read_write_(read_write) {
    esp_err_t err = nvs_open(ns.c_str(), read_write_ ? NVS_READWRITE : NVS_READONLY, &nvs_handle_);
    if (err != ESP_OK) {
        nvs_handle_ = 0;
        // 只读方式打开一个尚未创建的命名空间属于正常情况，不告警
        if (read_write_ || err != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGE(TAG, "Failed to open namespace %s: %s", ns_.c_str(), esp_err_to_name(err));
        }
    }
}

Settings::~Settings() {
    if (nvs_handle_ != 0) {
        if (read_write_ && dirty_) {
            esp_err_t err = nvs_commit(nvs_handle_);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "Failed to commit namespace %s: %s", ns_.c_str(), esp_err_to_name(err));
            }
        }
        nvs_close(nvs_handle_);
    }
}

std::string Settings::GetString(const std::string& key, const std::string& default_value) {
    if (nvs_handle_ == 0) {
        return default_value;
    }

    size_t length = 0;
    if (nvs_get_str(nvs_handle_, key.c_str(), nullptr, &length) != ESP_OK) {
        return default_value;
    }

    std::string value;
    value.resize(length);
    if (nvs_get_str(nvs_handle_, key.c_str(), value.data(), &length) != ESP_OK) {
        return default_value;
    }
    while (!value.empty() && value.back() == '\0') {
        value.pop_back();
    }
    return value;
}

void Settings::SetString(const std::string& key, const std::string& value) {
    if (read_write_) {
        esp_err_t err = nvs_set_str(nvs_handle_, key.c_str(), value.c_str());
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to set %s.%s (%u bytes): %s", ns_.c_str(), key.c_str(),
                     static_cast<unsigned>(value.size()), esp_err_to_name(err));
            return;
        }
        dirty_ = true;
    } else {
        ESP_LOGW(TAG, "Namespace %s is not open for writing", ns_.c_str());
    }
}

int32_t Settings::GetInt(const std::string& key, int32_t default_value) {
    if (nvs_handle_ == 0) {
        return default_value;
    }

    int32_t value;
    if (nvs_get_i32(nvs_handle_, key.c_str(), &value) != ESP_OK) {
        return default_value;
    }
    return value;
}

void Settings::SetInt(const std::string& key, int32_t value) {
    if (read_write_) {
        esp_err_t err = nvs_set_i32(nvs_handle_, key.c_str(), value);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to set %s.%s: %s", ns_.c_str(), key.c_str(), esp_err_to_name(err));
            return;
        }
        dirty_ = true;
    } else {
        ESP_LOGW(TAG, "Namespace %s is not open for writing", ns_.c_str());
    }
}

bool Settings::GetBool(const std::string& key, bool default_value) {
    if (nvs_handle_ == 0) {
        return default_value;
    }

    uint8_t value;
    if (nvs_get_u8(nvs_handle_, key.c_str(), &value) != ESP_OK) {
        return default_value;
    }
    return value != 0;
}

void Settings::SetBool(const std::string& key, bool value) {
    if (read_write_) {
        esp_err_t err = nvs_set_u8(nvs_handle_, key.c_str(), value ? 1 : 0);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to set %s.%s: %s", ns_.c_str(), key.c_str(), esp_err_to_name(err));
            return;
        }
        dirty_ = true;
    } else {
        ESP_LOGW(TAG, "Namespace %s is not open for writing", ns_.c_str());
    }
}

void Settings::EraseKey(const std::string& key) {
    if (read_write_) {
        auto ret = nvs_erase_key(nvs_handle_, key.c_str());
        if (ret == ESP_OK) {
            dirty_ = true;
        } else if (ret != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGE(TAG, "Failed to erase %s.%s: %s", ns_.c_str(), key.c_str(), esp_err_to_name(ret));
        }
    } else {
        ESP_LOGW(TAG, "Namespace %s is not open for writing", ns_.c_str());
    }
}

void Settings::EraseAll() {
    if (read_write_) {
        esp_err_t err = nvs_erase_all(nvs_handle_);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to erase namespace %s: %s", ns_.c_str(), esp_err_to_name(err));
            return;
        }
        dirty_ = true;
    } else {
        ESP_LOGW(TAG, "Namespace %s is not open for writing", ns_.c_str());
    }
}
