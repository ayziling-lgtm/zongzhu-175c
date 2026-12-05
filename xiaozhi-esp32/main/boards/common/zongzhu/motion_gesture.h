#pragma once
// Rich 6-axis IMU gesture & posture engine for Zongzhu eyes:
// - 2D tilt gaze
// - Left-right shake -> Dizzy
// - Face-down flip (screen down on desk) -> Sleepy, flip back up -> Surprised
// - Upside-down hold (USB-C pointing up) -> Silly / Confused
// - Sharp tap / sudden pickup jolt -> Shocked / Surprised
// - Flat spin / twist on desk (gyro Z) -> Cool

#include <esp_log.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <utility>

enum class ImuEvent : uint8_t {
    FaceDownEnter,
    FaceDownExit,
    UpsideDownEnter,
    UpsideDownExit,
    Jolt,
    Spin,
    PendantEnter,
    PendantExitStill,
    AnswerMotion,
};

class MotionGesture {
public:
    using TiltCallback = std::function<void(float tilt_x, float tilt_y)>;
    using ShakeCallback = std::function<void(bool active)>;
    using EventCallback = std::function<void(ImuEvent event)>;

    void SetCallbacks(TiltCallback on_tilt, ShakeCallback on_shake, EventCallback on_event = nullptr) {
        on_tilt_ = std::move(on_tilt);
        on_shake_ = std::move(on_shake);
        on_event_ = std::move(on_event);
    }

    void ResetPendant() {
        pendant_active_ = false;
        pendant_sway_ms_ = 0;
        pendant_pause_ms_ = 0;
        pendant_still_ms_ = 0;
    }

