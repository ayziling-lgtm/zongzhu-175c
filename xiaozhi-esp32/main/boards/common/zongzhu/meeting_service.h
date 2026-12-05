#pragma once

#include <cJSON.h>
#include <esp_heap_caps.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_random.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#if CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
#include <esp_crt_bundle.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <string>

#include "application.h"
#include "settings.h"
#include "wifi_manager.h"

namespace zongzhu_meeting {

enum class State : uint8_t { Idle, Recording, Paused, Summarizing, Done };

struct SummaryResult {
    std::string title;
    std::string summary;
    std::string todos;
    bool summary_ready = false;
    bool feishu_synced = false;
};

class MeetingService {
public:
    static MeetingService& Instance() {
        static MeetingService service;
        return service;
    }

    bool SetRelayUrl(std::string url) {
        while (!url.empty() && url.back() == '/')
            url.pop_back();
        if (!url.empty() && (url.size() > 200 || url.find_first_of(" \t\r\n?#@") != std::string::npos ||
                            (!url.starts_with("http://") && !url.starts_with("https://")) ||
                            url.find("://") + 3 == url.size() ||
                            url.starts_with("https://open.feishu.cn/") ||
                            url.starts_with("https://open.larksuite.com/")))
            return false;
        Settings settings("zongzhu", true);
        settings.SetString("meeting_url", url);
        return true;
    }

    State GetState() const { return state_.load(); }
    uint32_t GetElapsedSec() const { return captured_frames_.load(std::memory_order_relaxed) / kSampleRate; }
    float GetLiveLevel() const { return live_level_.load(std::memory_order_relaxed); }

    SummaryResult GetSummary() const {
        // Done publishes the completed result. The UI serializes its own reads and start actions.
        if (GetState() != State::Done)
            return {};
        return summary_;
    }

    void AcknowledgeResult() {
        if (GetState() == State::Done)
            state_.store(State::Idle);
    }

    bool StartOrTogglePause() {
        const State state = GetState();
        if (state == State::Idle)
            return StartNewSession();
        if (state != State::Recording && state != State::Paused)
            return false;
        auto& app = Application::GetInstance();
        auto& audio = app.GetAudioService();
        bool changed = false;
        xSemaphoreTake(mutex_, portMAX_DELAY);
        if (GetState() == state && state == State::Recording) {
            state_.store(State::Paused);
            audio.SetPcmCapturePaused(ReceivePcm, true);
            live_level_.store(0.0f, std::memory_order_relaxed);
            changed = true;
        } else if (GetState() == state && app.GetDeviceState() == kDeviceStateIdle &&
                   audio.SetPcmCapturePaused(ReceivePcm, false)) {
            last_pcm_tick_.store(xTaskGetTickCount(), std::memory_order_relaxed);
            state_.store(State::Recording);
            changed = true;
        }
        xSemaphoreGive(mutex_);
        return changed;
    }

    void EndAndSummarize() {
        const State state = GetState();
        if (state != State::Recording && state != State::Paused)
            return;
        xSemaphoreTake(mutex_, portMAX_DELAY);
        if (GetState() != State::Recording && GetState() != State::Paused) {
            xSemaphoreGive(mutex_);
            return;
        }
        auto& app = Application::GetInstance();
        const bool restore_wake_word = restore_wake_word_;
        app.GetAudioService().EndPcmCapture(ReceivePcm);
        end_started_.store(xTaskGetTickCount(), std::memory_order_relaxed);
        state_.store(State::Summarizing);
        live_level_.store(0.0f, std::memory_order_relaxed);
        QueueCaptureSlotLocked();
        xSemaphoreGive(mutex_);
        if (restore_wake_word) {
            app.Schedule([this]() {
                auto& current = Application::GetInstance();
                const auto state = GetState();
                if (state != State::Recording && state != State::Paused &&
                    current.GetDeviceState() == kDeviceStateIdle)
                    current.GetAudioService().EnableWakeWordDetection(true);
            });
        }
    }

private:
    static constexpr const char* kTag = "MeetingSvc";
    static constexpr int kSampleRate = 16000;
    static constexpr size_t kWavHeaderBytes = 44;
    static constexpr size_t kSlotCount = 3;
    static constexpr uint32_t kMaxRecordingFrames = kSampleRate * 60 * 60;
    static constexpr int kMaxAttempts = 3;
    static constexpr int kHttpTimeoutMs = 5000;
    static constexpr size_t kMaxResponseBytes = 8192;
    static constexpr int kSummaryTimeoutMs = 90000;

