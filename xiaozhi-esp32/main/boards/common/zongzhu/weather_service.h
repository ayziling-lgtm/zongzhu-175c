#pragma once
// Lightweight background weather fetcher for Zongzhu 1.75C.
// 1) IP geolocation via http://ip-api.com/json/?lang=zh-CN (no API key required)
// 2) Live & daily weather via https://api.open-meteo.com/v1/forecast (no API key required)

#include <cJSON.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <string>
#include <string_view>

#include "board.h"
#include "wifi_manager.h"

namespace zongzhu_weather {

enum class IconKind { Sun, PartlyCloudy, Cloud, Fog, Rain, Snow, Thunder };

struct WeatherData {
    bool valid = false;
    bool loading = false;
    std::string city = "本地";
    int temp_c = 0;
    int apparent_c = 0;
    int temp_min = 0;
    int temp_max = 0;
    int humidity = 0;
    int wind_kmh = 0;
    int wmo_code = 0;
    IconKind icon = IconKind::Sun;
    std::string desc = "加载中";
    std::string error;
    int64_t updated_ms = 0;
};

inline void DecodeWmo(int code, IconKind& icon, const char*& desc) {
    if (code == 0) {
        icon = IconKind::Sun; desc = "晴";
    } else if (code == 1 || code == 2) {
        icon = IconKind::PartlyCloudy; desc = "多云";
    } else if (code == 3) {
        icon = IconKind::Cloud; desc = "阴";
    } else if (code == 45 || code == 48) {
        icon = IconKind::Fog; desc = "雾";
    } else if ((code >= 51 && code <= 67) || (code >= 80 && code <= 82)) {
        icon = IconKind::Rain;
        desc = (code == 51 || code == 61 || code == 80) ? "小雨" : (code == 65 || code == 82 ? "大雨" : "中雨");
    } else if ((code >= 71 && code <= 77) || (code == 85 || code == 86)) {
        icon = IconKind::Snow;
        desc = (code == 71 || code == 85) ? "小雪" : (code == 75 || code == 86 ? "大雪" : "降雪");
    } else if (code >= 95) {
        icon = IconKind::Thunder; desc = "雷阵雨";
    } else {
        icon = IconKind::PartlyCloudy; desc = "多云";
    }
}

class WeatherService {
public:
    static WeatherService& Instance() {
        static WeatherService inst;
        return inst;
    }

    WeatherData Snapshot() const {
        std::lock_guard<std::mutex> lk(mu_);
        return data_;
    }

    // Triggers an async refresh if not already loading (or if force == true / stale > 30min).
    void RefreshAsync(bool force = false) {
        if (!WifiManager::GetInstance().IsConnected()) {
            std::lock_guard<std::mutex> lk(mu_);
            data_.loading = false;
            if (!data_.valid)
                data_.error = "请先连接 Wi-Fi";
            return;
        }
        const int64_t now_ms = esp_timer_get_time() / 1000;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (data_.loading || (!force && now_ms < next_retry_ms_))
                return;
            if (!force && data_.valid && (now_ms - data_.updated_ms) < 15 * 60 * 1000)
                return;
            data_.loading = true;
            data_.error.clear();
        }
        if (xTaskCreate(TaskEntry, "weather_fetch", 6144, this, 3, nullptr) != pdPASS) {
            std::lock_guard<std::mutex> lk(mu_);
            data_.loading = false;
            data_.error = "任务创建失败";
            next_retry_ms_ = now_ms + 60000;
        }
    }

private:
    static constexpr const char* kTag = "Weather";
    mutable std::mutex mu_;
    WeatherData data_;
    int64_t next_retry_ms_ = 0;
    int64_t location_ms_ = 0;
    double latitude_ = 0, longitude_ = 0;
    std::string location_city_;

    static void TaskEntry(void* arg) {
        static_cast<WeatherService*>(arg)->FetchSync();
        vTaskDelete(nullptr);
    }

    static bool HttpGet(const std::string& url, std::string& out, int timeout_ms) {
        auto* network = Board::GetInstance().GetNetwork();
        if (!network)
            return false;
        auto http = network->CreateHttp(0);
        if (!http)
            return false;
        http->SetTimeout(timeout_ms);
        http->SetHeader("User-Agent", "ZongzhuBot/1.0");
        if (!http->Open("GET", url))
            return false;
        auto status = http->GetStatusCode();
        if (!status || *status < 200 || *status >= 300) {
            http->Close();
            return false;
        }
        out = http->ReadAll();
        http->Close();
        return !out.empty();
    }