    void Feed(float sx, float sy, uint32_t now, float sz = 1.0f, float gz_dps = 0.0f) {
        if (settled_ == 0) {
            lp_x_ = slow_x_ = sx;
            lp_y_ = sy;
            lp_z_ = sz;
        }
        lp_x_ += (sx - lp_x_) * 0.15f;
        lp_y_ += (sy - lp_y_) * 0.15f;
        lp_z_ += (sz - lp_z_) * 0.12f;
        slow_x_ += (sx - slow_x_) * 0.05f;
        const float hp = sx - slow_x_;
        activity_ = activity_ * 0.9f + std::fabs(hp) * 0.1f;

        if (settled_ < kSettleSamples) {
            centre_x_ = lp_x_;
            centre_y_ = lp_y_;
            if (++settled_ == kSettleSamples)
                ESP_LOGI(kTag, "Motion ready, rest (%.2f, %.2f, %.2f)", centre_x_, centre_y_, lp_z_);
            return;
        }

        // Re-centre only after the board has rested in normal orientation for a while.
        if (activity_ < kCalmG && lp_z_ > -0.3f && lp_y_ > -0.4f) {
            if (still_since_ == 0)
                still_since_ = now;
            if (now - still_since_ > kRecentreAfterMs) {
                centre_x_ += (lp_x_ - centre_x_) * 0.02f;
                centre_y_ += (lp_y_ - centre_y_) * 0.02f;
            }
        } else {
            still_since_ = 0;
        }
        if (on_tilt_)
            on_tilt_(Shape(lp_x_ - centre_x_), Shape(lp_y_ - centre_y_));

        // 1. Face-down flip detection (placed screen-down on desk: sz strongly negative)
        if (!face_down_) {
            if (lp_z_ < -0.68f && std::fabs(lp_x_) < 0.45f) {
                if (face_down_since_ == 0) face_down_since_ = now;
                else if (now - face_down_since_ >= 600) {
                    face_down_ = true;
                    ESP_LOGI(kTag, "IMU: face-down sleep");
                    if (on_event_) on_event_(ImuEvent::FaceDownEnter);
                }
            } else {
                face_down_since_ = 0;
            }
        } else if (lp_z_ > 0.25f) {
            face_down_ = false;
            face_down_since_ = 0;
            ESP_LOGI(kTag, "IMU: flipped back up");
            if (on_event_) on_event_(ImuEvent::FaceDownExit);
        }

        // 2. Upside-down orientation (held with top pointing down: sy < -0.68g)
        if (!upside_down_) {
            if (!face_down_ && lp_y_ < -0.68f) {
                if (upside_since_ == 0) upside_since_ = now;
                else if (now - upside_since_ >= 550) {
                    upside_down_ = true;
                    ESP_LOGI(kTag, "IMU: upside-down");
                    if (on_event_) on_event_(ImuEvent::UpsideDownEnter);
                }
            } else {
                upside_since_ = 0;
            }
        } else if (lp_y_ > -0.25f) {
            upside_down_ = false;
            upside_since_ = 0;
            if (on_event_) on_event_(ImuEvent::UpsideDownExit);
        }

        // 3. Sudden jolt / tap impulse (single sharp acceleration spike when not already shaking)
        const float mag = std::sqrt(sx * sx + sy * sy + sz * sz);
        if (!shaking_ && !face_down_ && std::fabs(mag - 1.0f) > 0.95f && now - last_jolt_ > 1800) {
            last_jolt_ = now;
            ESP_LOGI(kTag, "IMU: jolt (mag=%.2fg)", mag);
            if (on_event_) on_event_(ImuEvent::Jolt);
        }

        if (on_event_)
            UpdateAnswerMotion(sx - lp_x_, sy - lp_y_, sz - lp_z_, now);

        // 4. Flat spin / twist around Z axis (gyro)
        if (!shaking_ && !face_down_ && std::fabs(gz_dps) > 120.0f) {
            const float dt_s = last_feed_ ? std::min<uint32_t>(now - last_feed_, 50) * 0.001f : 0.02f;
            spin_deg_ += gz_dps * dt_s;
            if (std::fabs(spin_deg_) >= 95.0f && now - last_spin_ > 2200) {
                spin_deg_ = 0;
                last_spin_ = now;
                ESP_LOGI(kTag, "IMU: spin twist");
                if (on_event_) on_event_(ImuEvent::Spin);
            }
        } else {
            spin_deg_ *= 0.9f;
        }
        const uint32_t dt_ms = last_feed_ ? std::min<uint32_t>(now - last_feed_, 50) : 20;
        last_feed_ = now;

        // 4b. Pendant Mode detection: sustained gentle sway (0.15g..0.80g) for 120s
        //     with <=5s pause tolerance; auto-exit after 180s continuous stillness.
        const float sway = std::max(std::fabs(mag - 1.0f), std::fabs(mag - prev_mag_));
        prev_mag_ = mag;
        if (!pendant_active_) {
            if (sway >= kPendantMinG && sway <= kPendantMaxG) {
                pendant_sway_ms_ += dt_ms;
                pendant_pause_ms_ = 0;
                if (pendant_sway_ms_ >= kPendantEnterMs) {
                    pendant_active_ = true;
                    pendant_still_ms_ = 0;
                    ESP_LOGI(kTag, "IMU: Pendant Mode enter");
                    if (on_event_) on_event_(ImuEvent::PendantEnter);
                }
            } else {
                pendant_pause_ms_ += dt_ms;
                if (pendant_pause_ms_ > kPendantPauseGraceMs) {
                    pendant_sway_ms_ = 0;
                }
            }
        } else {
            if (sway < kPendantStillG) {
                pendant_still_ms_ += dt_ms;
                if (pendant_still_ms_ >= kPendantExitStillMs) {
                    pendant_active_ = false;
                    pendant_sway_ms_ = 0;
                    pendant_pause_ms_ = 0;
                    ESP_LOGI(kTag, "IMU: Pendant Mode auto-exit (still)");
                    if (on_event_) on_event_(ImuEvent::PendantExitStill);
                }
            } else {
                pendant_still_ms_ = 0;
            }
        }

        // 5. Left-right shake -> Dizzy
        if (!shaking_) {
            if (lobes_ > 0 && now - last_lobe_ > kLobeMaxGapMs)
                lobes_ = 0;
            if (lobe_open_ && std::fabs(hp) < kLobeResetG)
                lobe_open_ = false;
            const int sign = hp > 0 ? 1 : -1;
            if (!lobe_open_ && std::fabs(hp) > kLobeG) {
                lobe_open_ = true;
                const uint32_t gap = now - last_lobe_;
                if (lobes_ == 0 || (sign != last_sign_ && gap >= kLobeMinGapMs))
                    ++lobes_;
                else
                    lobes_ = 1;
                last_sign_ = sign;
                last_lobe_ = now;
                ESP_LOGI(kTag, "Shake lobe %d/%d", lobes_, kLobesToTrigger);
            }
            if (lobes_ >= kLobesToTrigger) {
                shaking_ = true;
                lobes_ = 0;
                calm_since_ = 0;
                ESP_LOGI(kTag, "Shake: dizzy");
                if (on_shake_)
                    on_shake_(true);
            }
        } else if (activity_ < kCalmG) {
            if (calm_since_ == 0)
                calm_since_ = now;
            else if (now - calm_since_ >= kCalmForMs) {
                shaking_ = false;
                ESP_LOGI(kTag, "Steady again");
                if (on_shake_)
                    on_shake_(false);
            }
        } else {
            calm_since_ = 0;
        }
    }

private:
    static constexpr const char* kTag = "MotionGesture";