    enum class SlotState { Free, Capturing, Ready, Uploading };

    struct WavSlot {
        int part = 0;
        std::unique_ptr<uint8_t, decltype(&heap_caps_free)> wav{nullptr, heap_caps_free};
        size_t filled = 0;
        int attempts = 0;
        SlotState state = SlotState::Free;
    };

    SemaphoreHandle_t mutex_ = nullptr;
    std::array<WavSlot, kSlotCount> slots_;
    WavSlot* capture_slot_ = nullptr;
    size_t slot_samples_ = 0;

    std::atomic<State> state_{State::Idle};
    std::atomic<uint32_t> captured_frames_{0};
    std::atomic<float> live_level_{0.0f};
    std::atomic<TickType_t> end_started_{0};
    std::atomic<TickType_t> last_pcm_tick_{0};
    std::atomic<bool> capture_overrun_{false};
    bool restore_wake_word_ = false;
    int total_parts_ = 0;
    std::string session_id_;
    std::string relay_url_;
    SummaryResult summary_;

    bool Init() {
        if (mutex_)
            return true;
        // Publish the mutex before starting the worker so the worker can take it immediately.
        mutex_ = xSemaphoreCreateMutex();
        if (!mutex_)
            return false;
        if (xTaskCreate([](void* arg) { static_cast<MeetingService*>(arg)->UploadTask(); },
                        "meeting_up", 6144, this, 3, nullptr) == pdPASS)
            return true;
        vSemaphoreDelete(mutex_);
        mutex_ = nullptr;
        return false;
    }

