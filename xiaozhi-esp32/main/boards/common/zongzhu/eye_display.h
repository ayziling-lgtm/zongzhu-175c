#pragma once
// Zongzhu UI for 466x466 round AMOLED (1.75C):
// - Strict monochrome (pure #000000 & #FFFFFF + grayscale alpha)
// - Typography: Inter for English & digits, falling back to Source Han Sans SC (Noto Sans SC) for CJK
// - All 21 Xiaozhi emotions + Resting (30s idle) + Idle Clock Face (5min idle)
// - Audio-reactive eyes & mouth, 6-axis IMU reactions, forehead petting & eye poking
// - Circular Wi-Fi / BLE & System Control Sheet (swipe up) + Wi-Fi Provisioning Screen

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_random.h>
#include <esp_timer.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <ctime>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>

#include "application.h"
#include "assets.h"
#include "assets/lang_config.h"
#include "audio/audio_codec.h"
#include "ble_hid_service.h"
#include "meeting_service.h"
#include "board.h"
#include "display/lcd_display.h"
#include "lvgl_theme.h"
#include "custom_faces.h"
#include "eye_model.h"
#include "inter_fonts.h"
#include "motion_gesture.h"
#include "reminder_service.h"
#include "settings.h"
#include "weather_service.h"
#include "wifi_manager.h"

struct EyeScreen {
    struct Layout {
        int box_y, box_h, center_y;
        float scale;
    };
    int width = 466;
    int status_bar_w = 288, status_bar_h = 48, status_bar_y = 64;
    int top_bar_w = 176, top_bar_h = 36, top_bar_y = 28;
    int status_w = 280, text_w = 284, popup_w = 300;
    Layout large{40, 386, 193, 1.0f};
    Layout medium{56, 274, 137, 0.82f};
    Layout small{76, 172, 86, 0.60f};
    int text_y = 334, text_h = 80;
    int text_y_small = 252, text_h_small = 160;
    float follow_px = 150;
};

class EyeDisplay : public SpiLcdDisplay {
public:
    using SpiLcdDisplay::SpiLcdDisplay;

    void SetScreen(const EyeScreen& screen) { screen_ = screen; }

    ~EyeDisplay() override {
        DisplayLockGuard lock(this);
        if (frame_timer_)
            lv_timer_delete(frame_timer_);
        if (performance_timer_)
            lv_timer_delete(performance_timer_);
        heap_caps_free(face_pixels_);
    }

    void SetupUI() override {
        if (setup_ui_called_)
            return;
        SpiLcdDisplay::SetupUI();
        DisplayLockGuard lock(this);

        // Chain Inter (English + digits) -> built-in Source Han Sans SC / Noto Sans SC (Chinese).
        cjk_font_ = lv_obj_get_style_text_font(chat_message_label_, LV_PART_MAIN);
        ui_font_ = zongzhu_fonts::Inter28(cjk_font_);
        small_font_ = zongzhu_fonts::Inter20(cjk_font_);

        for (auto bar : {top_bar_, status_bar_}) {
            lv_obj_set_size(bar, screen_.status_bar_w, screen_.status_bar_h);
            lv_obj_set_style_pad_all(bar, 0, 0);
            lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, screen_.status_bar_y);
        }
        lv_obj_set_size(top_bar_, screen_.top_bar_w, screen_.top_bar_h);
        lv_obj_align(top_bar_, LV_ALIGN_TOP_MID, 0, screen_.top_bar_y);
        lv_obj_set_width(status_label_, screen_.status_w);
        lv_label_set_long_mode(status_label_, LV_LABEL_LONG_SCROLL_CIRCULAR);
        lv_obj_set_width(notification_label_, screen_.status_w);
        lv_label_set_long_mode(notification_label_, LV_LABEL_LONG_SCROLL_CIRCULAR);
        lv_obj_set_style_bg_opa(top_bar_, LV_OPA_TRANSP, 0);

        lv_obj_set_style_text_font(status_label_, small_font_, 0);
        lv_obj_set_style_text_font(notification_label_, small_font_, 0);
        lv_obj_set_style_text_font(chat_message_label_, ui_font_, 0);

