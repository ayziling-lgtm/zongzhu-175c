#pragma once
// Local one-shot & daily recurring reminder manager with NVS persistence for Zongzhu 1.75C.
// Triggered by Xiaozhi MCP voice tools (e.g. "15分钟后提醒我关火", "每天下午3点提醒喝水").

#include <cJSON.h>
#include <algorithm>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <string>
#include <vector>

#include "settings.h"

namespace zongzhu_reminder {

struct Reminder {
    bool daily = false;
    int hour = 0;
    int minute = 0;
    int64_t trigger_epoch = 0;  // for one-shot
    int last_fired_yday = -1;   // for daily
    std::string text;
};

class ReminderService {
public:
    static ReminderService& Instance() {
        static ReminderService inst;
        return inst;
    }

    void AddAfterMinutes(int minutes, const std::string& text) {
        if (minutes < 1)
            minutes = 1;
        std::lock_guard<std::mutex> lk(mu_);
        if (items_.size() >= 12)
            items_.erase(items_.begin());
        Reminder r;
        r.daily = false;
        r.trigger_epoch = static_cast<int64_t>(time(nullptr)) + static_cast<int64_t>(minutes) * 60;
        r.text = text.empty() ? "时间到啦" : text;
        items_.push_back(std::move(r));
    }

    void AddDaily(int hour, int minute, const std::string& text) {
        hour = std::clamp(hour, 0, 23);
        minute = std::clamp(minute, 0, 59);
        std::lock_guard<std::mutex> lk(mu_);
        if (items_.size() >= 12)
            items_.erase(items_.begin());
        Reminder r;
        r.daily = true;
        r.hour = hour;
        r.minute = minute;
        r.text = text.empty() ? "日常提醒" : text;
        items_.push_back(std::move(r));
        SaveDailyLocked();
    }

    void ClearAll() {
        std::lock_guard<std::mutex> lk(mu_);
        items_.clear();
        SaveDailyLocked();
    }

    std::string ListJson() const {
        std::lock_guard<std::mutex> lk(mu_);
        cJSON* arr = cJSON_CreateArray();
        const int64_t now = static_cast<int64_t>(time(nullptr));
        for (const auto& r : items_) {
            cJSON* obj = cJSON_CreateObject();
            cJSON_AddBoolToObject(obj, "daily", r.daily);
            cJSON_AddStringToObject(obj, "text", r.text.c_str());
            if (r.daily) {
                char buf[16];
                snprintf(buf, sizeof(buf), "%02d:%02d", r.hour, r.minute);
                cJSON_AddStringToObject(obj, "time", buf);
            } else {
                const int rem_min = std::max<int>(0, static_cast<int>((r.trigger_epoch - now + 59) / 60));
                cJSON_AddNumberToObject(obj, "remaining_minutes", rem_min);
            }
            cJSON_AddItemToArray(arr, obj);
        }
        char* s = cJSON_PrintUnformatted(arr);
        std::string out = s ? s : "[]";
        if (s)
            cJSON_free(s);
        cJSON_Delete(arr);
        return out;
    }

    bool CheckDue(std::string& out_text) {
        std::lock_guard<std::mutex> lk(mu_);
        const time_t now = time(nullptr);
        struct tm tm_now{};
        localtime_r(&now, &tm_now);
        const bool time_valid = tm_now.tm_year >= 2025 - 1900;

        for (size_t i = 0; i < items_.size(); ++i) {
            auto& r = items_[i];
            if (!r.daily) {
                if (static_cast<int64_t>(now) >= r.trigger_epoch) {
                    out_text = r.text;
                    items_.erase(items_.begin() + static_cast<ptrdiff_t>(i));
                    return true;
                }
            } else if (time_valid) {
                if (tm_now.tm_hour == r.hour && tm_now.tm_min == r.minute &&
                    r.last_fired_yday != tm_now.tm_yday) {
                    r.last_fired_yday = tm_now.tm_yday;
                    out_text = r.text;
                    return true;
                }
            }
        }
        return false;
    }

private:
    ReminderService() { LoadDaily(); }

    void LoadDaily() {
        Settings s("reminders");
        const std::string raw = s.GetString("daily", "");
        if (raw.empty())
            return;
        if (cJSON* arr = cJSON_Parse(raw.c_str())) {
            if (cJSON_IsArray(arr)) {
                const int n = cJSON_GetArraySize(arr);
                for (int i = 0; i < n; ++i) {
                    cJSON* it = cJSON_GetArrayItem(arr, i);
                    cJSON* jh = cJSON_GetObjectItem(it, "h");
                    cJSON* jm = cJSON_GetObjectItem(it, "m");
                    cJSON* jt = cJSON_GetObjectItem(it, "t");
                    if (cJSON_IsNumber(jh) && cJSON_IsNumber(jm) && cJSON_IsString(jt)) {
                        Reminder r;
                        r.daily = true;
                        r.hour = std::clamp(jh->valueint, 0, 23);
                        r.minute = std::clamp(jm->valueint, 0, 59);
                        r.text = jt->valuestring;
                        items_.push_back(std::move(r));
                    }
                }
            }
            cJSON_Delete(arr);
        }
    }

    void SaveDailyLocked() {
        cJSON* arr = cJSON_CreateArray();
        for (const auto& r : items_) {
            if (!r.daily)
                continue;
            cJSON* obj = cJSON_CreateObject();
            cJSON_AddNumberToObject(obj, "h", r.hour);
            cJSON_AddNumberToObject(obj, "m", r.minute);
            cJSON_AddStringToObject(obj, "t", r.text.c_str());
            cJSON_AddItemToArray(arr, obj);
        }
        char* s = cJSON_PrintUnformatted(arr);
        if (s) {
            Settings st("reminders", true);
            st.SetString("daily", s);
            cJSON_free(s);
        }
        cJSON_Delete(arr);
    }

    mutable std::mutex mu_;
    std::vector<Reminder> items_;
};

}  // namespace zongzhu_reminder