    bool AllocateSlots() {
        constexpr uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
        for (const size_t samples : {size_t{2 * kSampleRate}, size_t{kSampleRate}}) {
            size_t allocated = 0;
            for (auto& slot : slots_) {
                slot = {};
                slot.wav.reset(static_cast<uint8_t*>(
                    heap_caps_malloc(kWavHeaderBytes + samples * sizeof(int16_t), caps)));
                if (slot.wav)
                    ++allocated;
            }
            if (allocated >= 2) {
                slot_samples_ = samples;
                ESP_LOGI(kTag, "Recording buffer: %zu slots, %zu bytes each", allocated,
                         kWavHeaderBytes + samples * sizeof(int16_t));
                return true;
            }
            for (auto& slot : slots_)
                slot = {};
        }
        ESP_LOGW(kTag, "WAV allocation failed: PSRAM %zu free, %zu largest, internal %zu free",
                 heap_caps_get_free_size(caps), heap_caps_get_largest_free_block(caps),
                 heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        return false;
    }

    bool StartNewSession() {
        Settings settings("zongzhu", false);
#ifdef CONFIG_ZONGZHU_MEETING_RELAY_URL
        auto url = settings.GetString("meeting_url", CONFIG_ZONGZHU_MEETING_RELAY_URL);
#else
        auto url = settings.GetString("meeting_url", "");
#endif
        while (!url.empty() && url.back() == '/')
            url.pop_back();
        auto& app = Application::GetInstance();
        auto& audio = app.GetAudioService();
        const char* error = nullptr;
        if (url.empty())
            error = "请先配置会议录音中转";
        else if (!WifiManager::GetInstance().IsConnected())
            error = "请先连接 Wi-Fi";
        else if (app.GetDeviceState() != kDeviceStateIdle || audio.IsAudioProcessorRunning())
            error = "请结束对话后再录音";
        else if (!AllocateSlots())
            error = "录音缓冲区分配失败";
        else if (!Init())
            error = "上传任务启动失败";
        if (error) {
            FinishWithError(error, "录音未开始");
            return false;
        }

        char sid[32];
        snprintf(sid, sizeof(sid), "m_%08lx%08lx", static_cast<unsigned long>(esp_random()),
                 static_cast<unsigned long>(esp_random()));
        session_id_ = sid;
        relay_url_ = std::move(url);
        capture_slot_ = nullptr;
        total_parts_ = 0;
        summary_ = {};
        captured_frames_.store(0, std::memory_order_relaxed);
        live_level_.store(0.0f, std::memory_order_relaxed);
        capture_overrun_.store(false, std::memory_order_relaxed);
        last_pcm_tick_.store(xTaskGetTickCount(), std::memory_order_relaxed);
        restore_wake_word_ = audio.IsWakeWordRunning();
        audio.EnableWakeWordDetection(false);
        if (!audio.BeginPcmCapture(ReceivePcm)) {
            if (restore_wake_word_)
                audio.EnableWakeWordDetection(true);
            FinishWithError("麦克风还未就绪", "录音未开始");
            return false;
        }
        state_.store(State::Recording);
        return true;
    }

    void QueueCaptureSlotLocked() {
        if (!capture_slot_)
            return;
        constexpr uint8_t header[] = {
            'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E',
            'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 1, 0,
            0x80, 0x3E, 0, 0, 0x00, 0x7D, 0, 0, 2, 0, 16, 0,
            'd', 'a', 't', 'a', 0, 0, 0, 0
        };
        static_assert(sizeof(header) == kWavHeaderBytes);
        const uint32_t data_bytes = capture_slot_->filled * sizeof(int16_t);
        const uint32_t riff_size = 36 + data_bytes;
        auto* wav = capture_slot_->wav.get();
        memcpy(wav, header, sizeof(header));
        memcpy(wav + 4, &riff_size, sizeof(riff_size));
        memcpy(wav + 40, &data_bytes, sizeof(data_bytes));
        capture_slot_->part = ++total_parts_;
        capture_slot_->state = SlotState::Ready;
        capture_slot_ = nullptr;
    }

    static void ReceivePcm(const int16_t* data, size_t frames, size_t channels) {
        Instance().CapturePcm(data, frames, channels);
    }

    void CapturePcm(const int16_t* data, size_t frames, size_t channels) {
        if (!frames || !channels || GetState() != State::Recording ||
            Application::GetInstance().GetDeviceState() != kDeviceStateIdle ||
            capture_overrun_.load(std::memory_order_relaxed))
            return;
        if (xSemaphoreTake(mutex_, pdMS_TO_TICKS(2)) != pdTRUE) {
            if (GetState() == State::Recording)
                capture_overrun_.store(true, std::memory_order_relaxed);
            return;
        }
        if (GetState() != State::Recording ||
            Application::GetInstance().GetDeviceState() != kDeviceStateIdle) {
            xSemaphoreGive(mutex_);
            return;
        }

        frames = std::min<size_t>(
            frames, kMaxRecordingFrames - captured_frames_.load(std::memory_order_relaxed));
        int64_t sum_squares = 0;
        size_t written = 0;
        while (written < frames) {
            if (!capture_slot_) {
                for (auto& slot : slots_) {
                    if (slot.wav && slot.state == SlotState::Free) {
                        slot.state = SlotState::Capturing;
                        slot.filled = 0;
                        slot.attempts = 0;
                        capture_slot_ = &slot;
                        break;
                    }
                }
                if (!capture_slot_) {
                    capture_overrun_.store(true, std::memory_order_relaxed);
                    break;
                }
            }
            const size_t count = std::min(frames - written, slot_samples_ - capture_slot_->filled);
            auto* pcm = reinterpret_cast<int16_t*>(capture_slot_->wav.get() + kWavHeaderBytes);
            for (size_t i = 0; i < count; ++i) {
                // Channel zero is the primary microphone. Channel one on this board is a reference.
                const int32_t sample = data[(written + i) * channels];
                pcm[capture_slot_->filled + i] = static_cast<int16_t>(sample);
                sum_squares += sample * sample;
            }
            capture_slot_->filled += count;
            written += count;
            if (capture_slot_->filled == slot_samples_)
                QueueCaptureSlotLocked();
        }
        captured_frames_.fetch_add(written, std::memory_order_relaxed);
        xSemaphoreGive(mutex_);
        if (written) {
            const float rms = std::sqrt(static_cast<float>(sum_squares) / written);
            last_pcm_tick_.store(xTaskGetTickCount(), std::memory_order_relaxed);
            live_level_.store(std::clamp((rms - 120.0f) / 4200.0f, 0.0f, 1.0f),
                              std::memory_order_relaxed);
        }
    }

    WavSlot* TakeReadySlot(int& parts) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        WavSlot* next = nullptr;
        for (auto& slot : slots_) {
            if (slot.state == SlotState::Ready && (!next || slot.part < next->part))
                next = &slot;
        }
        if (next)
            next->state = SlotState::Uploading;
        parts = total_parts_;
        xSemaphoreGive(mutex_);
        return next;
    }