    void RefreshLocation(int64_t now) {
        if (location_ms_ && now - location_ms_ < 6 * 60 * 60 * 1000)
            return;
        std::string geo_body;
        if (HttpGet("http://ip-api.com/json/?lang=zh-CN&fields=status,lat,lon,city", geo_body, 2800)) {
            if (cJSON* root = cJSON_Parse(geo_body.c_str())) {
                const auto* status = cJSON_GetObjectItem(root, "status");
                const auto* lat = cJSON_GetObjectItem(root, "lat");
                const auto* lon = cJSON_GetObjectItem(root, "lon");
                const auto* city = cJSON_GetObjectItem(root, "city");
                if (cJSON_IsString(status) && std::string_view(status->valuestring) == "success" &&
                    cJSON_IsNumber(lat) && cJSON_IsNumber(lon) &&
                    std::abs(lat->valuedouble) <= 90 && std::abs(lon->valuedouble) <= 180) {
                    latitude_ = lat->valuedouble;
                    longitude_ = lon->valuedouble;
                    location_city_ = cJSON_IsString(city) && *city->valuestring ? city->valuestring : "本地";
                    location_ms_ = now;
                }
                cJSON_Delete(root);
            }
        }
    }

    void FetchSync() {
        const auto now = esp_timer_get_time() / 1000;
        RefreshLocation(now);
        if (!location_ms_) {
            std::lock_guard<std::mutex> lk(mu_);
            data_.loading = false;
            data_.error = "暂未定位";
            next_retry_ms_ = now + 60000;
            return;
        }

        // 2) Live + Today Min/Max Weather from Open-Meteo
        char url[320];
        snprintf(url, sizeof(url),
                 "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
                 "&current=temperature_2m,relative_humidity_2m,apparent_temperature,weather_code,wind_speed_10m"
                 "&daily=temperature_2m_max,temperature_2m_min&timezone=auto&forecast_days=1",
                 latitude_, longitude_);

        std::string wx_body;
        bool ok = false;
        WeatherData next;
        next.city = location_city_;
        if (HttpGet(url, wx_body, 4500)) {
            if (cJSON* root = cJSON_Parse(wx_body.c_str())) {
                cJSON* cur = cJSON_GetObjectItem(root, "current");
                if (cJSON_IsObject(cur)) {
                    auto num = [&](const char* key, double fallback) -> double {
                        cJSON* it = cJSON_GetObjectItem(cur, key);
                        return cJSON_IsNumber(it) ? it->valuedouble : fallback;
                    };
                    next.temp_c = static_cast<int>(std::lround(num("temperature_2m", 0)));
                    next.apparent_c = static_cast<int>(std::lround(num("apparent_temperature", next.temp_c)));
                    next.humidity = static_cast<int>(std::lround(num("relative_humidity_2m", 0)));
                    next.wind_kmh = static_cast<int>(std::lround(num("wind_speed_10m", 0)));
                    next.wmo_code = static_cast<int>(std::lround(num("weather_code", 0)));
                    const char* desc = "晴";
                    DecodeWmo(next.wmo_code, next.icon, desc);
                    next.desc = desc;
                    next.temp_min = next.temp_c;
                    next.temp_max = next.temp_c;
                    ok = true;
                }
                cJSON* daily = cJSON_GetObjectItem(root, "daily");
                if (cJSON_IsObject(daily)) {
                    cJSON* tmax = cJSON_GetObjectItem(daily, "temperature_2m_max");
                    cJSON* tmin = cJSON_GetObjectItem(daily, "temperature_2m_min");
                    if (cJSON_IsArray(tmax) && cJSON_GetArraySize(tmax) > 0)
                        next.temp_max = static_cast<int>(std::lround(cJSON_GetArrayItem(tmax, 0)->valuedouble));
                    if (cJSON_IsArray(tmin) && cJSON_GetArraySize(tmin) > 0)
                        next.temp_min = static_cast<int>(std::lround(cJSON_GetArrayItem(tmin, 0)->valuedouble));
                }
                cJSON_Delete(root);
            }
        }

        std::lock_guard<std::mutex> lk(mu_);
        if (ok) {
            next.valid = true;
            next.loading = false;
            next.updated_ms = esp_timer_get_time() / 1000;
            data_ = next;
            ESP_LOGI(kTag, "%s: %dC (%d~%dC) %s RH=%d%% Wind=%dkm/h",
                     data_.city.c_str(), data_.temp_c, data_.temp_min, data_.temp_max,
                     data_.desc.c_str(), data_.humidity, data_.wind_kmh);
        } else {
            data_.loading = false;
            if (!data_.valid)
                data_.error = "获取天气失败";
            next_retry_ms_ = esp_timer_get_time() / 1000 + 60000;
        }
    }
};

}  // namespace zongzhu_weather