    static constexpr float kDeadZoneG = 0.03f;
    static constexpr float kFullTiltG = 0.30f;
    static constexpr uint32_t kRecentreAfterMs = 3000;
    static constexpr int kSettleSamples = 25;

    static constexpr float kLobeG = 0.55f;
    static constexpr float kLobeResetG = 0.2f;
    static constexpr uint32_t kLobeMinGapMs = 70;
    static constexpr uint32_t kLobeMaxGapMs = 450;
    static constexpr int kLobesToTrigger = 4;
    static constexpr float kCalmG = 0.06f;
    static constexpr uint32_t kCalmForMs = 700;

    static constexpr float kPendantMinG = 0.15f;
    static constexpr float kPendantMaxG = 0.80f;
    static constexpr float kPendantStillG = 0.12f;
    static constexpr uint32_t kPendantEnterMs = 120000;
    static constexpr uint32_t kPendantPauseGraceMs = 5000;
    static constexpr uint32_t kPendantExitStillMs = 180000;

    TiltCallback on_tilt_;
    ShakeCallback on_shake_;
    EventCallback on_event_;

    float lp_x_ = 0, lp_y_ = 0, lp_z_ = 1.0f;
    float slow_x_ = 0;
    float centre_x_ = 0, centre_y_ = 0;
    float activity_ = 0;
    int settled_ = 0;
    uint32_t still_since_ = 0;

    bool face_down_ = false, upside_down_ = false;
    uint32_t face_down_since_ = 0, upside_since_ = 0;
    uint32_t last_jolt_ = 0, last_spin_ = 0, last_feed_ = 0;
    float answer_lobe_x_ = 0, answer_lobe_y_ = 0, answer_lobe_z_ = 0;
    uint32_t answer_lobe_ms_ = 0, answer_emit_ms_ = 0;
    bool answer_lobe_seen_ = false, answer_shaking_ = false;
    float spin_deg_ = 0;

    int lobes_ = 0, last_sign_ = 0;
    bool lobe_open_ = false;
    uint32_t last_lobe_ = 0, calm_since_ = 0;
    bool shaking_ = false;

    float prev_mag_ = 1.0f;
    bool pendant_active_ = false;
    uint32_t pendant_sway_ms_ = 0;
    uint32_t pendant_pause_ms_ = 0;
    uint32_t pendant_still_ms_ = 0;

    void UpdateAnswerMotion(float x, float y, float z, uint32_t now) {
        constexpr float kMotionG = 0.25f;
        constexpr uint32_t kMinReversalMs = 60;
        constexpr uint32_t kMaxReversalMs = 380;
        constexpr uint32_t kEmitIntervalMs = 80;

        if (answer_lobe_seen_ && now - answer_lobe_ms_ > kMaxReversalMs) {
            answer_lobe_seen_ = false;
            answer_shaking_ = false;
        }
        if (x * x + y * y + z * z < kMotionG * kMotionG)
            return;

        // A reversal distinguishes a deliberate shake from a single bump or slow tilt.
        const float dot = x * answer_lobe_x_ + y * answer_lobe_y_ + z * answer_lobe_z_;
        if (!answer_lobe_seen_ || (dot < -0.03f && now - answer_lobe_ms_ >= kMinReversalMs)) {
            const bool first_reversal = answer_lobe_seen_ && !answer_shaking_;
            answer_shaking_ = answer_lobe_seen_;
            answer_lobe_seen_ = true;
            answer_lobe_x_ = x;
            answer_lobe_y_ = y;
            answer_lobe_z_ = z;
            answer_lobe_ms_ = now;
            if (first_reversal)
                answer_emit_ms_ = now - kEmitIntervalMs;
        }
        if (answer_shaking_ && now - answer_emit_ms_ >= kEmitIntervalMs) {
            answer_emit_ms_ = now;
            on_event_(ImuEvent::AnswerMotion);
        }
    }

    static float Shape(float d) {
        const float m = std::max(0.0f, std::fabs(d) - kDeadZoneG) / kFullTiltG;
        return std::copysign(std::min(1.0f, m), d);
    }
};