    bool FinishUpload(WavSlot& slot, bool uploaded) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        const bool attempts_exhausted = !uploaded && ++slot.attempts >= kMaxAttempts;
        slot.state = uploaded ? SlotState::Free : SlotState::Ready;
        xSemaphoreGive(mutex_);
        return attempts_exhausted;
    }

    bool SummaryTimedOut() const {
        return GetState() == State::Summarizing &&
               xTaskGetTickCount() - end_started_.load(std::memory_order_relaxed) >=
                   pdMS_TO_TICKS(kSummaryTimeoutMs);
    }

    bool PostHttp(const std::string& url, const void* body, size_t size,
                  const char* content_type, std::string* response) {
        if (size > std::numeric_limits<int>::max() || SummaryTimedOut())
            return false;

        // Keep the socket and parser on the upload task through cleanup. The generic HTTP
        // client can destroy its state while its receive task is handling a peer close.
        esp_http_client_config_t config{};
        config.url = url.c_str();
        config.method = HTTP_METHOD_POST;
        config.timeout_ms = kHttpTimeoutMs;
        config.disable_auto_redirect = true;
        if (url.starts_with("https://")) {
#if CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
            config.crt_bundle_attach = esp_crt_bundle_attach;
#else
            return false;
#endif
        }
        const std::unique_ptr<esp_http_client, decltype(&esp_http_client_cleanup)> http(
            esp_http_client_init(&config), esp_http_client_cleanup);
        if (!http || esp_http_client_set_header(http.get(), "Content-Type", content_type) != ESP_OK ||
            esp_http_client_set_header(http.get(), "Connection", "close") != ESP_OK ||
            esp_http_client_open(http.get(), static_cast<int>(size)) != ESP_OK)
            return false;

        // Send directly from the WAV slot; avoid copying the complete recording chunk.
        const auto* data = static_cast<const char*>(body);
        while (size) {
            const int block = static_cast<int>(std::min<size_t>(size, 4096));
            if (SummaryTimedOut() || esp_http_client_write(http.get(), data, block) != block)
                return false;
            data += block;
            size -= block;
        }

        const auto length = esp_http_client_fetch_headers(http.get());
        const int status = esp_http_client_get_status_code(http.get());
        if (length < 0 || length > static_cast<int64_t>(kMaxResponseBytes) ||
            status < 200 || status >= 300 || SummaryTimedOut())
            return false;
        if (status == 204 || status == 205)
            return !response;

        // Drain the acknowledgment as well as a summary. A successful status line followed
        // by a truncated response must not make the recorder discard an unacknowledged chunk.
        char buffer[512];
        size_t received = 0;
        while (!SummaryTimedOut()) {
            const int count = esp_http_client_read(http.get(), buffer, sizeof(buffer));
            if (count < 0 || static_cast<size_t>(count) > kMaxResponseBytes - received)
                return false;
            if (count == 0)
                return esp_http_client_is_complete_data_received(http.get()) && !SummaryTimedOut();
            received += static_cast<size_t>(count);
            if (response)
                response->append(buffer, count);
        }
        return false;
    }

    void FinishWithError(const char* reason, const char* title = "录音已结束") {
        ESP_LOGW(kTag, "%s", reason);
        SummaryResult result;
        result.title = title;
        result.summary = reason;
        Finish(std::move(result));
    }