        lv_obj_remove_flag(emoji_box_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(emoji_box_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_width(bottom_bar_, screen_.text_w);
        lv_obj_set_style_pad_all(bottom_bar_, 0, 0);
        lv_obj_set_style_bg_opa(bottom_bar_, LV_OPA_TRANSP, 0);
        lv_obj_remove_flag(bottom_bar_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_width(chat_message_label_, screen_.text_w);
        lv_label_set_long_mode(chat_message_label_, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_line_space(chat_message_label_, 4, 0);
        lv_obj_set_style_text_align(chat_message_label_, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_width(low_battery_popup_, screen_.popup_w);
        lv_obj_center(low_battery_popup_);
        lv_obj_add_flag(top_bar_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(status_bar_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(emoji_label_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(emoji_image_, LV_OBJ_FLAG_HIDDEN);

        canvas_ = lv_obj_create(emoji_box_);
        lv_obj_remove_style_all(canvas_);
        lv_obj_set_size(canvas_, LV_PCT(100), LV_PCT(100));
        lv_obj_remove_flag(canvas_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(canvas_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(
            canvas_,
            [](lv_event_t* e) {
                static_cast<EyeDisplay*>(lv_event_get_user_data(e))->Draw(lv_event_get_layer(e));
            },
            LV_EVENT_DRAW_MAIN, this);
        lv_display_add_event_cb(
            display_,
            [](lv_event_t* e) { ++static_cast<EyeDisplay*>(lv_event_get_user_data(e))->refreshes_; },
            LV_EVENT_REFR_READY, this);

        constexpr int kWidth = zongzhu_faces::FaceRaster::kMaxWidth;
        const int height = screen_.large.box_h;
        if (screen_.width <= kWidth) {
            const size_t size = screen_.width * height * sizeof(uint16_t);
            face_pixels_ = static_cast<uint16_t*>(
                heap_caps_aligned_alloc(LV_DRAW_BUF_ALIGN, size, MALLOC_CAP_SPIRAM));
            if (face_pixels_) {
                face_raster_.Attach(face_pixels_, screen_.width, height);
                face_image_.header.magic = LV_IMAGE_HEADER_MAGIC;
                face_image_.header.cf = LV_COLOR_FORMAT_RGB565;
                face_image_.header.flags = LV_IMAGE_FLAGS_MODIFIABLE;
                face_image_.header.w = screen_.width;
                face_image_.header.h = height;
                face_image_.header.stride = screen_.width * sizeof(uint16_t);
                face_image_.data_size = size;
                face_image_.data = reinterpret_cast<const uint8_t*>(face_pixels_);
            }
        }
        ApplyMonochrome();
        ApplyLayout(Layout::Large);
        SetupClockOverlay();
        SetupWifiProvisionOverlay();
        SetupWeatherOverlay();
        SetupLevelOverlay();
        SetupDecibelOverlay();
        SetupPomodoroOverlay();
        SetupAnswerOverlay();
        SetupRemoteOverlay();
        SetupMeetingOverlay();
        SetupReminderOverlay();
        SetupControlSheet();

        last_tick_ = lv_tick_get();
        last_activity_ = last_tick_;
        boot_started_ = last_tick_;
        boot_animating_ = true;
        face_ = eyes::FaceFor(eyes::Mood::Resting, 0.0f);
        if (auto refr = lv_display_get_refr_timer(display_))
            lv_timer_set_period(refr, kFrameMs);
        frame_timer_ = lv_timer_create(
            [](lv_timer_t* timer) {
                static_cast<EyeDisplay*>(lv_timer_get_user_data(timer))->Render();
            },
            kFrameMs, this);
        ESP_LOGI(kTag, "Eyes ready, face bitmap: %s", face_pixels_ ? "PSRAM" : "capsule fallback");
    }

    void SetStatus(const char* status) override {
        const std::string title = std::string("宗主 · ") + (status ? status : "");
        SpiLcdDisplay::SetStatus(title.c_str());
        const auto st = Application::GetInstance().GetDeviceState();
        if (status && strncmp(status, "等待 Bot", strlen("等待 Bot")) == 0) {
            SetEmotion("thinking");
        } else if (st == kDeviceStateIdle || st == kDeviceStateListening) {
            SetEmotion("neutral");
        }
    }

    void SetEmotion(const char* emotion) override {
        if (!setup_ui_called_)
            return;
        DisplayLockGuard lock(this);
        if (!performance_timer_) {
            mood_ = MoodFor(emotion);
            last_activity_ = lv_tick_get();
        }
    }

    void SetTheme(Theme* theme) override {
        SpiLcdDisplay::SetTheme(theme);
        if (setup_ui_called_) {
            DisplayLockGuard lock(this);
            const lv_font_t* new_cjk = nullptr;
            if (auto* lv_theme = static_cast<LvglTheme*>(theme); lv_theme && lv_theme->text_font())
                new_cjk = lv_theme->text_font()->font();
            if (new_cjk && new_cjk != ui_font_ && new_cjk != small_font_) {
                cjk_font_ = new_cjk;
                ui_font_ = zongzhu_fonts::Inter28(cjk_font_);
                small_font_ = zongzhu_fonts::Inter20(cjk_font_);
            }
            if (chat_message_label_)
                lv_obj_set_style_text_font(chat_message_label_, ui_font_, 0);
            if (status_label_)
                lv_obj_set_style_text_font(status_label_, small_font_, 0);
            if (notification_label_)
                lv_obj_set_style_text_font(notification_label_, small_font_, 0);
            RefreshControlSheetFont();
            ApplyMonochrome();
        }
    }

    void PlayPerformance(const std::string& action) {
        DisplayLockGuard lock(this);
        mood_ = MoodFor(action.c_str());
        last_activity_ = lv_tick_get();
        if (performance_timer_)
            lv_timer_delete(performance_timer_);
        performance_timer_ = lv_timer_create(
            [](lv_timer_t* timer) {
                auto self = static_cast<EyeDisplay*>(lv_timer_get_user_data(timer));
                self->performance_timer_ = nullptr;
                self->SetEmotion("neutral");
            },
            12000, this);
        lv_timer_set_repeat_count(performance_timer_, 1);
    }

    void SetChatMessage(const char* role, const char* content) override {
        if (!setup_ui_called_)
            return;
        DisplayLockGuard lock(this);
        if (!lock)
            return;
        const bool system = role && strcmp(role, "system") == 0;
        const char* shown = system && content ? content : "";
        if (!system && role && strcmp(role, "user") == 0 && content && *content && !performance_timer_)
            mood_ = eyes::Mood::Thinking;
        if (last_text_ == shown)
            return;
        last_text_ = shown;
        last_activity_ = lv_tick_get();
        ShowChat();
    }

    void ClearChatMessages() override {
        SpiLcdDisplay::ClearChatMessages();
        SetChatMessage("system", "");
    }

    void SetTilt(float x, float y) {
        tilt_x_.store(x, std::memory_order_relaxed);
        tilt_y_.store(y, std::memory_order_relaxed);
    }
    void SetDizzy(bool active) {
        const bool was_active = dizzy_.exchange(active, std::memory_order_relaxed);
        if (active && !was_active) {
            dizzy_started_.store(true, std::memory_order_relaxed);
#if !CONFIG_BOARD_TYPE_WAVESHARE_ESP32_S3_TOUCH_AMOLED_1_75C
            // Boards with only the legacy shake callback still start the answer wheel.
            answer_motion_.store(true, std::memory_order_relaxed);
#endif
        }
    }
    void OnImuEvent(ImuEvent ev) {
        if (ev == ImuEvent::AnswerMotion) {
            answer_motion_.store(true, std::memory_order_relaxed);
            return;
        }
        pending_imu_event_.store(static_cast<uint8_t>(ev) + 1, std::memory_order_relaxed);
    }
    void OnTouch(std::function<void()> callback) { on_touch_ = std::move(callback); }
    void OnReaction(std::function<void(eyes::Mood)> callback) { on_reaction_ = std::move(callback); }
    void OnReconfigureWifi(std::function<void()> callback) { on_reconfig_wifi_ = std::move(callback); }
    void OnPendantMode(std::function<void(bool active)> callback) { on_pendant_mode_ = std::move(callback); }
    bool IsPendantMode() const { return pendant_active_; }
    void ExitPendantMode() {
        if (!setup_ui_called_)
            return;
        DisplayLockGuard lock(this);
        if (pendant_active_)
            ExitPendantModeLocked();
    }

    // PWR single-click cycle: Eyes -> Weather -> Clock -> Level -> Pomodoro -> AnswerBook -> Eyes
    void CyclePwrScreen() {
        if (!setup_ui_called_)
            return;
        DisplayLockGuard lock(this);
        if (pendant_active_) {
            ExitPendantModeLocked();
            return;
        }
        if (meeting_active_) {
            HandleMeetingTap();
            return;
        }
        if (remote_active_) {
            SetRemoteVisible(false);
            return;
        }
        last_activity_ = lv_tick_get();
        if (weather_active_) {
            SetWeatherVisible(false);
            SetClockVisible(true);
        } else if (clock_active_) {
            SetClockVisible(false);
            SetLevelVisible(true);
        } else if (level_active_) {
            SetLevelVisible(false);
            SetPomodoroVisible(true);
        } else if (pomodoro_active_) {
            SetPomodoroVisible(false);
            SetAnswerVisible(true);
        } else if (answer_active_) {
            SetAnswerVisible(false);
            SetRemoteVisible(true);
        } else {
            SetDecibelVisible(false);
            SetRemoteVisible(false);
            SetSheetVisible(false);
            SetWeatherVisible(true);
        }
    }

    void ToggleMeetingScreen() {
        if (!setup_ui_called_)
            return;
        DisplayLockGuard lock(this);
        if (pendant_active_) {
            ExitPendantModeLocked();
            return;
        }
        last_activity_ = lv_tick_get();
        if (!meeting_active_ && meeting_result_seen_)
            zongzhu_meeting::MeetingService::Instance().AcknowledgeResult();
        SetMeetingVisible(!meeting_active_);
    }

    void OpenAnswerBookAndSpin() {
        if (!setup_ui_called_)
            return;
        DisplayLockGuard lock(this);
        SetAnswerVisible(true);
        if (answer_phase_ == AnswerPhase::Ready || answer_phase_ == AnswerPhase::Result)
            BeginAnswerSpin(lv_tick_get());
    }

    void OpenRemoteScreen() {
        if (!setup_ui_called_)
            return;
        DisplayLockGuard lock(this);
        SetRemoteVisible(true);
    }

    void FlashRemoteTrigger(const std::string& action) {
        if (!setup_ui_called_)
            return;
        DisplayLockGuard lock(this);
        const uint32_t now = lv_tick_get();
        remote_flash_until_ = now + 260;
        if (action == "next") {
            remote_banner_ = "NEXT";
            remote_banner_dx_ = -18;
            remote_banner_until_ = now + 700;
            remote_dot_hop_until_ = now + 260;
        } else if (action == "prev") {
            remote_banner_ = "PREV";
            remote_banner_dx_ = 18;
            remote_banner_until_ = now + 700;
        } else if (action == "vol_up") {
            remote_vol_ = std::min(100, remote_vol_ + 8);
        } else if (action == "vol_down") {
            remote_vol_ = std::max(0, remote_vol_ - 8);
        }
        if (remote_active_)
            RefreshRemote(now, true);
    }

    void OpenMeetingScreen(const std::string& action = "open") {
        if (!setup_ui_called_)
            return;
        DisplayLockGuard lock(this);
        SetMeetingVisible(true);
        if (action == "start") {
            auto& ms = zongzhu_meeting::MeetingService::Instance();
            ms.AcknowledgeResult();
            if (ms.GetState() != zongzhu_meeting::State::Recording && ms.StartOrTogglePause())
                meeting_result_seen_ = false;
        } else if (action == "pause") {
            auto& ms = zongzhu_meeting::MeetingService::Instance();
            if (ms.GetState() == zongzhu_meeting::State::Recording)
                ms.StartOrTogglePause();
        } else if (action == "end" || action == "stop") {
            zongzhu_meeting::MeetingService::Instance().EndAndSummarize();
        }
    }

    void ControlPomodoro(const std::string& action, int minutes = 25) {
        if (!setup_ui_called_)
            return;
        DisplayLockGuard lock(this);
        last_activity_ = lv_tick_get();
        if (action == "reset") {
            pomodoro_total_s_ = std::clamp(minutes, 1, 90) * 60;
            pomodoro_remaining_s_ = pomodoro_total_s_;
            pomodoro_running_ = false;
            pomodoro_last_tick_ms_ = lv_tick_get();
            SetPomodoroVisible(true);
        } else if (action == "pause") {
            pomodoro_running_ = false;
            SetPomodoroVisible(true);
        } else if (action == "start") {
            if (minutes > 0) {
                pomodoro_total_s_ = std::clamp(minutes, 1, 90) * 60;
                pomodoro_remaining_s_ = pomodoro_total_s_;
            }
            pomodoro_running_ = true;
            pomodoro_last_tick_ms_ = lv_tick_get();
            SetPomodoroVisible(true);
        } else {
            SetPomodoroVisible(true);
        }
    }

    // PWR double-click: toggle Environment Decibel Meter
    void ToggleDecibelScreen() {
        if (!setup_ui_called_)
            return;
        DisplayLockGuard lock(this);
        if (pendant_active_) {
            ExitPendantModeLocked();
            return;
        }
        if (meeting_active_) {
            HandleMeetingTap();
            return;
        }
        if (remote_active_) {
            SetRemoteVisible(false);
            return;
        }
        last_activity_ = lv_tick_get();
        SetDecibelVisible(!decibel_active_);
    }

private:
    static constexpr const char* kTag = "EyeUI";
    static constexpr uint32_t kFrameMs = 16;
    static constexpr uint32_t kIdleRestingMs = 30000;   // 30s -> Resting mood
    static constexpr uint32_t kIdleClockMs = 300000;    // 5min -> Idle Clock Face

    enum class Layout { Large, Medium, Small };
    EyeScreen screen_;
    const lv_font_t* cjk_font_ = nullptr;
    const lv_font_t* ui_font_ = nullptr;
    const lv_font_t* small_font_ = nullptr;

    const EyeScreen::Layout& Spec(Layout layout) const {
        switch (layout) {
            case Layout::Medium: return screen_.medium;
            case Layout::Small:  return screen_.small;
            default:             return screen_.large;
        }
    }
    int CenterX() const { return screen_.width / 2; }

    struct EyeGeom {
        int32_t cx = 0, cy = 0, w = 0, h = 0, tilt10 = 0, body_opa = 0;
        int32_t lid_on = 0, lid_l = 0, lid_r = 0;
        int32_t swirl_opa = 0, swirl_d = 0, swirl_rot = 0;
        int32_t cap_opa = 0, cap_d = 0, cap_w = 0, cap_cy = 0, cap_up = 0, cap_rot = 0;
        int32_t blush_opa = 0, blush_cx = 0, blush_cy = 0, blush_w = 0;
        int32_t tear_opa = 0, tear_x = 0, tear_y = 0, tear_r = 0;
        int32_t ring_opa = 0, ring_r = 0;
        int32_t zzz_opa = 0, zzz_x = 0, zzz_y = 0, zzz_phase = 0;
        lv_area_t box{0, 0, -1, -1};
        bool operator==(const EyeGeom& o) const { return memcmp(this, &o, sizeof(*this)) == 0; }
    };
    // style: 0=none, 1=oval/voice, 2=smile, 3=frown, 4=cat_w, 5=laugh_d, 6=smirk, 7=delicious, 8=kissy3, 9=wavy, 10=dot
    struct MouthGeom {
        int32_t cx = 0, cy = 0, w = 0, h = 0, opa = 0, style = 0;
        lv_area_t box{0, 0, -1, -1};
        bool operator==(const MouthGeom& o) const { return memcmp(this, &o, sizeof(*this)) == 0; }
    };

    lv_obj_t* canvas_ = nullptr;
    EyeGeom geom_[2];
    MouthGeom mouth_geom_;
    float voice_level_ = 0.0f;
    zongzhu_faces::FaceRaster face_raster_;
    uint16_t* face_pixels_ = nullptr;
    lv_image_dsc_t face_image_{};
    uint32_t last_face_paint_ = 0;
    int64_t paint_us_ = 0, max_paint_us_ = 0;
    unsigned paints_ = 0;
    uint32_t boot_started_ = 0;
    uint32_t weather_poll_tick_ = 0;
    bool boot_animating_ = false;
    eyes::Mood active_mood_ = eyes::Mood::Idle;
    float anim_time_s_ = 0.0f;
    bool was_illustrated_ = false;

    // Overlays: 1) 5-min Idle Clock Face, 2) Wi-Fi Provisioning Screen, 3) Swipe-up Control Sheet
    lv_obj_t* clock_overlay_ = nullptr;
    lv_obj_t* clock_time_label_ = nullptr;
    lv_obj_t* clock_date_label_ = nullptr;
    lv_obj_t* clock_batt_label_ = nullptr;
    bool clock_active_ = false;
    bool idle_resting_entered_ = false;
    uint32_t last_activity_ = 0;
    uint32_t last_clock_refresh_ = 0;
    int clock_hour_ = -2, clock_min_ = -2;
    int clock_batt_ = -1;
    bool clock_charging_ = false;
    int clock_shift_x_ = 0, clock_shift_y_ = 0;

    lv_obj_t* wifi_prov_overlay_ = nullptr;
    lv_obj_t* wifi_prov_ssid_ = nullptr;
    lv_obj_t* wifi_prov_url_ = nullptr;
    bool wifi_prov_active_ = false;

    lv_obj_t* sheet_overlay_ = nullptr;
    lv_obj_t* sheet_wifi_label_ = nullptr;
    lv_obj_t* sheet_wifi_detail_label_ = nullptr;
    lv_obj_t* sheet_ble_label_ = nullptr;
    std::array<lv_obj_t*, 8> sheet_body_labels_{};
    std::unique_ptr<LvglCBinFont> sheet_font_;
    lv_obj_t* vol_val_label_ = nullptr;
    lv_obj_t* bri_val_label_ = nullptr;
    lv_obj_t* vol_slider_ = nullptr;
    lv_obj_t* bri_slider_ = nullptr;
    bool sheet_active_ = false;
    enum class ReturnScreen : uint8_t {
        Eyes = 0, Weather, Clock, Level, Decibel, Pomodoro, Answer, Remote, Meeting
    };
    ReturnScreen sheet_return_ = ReturnScreen::Eyes;
    lv_point_t sheet_press_pt_{};
    bool sheet_swiping_ = false;
    uint32_t last_sheet_refresh_ = 0;
    int cached_brightness_ = 80;

    lv_obj_t* weather_overlay_ = nullptr;
    lv_obj_t* wx_city_label_ = nullptr;
    lv_obj_t* wx_temp_label_ = nullptr;
    lv_obj_t* wx_desc_label_ = nullptr;
    lv_obj_t* wx_range_label_ = nullptr;
    lv_obj_t* wx_detail_label_ = nullptr;
    bool weather_active_ = false;
    uint32_t last_weather_refresh_ = 0;

    lv_obj_t* level_overlay_ = nullptr;
    lv_obj_t* lvl_status_label_ = nullptr;
    lv_obj_t* lvl_deg_label_ = nullptr;
    bool level_active_ = false;
    float lvl_bx_ = 0.0f, lvl_by_ = 0.0f;

    lv_obj_t* decibel_overlay_ = nullptr;
    lv_obj_t* db_val_label_ = nullptr;
    lv_obj_t* db_desc_label_ = nullptr;
    lv_obj_t* db_peak_label_ = nullptr;
    bool decibel_active_ = false;
    float db_smooth_ = 36.0f, db_peak_ = 36.0f;
    uint32_t last_db_text_ = 0;

    lv_obj_t* pomodoro_overlay_ = nullptr;
    lv_obj_t* pomo_time_label_ = nullptr;
    lv_obj_t* pomo_eyes_ = nullptr;
    bool pomodoro_active_ = false;
    bool pomodoro_running_ = false;
    int pomodoro_total_s_ = 25 * 60;
    int pomodoro_remaining_s_ = 25 * 60;
    uint32_t pomodoro_last_tick_ms_ = 0;
    uint32_t pomodoro_last_eye_frame_ = 0;
    bool pomodoro_drew_running_ = false;

    lv_obj_t* reminder_overlay_ = nullptr;
    lv_obj_t* rem_text_label_ = nullptr;
    bool reminder_active_ = false;
    uint32_t reminder_last_sound_ms_ = 0;
    uint32_t last_reminder_check_ms_ = 0;

    lv_obj_t* answer_overlay_ = nullptr;
    lv_obj_t* ans_main_label_ = nullptr;
    lv_obj_t* ans_sub_label_ = nullptr;
    lv_obj_t* ans_divider_ = nullptr;
    bool answer_active_ = false;
    enum class AnswerPhase { Ready, Shaking, Spinning, Result };
    AnswerPhase answer_phase_ = AnswerPhase::Ready;
    float ans_angle_ = 0.0f, ans_start_angle_ = 0.0f;
    uint32_t ans_spin_start_ms_ = 0, ans_last_motion_ms_ = 0;
    uint32_t ans_last_rattle_ms_ = 0, ans_fade_start_ms_ = 0;
    int ans_idx_ = 0, ans_no_ = 1;
    bool lvl_flat_ = false;

    lv_obj_t* remote_overlay_ = nullptr;
    lv_obj_t* rem_vol_arc_ = nullptr;
    lv_obj_t* rem_trig_arc_ = nullptr;
    lv_obj_t* rem_status_label_ = nullptr;
    bool remote_active_ = false;
    bool remote_music_mode_ = false;
    int remote_vol_ = 65;
    int remote_vol_step_ = 65;
    int remote_zone_ = 0;  // 0=none, 1=left_vol, 2=right_trig, 3=center
    int remote_right_taps_ = 0;
    uint32_t remote_right_tap_ms_ = 0;
    uint32_t remote_press_ms_ = 0;
    uint32_t remote_burst_ms_ = 0;
    bool remote_burst_active_ = false;
    int remote_center_taps_ = 0;
    uint32_t remote_center_tap_ms_ = 0;
    uint32_t remote_flash_until_ = 0;
    uint32_t remote_dot_hop_until_ = 0;
    uint32_t remote_banner_until_ = 0;
    int remote_banner_dx_ = 0;
    std::string remote_banner_;
    uint32_t last_remote_refresh_ = 0;

    lv_obj_t* meeting_overlay_ = nullptr;
    lv_obj_t* mtg_time_label_ = nullptr;
    lv_obj_t* mtg_sub_label_ = nullptr;
    lv_obj_t* mtg_card_ = nullptr;
    lv_obj_t* mtg_card_title_ = nullptr;
    lv_obj_t* mtg_card_body_ = nullptr;
    lv_obj_t* mtg_feishu_label_ = nullptr;
    bool meeting_active_ = false;
    bool meeting_dimmed_ = false;
    int meeting_saved_bri_ = 80;
    float meeting_cur_bri_ = 80.0f;
    float meeting_wave_lvl_ = 0.0f;
    float meeting_hold_prog_ = 0.0f;
    float meeting_spin_deg_ = 0.0f;
    uint32_t meeting_last_touch_ms_ = 0;
    uint32_t meeting_last_bri_ms_ = 0;
    uint32_t meeting_press_ms_ = 0;
    bool meeting_long_fired_ = false;
    bool meeting_result_seen_ = false;
    uint32_t meeting_result_since_ = 0;
    zongzhu_meeting::State meeting_drawn_state_ = zongzhu_meeting::State::Idle;

    bool pendant_active_ = false;
    bool pendant_low_batt_ = false;
    int pendant_saved_bri_ = 75;
    float pendant_cur_bri_ = 75.0f;
    uint32_t pendant_last_bri_ms_ = 0;
    uint32_t pendant_last_batt_ms_ = 0;
    uint32_t pendant_next_switch_ms_ = 0;
    eyes::Mood pendant_pool_[21] = {};
    int pendant_pool_pos_ = 21;
    std::function<void(bool)> on_pendant_mode_;

    uint32_t refreshes_ = 0, renders_ = 0, max_gap_ms_ = 0, last_stat_ = 0;
    int64_t draw_us_ = 0, max_draw_us_ = 0;
    uint32_t draws_ = 0;
    eyes::Face face_ = eyes::FaceFor(eyes::Mood::Idle, 0);
    eyes::Mood mood_ = eyes::Mood::Idle;
    Layout layout_ = Layout::Large;
    lv_timer_t* frame_timer_ = nullptr;
    lv_timer_t* performance_timer_ = nullptr;
    uint32_t last_tick_ = 0;

    std::string last_text_;

    uint32_t next_blink_ = 2500, blink_start_ = 0;
    bool blinking_ = false, double_blink_ = false;

    uint32_t next_glance_ = 1500;
    float glance_x_ = 0, glance_y_ = 0;
    float gaze_x_ = 0, gaze_y_ = 0;
    std::atomic<float> tilt_x_{0}, tilt_y_{0};
    std::atomic<bool> dizzy_{false};
    std::atomic<uint8_t> pending_imu_event_{0};
    std::atomic<bool> answer_motion_{false}, dizzy_started_{false};
    bool face_down_sleep_ = false;
    bool upside_down_ = false;

    eyes::Mood reaction_ = eyes::Mood::Idle;
    uint32_t reaction_until_ = 0;
    std::function<void()> on_touch_;
    std::function<void(eyes::Mood)> on_reaction_;
    std::function<void()> on_reconfig_wifi_;

    enum class Gesture { None, Horizontal, Vertical, Follow, Pet };
    lv_indev_t* touch_ = nullptr;
    bool pressed_ = false, committed_ = false;
    Gesture gesture_ = Gesture::None;
    lv_point_t press_point_{}, touch_point_{};
    uint32_t press_time_ = 0, pending_tap_ = 0;
    lv_point_t pending_tap_point_{};
    int pet_last_x_ = 0;
    size_t browse_index_ = 0;

    void ApplyMonochrome() {
        for (auto obj : {lv_screen_active(), container_, bottom_bar_}) {
            lv_obj_set_style_bg_color(obj, lv_color_black(), 0);
            lv_obj_set_style_bg_image_src(obj, nullptr, 0);
        }
        lv_obj_set_style_bg_opa(top_bar_, LV_OPA_TRANSP, 0);
        for (auto label :
             {status_label_, notification_label_, network_label_, mute_label_, battery_label_}) {
            lv_obj_set_style_text_color(label, lv_color_hex(0xCCCCCC), 0);
        }
        lv_obj_set_style_text_color(chat_message_label_, lv_color_white(), 0);
    }

    static void FitLabel(lv_obj_t* label, int width, int lines = 1) {
        const auto* font = lv_obj_get_style_text_font(label, LV_PART_MAIN);
        const int line_space = lv_obj_get_style_text_line_space(label, LV_PART_MAIN);
        lv_obj_set_size(label, width, lines * lv_font_get_line_height(font) +
                                         (lines - 1) * line_space);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
        lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
    }

    static void SetTextIfChanged(lv_obj_t* label, const char* text) {
        if (std::strcmp(lv_label_get_text(label), text) != 0)
            lv_label_set_text(label, text);
    }

    static lv_obj_t* MakeReadingRow(lv_obj_t* parent) {
        auto* row = lv_obj_create(parent);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, 320, 112);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_pad_column(row, 14, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                             LV_FLEX_ALIGN_CENTER);
        return row;
    }

    void ApplyLayout(Layout layout) {
        if (layout_ != layout)
            last_face_paint_ = lv_tick_get() - 30;
        layout_ = layout;
        const auto& spec = Spec(layout);
        lv_obj_set_size(emoji_box_, screen_.width, spec.box_h);
        lv_obj_align(emoji_box_, LV_ALIGN_TOP_MID, 0, spec.box_y);
        const bool small = layout == Layout::Small;
        lv_obj_set_height(bottom_bar_, small ? screen_.text_h_small : screen_.text_h);
        lv_obj_align(bottom_bar_, LV_ALIGN_TOP_MID, 0, small ? screen_.text_y_small : screen_.text_y);
    }

    void ShowChat() {
        lv_anim_delete(chat_message_label_, nullptr);
        const bool visible = !boot_animating_ && !last_text_.empty();
        SpiLcdDisplay::SetChatMessage("system", visible ? last_text_.c_str() : "");
        ApplyLayout(visible ? Layout::Small : Layout::Large);
        lv_obj_set_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN, !visible);
        lv_obj_align(chat_message_label_, LV_ALIGN_TOP_MID, 0, 0);
    }

    // Complete 1-to-1 mapping for all 21 standard Xiaozhi emotions + internal actions.
    static eyes::Mood MoodFor(const char* name) {
        using eyes::Mood;
        struct Alias {
            const char* name;
            Mood mood;
        };
        static constexpr Alias kAliases[] = {
            {"neutral", Mood::Idle},         {"idle", Mood::Idle},
            {"resting", Mood::Resting},      {"listening", Mood::Listening},
            {"speaking", Mood::Speaking},    {"thinking", Mood::Thinking},
            {"happy", Mood::Happy},          {"laughing", Mood::Laughing},
            {"funny", Mood::Funny},          {"sad", Mood::Sad},
            {"angry", Mood::Angry},          {"crying", Mood::Crying},
            {"loving", Mood::Loving},        {"embarrassed", Mood::Embarrassed},
            {"surprised", Mood::Surprised},  {"shocked", Mood::Shocked},
            {"winking", Mood::Winking},      {"cool", Mood::Cool},
            {"relaxed", Mood::Relaxed},      {"delicious", Mood::Delicious},
            {"kissy", Mood::Kissy},          {"confident", Mood::Confident},
            {"sleepy", Mood::Sleepy},        {"silly", Mood::Silly},
            {"confused", Mood::Confused},    {"dizzy", Mood::Dizzy},
            // Performance tool aliases
            {"singing", Mood::Laughing},     {"dancing", Mood::Cool},
            {"rapper", Mood::Confident},     {"basketball", Mood::Funny},
        };
        if (name) {
            for (const auto& alias : kAliases) {
                if (!strcmp(name, alias.name))
                    return alias.mood;
            }
        }
        switch (Application::GetInstance().GetDeviceState()) {
            case kDeviceStateListening:  return Mood::Listening;
            case kDeviceStateSpeaking:
            case kDeviceStateNotifying:  return Mood::Speaking;
            case kDeviceStateConnecting: return Mood::Thinking;
            default:                     return Mood::Idle;
        }
    }

    static const char* MoodLabel(eyes::Mood m) {
        using eyes::Mood;
        switch (m) {
            case Mood::Happy:       return "开心 Happy";
            case Mood::Laughing:    return "大笑 Laughing";
            case Mood::Funny:       return "滑稽 Funny";
            case Mood::Sad:         return "难过 Sad";
            case Mood::Angry:       return "生气 Angry";
            case Mood::Crying:      return "哭泣 Crying";
            case Mood::Loving:      return "喜爱 Loving";
            case Mood::Embarrassed: return "害羞 Embarrassed";
            case Mood::Surprised:   return "惊讶 Surprised";
            case Mood::Shocked:     return "震惊 Shocked";
            case Mood::Thinking:    return "思考 Thinking";
            case Mood::Winking:     return "眨眼 Winking";
            case Mood::Cool:        return "耍酷 Cool";
            case Mood::Relaxed:     return "惬意 Relaxed";
            case Mood::Delicious:   return "美味 Delicious";
            case Mood::Kissy:       return "亲亲 Kissy";
            case Mood::Confident:   return "自信 Confident";
            case Mood::Sleepy:      return "困倦 Sleepy";
            case Mood::Silly:       return "呆萌 Silly";
            case Mood::Confused:    return "困惑 Confused";
            case Mood::Dizzy:       return "眩晕 Dizzy";
            case Mood::Resting:     return "待机 Resting";
            default:                return "平静 Neutral";
        }
    }

    void React(eyes::Mood mood, uint32_t now, uint32_t duration_ms = 2400) {
        reaction_ = mood;
        reaction_until_ = now + duration_ms;
        last_activity_ = now;
        idle_resting_entered_ = false;
        if (on_reaction_)
            on_reaction_(mood);
    }

    void ConsumeImuEvents(uint32_t now) {
        if (dizzy_started_.exchange(false, std::memory_order_relaxed)) {
            if (reminder_active_) {
                DismissReminderAlert();
            } else if (pendant_active_) {
                TriggerPendantSurprise(now);
            } else if (!answer_active_ && !sheet_active_ && !weather_active_ && !clock_active_ &&
                       !level_active_ && !decibel_active_ && !pomodoro_active_ && !remote_active_ &&
                       !meeting_active_ && !wifi_prov_active_) {
                React(eyes::Mood::Dizzy, now, 2800);
            }
        }
        const uint8_t code = pending_imu_event_.exchange(0, std::memory_order_relaxed);
        if (!code)
            return;
        const auto ev = static_cast<ImuEvent>(code - 1);
        if (reminder_active_ && (ev == ImuEvent::Jolt || ev == ImuEvent::Spin || ev == ImuEvent::FaceDownExit)) {
            DismissReminderAlert();
            return;
        }
        if (answer_active_)
            return;
        if (ev == ImuEvent::PendantEnter) {
            EnterPendantMode(now);
            return;
        }
        if (ev == ImuEvent::PendantExitStill) {
            if (pendant_active_)
                ExitPendantModeLocked();
            return;
        }
        if (pendant_active_) {
            if (ev == ImuEvent::Jolt) {
                TriggerPendantSurprise(now);
            }
            return;
        }
        switch (ev) {
            case ImuEvent::FaceDownEnter:
                if (pomodoro_active_ || pomodoro_running_ || pomodoro_remaining_s_ < pomodoro_total_s_) {
                    SetPomodoroVisible(true);
                    if (pomodoro_remaining_s_ <= 0)
                        pomodoro_remaining_s_ = pomodoro_total_s_;
                    pomodoro_running_ = true;
                    pomodoro_last_tick_ms_ = now;
                    break;
                }
                face_down_sleep_ = true;
                SetClockVisible(false);
                SetSheetVisible(false);
                break;
            case ImuEvent::FaceDownExit:
                if (pomodoro_active_) {
                    pomodoro_running_ = false;
                    break;
                }
                face_down_sleep_ = false;
                SetClockVisible(false);
                React(eyes::Mood::Surprised, now, 2200);
                break;
            case ImuEvent::UpsideDownEnter:
                upside_down_ = true;
                SetClockVisible(false);
                break;
            case ImuEvent::UpsideDownExit:
                upside_down_ = false;
                React(eyes::Mood::Confused, now, 1800);
                break;
            case ImuEvent::Jolt:
                if (dizzy_.load(std::memory_order_relaxed))
                    break;
                SetClockVisible(false);
                React(eyes::Mood::Shocked, now, 2200);
                break;
            case ImuEvent::Spin:
                SetClockVisible(false);
                React(eyes::Mood::Cool, now, 2600);
                break;
            default:
                break;
        }
    }

    eyes::Mood CurrentMood(uint32_t now) const {
        if (dizzy_.load(std::memory_order_relaxed))
            return eyes::Mood::Dizzy;
        if (face_down_sleep_)
            return eyes::Mood::Sleepy;
        if (upside_down_)
            return eyes::Mood::Silly;
        if (static_cast<int32_t>(reaction_until_ - now) > 0)
            return reaction_;
        if (idle_resting_entered_ && Application::GetInstance().GetDeviceState() == kDeviceStateIdle)
            return eyes::Mood::Resting;
        return mood_;
    }

    void PollTouch(uint32_t now) {
        static constexpr int kLockPx = 14;
        static constexpr int kSwipePx = 58;
        static constexpr uint32_t kFollowAfterMs = 220;
        static constexpr uint32_t kLongPressMs = 650;
        static constexpr uint32_t kDoubleTapMs = 280;

        if (!touch_) {
            for (auto indev = lv_indev_get_next(nullptr); indev; indev = lv_indev_get_next(indev)) {
                if (lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER) {
                    touch_ = indev;
                    break;
                }
            }
            if (!touch_)
                return;
        }
        // Control Sheet open: swipe up anywhere (outside sliders) to return to previous screen.
        if (sheet_active_) {
            const bool down = lv_indev_get_state(touch_) == LV_INDEV_STATE_PRESSED;
            if (down) {
                last_activity_ = now;
                const bool on_slider =
                    (vol_slider_ && lv_obj_has_state(vol_slider_, LV_STATE_PRESSED)) ||
                    (bri_slider_ && lv_obj_has_state(bri_slider_, LV_STATE_PRESSED));
                if (on_slider) {
                    sheet_swiping_ = false;
                    return;
                }
                lv_indev_get_point(touch_, &touch_point_);
                if (!sheet_swiping_) {
                    sheet_swiping_ = true;
                    sheet_press_pt_ = touch_point_;
                } else if ((sheet_press_pt_.y - touch_point_.y) >= kSwipePx &&
                           std::abs(sheet_press_pt_.y - touch_point_.y) >
                               std::abs(touch_point_.x - sheet_press_pt_.x)) {
                    sheet_swiping_ = false;
                    CloseSheetToReturn();
                }
            } else {
                sheet_swiping_ = false;
            }
            return;
        }
        // Tap anywhere on Reminder alert to silence & dismiss.
        if (reminder_active_) {
            if (lv_indev_get_state(touch_) == LV_INDEV_STATE_PRESSED) {
                DismissReminderAlert();
                committed_ = true;
                pressed_ = true;
            } else {
                pressed_ = false;
            }
            return;
        }
        // Any touch in Pendant Mode immediately exits back to normal Xiaozhi standby.
        if (pendant_active_) {
            if (lv_indev_get_state(touch_) == LV_INDEV_STATE_PRESSED) {
                ExitPendantModeLocked();
                committed_ = true;
                pressed_ = true;
            } else {
                pressed_ = false;
            }
            return;
        }
        // Dual-arc BLE Remote: left arc volume drag, right arc 1/2/3-tap & burst, center swipe/double-tap
        if (remote_active_) {
            const int32_t cx = screen_.width / 2;
            const int32_t cy = screen_.width / 2;
            const bool down = lv_indev_get_state(touch_) == LV_INDEV_STATE_PRESSED;
            if (down) {
                lv_indev_get_point(touch_, &touch_point_);
                last_activity_ = now;
                if (!pressed_) {
                    pressed_ = true;
                    committed_ = false;
                    press_point_ = touch_point_;
                    remote_press_ms_ = now;
                    remote_burst_active_ = false;
                    remote_burst_ms_ = now;
                    if (touch_point_.x < cx - 72)
                        remote_zone_ = 1;
                    else if (touch_point_.x > cx + 72)
                        remote_zone_ = 2;
                    else
                        remote_zone_ = 3;
                }
                if (remote_zone_ == 1) {
                    const float norm = std::clamp(
                        static_cast<float>((cy + 130) - touch_point_.y) / 260.0f, 0.0f, 1.0f);
                    const int nv = static_cast<int>(std::lround(norm * 100.0f));
                    remote_vol_ = nv;
                    if (std::abs(nv - remote_vol_step_) >= 6) {
                        const bool up = nv > remote_vol_step_;
                        remote_vol_step_ = nv;
                        zongzhu_ble::BleHidService::Instance().SendConsumer(
                            up ? zongzhu_ble::kVolUp : zongzhu_ble::kVolDown);
                    }
                    RefreshRemote(now, true);
                } else if (remote_zone_ == 2 && !remote_music_mode_ &&
                           now - remote_press_ms_ >= 450) {
                    remote_burst_active_ = true;
                    committed_ = true;
                    if (now - remote_burst_ms_ >= 280) {
                        remote_burst_ms_ = now;
                        zongzhu_ble::BleHidService::Instance().SendConsumer(zongzhu_ble::kVolUp);
                        Application::GetInstance().PlaySound(Lang::Sounds::OGG_POPUP);
                        remote_flash_until_ = now + 140;
                        RefreshRemote(now, true);
                    }
                } else if (remote_zone_ == 3 && !committed_) {
                    const int dx = touch_point_.x - press_point_.x;
                    const int dy = touch_point_.y - press_point_.y;
                    if (dy >= kSwipePx && std::abs(dy) > std::abs(dx)) {
                        committed_ = true;
                        OpenSheetFromCurrent();
                    } else if (dx <= -52 && std::abs(dx) > std::abs(dy)) {
                        committed_ = true;
                        zongzhu_ble::BleHidService::Instance().SendConsumer(zongzhu_ble::kNextTrack);
                        FlashRemoteTrigger("next");
                    } else if (dx >= kSwipePx && std::abs(dx) > std::abs(dy)) {
                        committed_ = true;
                        SetRemoteVisible(false);
                    }
                }
            } else {
                if (pressed_ && !committed_) {
                    if (remote_zone_ == 2) {
                        ++remote_right_taps_;
                        remote_right_tap_ms_ = now;
                    } else if (remote_zone_ == 3) {
                        ++remote_center_taps_;
                        remote_center_tap_ms_ = now;
                    }
                }
                pressed_ = false;
                committed_ = false;
                remote_zone_ = 0;
                remote_burst_active_ = false;
            }
            if (remote_right_taps_ > 0 && now - remote_right_tap_ms_ >= 270) {
                const int taps = remote_right_taps_;
                remote_right_taps_ = 0;
                if (taps >= 3) {
                    zongzhu_ble::BleHidService::Instance().SendConsumer(zongzhu_ble::kPrevTrack);
                    FlashRemoteTrigger("prev");
                } else if (taps == 2) {
                    zongzhu_ble::BleHidService::Instance().SendConsumer(zongzhu_ble::kNextTrack);
                    FlashRemoteTrigger("next");
                } else {
                    const uint8_t key = remote_music_mode_ ? zongzhu_ble::kPlayPause : zongzhu_ble::kVolUp;
                    zongzhu_ble::BleHidService::Instance().SendConsumer(key);
                    if (!remote_music_mode_)
                        Application::GetInstance().PlaySound(Lang::Sounds::OGG_POPUP);
                    remote_flash_until_ = now + 200;
                    RefreshRemote(now, true);
                }
            }
            if (remote_center_taps_ > 0 && now - remote_center_tap_ms_ >= 270) {
                const int taps = remote_center_taps_;
                remote_center_taps_ = 0;
                if (taps >= 2) {
                    remote_music_mode_ = !remote_music_mode_;
                    RefreshRemote(now, true);
                }
            }
            return;
        }
        // Unified swipe-right to return to Eyes from Weather / Clock / Level / Decibel / Pomodoro / Answer / Meeting.
        if (weather_active_ || clock_active_ || level_active_ || decibel_active_ ||
            pomodoro_active_ || answer_active_ || meeting_active_) {
            const bool down = lv_indev_get_state(touch_) == LV_INDEV_STATE_PRESSED;
            if (down) {
                lv_indev_get_point(touch_, &touch_point_);
                last_activity_ = now;
                if (meeting_active_) {
                    meeting_last_touch_ms_ = now;
                    WakeMeetingBrightness();
                }
                if (!pressed_) {
                    pressed_ = true;
                    committed_ = false;
                    press_point_ = touch_point_;
                    press_time_ = now;
                    meeting_press_ms_ = now;
                    meeting_long_fired_ = false;
                } else if (!committed_ && !lv_indev_get_scroll_obj(touch_) &&
                           (touch_point_.y - press_point_.y) >= kSwipePx &&
                           std::abs(touch_point_.y - press_point_.y) >
                               std::abs(touch_point_.x - press_point_.x)) {
                    committed_ = true;
                    meeting_hold_prog_ = 0.0f;
                    OpenSheetFromCurrent();
                } else if (!committed_ && (touch_point_.x - press_point_.x) >= kSwipePx &&
                           (touch_point_.x - press_point_.x) >=
                               std::abs(touch_point_.y - press_point_.y)) {
                    committed_ = true;
                    meeting_hold_prog_ = 0.0f;
                    SetWeatherVisible(false);
                    SetClockVisible(false);
                    SetLevelVisible(false);
                    SetDecibelVisible(false);
                    SetPomodoroVisible(false);
                    SetAnswerVisible(false);
                    SetRemoteVisible(false);
                    SetMeetingVisible(false);
                } else if (pomodoro_active_ && !committed_ && now - press_time_ >= 1200 &&
                           std::abs(touch_point_.x - press_point_.x) < 16 &&
                           std::abs(touch_point_.y - press_point_.y) < 16 &&
                           (pomodoro_running_ || pomodoro_remaining_s_ < pomodoro_total_s_)) {
                    pomodoro_running_ = false;
                    pomodoro_remaining_s_ = pomodoro_total_s_;
                    committed_ = true;
                    SetPomodoroVisible(false);
                } else if (meeting_active_ && !committed_ && !meeting_long_fired_) {
                    const auto st = zongzhu_meeting::MeetingService::Instance().GetState();
                    if (st == zongzhu_meeting::State::Recording || st == zongzhu_meeting::State::Paused) {
                        const uint32_t held = now - meeting_press_ms_;
                        if (held >= 180) {
                            meeting_hold_prog_ = std::min(1.0f, static_cast<float>(held - 180) / 1320.0f);
                        }
                        if (held >= 1500) {
                            meeting_long_fired_ = true;
                            committed_ = true;
                            meeting_hold_prog_ = 0.0f;
                            zongzhu_meeting::MeetingService::Instance().EndAndSummarize();
                        }
                    }
                }
            } else {
                if (pressed_ && !committed_) {
                    if (pomodoro_active_) {
                        if (pomodoro_remaining_s_ <= 0)
                            pomodoro_remaining_s_ = pomodoro_total_s_;
                        pomodoro_running_ = !pomodoro_running_;
                        pomodoro_last_tick_ms_ = now;
                    } else if (answer_active_) {
                        if (answer_phase_ == AnswerPhase::Ready || answer_phase_ == AnswerPhase::Result)
                            BeginAnswerSpin(now);
                    } else if (meeting_active_) {
                        HandleMeetingTap(true);
                    }
                }
                meeting_hold_prog_ = 0.0f;
                pressed_ = false;
                committed_ = false;
            }
            return;
        }

        if (pending_tap_ && now - pending_tap_ > kDoubleTapMs) {
            pending_tap_ = 0;
            const auto& spec = Spec(layout_);
            const int eye_cy = spec.box_y + spec.center_y;
            const int half_x = static_cast<int>(eyes::kHomeX * spec.scale);
            const int hit_x = static_cast<int>(65 * spec.scale);
            const int hit_y = static_cast<int>(85 * spec.scale);
            const bool poked_eye =
                std::abs(pending_tap_point_.y - eye_cy) <= hit_y &&
                (std::abs(pending_tap_point_.x - (CenterX() - half_x)) <= hit_x ||
                 std::abs(pending_tap_point_.x - (CenterX() + half_x)) <= hit_x);
            React(poked_eye ? eyes::Mood::Angry : eyes::Mood::Happy, now, 2200);
        }
        const bool down = lv_indev_get_state(touch_) == LV_INDEV_STATE_PRESSED;
        if (down)
            lv_indev_get_point(touch_, &touch_point_);
        if (down && !pressed_) {
            pressed_ = true;
            committed_ = false;
            gesture_ = Gesture::None;
            press_point_ = touch_point_;
            press_time_ = now;
            pet_last_x_ = touch_point_.x;
            last_activity_ = now;
            idle_resting_entered_ = false;
            if (on_touch_)
                on_touch_();
            if (clock_active_) {
                SetClockVisible(false);
                committed_ = true;
            }
            return;
        }
        if (!down) {
            if (pressed_ && !committed_ && gesture_ == Gesture::None) {
                if (pending_tap_) {
                    pending_tap_ = 0;
                    React(eyes::Mood::Winking, now, 2200);
                } else {
                    pending_tap_ = std::max<uint32_t>(now, 1);
                    pending_tap_point_ = press_point_;
                }
            }
            pressed_ = false;
            gesture_ = Gesture::None;
            return;
        }
        last_activity_ = now;
        const int dx = touch_point_.x - press_point_.x;
        const int dy = touch_point_.y - press_point_.y;
        const bool in_forehead = press_point_.y < screen_.width * 36 / 100;
        if (gesture_ == Gesture::None && std::max(std::abs(dx), std::abs(dy)) >= kLockPx) {
            if (in_forehead && std::abs(dx) >= std::abs(dy)) {
                gesture_ = Gesture::Pet;
            } else if (now - press_time_ >= kFollowAfterMs) {
                gesture_ = Gesture::Follow;
            } else {
                gesture_ = std::abs(dx) >= std::abs(dy) ? Gesture::Horizontal : Gesture::Vertical;
            }
        }
        if (gesture_ == Gesture::Pet) {
            const int step = touch_point_.x - pet_last_x_;
            if (std::abs(step) >= 12) {
                pet_last_x_ = touch_point_.x;
                React(eyes::Mood::Loving, now, 2800);
                committed_ = true;
            }
            return;
        }
        if (committed_)
            return;
        if (gesture_ == Gesture::Horizontal && std::abs(dx) >= kSwipePx) {
            using eyes::Mood;
            static constexpr Mood kBrowse[21] = {
                Mood::Idle,      Mood::Happy,       Mood::Laughing,  Mood::Funny,     Mood::Sad,
                Mood::Angry,     Mood::Crying,      Mood::Loving,    Mood::Embarrassed, Mood::Surprised,
                Mood::Shocked,   Mood::Thinking,    Mood::Winking,   Mood::Cool,      Mood::Relaxed,
                Mood::Delicious, Mood::Kissy,       Mood::Confident, Mood::Sleepy,    Mood::Silly,
                Mood::Confused,
            };
            browse_index_ = (browse_index_ + (dx > 0 ? 1 : 20)) % 21;
            const auto chosen = kBrowse[browse_index_];
            React(chosen, now, 3200);
            ShowNotification(MoodLabel(chosen), 1500);
            committed_ = true;
        } else if (gesture_ == Gesture::Vertical && std::abs(dy) >= kSwipePx) {
            if (dy > 0) {
                // Swipe down from any screen -> open System / Wi-Fi Control Sheet
                OpenSheetFromCurrent();
            } else {
                React(eyes::Mood::Surprised, now, 2600);
            }
            committed_ = true;
        } else if (gesture_ == Gesture::None && now - press_time_ >= kLongPressMs) {
            React(eyes::Mood::Shocked, now, 2400);
            committed_ = true;
            gesture_ = Gesture::Follow;
        }
    }

    float BlinkFactor(uint32_t now, eyes::Mood mood) {
        using eyes::Mood;
        static constexpr uint32_t kClose = 70, kHold = 30, kOpen = 140;
        const bool no_blink = mood == Mood::Happy || mood == Mood::Laughing || mood == Mood::Sleepy ||
                              mood == Mood::Relaxed || mood == Mood::Dizzy || mood == Mood::Surprised ||
                              mood == Mood::Shocked || mood == Mood::Loving || mood == Mood::Embarrassed ||
                              mood == Mood::Winking || mood == Mood::Delicious || mood == Mood::Kissy;
        if (!blinking_) {
            if (static_cast<int32_t>(now - next_blink_) < 0 || no_blink)
                return 1.0f;
            blinking_ = true;
            blink_start_ = now;
        }
        const uint32_t age = now - blink_start_;
        float k;
        if (age < kClose)
            k = 1.0f - static_cast<float>(age) / kClose;
        else if (age < kClose + kHold)
            k = 0;
        else if (age < kClose + kHold + kOpen)
            k = static_cast<float>(age - kClose - kHold) / kOpen;
        else {
            blinking_ = false;
            if (!double_blink_ && esp_random() % 5 == 0) {
                double_blink_ = true;
                next_blink_ = now + 90;
            } else {
                double_blink_ = false;
                next_blink_ = now + (mood == Mood::Resting ? 3800 : 2600) + esp_random() % 3400;
            }
            return 1.0f;
        }
        return std::max(0.06f, k);
    }

    void UpdateGaze(uint32_t now, float dt, eyes::Mood mood, float center_y) {
        using eyes::Mood;
        const bool glancing = mood == Mood::Idle || mood == Mood::Resting ||
                              mood == Mood::Listening || mood == Mood::Speaking;
        if (static_cast<int32_t>(now - next_glance_) >= 0) {
            next_glance_ = now + (mood == Mood::Resting ? 2400 : 1200) + esp_random() % 2300;
            const bool home = !glancing || esp_random() % 3 == 0;
            const float amp = mood == Mood::Resting ? 0.35f : 0.7f;
            glance_x_ = home ? 0 : ((esp_random() % 1000) / 1000.0f - 0.5f) * amp;
            glance_y_ = home ? 0 : ((esp_random() % 1000) / 1000.0f - 0.5f) * (amp * 0.6f);
        }
        float gx = tilt_x_.load(std::memory_order_relaxed) + glance_x_;
        float gy = tilt_y_.load(std::memory_order_relaxed) + glance_y_;
        if (pressed_ && gesture_ == Gesture::Follow) {
            gx = (touch_point_.x - CenterX()) / screen_.follow_px;
            gy = (touch_point_.y - center_y) / screen_.follow_px;
        }
        const float k = eyes::Ease(dt, pressed_ ? 14 : (mood == Mood::Resting ? 8 : 18));
        gaze_x_ += (std::clamp(gx, -1.0f, 1.0f) - gaze_x_) * k;
        gaze_y_ += (std::clamp(gy, -1.0f, 1.0f) - gaze_y_) * k;
    }

    EyeGeom ComputeEye(const eyes::Shape& s, float home_x, float center_y, float scale, float blink,
                       uint32_t now, int index, eyes::Mood mood) const {
        EyeGeom g;
        const float shape_weight = 1.0f - std::min(1.0f, std::fabs(s.arc));
        g.cx = std::lround(home_x + (s.dx + gaze_x_ * 34) * scale);
        g.cy = std::lround(center_y + (s.dy + gaze_y_ * 26) * scale);
        int32_t x1 = g.cx, y1 = g.cy, x2 = g.cx, y2 = g.cy;
        auto grow = [&](int32_t l, int32_t t, int32_t r, int32_t b) {
            x1 = std::min(x1, l);
            y1 = std::min(y1, t);
            x2 = std::max(x2, r);
            y2 = std::max(y2, b);
        };
        if (shape_weight >= 0.03f) {
            g.w = std::max<int32_t>(4, std::lround(s.w * scale));
            g.h = std::max<int32_t>(4, std::lround(s.h * scale * blink * shape_weight));
            g.body_opa = std::lround(255 * shape_weight);
            g.tilt10 = g.h > g.w ? std::lround(s.tilt * 10) : 0;
            const int32_t reach = std::max(g.w, g.h) / 2 + 2;
            grow(g.cx - reach, g.cy - reach, g.cx + reach, g.cy + reach);
            if (s.lid >= 0.01f) {
                const float edge = g.cy - g.h / 2.0f + s.lid * g.h;
                const float slope = std::tan(s.lid_tilt * 0.0174533f) * g.w / 2;
                g.lid_on = 1;
                g.lid_l = std::lround(edge - slope);
                g.lid_r = std::lround(edge + slope);
            }
            const int32_t d = std::min(g.w, g.h);
            if (s.spin >= 0.05f && d >= 20) {
                g.swirl_opa = std::lround(255 * s.spin);
                g.swirl_d = d;
                g.swirl_rot = static_cast<int32_t>(now * 0.42f) % 360 + index * 90;
            }
            if (s.ring >= 0.05f && d >= 28) {
                g.ring_opa = std::lround(255 * s.ring);
                g.ring_r = std::lround(d * 0.27f);
            }
        }
        const float arc_weight = std::min(1.0f, std::fabs(s.arc));
        if (arc_weight >= 0.03f) {
            g.cap_up = s.arc > 0;
            g.cap_opa = std::lround(255 * arc_weight);
            g.cap_d = std::max<int32_t>(10, std::lround(s.w * scale));
            g.cap_w = std::max<int32_t>(3, std::lround(g.cap_d * (g.cap_up ? 0.22f : 0.085f)));
            g.cap_cy = g.cy + std::lround(g.cap_d * (g.cap_up ? 0.22f : -0.28f));
            g.cap_rot = std::lround(s.tilt);
            const int32_t r = g.cap_d / 2 + 2;
            grow(g.cx - r, g.cap_cy - r, g.cx + r, g.cap_cy + r);
        }
        // Monochrome manga-style '///' blush strokes beneath each eye
        if (s.blush >= 0.05f) {
            g.blush_opa = std::lround(220 * std::min(1.0f, s.blush));
            g.blush_w = std::max<int32_t>(16, std::lround(36 * scale));
            g.blush_cx = g.cx + std::lround((index == 0 ? -18 : 18) * scale);
            g.blush_cy = g.cy + std::lround(62 * scale);
            grow(g.blush_cx - g.blush_w, g.blush_cy - 14, g.blush_cx + g.blush_w, g.blush_cy + 14);
        }
        // Falling monochrome teardrop for Crying
        if (s.tear >= 0.05f) {
            g.tear_opa = std::lround(255 * std::min(1.0f, s.tear));
            g.tear_r = std::max<int32_t>(4, std::lround(7 * scale));
            const float cycle = std::fmod((now * 0.0018f) + index * 0.45f, 1.0f);
            g.tear_x = g.cx + std::lround((index == 0 ? -24 : 24) * scale);
            g.tear_y = g.cy + std::lround((42 + cycle * 54) * scale);
            grow(g.tear_x - g.tear_r - 2, g.tear_y - g.tear_r * 2 - 2,
                 g.tear_x + g.tear_r + 2, g.tear_y + g.tear_r + 2);
        }
        // Floating monochrome 'Z z' above right eye for Sleepy
        if (index == 1 && mood == eyes::Mood::Sleepy) {
            g.zzz_opa = 210;
            g.zzz_phase = static_cast<int32_t>((now / 60) % 24);
            g.zzz_x = g.cx + std::lround(44 * scale);
            g.zzz_y = g.cy - std::lround((48 + g.zzz_phase * 1.4f) * scale);
            grow(g.zzz_x - 16, g.zzz_y - 26, g.zzz_x + 28, g.zzz_y + 16);
        }
        g.box = {x1, y1, x2, y2};
        return g;
    }

    MouthGeom ComputeMouth(eyes::Mood mood, float center_y, float scale) const {
        using eyes::Mood;
        MouthGeom m;
        const bool speaking = (mood == Mood::Speaking) || (voice_level_ > 0.03f);
        if (layout_ == Layout::Small && !speaking)
            return m;
        m.cx = CenterX() + std::lround(gaze_x_ * 14 * scale);
        m.cy = std::lround(center_y + (layout_ == Layout::Small ? 56.0f : 86.0f) * scale + gaze_y_ * 10 * scale);
        if (speaking) {
            const float v = std::clamp(voice_level_, 0.0f, 1.0f);
            m.style = 1; m.opa = 255;
            m.w = std::max<int32_t>(18, std::lround((28.0f + v * 36.0f) * scale));
            m.h = std::max<int32_t>(6, std::lround((7.0f + v * 38.0f) * scale));
        } else {
            switch (mood) {
                case Mood::Laughing:
                    m.style = 5; m.opa = 255;
                    m.w = std::lround(52 * scale); m.h = std::lround(28 * scale);
                    break;
                case Mood::Happy:
                case Mood::Winking:
                case Mood::Confident:
                case Mood::Relaxed:
                    m.style = 2; m.opa = 240;
                    m.w = std::lround(44 * scale); m.h = std::lround(20 * scale);
                    break;
                case Mood::Loving:
                case Mood::Embarrassed:
                    m.style = 4; m.opa = 240;
                    m.w = std::lround(42 * scale); m.h = std::lround(16 * scale);
                    break;
                case Mood::Delicious:
                    m.style = 7; m.opa = 255;
                    m.w = std::lround(46 * scale); m.h = std::lround(22 * scale);
                    break;
                case Mood::Kissy:
                    m.style = 8; m.opa = 255;
                    m.w = std::lround(22 * scale); m.h = std::lround(26 * scale);
                    break;
                case Mood::Cool:
                case Mood::Funny:
                    m.style = 6; m.opa = 240;
                    m.w = std::lround(40 * scale); m.h = std::lround(16 * scale);
                    break;
                case Mood::Surprised:
                    m.style = 1; m.opa = 255;
                    m.w = std::lround(24 * scale); m.h = std::lround(28 * scale);
                    break;
                case Mood::Shocked:
                    m.style = 1; m.opa = 255;
                    m.w = std::lround(34 * scale); m.h = std::lround(42 * scale);
                    break;
                case Mood::Silly:
                    m.style = 1; m.opa = 230;
                    m.w = std::lround(16 * scale); m.h = std::lround(16 * scale);
                    break;
                case Mood::Sad:
                case Mood::Angry:
                    m.style = 3; m.opa = 230;
                    m.w = std::lround(36 * scale); m.h = std::lround(16 * scale);
                    break;
                case Mood::Crying:
                case Mood::Confused:
                    m.style = 9; m.opa = 240;
                    m.w = std::lround(42 * scale); m.h = std::lround(16 * scale);
                    break;
                case Mood::Thinking:
                    m.style = 10; m.opa = 210;
                    m.w = std::lround(18 * scale); m.h = std::lround(6 * scale);
                    break;
                default:
                    return m;
            }
        }
        const int32_t rx = m.w / 2 + 8;
        const int32_t ry = m.h / 2 + 14;
        m.box = {m.cx - rx, m.cy - ry, m.cx + rx, m.cy + ry};
        return m;
    }

    void Draw(lv_layer_t* layer) {
        const int64_t start = esp_timer_get_time();
        lv_area_t origin;
        lv_obj_get_coords(canvas_, &origin);
        if (was_illustrated_) {
            lv_draw_image_dsc_t image;
            lv_draw_image_dsc_init(&image);
            image.src = &face_image_;
            const lv_area_t area = {origin.x1, origin.y1,
                                    origin.x1 + face_image_.header.w - 1,
                                    origin.y1 + face_image_.header.h - 1};
            lv_draw_image(layer, &image, &area);
        } else {
            for (const auto& g : geom_)
                DrawEye(layer, g, origin.x1, origin.y1);
            if (mouth_geom_.opa > 0)
                DrawMouth(layer, mouth_geom_, origin.x1, origin.y1);
        }
        const int64_t spent = esp_timer_get_time() - start;
        draw_us_ += spent;
        max_draw_us_ = std::max(max_draw_us_, spent);
        ++draws_;
    }

    static void DrawEye(lv_layer_t* layer, const EyeGeom& g, int32_t ox, int32_t oy) {
        const int32_t cx = ox + g.cx, cy = oy + g.cy;
        if (g.body_opa > 0) {
            if (g.tilt10 == 0) {
                lv_draw_rect_dsc_t body;
                lv_draw_rect_dsc_init(&body);
                body.bg_color = lv_color_white();
                body.bg_opa = g.body_opa;
                body.radius = LV_RADIUS_CIRCLE;
                const lv_area_t area = {cx - g.w / 2, cy - g.h / 2, cx - g.w / 2 + g.w - 1,
                                        cy - g.h / 2 + g.h - 1};
                lv_draw_rect(layer, &body, &area);
            } else {
                const float a = g.tilt10 * 0.00174533f;
                const float half = (g.h - g.w) / 2.0f;
                lv_draw_line_dsc_t line;
                lv_draw_line_dsc_init(&line);
                line.color = lv_color_white();
                line.opa = g.body_opa;
                line.width = g.w;
                line.round_start = line.round_end = 1;
                line.p1 = {static_cast<lv_value_precise_t>(cx - std::sin(a) * half),
                           static_cast<lv_value_precise_t>(cy + std::cos(a) * half)};
                line.p2 = {static_cast<lv_value_precise_t>(cx + std::sin(a) * half),
                           static_cast<lv_value_precise_t>(cy - std::cos(a) * half)};
                lv_draw_line(layer, &line);
            }
            if (g.ring_opa > 0 && g.ring_r > 4) {
                lv_draw_rect_dsc_t hole;
                lv_draw_rect_dsc_init(&hole);
                hole.bg_color = lv_color_black();
                hole.bg_opa = g.ring_opa;
                hole.radius = LV_RADIUS_CIRCLE;
                const lv_area_t ha = {cx - g.ring_r, cy - g.ring_r, cx + g.ring_r, cy + g.ring_r};
                lv_draw_rect(layer, &hole, &ha);
            }
            if (g.lid_on) {
                const int32_t reach = std::max(g.w, g.h) / 2 + 2;
                const lv_value_precise_t l = cx - reach, r = cx + reach, top = cy - reach;
                const float k = static_cast<float>(g.lid_r - g.lid_l) / std::max<int32_t>(1, g.w);
                const lv_value_precise_t yl = oy + g.lid_l - k * (reach - g.w / 2);
                const lv_value_precise_t yr = oy + g.lid_r + k * (reach - g.w / 2);
                lv_draw_triangle_dsc_t tri;
                lv_draw_triangle_dsc_init(&tri);
                tri.color = lv_color_black();
                tri.opa = LV_OPA_COVER;
                tri.p[0] = {l, top};
                tri.p[1] = {r, top};
                tri.p[2] = {r, yr};
                lv_draw_triangle(layer, &tri);
                tri.p[1] = {r, yr};
                tri.p[2] = {l, yl};
                lv_draw_triangle(layer, &tri);
            }
            if (g.swirl_opa > 0) {
                lv_draw_arc_dsc_t arc;
                lv_draw_arc_dsc_init(&arc);
                arc.color = lv_color_black();
                arc.opa = g.swirl_opa;
                arc.center = {cx, cy};
                arc.width = std::max<int32_t>(3, g.swirl_d / 11);
                arc.rounded = 1;
                for (int r = 0; r < 2; ++r) {
                    const int32_t turn = r ? 360 - g.swirl_rot % 360 : g.swirl_rot;
                    arc.radius = static_cast<uint16_t>(g.swirl_d * (r ? 0.2f : 0.37f));
                    arc.start_angle = turn;
                    arc.end_angle = turn + (r ? 220 : 260);
                    lv_draw_arc(layer, &arc);
                }
            }
        }
        if (g.cap_opa > 0) {
            lv_draw_arc_dsc_t arc;
            lv_draw_arc_dsc_init(&arc);
            arc.color = lv_color_white();
            arc.opa = g.cap_opa;
            arc.center = {cx, oy + g.cap_cy};
            arc.radius = static_cast<uint16_t>(g.cap_d / 2);
            arc.width = g.cap_w;
            arc.rounded = 1;
            arc.start_angle = (g.cap_up ? 182 : 32) + g.cap_rot;
            arc.end_angle = (g.cap_up ? 358 : 148) + g.cap_rot;
            lv_draw_arc(layer, &arc);
        }
        // Pure white '///' blush hash marks
        if (g.blush_opa > 0) {
            lv_draw_line_dsc_t ln;
            lv_draw_line_dsc_init(&ln);
            ln.color = lv_color_white();
            ln.opa = g.blush_opa;
            ln.width = 3;
            ln.round_start = ln.round_end = 1;
            const int32_t bx = ox + g.blush_cx, by = oy + g.blush_cy;
            for (int i = -1; i <= 1; ++i) {
                const int32_t sx = bx + i * 11;
                ln.p1 = {static_cast<lv_value_precise_t>(sx + 4), static_cast<lv_value_precise_t>(by - 7)};
                ln.p2 = {static_cast<lv_value_precise_t>(sx - 4), static_cast<lv_value_precise_t>(by + 7)};
                lv_draw_line(layer, &ln);
            }
        }
        // Pure white teardrop
        if (g.tear_opa > 0) {
            const int32_t tx = ox + g.tear_x, ty = oy + g.tear_y;
            lv_draw_rect_dsc_t drop;
            lv_draw_rect_dsc_init(&drop);
            drop.bg_color = lv_color_white();
            drop.bg_opa = g.tear_opa;
            drop.radius = LV_RADIUS_CIRCLE;
            const lv_area_t da = {tx - g.tear_r, ty - g.tear_r * 2, tx + g.tear_r, ty + g.tear_r};
            lv_draw_rect(layer, &drop, &da);
        }
        // Pure white floating 'Z'
        if (g.zzz_opa > 0) {
            lv_draw_line_dsc_t ln;
            lv_draw_line_dsc_init(&ln);
            ln.color = lv_color_white();
            ln.opa = std::max<int32_t>(40, g.zzz_opa - g.zzz_phase * 7);
            ln.width = 3;
            ln.round_start = ln.round_end = 1;
            const int32_t zx = ox + g.zzz_x, zy = oy + g.zzz_y;
            auto seg = [&](int x1, int y1, int x2, int y2) {
                ln.p1 = {static_cast<lv_value_precise_t>(x1), static_cast<lv_value_precise_t>(y1)};
                ln.p2 = {static_cast<lv_value_precise_t>(x2), static_cast<lv_value_precise_t>(y2)};
                lv_draw_line(layer, &ln);
            };
            seg(zx - 8, zy - 8, zx + 8, zy - 8);
            seg(zx + 8, zy - 8, zx - 8, zy + 8);
            seg(zx - 8, zy + 8, zx + 8, zy + 8);
        }
    }

    static void DrawMouth(lv_layer_t* layer, const MouthGeom& m, int32_t ox, int32_t oy) {
        const int32_t cx = ox + m.cx, cy = oy + m.cy;
        if (m.style == 1 || m.style == 10) {
            lv_draw_rect_dsc_t rect;
            lv_draw_rect_dsc_init(&rect);
            rect.bg_color = lv_color_white();
            rect.bg_opa = m.opa;
            rect.radius = LV_RADIUS_CIRCLE;
            const lv_area_t area = {cx - m.w / 2, cy - m.h / 2, cx - m.w / 2 + m.w - 1,
                                    cy - m.h / 2 + m.h - 1};
            lv_draw_rect(layer, &rect, &area);
            return;
        }
        lv_draw_arc_dsc_t arc;
        lv_draw_arc_dsc_init(&arc);
        arc.color = lv_color_white();
        arc.opa = m.opa;
        arc.rounded = 1;
        arc.width = std::max<int32_t>(4, m.w / 8);

        if (m.style == 2) {  // smile
            arc.radius = static_cast<uint16_t>(std::max<int32_t>(8, m.w / 2));
            arc.center = {cx, cy - m.h / 3};
            arc.start_angle = 25; arc.end_angle = 155;
            lv_draw_arc(layer, &arc);
        } else if (m.style == 3) {  // frown
            arc.radius = static_cast<uint16_t>(std::max<int32_t>(8, m.w / 2));
            arc.center = {cx, cy + m.h / 2};
            arc.start_angle = 210; arc.end_angle = 330;
            lv_draw_arc(layer, &arc);
        } else if (m.style == 4) {  // cat 'w'
            const int32_t r = std::max<int32_t>(6, m.w / 4);
            arc.radius = static_cast<uint16_t>(r);
            arc.width = std::max<int32_t>(3, m.w / 10);
            arc.start_angle = 15; arc.end_angle = 165;
            arc.center = {cx - r + 1, cy - r / 3};
            lv_draw_arc(layer, &arc);
            arc.center = {cx + r - 1, cy - r / 3};
            lv_draw_arc(layer, &arc);
        } else if (m.style == 5) {  // laughing wide D-smile
            arc.radius = static_cast<uint16_t>(std::max<int32_t>(10, m.w / 2));
            arc.width = std::max<int32_t>(6, m.h / 3);
            arc.center = {cx, cy - m.h / 4};
            arc.start_angle = 10; arc.end_angle = 170;
            lv_draw_arc(layer, &arc);
        } else if (m.style == 6) {  // cool smirk
            arc.radius = static_cast<uint16_t>(std::max<int32_t>(10, m.w / 2));
            arc.center = {cx - 4, cy - m.h / 3};
            arc.start_angle = 15; arc.end_angle = 115;
            lv_draw_arc(layer, &arc);
        } else if (m.style == 7) {  // delicious smile + little tongue loop
            arc.radius = static_cast<uint16_t>(std::max<int32_t>(8, m.w / 2));
            arc.center = {cx, cy - m.h / 3};
            arc.start_angle = 25; arc.end_angle = 155;
            lv_draw_arc(layer, &arc);
            arc.radius = static_cast<uint16_t>(std::max<int32_t>(5, m.w / 5));
            arc.width = 3;
            arc.center = {cx + m.w / 5, cy + m.h / 5};
            arc.start_angle = 0; arc.end_angle = 185;
            lv_draw_arc(layer, &arc);
        } else if (m.style == 8) {  // kissy '3'
            const int32_t r = std::max<int32_t>(5, m.h / 4);
            arc.radius = static_cast<uint16_t>(r);
            arc.width = 3;
            arc.start_angle = 270; arc.end_angle = 450;
            arc.center = {cx - 2, cy - r + 1};
            lv_draw_arc(layer, &arc);
            arc.center = {cx - 2, cy + r - 1};
            lv_draw_arc(layer, &arc);
        } else if (m.style == 9) {  // wavy '~' mouth (crying/confused)
            const int32_t r = std::max<int32_t>(6, m.w / 4);
            arc.radius = static_cast<uint16_t>(r);
            arc.width = 3;
            arc.center = {cx - r + 1, cy + 2};
            arc.start_angle = 200; arc.end_angle = 340;
            lv_draw_arc(layer, &arc);
            arc.center = {cx + r - 1, cy - 2};
            arc.start_angle = 20; arc.end_angle = 160;
            lv_draw_arc(layer, &arc);
        }
    }

    // ==================== 1) 5-Minute Idle Clock Face (Pure B&W + Inter 88px) ====================
    void SetupClockOverlay() {
        clock_overlay_ = lv_obj_create(lv_screen_active());
        lv_obj_remove_style_all(clock_overlay_);
        lv_obj_set_size(clock_overlay_, screen_.width, screen_.width);
        lv_obj_center(clock_overlay_);
        lv_obj_set_style_bg_color(clock_overlay_, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(clock_overlay_, LV_OPA_COVER, 0);
        lv_obj_remove_flag(clock_overlay_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(clock_overlay_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(clock_overlay_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_event_cb(
            clock_overlay_,
            [](lv_event_t* e) {
                static_cast<EyeDisplay*>(lv_event_get_user_data(e))->DrawClockRing(lv_event_get_layer(e));
            },
            LV_EVENT_DRAW_MAIN, this);

        clock_time_label_ = lv_label_create(clock_overlay_);
        lv_obj_set_style_text_font(clock_time_label_, zongzhu_fonts::InterClock88(), 0);
        lv_obj_set_style_text_color(clock_time_label_, lv_color_white(), 0);
        lv_label_set_text(clock_time_label_, "--:--");
        lv_obj_align(clock_time_label_, LV_ALIGN_CENTER, 0, -24);

        clock_date_label_ = lv_label_create(clock_overlay_);
        lv_obj_set_style_text_font(clock_date_label_, ui_font_, 0);
        lv_obj_set_style_text_color(clock_date_label_, lv_color_hex(0xCCCCCC), 0);
        lv_label_set_text(clock_date_label_, "等待网络校时");
        lv_obj_align(clock_date_label_, LV_ALIGN_CENTER, 0, 56);

        clock_batt_label_ = lv_label_create(clock_overlay_);
        lv_obj_set_style_text_font(clock_batt_label_, ui_font_, 0);
        FitLabel(clock_batt_label_, 288);
        lv_obj_set_height(clock_batt_label_, 44);
        lv_obj_set_style_text_color(clock_batt_label_, lv_color_white(), 0);
        lv_label_set_text(clock_batt_label_, "电量 --");
        lv_obj_align(clock_batt_label_, LV_ALIGN_CENTER, 0, 104);
    }

    void SetClockVisible(bool visible) {
        if (!clock_overlay_ || clock_active_ == visible)
            return;
        clock_active_ = visible;
        if (visible) {
            lv_obj_remove_flag(clock_overlay_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(clock_overlay_);
            last_clock_refresh_ = 0;
            clock_hour_ = -2;
            UpdateClock(lv_tick_get());
        } else {
            lv_obj_add_flag(clock_overlay_, LV_OBJ_FLAG_HIDDEN);
            last_activity_ = lv_tick_get();
        }
    }

    void UpdateClock(uint32_t now) {
        if (last_clock_refresh_ && now - last_clock_refresh_ < 500)
            return;
        last_clock_refresh_ = now;

        time_t t = time(nullptr);
        struct tm tm_now{};
        localtime_r(&t, &tm_now);
        const bool time_valid = tm_now.tm_year >= 2025 - 1900;
        const int new_h = time_valid ? tm_now.tm_hour : -1;
        const int new_m = time_valid ? tm_now.tm_min : -1;
        const int previous_level = clock_batt_;
        const bool previous_charging = clock_charging_;
        int level = -1;
        bool charging = false, discharging = false;
        if (Board::GetInstance().GetBatteryLevel(level, charging, discharging)) {
            clock_batt_ = std::clamp(level, 0, 100);
            clock_charging_ = charging;
        }

        if (new_m != clock_min_ || new_h != clock_hour_) {
            clock_hour_ = new_h;
            clock_min_ = new_m;
            static constexpr int kShift[4][2] = {{0, 0}, {2, 0}, {2, 2}, {0, 2}};
            const int idx = (new_m >= 0 ? new_m : 0) & 3;
            clock_shift_x_ = kShift[idx][0];
            clock_shift_y_ = kShift[idx][1];

            char tbuf[16];
            if (time_valid)
                snprintf(tbuf, sizeof(tbuf), "%02d:%02d", new_h, new_m);
            else
                snprintf(tbuf, sizeof(tbuf), "--:--");
            lv_label_set_text(clock_time_label_, tbuf);
            lv_obj_align(clock_time_label_, LV_ALIGN_CENTER, clock_shift_x_, -24 + clock_shift_y_);

            if (time_valid) {
                static const char* kWeekdays[] = {"周日", "周一", "周二", "周三", "周四", "周五", "周六"};
                char dbuf[40];
                snprintf(dbuf, sizeof(dbuf), "%d月%d日  %s", tm_now.tm_mon + 1, tm_now.tm_mday,
                         kWeekdays[tm_now.tm_wday % 7]);
                lv_label_set_text(clock_date_label_, dbuf);
            } else {
                lv_label_set_text(clock_date_label_, "等待网络校时");
            }
            lv_obj_align(clock_date_label_, LV_ALIGN_CENTER, clock_shift_x_, 56 + clock_shift_y_);
            lv_obj_align(clock_batt_label_, LV_ALIGN_CENTER, clock_shift_x_, 104 + clock_shift_y_);
        }

        if (clock_batt_ != previous_level || clock_charging_ != previous_charging) {
            char bbuf[32];
            snprintf(bbuf, sizeof(bbuf), "%s %d%%", clock_charging_ ? "充电中" : "电量", clock_batt_);
            lv_label_set_text(clock_batt_label_, bbuf);
        }
        if (clock_batt_ != previous_level)
            lv_obj_invalidate(clock_overlay_);
    }

    void DrawClockRing(lv_layer_t* layer) {
        lv_area_t origin;
        lv_obj_get_coords(clock_overlay_, &origin);
        const int32_t cx = (origin.x1 + origin.x2) / 2;
        const int32_t cy = (origin.y1 + origin.y2) / 2;
        const uint16_t ring_r = static_cast<uint16_t>(screen_.width / 2 - 12);

        lv_draw_arc_dsc_t arc;
        lv_draw_arc_dsc_init(&arc);
        arc.center = {cx, cy};
        arc.radius = ring_r;
        arc.width = 8;
        arc.rounded = 1;
        arc.color = lv_color_hex(0x2B2B2B);
        arc.opa = LV_OPA_COVER;
        arc.start_angle = 0;
        arc.end_angle = 360;
        lv_draw_arc(layer, &arc);

        if (clock_batt_ < 0)
            return;
        const int32_t sweep = std::max<int32_t>(4, clock_batt_ * 360 / 100);
        arc.color = lv_color_white();
        arc.start_angle = 270;
        arc.end_angle = 270 + sweep;
        lv_draw_arc(layer, &arc);
    }

    // ==================== 2) Monochrome Wi-Fi Provisioning Circular Screen ====================
    void SetupWifiProvisionOverlay() {
        wifi_prov_overlay_ = lv_obj_create(lv_screen_active());
        lv_obj_remove_style_all(wifi_prov_overlay_);
        lv_obj_set_size(wifi_prov_overlay_, screen_.width, screen_.width);
        lv_obj_center(wifi_prov_overlay_);
        lv_obj_set_style_bg_color(wifi_prov_overlay_, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(wifi_prov_overlay_, LV_OPA_COVER, 0);
        lv_obj_remove_flag(wifi_prov_overlay_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(wifi_prov_overlay_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(wifi_prov_overlay_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_event_cb(
            wifi_prov_overlay_,
            [](lv_event_t* e) {
                auto self = static_cast<EyeDisplay*>(lv_event_get_user_data(e));
                self->DrawWifiIcon(lv_event_get_layer(e), self->wifi_prov_overlay_, 92);
            },
            LV_EVENT_DRAW_MAIN, this);

        auto* title = lv_label_create(wifi_prov_overlay_);
        lv_obj_set_style_text_font(title, ui_font_, 0);
        lv_obj_set_style_text_color(title, lv_color_white(), 0);
        lv_label_set_text(title, "Wi-Fi 配网模式");
        lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 134);

        auto* step1 = lv_label_create(wifi_prov_overlay_);
        lv_obj_set_style_text_font(step1, small_font_, 0);
        lv_obj_set_style_text_color(step1, lv_color_hex(0xAAAAAA), 0);
        lv_label_set_text(step1, "1. 手机连接热点");
        lv_obj_align(step1, LV_ALIGN_TOP_MID, 0, 186);

        wifi_prov_ssid_ = lv_label_create(wifi_prov_overlay_);
        lv_obj_set_style_text_font(wifi_prov_ssid_, ui_font_, 0);
        lv_obj_set_style_text_color(wifi_prov_ssid_, lv_color_white(), 0);
        FitLabel(wifi_prov_ssid_, 350);
        lv_label_set_text(wifi_prov_ssid_, "Xiaozhi-XXXX");
        lv_obj_align(wifi_prov_ssid_, LV_ALIGN_TOP_MID, 0, 218);

        auto* step2 = lv_label_create(wifi_prov_overlay_);
        lv_obj_set_style_text_font(step2, small_font_, 0);
        lv_obj_set_style_text_color(step2, lv_color_hex(0xAAAAAA), 0);
        lv_label_set_text(step2, "2. 浏览器打开网址");
        lv_obj_align(step2, LV_ALIGN_TOP_MID, 0, 274);

        wifi_prov_url_ = lv_label_create(wifi_prov_overlay_);
        lv_obj_set_style_text_font(wifi_prov_url_, ui_font_, 0);
        lv_obj_set_style_text_color(wifi_prov_url_, lv_color_white(), 0);
        FitLabel(wifi_prov_url_, 320);
        lv_label_set_text(wifi_prov_url_, "http://192.168.4.1");
        lv_obj_align(wifi_prov_url_, LV_ALIGN_TOP_MID, 0, 306);

        auto* foot = lv_label_create(wifi_prov_overlay_);
        lv_obj_set_style_text_font(foot, small_font_, 0);
        lv_obj_set_style_text_color(foot, lv_color_hex(0x888888), 0);
        lv_label_set_text(foot, "配网成功后自动返回");
        lv_obj_align(foot, LV_ALIGN_TOP_MID, 0, 376);
    }

    static void DrawWifiIcon(lv_layer_t* layer, lv_obj_t* host, int32_t cy_ofs) {
        lv_area_t origin;
        lv_obj_get_coords(host, &origin);
        const int32_t cx = (origin.x1 + origin.x2) / 2;
        const int32_t cy = origin.y1 + cy_ofs;

        lv_draw_arc_dsc_t arc;
        lv_draw_arc_dsc_init(&arc);
        arc.center = {cx, cy};
        arc.color = lv_color_white();
        arc.opa = LV_OPA_COVER;
        arc.width = 4;
        arc.rounded = 1;
        arc.start_angle = 225;
        arc.end_angle = 315;
        for (uint16_t r : {16, 28, 40}) {
            arc.radius = r;
            lv_draw_arc(layer, &arc);
        }
        lv_draw_rect_dsc_t dot;
        lv_draw_rect_dsc_init(&dot);
        dot.bg_color = lv_color_white();
        dot.bg_opa = LV_OPA_COVER;
        dot.radius = LV_RADIUS_CIRCLE;
        const lv_area_t da = {cx - 4, cy - 4, cx + 4, cy + 4};
        lv_draw_rect(layer, &dot, &da);
    }

    void SyncWifiProvisionOverlay() {
        const bool should_show =
            Application::GetInstance().GetDeviceState() == kDeviceStateWifiConfiguring;
        if (should_show == wifi_prov_active_)
            return;
        wifi_prov_active_ = should_show;
        if (should_show) {
            SetClockVisible(false);
            SetSheetVisible(false);
            auto& wm = WifiManager::GetInstance();
            const std::string ssid = wm.GetApSsid();
            const std::string url = wm.GetApWebUrl();
            lv_label_set_text(wifi_prov_ssid_, ssid.empty() ? "Xiaozhi-AP" : ssid.c_str());
            lv_label_set_text(wifi_prov_url_, url.empty() ? "http://192.168.4.1" : url.c_str());
            lv_obj_remove_flag(wifi_prov_overlay_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(wifi_prov_overlay_);
        } else {
            lv_obj_add_flag(wifi_prov_overlay_, LV_OBJ_FLAG_HIDDEN);
        }
    }

    // ==================== 3) Swipe-Up Monochrome System / Wi-Fi & BLE Sheet ====================
    void RefreshControlSheetFont() {
        if (!sheet_body_labels_.front())
            return;
        void* data = nullptr;
        size_t size = 0;
        std::unique_ptr<LvglCBinFont> next;
        if (Assets::GetInstance().GetAssetData("font_noto_sans_common_20_4.bin", data, size) &&
            size >= sizeof(lv_font_t)) {
            next = std::make_unique<LvglCBinFont>(data);
        }
        const auto* font = next && next->font() ? next->font() : small_font_;
        for (auto* label : sheet_body_labels_)
            lv_obj_set_style_text_font(label, font, LV_PART_MAIN);
        for (auto* label : {sheet_wifi_label_, sheet_wifi_detail_label_, sheet_ble_label_,
                            sheet_body_labels_.back()}) {
            lv_obj_set_height(label, lv_font_get_line_height(font));
        }
        sheet_font_ = std::move(next);
        ESP_LOGI(kTag, "Settings font: %s",
                 sheet_font_ && sheet_font_->font() ? "Noto Sans 20" : "fallback");
    }

    lv_obj_t* MakePillBtn(lv_obj_t* parent, const char* text, int w, int h, lv_event_cb_t cb) {
        auto* btn = lv_obj_create(parent);
        lv_obj_remove_style_all(btn);
        lv_obj_set_size(btn, w, h);
        lv_obj_set_style_bg_color(btn, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(btn, lv_color_white(), LV_STATE_PRESSED);
        lv_obj_set_style_border_color(btn, lv_color_white(), 0);
        lv_obj_set_style_border_width(btn, 2, 0);
        lv_obj_set_style_radius(btn, h / 2, 0);
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(btn, LV_OBJ_FLAG_SCROLLABLE);

        auto* lbl = lv_label_create(btn);
        lv_obj_set_style_text_font(lbl, small_font_, 0);
        lv_obj_set_style_text_color(lbl, lv_color_white(), 0);
        lv_obj_set_style_text_color(lbl, lv_color_black(), LV_STATE_PRESSED);
        FitLabel(lbl, w - 16);
        lv_label_set_text(lbl, text);
        lv_obj_center(lbl);
        if (cb)
            lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, this);
        return btn;
    }

    void SetupControlSheet() {
        {
            Settings s("display");
            cached_brightness_ = std::clamp<int>(s.GetInt("brightness", 80), 10, 100);
        }
        sheet_overlay_ = lv_obj_create(lv_screen_active());
        lv_obj_remove_style_all(sheet_overlay_);
        lv_obj_set_size(sheet_overlay_, screen_.width, screen_.width);
        lv_obj_center(sheet_overlay_);
        lv_obj_set_style_bg_color(sheet_overlay_, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(sheet_overlay_, LV_OPA_COVER, 0);
        lv_obj_add_flag(sheet_overlay_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(sheet_overlay_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(sheet_overlay_, LV_OBJ_FLAG_HIDDEN);

        auto* title = lv_label_create(sheet_overlay_);
        lv_obj_set_style_text_font(title, ui_font_, 0);
        lv_obj_set_style_text_color(title, lv_color_white(), 0);
        lv_label_set_text(title, "连接与设置");
        lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 48);

        sheet_wifi_label_ = lv_label_create(sheet_overlay_);
        lv_obj_set_style_text_font(sheet_wifi_label_, small_font_, 0);
        lv_obj_set_style_text_color(sheet_wifi_label_, lv_color_white(), 0);
        FitLabel(sheet_wifi_label_, 304);
        lv_label_set_text(sheet_wifi_label_, "Wi-Fi: 未连接");
        lv_obj_align(sheet_wifi_label_, LV_ALIGN_TOP_MID, 0, 90);

        sheet_wifi_detail_label_ = lv_label_create(sheet_overlay_);
        lv_obj_set_style_text_font(sheet_wifi_detail_label_, small_font_, 0);
        lv_obj_set_style_text_color(sheet_wifi_detail_label_, lv_color_hex(0xAAAAAA), 0);
        FitLabel(sheet_wifi_detail_label_, 320);
        lv_label_set_text(sheet_wifi_detail_label_, "");
        lv_obj_align(sheet_wifi_detail_label_, LV_ALIGN_TOP_MID, 0, 121);

        sheet_ble_label_ = lv_label_create(sheet_overlay_);
        lv_obj_set_style_text_font(sheet_ble_label_, small_font_, 0);
        lv_obj_set_style_text_color(sheet_ble_label_, lv_color_hex(0xAAAAAA), 0);
        FitLabel(sheet_ble_label_, 330);
        lv_label_set_text(sheet_ble_label_, "BLE: 待机 · 语音走 Wi-Fi");
        lv_obj_align(sheet_ble_label_, LV_ALIGN_TOP_MID, 0, 152);

        // Volume
        auto* vol_lbl = lv_label_create(sheet_overlay_);
        lv_obj_set_style_text_font(vol_lbl, small_font_, 0);
        lv_obj_set_style_text_color(vol_lbl, lv_color_hex(0xAAAAAA), 0);
        lv_label_set_text(vol_lbl, "音量");
        lv_obj_align(vol_lbl, LV_ALIGN_TOP_MID, -118, 185);

        vol_val_label_ = lv_label_create(sheet_overlay_);
        lv_obj_set_style_text_font(vol_val_label_, small_font_, 0);
        lv_obj_set_style_text_color(vol_val_label_, lv_color_white(), 0);
        lv_label_set_text(vol_val_label_, "70%");
        lv_obj_align(vol_val_label_, LV_ALIGN_TOP_MID, 114, 185);

        auto make_slider = [&](int32_t min_v, int32_t max_v, int32_t cur_v, lv_event_cb_t cb) {
            auto* s = lv_slider_create(sheet_overlay_);
            lv_obj_set_size(s, 272, 16);
            lv_slider_set_range(s, min_v, max_v);
            lv_slider_set_value(s, cur_v, LV_ANIM_OFF);
            lv_obj_set_style_bg_color(s, lv_color_hex(0x282828), LV_PART_MAIN);
            lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_set_style_radius(s, LV_RADIUS_CIRCLE, LV_PART_MAIN);
            lv_obj_set_style_bg_color(s, lv_color_white(), LV_PART_INDICATOR);
            lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_INDICATOR);
            lv_obj_set_style_radius(s, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
            lv_obj_set_style_bg_color(s, lv_color_white(), LV_PART_KNOB);
            lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_KNOB);
            lv_obj_set_style_border_color(s, lv_color_black(), LV_PART_KNOB);
            lv_obj_set_style_border_width(s, 2, LV_PART_KNOB);
            lv_obj_set_style_pad_all(s, 5, LV_PART_KNOB);
            lv_obj_set_ext_click_area(s, 14);
            lv_obj_add_event_cb(s, cb, LV_EVENT_VALUE_CHANGED, this);
            return s;
        };

        vol_slider_ = make_slider(0, 100, 70, [](lv_event_t* e) {
            auto* self = static_cast<EyeDisplay*>(lv_event_get_user_data(e));
            auto* s = static_cast<lv_obj_t*>(lv_event_get_target(e));
            self->SetVolume(lv_slider_get_value(s));
        });
        lv_obj_align(vol_slider_, LV_ALIGN_TOP_MID, 0, 221);
        lv_obj_add_event_cb(vol_slider_, [](lv_event_t* e) {
            const int volume = lv_slider_get_value(lv_event_get_target_obj(e));
            Application::GetInstance().Schedule([volume]() {
                if (auto* codec = Board::GetInstance().GetAudioCodec())
                    codec->SetOutputVolume(volume);
            });
        }, LV_EVENT_RELEASED, this);

        // Brightness
        auto* bri_lbl = lv_label_create(sheet_overlay_);
        lv_obj_set_style_text_font(bri_lbl, small_font_, 0);
        lv_obj_set_style_text_color(bri_lbl, lv_color_hex(0xAAAAAA), 0);
        lv_label_set_text(bri_lbl, "亮度");
        lv_obj_align(bri_lbl, LV_ALIGN_TOP_MID, -118, 248);

        bri_val_label_ = lv_label_create(sheet_overlay_);
        lv_obj_set_style_text_font(bri_val_label_, small_font_, 0);
        lv_obj_set_style_text_color(bri_val_label_, lv_color_white(), 0);
        lv_label_set_text(bri_val_label_, "80%");
        lv_obj_align(bri_val_label_, LV_ALIGN_TOP_MID, 114, 248);

        bri_slider_ = make_slider(10, 100, cached_brightness_, [](lv_event_t* e) {
            auto* self = static_cast<EyeDisplay*>(lv_event_get_user_data(e));
            auto* s = static_cast<lv_obj_t*>(lv_event_get_target(e));
            self->SetBrightnessValue(lv_slider_get_value(s));
        });
        lv_obj_align(bri_slider_, LV_ALIGN_TOP_MID, 0, 284);
        lv_obj_add_event_cb(bri_slider_, [](lv_event_t* e) {
            const int brightness = lv_slider_get_value(lv_event_get_target_obj(e));
            Application::GetInstance().Schedule([brightness]() {
                Settings settings("display", true);
                settings.SetInt("brightness", brightness);
            });
        }, LV_EVENT_RELEASED, this);

        auto* wifi_btn = MakePillBtn(sheet_overlay_, "Wi-Fi 配网", 144, 46, [](lv_event_t* e) {
            auto self = static_cast<EyeDisplay*>(lv_event_get_user_data(e));
            self->SetSheetVisible(false);
            if (self->on_reconfig_wifi_)
                self->on_reconfig_wifi_();
        });
        lv_obj_align(wifi_btn, LV_ALIGN_TOP_MID, 0, 336);
        sheet_body_labels_ = {sheet_wifi_label_, sheet_wifi_detail_label_, sheet_ble_label_,
                              vol_lbl, vol_val_label_, bri_lbl, bri_val_label_, lv_obj_get_child(wifi_btn, 0)};
    }

    void OpenSheetFromCurrent() {
        if (sheet_active_)
            return;
        if (weather_active_) { sheet_return_ = ReturnScreen::Weather; SetWeatherVisible(false); }
        else if (clock_active_) { sheet_return_ = ReturnScreen::Clock; SetClockVisible(false); }
        else if (level_active_) { sheet_return_ = ReturnScreen::Level; SetLevelVisible(false); }
        else if (decibel_active_) { sheet_return_ = ReturnScreen::Decibel; SetDecibelVisible(false); }
        else if (pomodoro_active_) { sheet_return_ = ReturnScreen::Pomodoro; SetPomodoroVisible(false); }
        else if (answer_active_) { sheet_return_ = ReturnScreen::Answer; SetAnswerVisible(false); }
        else if (remote_active_) { sheet_return_ = ReturnScreen::Remote; SetRemoteVisible(false); }
        else if (meeting_active_) { sheet_return_ = ReturnScreen::Meeting; SetMeetingVisible(false); }
        else { sheet_return_ = ReturnScreen::Eyes; }
        SetSheetVisible(true);
    }

    void CloseSheetToReturn() {
        if (!sheet_active_)
            return;
        SetSheetVisible(false);
        switch (sheet_return_) {
            case ReturnScreen::Weather:  SetWeatherVisible(true); break;
            case ReturnScreen::Clock:    SetClockVisible(true); break;
            case ReturnScreen::Level:    SetLevelVisible(true); break;
            case ReturnScreen::Decibel:  SetDecibelVisible(true); break;
            case ReturnScreen::Pomodoro: SetPomodoroVisible(true); break;
            case ReturnScreen::Answer:   SetAnswerVisible(true); break;
            case ReturnScreen::Remote:   SetRemoteVisible(true); break;
            case ReturnScreen::Meeting:  SetMeetingVisible(true); break;
            default: break;
        }
        sheet_return_ = ReturnScreen::Eyes;
    }

    // ==================== 4) Monochrome Circular Local Weather Page ====================
    void SetupWeatherOverlay() {
        weather_overlay_ = lv_obj_create(lv_screen_active());
        lv_obj_remove_style_all(weather_overlay_);
        lv_obj_set_size(weather_overlay_, screen_.width, screen_.width);
        lv_obj_center(weather_overlay_);
        lv_obj_set_style_bg_color(weather_overlay_, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(weather_overlay_, LV_OPA_COVER, 0);
        lv_obj_remove_flag(weather_overlay_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(weather_overlay_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(weather_overlay_, LV_OBJ_FLAG_HIDDEN);

        wx_city_label_ = lv_label_create(weather_overlay_);
        lv_obj_set_style_text_font(wx_city_label_, ui_font_, 0);
        lv_obj_set_style_text_color(wx_city_label_, lv_color_hex(0xCCCCCC), 0);
        FitLabel(wx_city_label_, 300);
        lv_label_set_text(wx_city_label_, "本地");
        lv_obj_align(wx_city_label_, LV_ALIGN_TOP_MID, 0, 74);

        auto* reading = MakeReadingRow(weather_overlay_);
        lv_obj_align(reading, LV_ALIGN_TOP_MID, 0, 124);
        wx_temp_label_ = lv_label_create(reading);
        lv_obj_set_style_text_font(wx_temp_label_, zongzhu_fonts::InterClock88(), 0);
        lv_obj_set_style_text_color(wx_temp_label_, lv_color_white(), 0);
        lv_label_set_text(wx_temp_label_, "--");
        auto* unit = lv_label_create(reading);
        lv_obj_set_style_text_font(unit, ui_font_, 0);
        lv_obj_set_style_text_color(unit, lv_color_white(), 0);
        lv_label_set_text(unit, "°C");

        wx_desc_label_ = lv_label_create(weather_overlay_);
        lv_obj_set_style_text_font(wx_desc_label_, ui_font_, 0);
        lv_obj_set_style_text_color(wx_desc_label_, lv_color_white(), 0);
        FitLabel(wx_desc_label_, 330);
        lv_label_set_text(wx_desc_label_, "");
        lv_obj_align(wx_desc_label_, LV_ALIGN_TOP_MID, 0, 244);

        wx_range_label_ = lv_label_create(weather_overlay_);
        lv_obj_set_style_text_font(wx_range_label_, small_font_, 0);
        lv_obj_set_style_text_color(wx_range_label_, lv_color_white(), 0);
        FitLabel(wx_range_label_, 334);
        lv_label_set_text(wx_range_label_, "今日 --° ~ --°  ·  体感 --°");
        lv_obj_align(wx_range_label_, LV_ALIGN_TOP_MID, 0, 294);

        wx_detail_label_ = lv_label_create(weather_overlay_);
        lv_obj_set_style_text_font(wx_detail_label_, small_font_, 0);
        lv_obj_set_style_text_color(wx_detail_label_, lv_color_hex(0xAAAAAA), 0);
        FitLabel(wx_detail_label_, 324);
        lv_label_set_text(wx_detail_label_, "湿度 --%  ·  风速 --km/h");
        lv_obj_align(wx_detail_label_, LV_ALIGN_TOP_MID, 0, 330);
    }

    void SetWeatherVisible(bool visible) {
        if (!weather_overlay_ || weather_active_ == visible)
            return;
        weather_active_ = visible;
        if (visible) {
            SetClockVisible(false);
            SetSheetVisible(false);
            zongzhu_weather::WeatherService::Instance().RefreshAsync(false);
            last_weather_refresh_ = 0;
            RefreshWeather(lv_tick_get(), true);
            lv_obj_remove_flag(weather_overlay_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(weather_overlay_);
        } else {
            lv_obj_add_flag(weather_overlay_, LV_OBJ_FLAG_HIDDEN);
            last_activity_ = lv_tick_get();
        }
    }

    void RefreshWeather(uint32_t now, bool force = false) {
        if (!force && last_weather_refresh_ && now - last_weather_refresh_ < 400)
            return;
        last_weather_refresh_ = now;

        const auto d = zongzhu_weather::WeatherService::Instance().Snapshot();

        char buf[96];
        if (d.valid) {
            SetTextIfChanged(wx_city_label_, d.city.c_str());

            snprintf(buf, sizeof(buf), "%d", d.temp_c);
            SetTextIfChanged(wx_temp_label_, buf);
            SetTextIfChanged(wx_desc_label_, d.desc.c_str());

            snprintf(buf, sizeof(buf), "今日 %d° ~ %d°  ·  体感 %d°",
                     d.temp_min, d.temp_max, d.apparent_c);
            SetTextIfChanged(wx_range_label_, buf);

            snprintf(buf, sizeof(buf), "湿度 %d%%  ·  风速 %dkm/h", d.humidity, d.wind_kmh);
            SetTextIfChanged(wx_detail_label_, buf);
        } else {
            SetTextIfChanged(wx_city_label_, d.city.empty() ? "本地" : d.city.c_str());
            SetTextIfChanged(wx_temp_label_, "--");
            SetTextIfChanged(wx_desc_label_, "");
            SetTextIfChanged(wx_range_label_, d.error.empty() ? "正在获取天气..." : d.error.c_str());
            SetTextIfChanged(wx_detail_label_, "右滑返回");
        }
    }

    // ==================== 5) Monochrome Circular Spirit Level (PWR Click #3) ====================
    void SetupLevelOverlay() {
        level_overlay_ = lv_obj_create(lv_screen_active());
        lv_obj_remove_style_all(level_overlay_);
        lv_obj_set_size(level_overlay_, screen_.width, screen_.width);
        lv_obj_center(level_overlay_);
        lv_obj_set_style_bg_color(level_overlay_, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(level_overlay_, LV_OPA_COVER, 0);
        lv_obj_remove_flag(level_overlay_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(level_overlay_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(level_overlay_, LV_OBJ_FLAG_HIDDEN);

        lvl_deg_label_ = lv_label_create(level_overlay_);
        lv_obj_set_style_text_font(lvl_deg_label_, ui_font_, 0);
        lv_obj_set_style_text_color(lvl_deg_label_, lv_color_white(), 0);
        lv_obj_set_style_transform_scale(lvl_deg_label_, 520, 0);
        lv_obj_set_style_transform_pivot_x(lvl_deg_label_, LV_PCT(50), 0);
        lv_obj_set_style_transform_pivot_y(lvl_deg_label_, LV_PCT(50), 0);
        lv_label_set_text(lvl_deg_label_, "0.0°");
        lv_obj_align(lvl_deg_label_, LV_ALIGN_CENTER, 0, 0);
    }

    void SetLevelVisible(bool visible) {
        if (!level_overlay_ || level_active_ == visible)
            return;
        level_active_ = visible;
        if (visible) {
            SetClockVisible(false);
            SetWeatherVisible(false);
            SetDecibelVisible(false);
            SetSheetVisible(false);
            lv_obj_remove_flag(level_overlay_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(level_overlay_);
        } else {
            lv_obj_add_flag(level_overlay_, LV_OBJ_FLAG_HIDDEN);
            last_activity_ = lv_tick_get();
        }
    }

    void UpdateLevel(float dt) {
        const float tx = std::clamp(tilt_x_.load(std::memory_order_relaxed), -1.0f, 1.0f);
        const float ty = std::clamp(tilt_y_.load(std::memory_order_relaxed), -1.0f, 1.0f);
        const float k = eyes::Ease(dt, 14.0f);
        lvl_bx_ += (tx - lvl_bx_) * k;
        lvl_by_ += (ty - lvl_by_) * k;

        const float deg_x = lvl_bx_ * 45.0f;
        const float deg_y = lvl_by_ * 45.0f;
        const bool flat = std::fabs(deg_x) <= (lvl_flat_ ? 1.4f : 1.0f) &&
                          std::fabs(deg_y) <= (lvl_flat_ ? 1.9f : 1.5f);
        if (flat != lvl_flat_) {
            lvl_flat_ = flat;
            lv_obj_set_style_bg_color(level_overlay_, flat ? lv_color_hex(0x00e06c) : lv_color_black(), 0);
            lv_obj_set_flag(lvl_deg_label_, LV_OBJ_FLAG_HIDDEN, flat);
        }

        if (flat)
            return;
        const int tenths = static_cast<int>(std::lround(deg_x * 10.0f));
        const float degrees = std::max(std::fabs(deg_x), std::fabs(deg_y));
        char buf[16];
        snprintf(buf, sizeof(buf), "%.1f°", degrees);
        SetTextIfChanged(lvl_deg_label_, buf);
        if (lv_obj_get_style_transform_rotation(lvl_deg_label_, LV_PART_MAIN) != -tenths)
            lv_obj_set_style_transform_rotation(lvl_deg_label_, -tenths, 0);
    }

    void DrawLevel(lv_layer_t*) {}

    // ==================== 6) Monochrome Circular Decibel Meter (PWR Double-Click) ====================
    void SetupDecibelOverlay() {
        decibel_overlay_ = lv_obj_create(lv_screen_active());
        lv_obj_remove_style_all(decibel_overlay_);
        lv_obj_set_size(decibel_overlay_, screen_.width, screen_.width);
        lv_obj_center(decibel_overlay_);
        lv_obj_set_style_bg_color(decibel_overlay_, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(decibel_overlay_, LV_OPA_COVER, 0);
        lv_obj_remove_flag(decibel_overlay_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(decibel_overlay_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(decibel_overlay_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_event_cb(
            decibel_overlay_,
            [](lv_event_t* e) {
                static_cast<EyeDisplay*>(lv_event_get_user_data(e))->DrawDecibel(lv_event_get_layer(e));
            },
            LV_EVENT_DRAW_MAIN, this);

        auto* reading = MakeReadingRow(decibel_overlay_);
        lv_obj_align(reading, LV_ALIGN_CENTER, 0, -14);
        db_val_label_ = lv_label_create(reading);
        lv_obj_set_style_text_font(db_val_label_, zongzhu_fonts::InterClock88(), 0);
        lv_obj_set_style_text_color(db_val_label_, lv_color_white(), 0);
        lv_label_set_text(db_val_label_, "36");

        auto* unit = lv_label_create(reading);
        lv_obj_set_style_text_font(unit, ui_font_, 0);
        lv_obj_set_style_text_color(unit, lv_color_hex(0xCCCCCC), 0);
        lv_label_set_text(unit, "dB");

        db_desc_label_ = lv_label_create(decibel_overlay_);
        lv_obj_set_style_text_font(db_desc_label_, ui_font_, 0);
        lv_obj_set_style_text_color(db_desc_label_, lv_color_white(), 0);
        lv_label_set_text(db_desc_label_, "安静");
        lv_obj_align(db_desc_label_, LV_ALIGN_CENTER, 0, 68);

        db_peak_label_ = lv_label_create(decibel_overlay_);
        lv_obj_set_style_text_font(db_peak_label_, small_font_, 0);
        lv_obj_set_style_text_color(db_peak_label_, lv_color_hex(0x888888), 0);
        lv_label_set_text(db_peak_label_, "峰值 36 dB");
        lv_obj_align(db_peak_label_, LV_ALIGN_CENTER, 0, 108);
    }

    void SetDecibelVisible(bool visible) {
        if (!decibel_overlay_ || decibel_active_ == visible)
            return;
        decibel_active_ = visible;
        if (visible) {
            SetClockVisible(false);
            SetWeatherVisible(false);
            SetLevelVisible(false);
            SetSheetVisible(false);
            db_peak_ = db_smooth_;
            last_db_text_ = 0;
            lv_obj_remove_flag(decibel_overlay_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(decibel_overlay_);
        } else {
            lv_obj_add_flag(decibel_overlay_, LV_OBJ_FLAG_HIDDEN);
            last_activity_ = lv_tick_get();
        }
    }

    void UpdateDecibel(uint32_t now, float dt) {
        const float raw_db = Application::GetInstance().GetAudioService().GetInputDb();
        const float k = eyes::Ease(dt, raw_db > db_smooth_ ? 20.0f : 6.0f);
        db_smooth_ += (raw_db - db_smooth_) * k;
        db_peak_ = std::max(db_smooth_, db_peak_ - dt * 0.003f);

        if (!last_db_text_ || now - last_db_text_ >= 120) {
            last_db_text_ = now;
            const int db_i = std::clamp<int>(std::lround(db_smooth_), 25, 110);
            const int pk_i = std::clamp<int>(std::lround(db_peak_), 25, 110);
            char buf[32];
            snprintf(buf, sizeof(buf), "%d", db_i);
            SetTextIfChanged(db_val_label_, buf);

            const char* desc = db_i < 45 ? "安静 · 图书馆" : (db_i < 65 ? "适中 · 交谈" : (db_i < 80 ? "较吵 · 注意听力" : "嘈杂 · 高噪音"));
            SetTextIfChanged(db_desc_label_, desc);

            snprintf(buf, sizeof(buf), "峰值 %d dB", pk_i);
            SetTextIfChanged(db_peak_label_, buf);
        }
        lv_obj_invalidate(decibel_overlay_);
    }

    void DrawDecibel(lv_layer_t* layer) {
        lv_area_t origin;
        lv_obj_get_coords(decibel_overlay_, &origin);
        const int32_t cx = (origin.x1 + origin.x2) / 2;
        const int32_t cy = (origin.y1 + origin.y2) / 2;
        const uint16_t ring_r = static_cast<uint16_t>(screen_.width / 2 - 14);

        lv_draw_arc_dsc_t arc;
        lv_draw_arc_dsc_init(&arc);
        arc.center = {cx, cy};
        arc.radius = ring_r;
        arc.width = 10;
        arc.rounded = 1;
        arc.color = lv_color_hex(0x2B2B2B);
        arc.opa = LV_OPA_COVER;
        arc.start_angle = 135;
        arc.end_angle = 405;
        lv_draw_arc(layer, &arc);

        const float norm = std::clamp((db_smooth_ - 28.0f) / 72.0f, 0.02f, 1.0f);
        arc.color = lv_color_white();
        arc.start_angle = 135;
        arc.end_angle = 135 + static_cast<int32_t>(std::lround(norm * 270.0f));
        lv_draw_arc(layer, &arc);
    }

    // ==================== 7) Monochrome Pomodoro Focus Companion ====================
    void SetupPomodoroOverlay() {
        pomodoro_overlay_ = lv_obj_create(lv_screen_active());
        lv_obj_remove_style_all(pomodoro_overlay_);
        lv_obj_set_size(pomodoro_overlay_, screen_.width, screen_.width);
        lv_obj_center(pomodoro_overlay_);
        lv_obj_set_style_bg_color(pomodoro_overlay_, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(pomodoro_overlay_, LV_OPA_COVER, 0);
        lv_obj_remove_flag(pomodoro_overlay_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(pomodoro_overlay_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(pomodoro_overlay_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_event_cb(
            pomodoro_overlay_,
            [](lv_event_t* e) {
                static_cast<EyeDisplay*>(lv_event_get_user_data(e))->DrawPomodoro(lv_event_get_layer(e));
            },
            LV_EVENT_DRAW_MAIN, this);

        pomo_time_label_ = lv_label_create(pomodoro_overlay_);
        lv_obj_set_style_text_font(pomo_time_label_, zongzhu_fonts::InterClock88(), 0);
        lv_obj_set_style_text_color(pomo_time_label_, lv_color_white(), 0);
        lv_label_set_text(pomo_time_label_, "25:00");
        lv_obj_align(pomo_time_label_, LV_ALIGN_CENTER, 0, 8);

        pomo_eyes_ = lv_obj_create(pomodoro_overlay_);
        lv_obj_remove_style_all(pomo_eyes_);
        lv_obj_remove_flag(pomo_eyes_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(pomo_eyes_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(pomo_eyes_, 142, 56);
        lv_obj_align(pomo_eyes_, LV_ALIGN_TOP_MID, 0, 86);
        lv_obj_add_event_cb(pomo_eyes_, [](lv_event_t* e) {
            auto* self = static_cast<EyeDisplay*>(lv_event_get_user_data(e));
            self->DrawPomodoroEyes(lv_event_get_layer(e));
        }, LV_EVENT_DRAW_MAIN, this);
    }

    void SetPomodoroVisible(bool visible) {
        if (!pomodoro_overlay_ || pomodoro_active_ == visible)
            return;
        pomodoro_active_ = visible;
        if (visible) {
            SetClockVisible(false);
            SetWeatherVisible(false);
            SetLevelVisible(false);
            SetDecibelVisible(false);
            SetSheetVisible(false);
            lv_obj_remove_flag(pomodoro_overlay_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(pomodoro_overlay_);
        } else {
            lv_obj_add_flag(pomodoro_overlay_, LV_OBJ_FLAG_HIDDEN);
            last_activity_ = lv_tick_get();
        }
    }

    void TickPomodoro(uint32_t now) {
        if (pomodoro_running_ && now - pomodoro_last_tick_ms_ >= 1000) {
            const int elapsed = static_cast<int>((now - pomodoro_last_tick_ms_) / 1000);
            pomodoro_last_tick_ms_ += static_cast<uint32_t>(elapsed) * 1000;
            pomodoro_remaining_s_ = std::max(0, pomodoro_remaining_s_ - elapsed);
            lv_obj_invalidate(pomodoro_overlay_);
            if (pomodoro_remaining_s_ == 0) {
                pomodoro_running_ = false;
                Application::GetInstance().Schedule([]() {
                    Application::GetInstance().Alert("专注完成", "番茄钟时间到，休息一下吧", "happy",
                                                     Lang::Sounds::OGG_SUCCESS);
                });
                ShowReminderAlert("专注时间到！休息一下");
            }
        }
    }

    void UpdatePomodoro(uint32_t now) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%02d:%02d", pomodoro_remaining_s_ / 60, pomodoro_remaining_s_ % 60);
        SetTextIfChanged(pomo_time_label_, buf);
        if (pomodoro_drew_running_ != pomodoro_running_ ||
            (pomodoro_running_ && now - pomodoro_last_eye_frame_ >= 32)) {
            pomodoro_last_eye_frame_ = now;
            pomodoro_drew_running_ = pomodoro_running_;
            lv_obj_invalidate(pomo_eyes_);
        }
    }

    void DrawPomodoro(lv_layer_t* layer) {
        lv_area_t origin;
        lv_obj_get_coords(pomodoro_overlay_, &origin);
        const int32_t cx = (origin.x1 + origin.x2) / 2;
        const int32_t cy = (origin.y1 + origin.y2) / 2;
        const uint16_t ring_r = static_cast<uint16_t>(screen_.width / 2 - 12);

        // Reuse Clock Face 360-degree outer progress ring
        lv_draw_arc_dsc_t arc;
        lv_draw_arc_dsc_init(&arc);
        arc.center = {cx, cy};
        arc.radius = ring_r;
        arc.width = 8;
        arc.rounded = 1;
        arc.color = lv_color_hex(0x2B2B2B);
        arc.opa = LV_OPA_COVER;
        arc.start_angle = 0;
        arc.end_angle = 360;
        lv_draw_arc(layer, &arc);

        const float frac = pomodoro_total_s_ > 0
                               ? static_cast<float>(pomodoro_remaining_s_) / pomodoro_total_s_
                               : 0.0f;
        const int32_t sweep = std::max<int32_t>(4, std::lround(frac * 360.0f));
        arc.color = lv_color_white();
        arc.start_angle = 270;
        arc.end_angle = 270 + sweep;
        lv_draw_arc(layer, &arc);

    }

    void DrawPomodoroEyes(lv_layer_t* layer) {
        lv_area_t origin;
        lv_obj_get_coords(pomo_eyes_, &origin);
        const int32_t cx = (origin.x1 + origin.x2 + 1) / 2;
        const int32_t ey = (origin.y1 + origin.y2 + 1) / 2;
        const float blink = zongzhu_faces::QuickBlink(anim_time_s_, 3.6f);
        const int32_t ew = 34;
        const int32_t eh = pomodoro_running_ ? std::max<int32_t>(6, std::lround(46 * blink)) : 18;
        const int32_t ex_ofs = pomodoro_running_ ? std::lround(std::sin(anim_time_s_ * 1.4f) * 8.0f) : 0;
        lv_draw_rect_dsc_t eye;
        lv_draw_rect_dsc_init(&eye);
        eye.bg_color = lv_color_white();
        eye.bg_opa = LV_OPA_COVER;
        eye.radius = LV_RADIUS_CIRCLE;
        for (int s : {-1, 1}) {
            const int32_t ex = cx + s * 36 + ex_ofs;
            const lv_area_t ea = {ex - ew / 2, ey - eh / 2, ex + ew / 2, ey + eh / 2};
            lv_draw_rect(layer, &eye, &ea);
        }
    }

    // ==================== 8) Monochrome Full-Screen Breathing Reminder Alert ====================
    void SetupReminderOverlay() {
        reminder_overlay_ = lv_obj_create(lv_screen_active());
        lv_obj_remove_style_all(reminder_overlay_);
        lv_obj_set_size(reminder_overlay_, screen_.width, screen_.width);
        lv_obj_center(reminder_overlay_);
        lv_obj_set_style_bg_color(reminder_overlay_, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(reminder_overlay_, LV_OPA_COVER, 0);
        lv_obj_remove_flag(reminder_overlay_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(reminder_overlay_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(reminder_overlay_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_event_cb(
            reminder_overlay_,
            [](lv_event_t* e) {
                static_cast<EyeDisplay*>(lv_event_get_user_data(e))->DrawReminderRing(lv_event_get_layer(e));
            },
            LV_EVENT_DRAW_MAIN, this);

        auto* tag = lv_label_create(reminder_overlay_);
        lv_obj_set_style_text_font(tag, small_font_, 0);
        lv_obj_set_style_text_color(tag, lv_color_hex(0xAAAAAA), 0);
        lv_label_set_text(tag, "提醒");
        lv_obj_align(tag, LV_ALIGN_CENTER, 0, -68);

        rem_text_label_ = lv_label_create(reminder_overlay_);
        lv_obj_set_style_text_font(rem_text_label_, ui_font_, 0);
        lv_obj_set_style_text_color(rem_text_label_, lv_color_white(), 0);
        FitLabel(rem_text_label_, 320, 3);
        lv_label_set_text(rem_text_label_, "时间到啦");
        lv_obj_align(rem_text_label_, LV_ALIGN_CENTER, 0, 0);

        auto* hint = lv_label_create(reminder_overlay_);
        lv_obj_set_style_text_font(hint, small_font_, 0);
        lv_obj_set_style_text_color(hint, lv_color_hex(0x888888), 0);
        lv_label_set_text(hint, "拍屏幕或晃一下静音");
        lv_obj_align(hint, LV_ALIGN_CENTER, 0, 76);
    }

    void ShowReminderAlert(const std::string& text) {
        if (!reminder_overlay_)
            return;
        reminder_active_ = true;
        reminder_last_sound_ms_ = 0;
        lv_label_set_text(rem_text_label_, text.c_str());
        lv_obj_remove_flag(reminder_overlay_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(reminder_overlay_);
    }

    void DismissReminderAlert() {
        if (!reminder_overlay_ || !reminder_active_)
            return;
        reminder_active_ = false;
        lv_obj_add_flag(reminder_overlay_, LV_OBJ_FLAG_HIDDEN);
        last_activity_ = lv_tick_get();
    }

    void UpdateReminderAlert(uint32_t now) {
        if (!reminder_last_sound_ms_ || now - reminder_last_sound_ms_ >= 3500) {
            reminder_last_sound_ms_ = now;
            Application::GetInstance().Schedule([]() {
                Application::GetInstance().PlaySound(Lang::Sounds::OGG_EXCLAMATION);
            });
        }
        lv_obj_invalidate(reminder_overlay_);
    }

    void DrawReminderRing(lv_layer_t* layer) {
        lv_area_t origin;
        lv_obj_get_coords(reminder_overlay_, &origin);
        const int32_t cx = (origin.x1 + origin.x2) / 2;
        const int32_t cy = (origin.y1 + origin.y2) / 2;
        const float pulse = 0.5f + 0.5f * std::sin(anim_time_s_ * 6.0f);

        lv_draw_arc_dsc_t arc;
        lv_draw_arc_dsc_init(&arc);
        arc.center = {cx, cy};
        arc.radius = static_cast<uint16_t>(screen_.width / 2 - 12);
        arc.width = 6 + static_cast<int32_t>(std::lround(pulse * 12.0f));
        arc.color = lv_color_white();
        arc.opa = static_cast<lv_opa_t>(80 + std::lround(pulse * 175.0f));
        arc.start_angle = 0;
        arc.end_angle = 360;
        lv_draw_arc(layer, &arc);
    }

    // ==================== 9) Book of Answers (Swiss Grid Minimalist) ====================
    static constexpr const char* kAnswers[] = {
        "现在就去", "再等等", "听小智的", "直接拿下",
        "换个方案", "必须冲", "今天休息", "果断买单",
    };

    void SetupAnswerOverlay() {
        answer_overlay_ = lv_obj_create(lv_screen_active());
        lv_obj_remove_style_all(answer_overlay_);
        lv_obj_set_size(answer_overlay_, screen_.width, screen_.width);
        lv_obj_center(answer_overlay_);
        lv_obj_set_style_bg_color(answer_overlay_, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(answer_overlay_, LV_OPA_COVER, 0);
        lv_obj_remove_flag(answer_overlay_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(answer_overlay_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(answer_overlay_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_event_cb(
            answer_overlay_,
            [](lv_event_t* e) {
                static_cast<EyeDisplay*>(lv_event_get_user_data(e))->DrawAnswerWheel(lv_event_get_layer(e));
            },
            LV_EVENT_DRAW_MAIN, this);

        ans_sub_label_ = lv_label_create(answer_overlay_);
        lv_obj_set_style_text_font(ans_sub_label_, small_font_, 0);
        lv_obj_set_style_text_color(ans_sub_label_, lv_color_hex(0x777777), 0);
        lv_obj_set_style_text_letter_space(ans_sub_label_, 2, 0);
        lv_label_set_text(ans_sub_label_, "");
        lv_obj_align(ans_sub_label_, LV_ALIGN_CENTER, 0, -40);

        ans_divider_ = lv_obj_create(answer_overlay_);
        lv_obj_remove_style_all(ans_divider_);
        lv_obj_set_size(ans_divider_, 108, 1);
        lv_obj_set_style_bg_color(ans_divider_, lv_color_hex(0x333333), 0);
        lv_obj_set_style_bg_opa(ans_divider_, LV_OPA_COVER, 0);
        lv_obj_align(ans_divider_, LV_ALIGN_CENTER, 0, -14);

        ans_main_label_ = lv_label_create(answer_overlay_);
        lv_obj_set_style_text_font(ans_main_label_, ui_font_, 0);
        lv_obj_set_style_text_color(ans_main_label_, lv_color_white(), 0);
        FitLabel(ans_main_label_, 320, 2);
        lv_label_set_text(ans_main_label_, "");
        lv_obj_align(ans_main_label_, LV_ALIGN_CENTER, 0, 37);
        SetAnswerCardOpacity(LV_OPA_TRANSP);
    }

    void SetAnswerVisible(bool visible) {
        if (!answer_overlay_ || answer_active_ == visible)
            return;
        answer_active_ = visible;
        answer_motion_.store(false, std::memory_order_relaxed);
        if (visible) {
            SetClockVisible(false);
            SetWeatherVisible(false);
            SetLevelVisible(false);
            SetDecibelVisible(false);
            SetPomodoroVisible(false);
            SetRemoteVisible(false);
            SetSheetVisible(false);
            lv_obj_remove_flag(answer_overlay_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(answer_overlay_);
        } else {
            if (answer_phase_ != AnswerPhase::Result) {
                answer_phase_ = AnswerPhase::Ready;
                SetAnswerCardOpacity(LV_OPA_TRANSP);
            }
            lv_obj_add_flag(answer_overlay_, LV_OBJ_FLAG_HIDDEN);
            last_activity_ = lv_tick_get();
        }
    }

    void BeginAnswerSpin(uint32_t now) {
        ans_idx_ = static_cast<int>(esp_random() % std::size(kAnswers));
        ans_no_ = 1 + static_cast<int>(esp_random() % 99);
        answer_phase_ = AnswerPhase::Spinning;
        ans_spin_start_ms_ = now;
        ans_start_angle_ = ans_angle_;
        SetAnswerCardOpacity(LV_OPA_TRANSP);
    }

    void SetAnswerCardOpacity(lv_opa_t opacity) {
        lv_obj_set_style_text_opa(ans_sub_label_, opacity, 0);
        lv_obj_set_style_text_opa(ans_main_label_, opacity, 0);
        lv_obj_set_style_bg_opa(ans_divider_, opacity, 0);
    }

    void UpdateAnswer(float dt) {
        constexpr uint32_t kRattleIntervalMs = 135;
        constexpr uint32_t kQuietBeforeSpinMs = 360;
        const uint32_t now = lv_tick_get();
        const bool moved = answer_motion_.exchange(false, std::memory_order_relaxed);
        if (moved && answer_phase_ != AnswerPhase::Spinning) {
            if (answer_phase_ != AnswerPhase::Shaking) {
                answer_phase_ = AnswerPhase::Shaking;
                ans_last_rattle_ms_ = now - kRattleIntervalMs;
                SetAnswerCardOpacity(LV_OPA_TRANSP);
            }
            ans_last_motion_ms_ = now;
            if (now - ans_last_rattle_ms_ >= kRattleIntervalMs) {
                ans_last_rattle_ms_ = now;
                QueueAnswerRattle();
            }
        }
        if (answer_phase_ == AnswerPhase::Shaking) {
            if (now - ans_last_motion_ms_ >= kQuietBeforeSpinMs) {
                BeginAnswerSpin(now);
            } else {
                const float quiet_fraction = static_cast<float>(now - ans_last_motion_ms_) /
                                             kQuietBeforeSpinMs;
                const float speed = 145.0f * (1.0f - quiet_fraction);
                ans_angle_ = std::fmod(ans_angle_ + speed * dt * 0.001f, 360.0f);
                lv_obj_invalidate(answer_overlay_);
                return;
            }
        }
        if (answer_phase_ == AnswerPhase::Spinning) {
            const float elapsed = (now - ans_spin_start_ms_) * 0.001f;
            static constexpr float kFastSec = 1.2f;
            static constexpr float kDecelSec = 1.5f;
            static constexpr float kFastSpeed = 1080.0f;  // deg/s
            if (elapsed < kFastSec) {
                ans_angle_ = ans_start_angle_ + kFastSpeed * elapsed;
            } else if (elapsed < kFastSec + kDecelSec) {
                const float u = (elapsed - kFastSec) / kDecelSec;  // 0..1
                const float inv = 1.0f - u;
                // Integral of kFastSpeed * (1 - u)^2 over [0, u] * kDecelSec
                const float dist = kFastSpeed * kDecelSec * (1.0f - inv * inv * inv) / 3.0f;
                ans_angle_ = ans_start_angle_ + kFastSpeed * kFastSec + dist;
            } else {
                ans_angle_ = std::fmod(ans_start_angle_ + kFastSpeed * (kFastSec + kDecelSec / 3),
                                       360.0f);
                answer_phase_ = AnswerPhase::Result;
                ans_fade_start_ms_ = now;
                char nbuf[16];
                snprintf(nbuf, sizeof(nbuf), "NO. %03d", ans_no_);
                lv_obj_set_style_text_letter_space(ans_sub_label_, 4, 0);
                lv_obj_set_style_text_color(ans_sub_label_, lv_color_hex(0x888888), 0);
                lv_label_set_text(ans_sub_label_, nbuf);
                lv_label_set_text(ans_main_label_, kAnswers[ans_idx_]);
            }
            lv_obj_invalidate(answer_overlay_);
        } else if (answer_phase_ == AnswerPhase::Result) {
            constexpr uint32_t kFadeMs = 360;
            const uint32_t elapsed = now - ans_fade_start_ms_;
            const auto opacity = static_cast<lv_opa_t>(std::min(elapsed, kFadeMs) * 255 / kFadeMs);
            if (lv_obj_get_style_text_opa(ans_main_label_, LV_PART_MAIN) != opacity)
                SetAnswerCardOpacity(opacity);
        }
    }

    void DrawAnswerWheel(lv_layer_t* layer) {
        lv_area_t origin;
        lv_obj_get_coords(answer_overlay_, &origin);
        const int32_t cx = (origin.x1 + origin.x2) / 2;
        const int32_t cy = (origin.y1 + origin.y2) / 2;
        const int32_t ring_r = screen_.width / 2 - 14;

        // 1px dark gray (#2A2A2A) hairline calibration ring near screen edge
        lv_draw_arc_dsc_t arc;
        lv_draw_arc_dsc_init(&arc);
        arc.center = {cx, cy};
        arc.radius = ring_r;
        arc.width = 1;
        arc.color = lv_color_hex(0x2A2A2A);
        arc.opa = LV_OPA_COVER;
        arc.start_angle = 0;
        arc.end_angle = 360;
        lv_draw_arc(layer, &arc);

        // Rotating hairline ticks on the outer calibration ring
        lv_draw_line_dsc_t ln;
        lv_draw_line_dsc_init(&ln);
        const float angle = (ans_angle_ - 90.0f) * 0.0174532925f;
        float dx = std::cos(angle), dy = std::sin(angle);
        constexpr float kCos15 = 0.965925826f, kSin15 = 0.258819045f;
        for (int i = 0; i < 24; ++i) {
            const int32_t inner = (i == 0) ? (ring_r - 12) : (ring_r - 6);
            ln.color = (i == 0) ? lv_color_white() : lv_color_hex(0x3A3A3A);
            ln.width = (i == 0) ? 2 : 1;
            ln.p1 = {static_cast<lv_value_precise_t>(cx + std::lround(dx * inner)),
                     static_cast<lv_value_precise_t>(cy + std::lround(dy * inner))};
            ln.p2 = {static_cast<lv_value_precise_t>(cx + std::lround(dx * ring_r)),
                     static_cast<lv_value_precise_t>(cy + std::lround(dy * ring_r))};
            lv_draw_line(layer, &ln);
            const float next_x = dx * kCos15 - dy * kSin15;
            dy = dx * kSin15 + dy * kCos15;
            dx = next_x;
        }

        // Fixed sharp alert-red (#DD001B) inverted triangle at 12 o'clock
        lv_draw_triangle_dsc_t tri;
        lv_draw_triangle_dsc_init(&tri);
        tri.color = lv_color_hex(0xDD001B);
        tri.opa = LV_OPA_COVER;
        const int32_t ty = cy - ring_r + 3;
        tri.p[0] = {static_cast<lv_value_precise_t>(cx - 7), static_cast<lv_value_precise_t>(ty)};
        tri.p[1] = {static_cast<lv_value_precise_t>(cx + 7), static_cast<lv_value_precise_t>(ty)};
        tri.p[2] = {static_cast<lv_value_precise_t>(cx), static_cast<lv_value_precise_t>(ty + 11)};
        lv_draw_triangle(layer, &tri);
    }

    // ==================== 10) BLE HID Remote (Dual-Arc Edge Rails - Scheme 6) ====================
    void SetupRemoteOverlay() {
        remote_overlay_ = lv_obj_create(lv_screen_active());
        lv_obj_remove_style_all(remote_overlay_);
        lv_obj_set_size(remote_overlay_, screen_.width, screen_.width);
        lv_obj_center(remote_overlay_);
        lv_obj_set_style_bg_color(remote_overlay_, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(remote_overlay_, LV_OPA_COVER, 0);
        lv_obj_remove_flag(remote_overlay_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(remote_overlay_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(remote_overlay_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_event_cb(
            remote_overlay_,
            [](lv_event_t* e) {
                static_cast<EyeDisplay*>(lv_event_get_user_data(e))->DrawRemote(lv_event_get_layer(e));
            },
            LV_EVENT_DRAW_MAIN, this);

        const int32_t arc_sz = screen_.width - 20;

        // Left edge arc: Volume control (130..230 deg, bottom-to-top)
        rem_vol_arc_ = lv_arc_create(remote_overlay_);
        lv_obj_set_size(rem_vol_arc_, arc_sz, arc_sz);
        lv_obj_center(rem_vol_arc_);
        lv_arc_set_bg_angles(rem_vol_arc_, 130, 230);
        lv_arc_set_angles(rem_vol_arc_, 130, 230);
        lv_arc_set_range(rem_vol_arc_, 0, 100);
        lv_arc_set_value(rem_vol_arc_, remote_vol_);
        lv_obj_remove_flag(rem_vol_arc_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_arc_color(rem_vol_arc_, lv_color_hex(0x262626), LV_PART_MAIN);
        lv_obj_set_style_arc_width(rem_vol_arc_, 16, LV_PART_MAIN);
        lv_obj_set_style_arc_rounded(rem_vol_arc_, true, LV_PART_MAIN);
        lv_obj_set_style_arc_color(rem_vol_arc_, lv_color_white(), LV_PART_INDICATOR);
        lv_obj_set_style_arc_width(rem_vol_arc_, 16, LV_PART_INDICATOR);
        lv_obj_set_style_arc_rounded(rem_vol_arc_, true, LV_PART_INDICATOR);
        lv_obj_set_style_opa(rem_vol_arc_, 0, LV_PART_KNOB);

        // Right edge arc: Main blind-touch trigger (310..50 deg)
        rem_trig_arc_ = lv_arc_create(remote_overlay_);
        lv_obj_set_size(rem_trig_arc_, arc_sz, arc_sz);
        lv_obj_center(rem_trig_arc_);
        lv_arc_set_bg_angles(rem_trig_arc_, 310, 50);
        lv_arc_set_angles(rem_trig_arc_, 310, 50);
        lv_arc_set_range(rem_trig_arc_, 0, 100);
        lv_arc_set_value(rem_trig_arc_, 100);
        lv_obj_remove_flag(rem_trig_arc_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_arc_color(rem_trig_arc_, lv_color_white(), LV_PART_MAIN);
        lv_obj_set_style_arc_width(rem_trig_arc_, 16, LV_PART_MAIN);
        lv_obj_set_style_arc_rounded(rem_trig_arc_, true, LV_PART_MAIN);
        lv_obj_set_style_arc_color(rem_trig_arc_, lv_color_white(), LV_PART_INDICATOR);
        lv_obj_set_style_arc_width(rem_trig_arc_, 16, LV_PART_INDICATOR);
        lv_obj_set_style_arc_rounded(rem_trig_arc_, true, LV_PART_INDICATOR);
        lv_obj_set_style_opa(rem_trig_arc_, 0, LV_PART_KNOB);

        // Minimalist center whitespace status label
        rem_status_label_ = lv_label_create(remote_overlay_);
        lv_obj_set_style_text_font(rem_status_label_, small_font_, 0);
        lv_obj_set_style_text_color(rem_status_label_, lv_color_hex(0x999999), 0);
        lv_obj_set_style_text_letter_space(rem_status_label_, 3, 0);
        lv_label_set_text(rem_status_label_, "NO BLE");
        lv_obj_align(rem_status_label_, LV_ALIGN_CENTER, 0, 0);
    }

    void SetRemoteVisible(bool visible) {
        if (!remote_overlay_ || remote_active_ == visible)
            return;
        remote_active_ = visible;
        if (visible) {
            SetClockVisible(false);
            SetWeatherVisible(false);
            SetLevelVisible(false);
            SetDecibelVisible(false);
            SetPomodoroVisible(false);
            SetAnswerVisible(false);
            SetMeetingVisible(false);
            SetSheetVisible(false);
            remote_right_taps_ = 0;
            remote_center_taps_ = 0;
            last_remote_refresh_ = 0;
            RefreshRemote(lv_tick_get(), true);
            lv_obj_remove_flag(remote_overlay_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(remote_overlay_);
        } else {
            lv_obj_add_flag(remote_overlay_, LV_OBJ_FLAG_HIDDEN);
            last_activity_ = lv_tick_get();
        }
    }

    void RefreshRemote(uint32_t now, bool force = false) {
        if (!force && last_remote_refresh_ && now - last_remote_refresh_ < 250)
            return;
        last_remote_refresh_ = now;
        lv_arc_set_value(rem_vol_arc_, remote_vol_);

        const bool flash = static_cast<int32_t>(remote_flash_until_ - now) > 0;
        lv_obj_set_style_arc_width(rem_trig_arc_, flash ? 22 : 16, LV_PART_INDICATOR);
        lv_obj_set_style_arc_width(rem_trig_arc_, flash ? 22 : 16, LV_PART_MAIN);

        const bool banner = static_cast<int32_t>(remote_banner_until_ - now) > 0;
        if (banner) {
            lv_obj_set_style_text_color(rem_status_label_, lv_color_white(), 0);
            lv_label_set_text(rem_status_label_, remote_banner_.c_str());
            lv_obj_align(rem_status_label_, LV_ALIGN_CENTER, remote_banner_dx_, 0);
        } else {
            const bool conn = zongzhu_ble::BleHidService::Instance().IsConnected();
            lv_obj_set_style_text_color(
                rem_status_label_, conn ? lv_color_hex(0xBBBBBB) : lv_color_hex(0x666666), 0);
            lv_label_set_text(
                rem_status_label_, conn ? (remote_music_mode_ ? "MUS / BLE" : "CAM / BLE") : "NO BLE");
            lv_obj_align(rem_status_label_, LV_ALIGN_CENTER, 0, 0);
        }
        lv_obj_invalidate(remote_overlay_);
    }

    void DrawRemote(lv_layer_t* layer) {
        lv_area_t origin;
        lv_obj_get_coords(remote_overlay_, &origin);
        const int32_t cx = (origin.x1 + origin.x2) / 2;
        const int32_t cy = (origin.y1 + origin.y2) / 2;
        const uint32_t now = lv_tick_get();
        const int32_t hop = (static_cast<int32_t>(remote_dot_hop_until_ - now) > 0) ? 14 : 0;

        // Sharp alert-red (#DD001B) anchor dot on inner midpoint of right arc
        lv_draw_rect_dsc_t dot;
        lv_draw_rect_dsc_init(&dot);
        dot.bg_color = lv_color_hex(0xDD001B);
        dot.bg_opa = LV_OPA_COVER;
        dot.radius = LV_RADIUS_CIRCLE;
        const int32_t dx = cx + (screen_.width / 2 - 36);
        const int32_t dy = cy + hop;
        const lv_area_t da = {dx - 6, dy - 6, dx + 6, dy + 6};
        lv_draw_rect(layer, &dot, &da);
    }

    void SetVolume(int val) {
        const int v = std::clamp(val, 0, 100);
        char buf[16];
        snprintf(buf, sizeof(buf), "%d%%", v);
        SetTextIfChanged(vol_val_label_, buf);
    }

    void SetBrightnessValue(int val) {
        auto* bl = Board::GetInstance().GetBacklight();
        if (!bl)
            return;
        cached_brightness_ = std::clamp(val, 10, 100);
        bl->SetBrightness(cached_brightness_, false);
        char buf[16];
        snprintf(buf, sizeof(buf), "%d%%", cached_brightness_);
        SetTextIfChanged(bri_val_label_, buf);
    }

    void SetSheetVisible(bool visible) {
        if (!sheet_overlay_ || sheet_active_ == visible)
            return;
        sheet_active_ = visible;
        if (visible) {
            SetClockVisible(false);
            if (!sheet_font_ || !sheet_font_->font())
                RefreshControlSheetFont();
            last_sheet_refresh_ = 0;
            RefreshControlSheet(lv_tick_get());
            lv_obj_remove_flag(sheet_overlay_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(sheet_overlay_);
        } else {
            lv_obj_add_flag(sheet_overlay_, LV_OBJ_FLAG_HIDDEN);
            last_activity_ = lv_tick_get();
        }
    }

    void RefreshControlSheet(uint32_t now) {
        if (last_sheet_refresh_ && now - last_sheet_refresh_ < 1000)
            return;
        last_sheet_refresh_ = now;

        auto& wm = WifiManager::GetInstance();
        char detail[64] = {};
        if (wm.IsConnected()) {
            const std::string name = "Wi-Fi: " + wm.GetSsid();
            SetTextIfChanged(sheet_wifi_label_, name.c_str());
            snprintf(detail, sizeof(detail), "%d dBm · %s", wm.GetRssi(), wm.GetIpAddress().c_str());
        } else {
            SetTextIfChanged(sheet_wifi_label_, "Wi-Fi: 未连接");
        }
        SetTextIfChanged(sheet_wifi_detail_label_, detail);

        SetTextIfChanged(sheet_ble_label_, zongzhu_ble::BleHidService::Instance().IsConnected()
                                              ? "蓝牙 1.75c · 已连接"
                                              : "蓝牙 1.75c · 等待配对");

        if (auto* codec = Board::GetInstance().GetAudioCodec();
            codec && !lv_obj_has_state(vol_slider_, LV_STATE_PRESSED)) {
            char vbuf[16];
            snprintf(vbuf, sizeof(vbuf), "%d%%", codec->output_volume());
            SetTextIfChanged(vol_val_label_, vbuf);
            lv_slider_set_value(vol_slider_, codec->output_volume(), LV_ANIM_OFF);
        }
        char bbuf[16];
        snprintf(bbuf, sizeof(bbuf), "%d%%", cached_brightness_);
        SetTextIfChanged(bri_val_label_, bbuf);
        if (bri_slider_ && !lv_obj_has_state(bri_slider_, LV_STATE_PRESSED))
            lv_slider_set_value(bri_slider_, cached_brightness_, LV_ANIM_OFF);
    }

    void Invalidate(const lv_area_t& a, const lv_area_t& b) {
        lv_area_t origin;
        lv_obj_get_coords(canvas_, &origin);
        lv_area_t u = a;
        if (b.x2 >= b.x1) {
            if (u.x2 < u.x1)
                u = b;
            else
                u = {std::min(a.x1, b.x1), std::min(a.y1, b.y1), std::max(a.x2, b.x2),
                     std::max(a.y2, b.y2)};
        }
        if (u.x2 < u.x1)
            return;
        // Pad by 4px and snap to even coordinates (CO5300 QSPI 2px alignment) to prevent 1px gray edge artifacts.
        u.x1 = (u.x1 - 4) & ~1;
        u.y1 = (u.y1 - 4) & ~1;
        u.x2 = (u.x2 + 4) | 1;
        u.y2 = (u.y2 + 4) | 1;
        lv_area_move(&u, origin.x1, origin.y1);
        lv_obj_invalidate_area(canvas_, &u);
    }

    static void QueueAnswerRattle() {
#if CONFIG_BOARD_TYPE_WAVESHARE_ESP32_S3_TOUCH_AMOLED_1_75C
        extern const char rattle_start[] asm("_binary_zongzhu_rattle_ogg_start");
        extern const char rattle_end[] asm("_binary_zongzhu_rattle_ogg_end");
        const std::string_view sound(rattle_start, static_cast<size_t>(rattle_end - rattle_start));
        auto& app = Application::GetInstance();
        if (app.GetDeviceState() != kDeviceStateIdle)
            return;
        static std::atomic<bool> queued{false};
        if (queued.exchange(true, std::memory_order_relaxed))
            return;
        const auto requested_at = esp_timer_get_time();
        app.Schedule([sound, requested_at]() {
            if (esp_timer_get_time() - requested_at < 100000)
                Application::GetInstance().PlayIdleSound(sound);
            queued.store(false, std::memory_order_relaxed);
        });
#endif
    }

    void LogStats(uint32_t now) {
        if (now - last_stat_ < 30000)
            return;
        const float secs = (now - last_stat_) / 1000.0f;
        ESP_LOGI(kTag, "fps %.1f (logic %.1f), max gap %lums, draw avg %lldus max %lldus, "
                 "raster avg %lldus max %lldus, internal heap %u (min %u)",
                 refreshes_ / secs, renders_ / secs, static_cast<unsigned long>(max_gap_ms_),
                 draws_ ? draw_us_ / draws_ : 0, max_draw_us_,
                 paints_ ? paint_us_ / paints_ : 0, max_paint_us_,
                 static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                 static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)));
        last_stat_ = now;
        refreshes_ = renders_ = max_gap_ms_ = draws_ = 0;
        draw_us_ = max_draw_us_ = 0;
        paint_us_ = max_paint_us_ = 0;
        paints_ = 0;
    }

    // ==================== 11) AI Meeting Minutes & Live Stream Recorder ====================
    void SetupMeetingOverlay() {
        meeting_overlay_ = lv_obj_create(lv_screen_active());
        lv_obj_remove_style_all(meeting_overlay_);
        lv_obj_set_size(meeting_overlay_, screen_.width, screen_.width);
        lv_obj_center(meeting_overlay_);
        lv_obj_set_style_bg_color(meeting_overlay_, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(meeting_overlay_, LV_OPA_COVER, 0);
        lv_obj_remove_flag(meeting_overlay_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(meeting_overlay_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(meeting_overlay_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_event_cb(
            meeting_overlay_,
            [](lv_event_t* e) {
                static_cast<EyeDisplay*>(lv_event_get_user_data(e))->DrawMeeting(lv_event_get_layer(e));
            },
            LV_EVENT_DRAW_MAIN, this);

        mtg_time_label_ = lv_label_create(meeting_overlay_);
        lv_obj_set_style_text_font(mtg_time_label_, zongzhu_fonts::InterClock88(), 0);
        lv_obj_set_style_text_color(mtg_time_label_, lv_color_white(), 0);
        lv_obj_set_style_transform_scale(mtg_time_label_, 170, 0);
        lv_obj_set_style_transform_pivot_x(mtg_time_label_, LV_PCT(50), 0);
        lv_obj_set_style_transform_pivot_y(mtg_time_label_, LV_PCT(50), 0);
        lv_label_set_text(mtg_time_label_, "00:00:00");
        lv_obj_align(mtg_time_label_, LV_ALIGN_CENTER, 0, -4);

        mtg_sub_label_ = lv_label_create(meeting_overlay_);
        lv_obj_set_style_text_font(mtg_sub_label_, small_font_, 0);
        lv_obj_set_style_text_color(mtg_sub_label_, lv_color_hex(0x999999), 0);
        lv_label_set_text(mtg_sub_label_, "正在整理");
        lv_obj_align(mtg_sub_label_, LV_ALIGN_CENTER, 0, 56);
        lv_obj_add_flag(mtg_sub_label_, LV_OBJ_FLAG_HIDDEN);

        // Centered pure-black summary view (Done state, no white card)
        mtg_card_ = lv_obj_create(meeting_overlay_);
        lv_obj_remove_style_all(mtg_card_);
        lv_obj_set_size(mtg_card_, 320, 244);
        lv_obj_center(mtg_card_);
        lv_obj_set_style_bg_opa(mtg_card_, LV_OPA_TRANSP, 0);
        lv_obj_remove_flag(mtg_card_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(mtg_card_, LV_OBJ_FLAG_HIDDEN);

        mtg_card_title_ = lv_label_create(mtg_card_);
        lv_obj_set_style_text_font(mtg_card_title_, small_font_, 0);
        lv_obj_set_style_text_color(mtg_card_title_, lv_color_white(), 0);
        FitLabel(mtg_card_title_, 300, 2);
        lv_label_set_text(mtg_card_title_, "会议纪要已生成");
        lv_obj_align(mtg_card_title_, LV_ALIGN_TOP_MID, 0, 10);

        mtg_card_body_ = lv_label_create(mtg_card_);
        lv_obj_set_style_text_font(mtg_card_body_, small_font_, 0);
        lv_obj_set_style_text_color(mtg_card_body_, lv_color_hex(0xCCCCCC), 0);
        lv_obj_set_style_text_line_space(mtg_card_body_, 3, 0);
        FitLabel(mtg_card_body_, 300, 5);
        lv_label_set_text(mtg_card_body_, "");
        lv_obj_align(mtg_card_body_, LV_ALIGN_TOP_MID, 0, 68);

        mtg_feishu_label_ = lv_label_create(mtg_card_);
        lv_obj_set_style_text_font(mtg_feishu_label_, small_font_, 0);
        lv_obj_set_style_text_color(mtg_feishu_label_, lv_color_hex(0xDD001B), 0);
        lv_obj_set_style_text_align(mtg_feishu_label_, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_text(mtg_feishu_label_, "");
        lv_obj_align(mtg_feishu_label_, LV_ALIGN_BOTTOM_MID, 0, -8);
    }

    void WakeMeetingBrightness() {
        if (!meeting_dimmed_)
            return;
        meeting_dimmed_ = false;
        meeting_cur_bri_ = 50.0f;
        if (auto* bl = Board::GetInstance().GetBacklight())
            bl->SetBrightness(50, false);
    }

    void SetMeetingVisible(bool visible) {
        if (!meeting_overlay_ || meeting_active_ == visible)
            return;
        meeting_active_ = visible;
        if (visible) {
            SetClockVisible(false);
            SetWeatherVisible(false);
            SetLevelVisible(false);
            SetDecibelVisible(false);
            SetPomodoroVisible(false);
            SetAnswerVisible(false);
            SetRemoteVisible(false);
            SetSheetVisible(false);
            meeting_saved_bri_ = cached_brightness_;
            meeting_cur_bri_ = static_cast<float>(cached_brightness_);
            meeting_dimmed_ = false;
            meeting_last_touch_ms_ = lv_tick_get();
            meeting_last_bri_ms_ = meeting_last_touch_ms_;
            meeting_hold_prog_ = 0.0f;
            meeting_result_since_ = 0;
            meeting_drawn_state_ = zongzhu_meeting::State::Idle;
            lv_obj_add_flag(mtg_card_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(meeting_overlay_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(meeting_overlay_);
        } else {
            lv_obj_add_flag(meeting_overlay_, LV_OBJ_FLAG_HIDDEN);
            meeting_dimmed_ = false;
            if (auto* bl = Board::GetInstance().GetBacklight())
                bl->SetBrightness(static_cast<uint8_t>(std::clamp(meeting_saved_bri_, 10, 100)), true);
            last_activity_ = lv_tick_get();
        }
    }

    void HandleMeetingTap(bool touch = false) {
        last_activity_ = lv_tick_get();
        meeting_last_touch_ms_ = last_activity_;
        WakeMeetingBrightness();
        auto& service = zongzhu_meeting::MeetingService::Instance();
        const auto state = service.GetState();
        if (state == zongzhu_meeting::State::Summarizing || state == zongzhu_meeting::State::Done) {
            SetMeetingVisible(false);
            return;
        }
        if (touch && state == zongzhu_meeting::State::Idle) {
            const int dx = press_point_.x - screen_.width / 2;
            const int dy = press_point_.y - screen_.width / 2;
            if (dx * dx + dy * dy > 60 * 60)
                return;
        }
        if (service.StartOrTogglePause())
            meeting_result_seen_ = false;
    }

    void UpdateMeeting(uint32_t now, float dt) {
        auto& ms = zongzhu_meeting::MeetingService::Instance();
        const auto st = ms.GetState();
        const bool state_changed = st != meeting_drawn_state_;
        meeting_drawn_state_ = st;
        const float raw_lvl = ms.GetLiveLevel();
        meeting_wave_lvl_ += (raw_lvl - meeting_wave_lvl_) * eyes::Ease(dt, 18.0f);

        if (st == zongzhu_meeting::State::Recording) {
            if (!meeting_dimmed_ && now - meeting_last_touch_ms_ >= 30000) {
                meeting_dimmed_ = true;
            }
            const float target_bri = meeting_dimmed_ ? 10.0f : 50.0f;
            if (std::fabs(meeting_cur_bri_ - target_bri) > 0.5f && now - meeting_last_bri_ms_ >= 50) {
                meeting_last_bri_ms_ = now;
                meeting_cur_bri_ += (target_bri - meeting_cur_bri_) * std::min(1.0f, dt * 0.008f);
                if (std::fabs(meeting_cur_bri_ - target_bri) <= 0.6f)
                    meeting_cur_bri_ = target_bri;
                if (auto* bl = Board::GetInstance().GetBacklight())
                    bl->SetBrightness(static_cast<uint8_t>(std::lround(meeting_cur_bri_)), false);
            }
        } else {
            WakeMeetingBrightness();
        }

        if (st == zongzhu_meeting::State::Idle) {
            lv_obj_add_flag(mtg_time_label_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(mtg_card_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(mtg_sub_label_, LV_OBJ_FLAG_HIDDEN);
            if (!state_changed)
                return;
        } else if (st == zongzhu_meeting::State::Recording || st == zongzhu_meeting::State::Paused) {
            lv_obj_add_flag(mtg_card_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(mtg_time_label_, LV_OBJ_FLAG_HIDDEN);
            const uint32_t sec = ms.GetElapsedSec();
            char tbuf[16];
            snprintf(tbuf, sizeof(tbuf), "%02lu:%02lu:%02lu",
                     static_cast<unsigned long>(sec / 3600),
                     static_cast<unsigned long>((sec / 60) % 60),
                     static_cast<unsigned long>(sec % 60));
            SetTextIfChanged(mtg_time_label_, tbuf);
            const auto color = meeting_dimmed_ ? lv_color_hex(0x666666) : lv_color_white();
            if (!lv_color_eq(lv_obj_get_style_text_color(mtg_time_label_, LV_PART_MAIN), color))
                lv_obj_set_style_text_color(mtg_time_label_, color, 0);
            lv_obj_add_flag(mtg_sub_label_, LV_OBJ_FLAG_HIDDEN);
        } else if (st == zongzhu_meeting::State::Summarizing) {
            meeting_spin_deg_ = std::fmod(meeting_spin_deg_ + dt * 0.36f, 360.0f);
            lv_obj_add_flag(mtg_time_label_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(mtg_card_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(mtg_sub_label_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_text_color(mtg_sub_label_, lv_color_white(), 0);
        } else if (st == zongzhu_meeting::State::Done) {
            if (!lv_obj_has_flag(mtg_card_, LV_OBJ_FLAG_HIDDEN)) {
                if (!pressed_ && now - meeting_result_since_ >= 6000)
                    SetMeetingVisible(false);
                return;
            }
            meeting_result_seen_ = true;
            meeting_result_since_ = now;
            lv_obj_add_flag(mtg_time_label_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(mtg_sub_label_, LV_OBJ_FLAG_HIDDEN);
            const auto res = ms.GetSummary();
            lv_label_set_text(mtg_card_title_, res.title.empty() ? "会议纪要已生成" : res.title.c_str());
            const std::string body = res.todos.empty() ? res.summary : res.summary + "\n" + res.todos;
            lv_label_set_text(mtg_card_body_, body.c_str());
            lv_label_set_text(mtg_feishu_label_, res.feishu_synced ? "已同步至飞书" :
                              res.summary_ready ? "未同步至飞书" : "");
            lv_obj_remove_flag(mtg_card_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(mtg_card_);
            return;
        }
        lv_obj_invalidate(meeting_overlay_);
    }

    void DrawMeeting(lv_layer_t* layer) {
        lv_area_t origin;
        lv_obj_get_coords(meeting_overlay_, &origin);
        const int32_t cx = (origin.x1 + origin.x2) / 2;
        const int32_t cy = (origin.y1 + origin.y2) / 2;
        const auto st = zongzhu_meeting::MeetingService::Instance().GetState();
        const uint32_t now = lv_tick_get();

        if (st == zongzhu_meeting::State::Idle) {
            // Enlarged 120px white hollow ring + 44px alert-red (#DD001B) center dot
            lv_draw_arc_dsc_t arc;
            lv_draw_arc_dsc_init(&arc);
            arc.center = {cx, cy};
            arc.radius = 60;
            arc.width = 3;
            arc.color = lv_color_white();
            arc.opa = LV_OPA_COVER;
            arc.start_angle = 0;
            arc.end_angle = 360;
            lv_draw_arc(layer, &arc);

            lv_draw_rect_dsc_t dot;
            lv_draw_rect_dsc_init(&dot);
            dot.bg_color = lv_color_hex(0xDD001B);
            dot.bg_opa = LV_OPA_COVER;
            dot.radius = LV_RADIUS_CIRCLE;
            const lv_area_t da = {cx - 22, cy - 22, cx + 22, cy + 22};
            lv_draw_rect(layer, &dot, &da);
            return;
        }

        if (st == zongzhu_meeting::State::Recording || st == zongzhu_meeting::State::Paused) {
            // 1Hz breathing red dot above timer
            const float breath = 0.35f + 0.65f * (0.5f + 0.5f * std::sin(now * 0.00628318f));
            lv_draw_rect_dsc_t dot;
            lv_draw_rect_dsc_init(&dot);
            dot.bg_color = lv_color_hex(0xDD001B);
            dot.bg_opa = static_cast<lv_opa_t>(
                std::lround((meeting_dimmed_ ? 90.0f : 255.0f) * (st == zongzhu_meeting::State::Paused ? 0.4f : breath)));
            dot.radius = LV_RADIUS_CIRCLE;
            const lv_area_t da = {cx - 7, cy - 72, cx + 7, cy - 58};
            lv_draw_rect(layer, &dot, &da);

            // A single native arc keeps the circle continuous as the voice level changes.
            if (!meeting_dimmed_) {
                const float level =
                    st == zongzhu_meeting::State::Recording ? meeting_wave_lvl_ : 0.0f;
                lv_draw_arc_dsc_t ring;
                lv_draw_arc_dsc_init(&ring);
                ring.center = {cx, cy};
                ring.radius = screen_.width / 2 - 14 - std::lround(level * 10.0f);
                ring.width = 2 + std::lround(level * 2.0f);
                ring.color = lv_color_white();
                ring.opa = st == zongzhu_meeting::State::Paused ? 90 : 200 + std::lround(level * 45);
                ring.start_angle = 0;
                ring.end_angle = 360;
                lv_draw_arc(layer, &ring);
            }

            // 1.5s long-press white confirmation progress ring
            if (meeting_hold_prog_ > 0.01f) {
                lv_draw_arc_dsc_t arc;
                lv_draw_arc_dsc_init(&arc);
                arc.center = {cx, cy};
                arc.radius = screen_.width / 2 - 26;
                arc.width = 6;
                arc.color = lv_color_white();
                arc.opa = LV_OPA_COVER;
                arc.start_angle = 270;
                arc.end_angle = 270 + static_cast<int32_t>(std::lround(meeting_hold_prog_ * 360.0f));
                lv_draw_arc(layer, &arc);
            }
            return;
        }

        if (st == zongzhu_meeting::State::Summarizing) {
            lv_draw_arc_dsc_t arc;
            lv_draw_arc_dsc_init(&arc);
            arc.center = {cx, cy - 16};
            arc.radius = 28;
            arc.width = 2;
            arc.color = lv_color_white();
            arc.opa = LV_OPA_COVER;
            arc.start_angle = static_cast<int32_t>(meeting_spin_deg_);
            arc.end_angle = static_cast<int32_t>(meeting_spin_deg_) + 110;
            lv_draw_arc(layer, &arc);
        }
    }

    void ShufflePendantPool(eyes::Mood avoid_first = eyes::Mood::Resting) {
        static constexpr eyes::Mood kPool[21] = {
            eyes::Mood::Idle,      eyes::Mood::Happy,       eyes::Mood::Laughing,
            eyes::Mood::Funny,     eyes::Mood::Sad,         eyes::Mood::Angry,
            eyes::Mood::Crying,    eyes::Mood::Loving,      eyes::Mood::Embarrassed,
            eyes::Mood::Surprised, eyes::Mood::Shocked,     eyes::Mood::Thinking,
            eyes::Mood::Winking,   eyes::Mood::Cool,        eyes::Mood::Relaxed,
            eyes::Mood::Delicious, eyes::Mood::Kissy,       eyes::Mood::Confident,
            eyes::Mood::Sleepy,    eyes::Mood::Silly,       eyes::Mood::Confused,
        };
        for (int i = 0; i < 21; ++i)
            pendant_pool_[i] = kPool[i];
        for (int i = 20; i > 0; --i) {
            const int j = static_cast<int>(esp_random() % static_cast<uint32_t>(i + 1));
            std::swap(pendant_pool_[i], pendant_pool_[j]);
        }
        if (pendant_pool_[0] == avoid_first)
            std::swap(pendant_pool_[0], pendant_pool_[1 + (esp_random() % 20)]);
        pendant_pool_pos_ = 0;
    }

    eyes::Mood NextPendantMood() {
        const eyes::Mood prev = mood_;
        if (pendant_pool_pos_ >= 21)
            ShufflePendantPool(prev);
        return pendant_pool_[pendant_pool_pos_++];
    }

    void EnterPendantMode(uint32_t now) {
        int level = 100;
        bool charging = false, discharging = false;
        if (Board::GetInstance().GetBatteryLevel(level, charging, discharging) && charging) {
            if (on_pendant_mode_)
                on_pendant_mode_(false);
            return;
        }
        pendant_active_ = true;
        pendant_low_batt_ = (level < 15);
        pendant_saved_bri_ = cached_brightness_;
        pendant_cur_bri_ = static_cast<float>(cached_brightness_);
        pendant_last_bri_ms_ = now;
        pendant_last_batt_ms_ = now;
        face_down_sleep_ = false;
        upside_down_ = false;
        idle_resting_entered_ = false;
        SetWeatherVisible(false);
        SetClockVisible(false);
        SetLevelVisible(false);
        SetDecibelVisible(false);
        SetPomodoroVisible(false);
        SetAnswerVisible(false);
        SetRemoteVisible(false);
        SetSheetVisible(false);
        if (chat_message_label_)
            lv_obj_add_flag(chat_message_label_, LV_OBJ_FLAG_HIDDEN);
        pendant_pool_pos_ = 21;
        mood_ = NextPendantMood();
        reaction_until_ = 0;
        pendant_next_switch_ms_ = now + 5000 + (esp_random() % 3001);
        ESP_LOGI(kTag, "Entered Pendant Mode (saved bri=%d, batt=%d%%)", pendant_saved_bri_, level);
        if (on_pendant_mode_)
            on_pendant_mode_(true);
    }

    void ExitPendantModeLocked() {
        if (!pendant_active_)
            return;
        pendant_active_ = false;
        pendant_low_batt_ = false;
        cached_brightness_ = pendant_saved_bri_;
        if (auto* bl = Board::GetInstance().GetBacklight())
            bl->SetBrightness(static_cast<uint8_t>(std::clamp(cached_brightness_, 10, 100)), true);
        mood_ = eyes::Mood::Idle;
        reaction_until_ = 0;
        last_activity_ = lv_tick_get();
        idle_resting_entered_ = false;
        ShowChat();
        ESP_LOGI(kTag, "Exited Pendant Mode (restored bri=%d)", cached_brightness_);
        if (on_pendant_mode_)
            on_pendant_mode_(false);
    }

    void TriggerPendantSurprise(uint32_t now) {
        static constexpr eyes::Mood kReactions[3] = {
            eyes::Mood::Surprised, eyes::Mood::Dizzy, eyes::Mood::Happy
        };
        mood_ = kReactions[esp_random() % 3];
        reaction_until_ = 0;
        pendant_next_switch_ms_ = now + 5000 + (esp_random() % 3001);
    }

    void UpdatePendant(uint32_t now, float dt) {
        if (now - pendant_last_batt_ms_ >= 2000) {
            pendant_last_batt_ms_ = now;
            int level = 100;
            bool charging = false, discharging = false;
            if (Board::GetInstance().GetBatteryLevel(level, charging, discharging)) {
                if (charging) {
                    ExitPendantModeLocked();
                    return;
                }
                pendant_low_batt_ = (level < 15);
            }
        }
        const float target_bri = pendant_low_batt_ ? 20.0f : 50.0f;
        if (std::fabs(pendant_cur_bri_ - target_bri) > 0.5f && now - pendant_last_bri_ms_ >= 50) {
            pendant_last_bri_ms_ = now;
            pendant_cur_bri_ += (target_bri - pendant_cur_bri_) * std::min(1.0f, dt * 0.008f);
            if (std::fabs(pendant_cur_bri_ - target_bri) <= 0.6f)
                pendant_cur_bri_ = target_bri;
            if (auto* bl = Board::GetInstance().GetBacklight())
                bl->SetBrightness(static_cast<uint8_t>(std::lround(pendant_cur_bri_)), false);
        }
        if (static_cast<int32_t>(now - pendant_next_switch_ms_) >= 0) {
            mood_ = NextPendantMood();
            reaction_until_ = 0;
            pendant_next_switch_ms_ = now + 5000 + (esp_random() % 3001);
        }
    }

    void Render() {
        if (!canvas_)
            return;
        const uint32_t now = lv_tick_get();
        const uint32_t gap = now - last_tick_;
        const float dt = std::min<uint32_t>(gap, 100);
        last_tick_ = now;
        ++renders_;
        max_gap_ms_ = std::max(max_gap_ms_, gap);

        if (boot_animating_) {
            constexpr float kBootDurationMs = 1440.0f;
            const float progress = (now - boot_started_) / kBootDurationMs;
            if (progress < 1.0f) {
                const float angle = progress * 6.283185307f;
                const float sweep = std::min(1.0f, std::min(progress, 1.0f - progress) * 10.0f);
                gaze_x_ = std::sin(angle) * sweep * 0.9f;
                gaze_y_ = -std::cos(angle) * sweep * 0.9f;
                anim_time_s_ = (now - boot_started_) * 0.001f;
                RenderCapsules(eyes::Mood::Resting, now, dt, 1.0f);
                LogStats(now);
                return;
            }
            boot_animating_ = false;
            last_activity_ = now;
            ShowChat();
        }

        if (now - weather_poll_tick_ >= 8000 &&
            Application::GetInstance().GetDeviceState() == kDeviceStateIdle &&
            heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) >= 18 * 1024) {
            weather_poll_tick_ = now;
            zongzhu_weather::WeatherService::Instance().RefreshAsync();
        }

        TickPomodoro(now);
        SyncWifiProvisionOverlay();
        if (wifi_prov_active_) {
            LogStats(now);
            return;
        }

        ConsumeImuEvents(now);
        PollTouch(now);

        if (!last_reminder_check_ms_ || now - last_reminder_check_ms_ >= 1000) {
            last_reminder_check_ms_ = now;
            std::string due_text;
            if (zongzhu_reminder::ReminderService::Instance().CheckDue(due_text)) {
                ShowReminderAlert(due_text);
            }
        }
        if (reminder_active_) {
            anim_time_s_ = now / 1000.0f;
            UpdateReminderAlert(now);
            LogStats(now);
            return;
        }
        if (answer_active_) {
            UpdateAnswer(dt);
            LogStats(now);
            return;
        }
        if (remote_active_) {
            RefreshRemote(now);
            LogStats(now);
            return;
        }
        if (meeting_active_) {
            UpdateMeeting(now, dt);
            LogStats(now);
            return;
        }
        if (pomodoro_active_) {
            anim_time_s_ = now / 1000.0f;
            UpdatePomodoro(now);
            LogStats(now);
            return;
        }
        if (level_active_) {
            UpdateLevel(dt);
            LogStats(now);
            return;
        }
        if (decibel_active_) {
            UpdateDecibel(now, dt);
            LogStats(now);
            return;
        }
        if (weather_active_) {
            RefreshWeather(now);
            if (now - last_activity_ >= 45000)
                SetWeatherVisible(false);
            LogStats(now);
            return;
        }
        if (sheet_active_) {
            RefreshControlSheet(now);
            // Auto-close control sheet after 30s of inactivity
            if (now - last_activity_ >= 30000)
                SetSheetVisible(false);
            LogStats(now);
            return;
        }

        if (pendant_active_) {
            UpdatePendant(now, dt);
        }

        auto& app = Application::GetInstance();
        const auto dev_state = app.GetDeviceState();
        const bool busy = pendant_active_ || (dev_state != kDeviceStateIdle) ||
                          dizzy_.load(std::memory_order_relaxed) ||
                          face_down_sleep_ || upside_down_ ||
                          (static_cast<int32_t>(reaction_until_ - now) > 0) || pressed_;
        if (busy) {
            last_activity_ = now;
            idle_resting_entered_ = false;
            if (clock_active_)
                SetClockVisible(false);
        } else {
            const uint32_t idle_for = now - last_activity_;
            // 1) 30 seconds idle -> switch to calm Resting expression & clear leftover chat text
            if (!idle_resting_entered_ && idle_for >= kIdleRestingMs) {
                idle_resting_entered_ = true;
                if (!last_text_.empty()) {
                    last_text_.clear();
                    ShowChat();
                }
            }
            // 2) 5 minutes (300s) idle -> enter Idle Clock Face
            if (!clock_active_ && idle_for >= kIdleClockMs) {
                SetClockVisible(true);
            }
        }

        if (clock_active_) {
            UpdateClock(now);
            LogStats(now);
            return;
        }

        const float raw_voice = app.GetAudioService().GetOutputLevel();
        const float vk = eyes::Ease(dt, raw_voice > voice_level_ ? 26.0f : 12.0f);
        voice_level_ += (raw_voice - voice_level_) * vk;
        if (voice_level_ < 0.005f)
            voice_level_ = 0.0f;

        const auto raw_mood = CurrentMood(now);
        const bool is_neutral_mood = (raw_mood == eyes::Mood::Idle || raw_mood == eyes::Mood::Resting ||
                                      raw_mood == eyes::Mood::Listening || raw_mood == eyes::Mood::Speaking);
        // During active conversation, preserve expressive AI emotions (Happy, Thinking, etc.)
        // while letting neutral/idle states animate as Speaking.
        const bool in_conv = (dev_state == kDeviceStateSpeaking || dev_state == kDeviceStateListening ||
                              dev_state == kDeviceStateNotifying);
        const bool reaction_on = !in_conv && (dizzy_.load(std::memory_order_relaxed) || face_down_sleep_ ||
                                              upside_down_ || (static_cast<int32_t>(reaction_until_ - now) > 0));
        const auto mood = (!reaction_on && is_neutral_mood &&
                           (dev_state == kDeviceStateSpeaking || dev_state == kDeviceStateNotifying ||
                            voice_level_ > 0.03f))
                              ? eyes::Mood::Speaking
                              : raw_mood;
        anim_time_s_ = now / 1000.0f;

        const auto& spec = Spec(layout_);
        UpdateGaze(now, dt, mood, spec.box_y + spec.center_y);

        if (face_pixels_ && zongzhu_faces::IsIllustrated(mood)) {
            if (!was_illustrated_ || mood != active_mood_ || now - last_face_paint_ >= 30) {
                const auto previous = face_raster_.Bounds();
                face_raster_.Clear();
                const auto start = esp_timer_get_time();
                zongzhu_faces::DrawFace(face_raster_, mood, CenterX(), spec.center_y,
                                        spec.scale, anim_time_s_, gaze_x_, gaze_y_);
                const auto elapsed = esp_timer_get_time() - start;
                paint_us_ += elapsed;
                max_paint_us_ = std::max(max_paint_us_, elapsed);
                ++paints_;
                if (!was_illustrated_)
                    lv_obj_invalidate(canvas_);
                else
                    Invalidate(previous, face_raster_.Bounds());
                was_illustrated_ = true;
                last_face_paint_ = now;
            }
            active_mood_ = mood;
            LogStats(now);
            return;
        }
        if (was_illustrated_) {
            was_illustrated_ = false;
            lv_obj_invalidate(canvas_);
        }
        active_mood_ = mood;
        RenderCapsules(mood, now, dt, BlinkFactor(now, mood));
        LogStats(now);
    }

    void RenderCapsules(eyes::Mood mood, uint32_t now, float dt, float blink) {
        const auto& spec = Spec(layout_);
        auto target = eyes::FaceFor(mood, anim_time_s_);
        if (voice_level_ > 0.02f) {
            const float bounce = voice_level_ * 16.0f;
            const float squash = voice_level_ * 6.0f;
            target.left.h += bounce;
            target.right.h += bounce;
            target.left.w -= squash;
            target.right.w -= squash;
            target.left.dy -= voice_level_ * 5.0f;
            target.right.dy -= voice_level_ * 5.0f;
        }
        const float k = eyes::Ease(dt, mood == eyes::Mood::Dizzy ? 16 : 11);
        face_.left = eyes::Mix(face_.left, target.left, k);
        face_.right = eyes::Mix(face_.right, target.right, k);

        const float half = eyes::kHomeX * spec.scale;
        const EyeGeom next[2] = {
            ComputeEye(face_.left, CenterX() - half, spec.center_y, spec.scale, blink, now, 0, mood),
            ComputeEye(face_.right, CenterX() + half, spec.center_y, spec.scale, blink, now, 1, mood)};
        for (int i = 0; i < 2; ++i) {
            if (!(next[i] == geom_[i])) {
                Invalidate(geom_[i].box, next[i].box);
                geom_[i] = next[i];
            }
        }
        const MouthGeom next_mouth = ComputeMouth(mood, spec.center_y, spec.scale);
        if (!(next_mouth == mouth_geom_)) {
            Invalidate(mouth_geom_.box, next_mouth.box);
            mouth_geom_ = next_mouth;
        }
    }
};