    void Finish(SummaryResult result) {
        if (mutex_)
            xSemaphoreTake(mutex_, portMAX_DELAY);
        for (auto& slot : slots_)
            slot = {};
        capture_slot_ = nullptr;
        if (mutex_)
            xSemaphoreGive(mutex_);
        summary_ = std::move(result);
        state_.store(State::Done);
    }

    void UploadTask() {
        int end_failures = 0;
        for (;;) {
            vTaskDelay(pdMS_TO_TICKS(250));
            State state = GetState();
            if (state == State::Idle || state == State::Done) {
                end_failures = 0;
                continue;
            }

            const bool wifi_connected = WifiManager::GetInstance().IsConnected();
            const bool capture_overrun = capture_overrun_.load(std::memory_order_relaxed);
            const bool no_pcm = state == State::Recording &&
                captured_frames_.load(std::memory_order_relaxed) < kMaxRecordingFrames &&
                xTaskGetTickCount() - last_pcm_tick_.load(std::memory_order_relaxed) >= pdMS_TO_TICKS(4000);
            if (!wifi_connected || capture_overrun || no_pcm) {
                EndAndSummarize();
                FinishWithError(!wifi_connected ? "Wi-Fi 已断开" :
                    capture_overrun ? "上传跟不上，录音已停止" : "麦克风未返回录音");
                continue;
            }
            if (Application::GetInstance().GetDeviceState() != kDeviceStateIdle ||
                captured_frames_.load(std::memory_order_relaxed) >= kMaxRecordingFrames) {
                EndAndSummarize();
                state = GetState();
            }

            if (SummaryTimedOut()) {
                FinishWithError("生成纪要超时");
                continue;
            }
            int parts = 0;
            if (auto* slot = TakeReadySlot(parts)) {
                const std::string endpoint = relay_url_ + "/upload?session_id=" + session_id_ +
                                             "&part=" + std::to_string(slot->part);
                const size_t bytes = kWavHeaderBytes + slot->filled * sizeof(int16_t);
                const bool uploaded = PostHttp(endpoint, slot->wav.get(), bytes, "audio/wav", nullptr);
                if (FinishUpload(*slot, uploaded)) {
                    EndAndSummarize();
                    FinishWithError("无法向会议录音中转上传");
                } else if (!uploaded) {
                    vTaskDelay(pdMS_TO_TICKS(400));
                }
                continue;
            }
            if (state != State::Summarizing)
                continue;

            if (!parts) {
                FinishWithError("未采集到录音");
                continue;
            }
            const std::string body = "{\"cmd\":\"END_SESSION\",\"session_id\":\"" + session_id_ +
                                     "\",\"parts\":" + std::to_string(parts) + "}";
            std::string response;
            if (PostHttp(relay_url_ + "/end_session", body.data(), body.size(), "application/json", &response)) {
                std::unique_ptr<cJSON, decltype(&cJSON_Delete)> json(cJSON_Parse(response.c_str()),
                                                                  cJSON_Delete);
                auto read = [&json](const char* key) -> std::string {
                    auto* item = cJSON_GetObjectItemCaseSensitive(json.get(), key);
                    return cJSON_IsString(item) && item->valuestring ? item->valuestring : "";
                };
                const auto status = read("status");
                if (status == "processing") {
                    end_failures = 0;
                    vTaskDelay(pdMS_TO_TICKS(1000));
                    continue;
                }
                SummaryResult result;
                result.title = read("title");
                result.summary = read("summary");
                result.todos = read("todos");
                if (!result.title.empty() && !result.summary.empty()) {
                    result.summary_ready = true;
                    result.feishu_synced = cJSON_IsTrue(
                        cJSON_GetObjectItemCaseSensitive(json.get(), "feishu_synced"));
                    Finish(std::move(result));
                    continue;
                }
                if (status == "error") {
                    FinishWithError("录音中转生成失败");
                    continue;
                }
            }
            if (++end_failures >= kMaxAttempts)
                FinishWithError("无法从录音中转获取纪要");
            else
                vTaskDelay(pdMS_TO_TICKS(600));
        }
    }
};

}  // namespace zongzhu_meeting
