#include "wifi_board.h"
#include "display/lcd_display.h"
#include "esp_lcd_co5300.h"

#include "codecs/box_audio_codec.h"
#include "application.h"
#include "button.h"
#include "led/single_led.h"
#include "mcp_server.h"
#include "config.h"
#include "power_save_timer.h"
#include "axp2101.h"
#include "i2c_device.h"

#include <algorithm>
#include <esp_log.h>
#include <esp_lcd_panel_vendor.h>
#include <driver/i2c_master.h>
#include <driver/spi_master.h>
#include "esp_io_expander_tca9554.h"
#include "settings.h"

#include <esp_lcd_touch_cst9217.h>
#include <esp_lvgl_port.h>
#include <lvgl.h>

#define TAG "WaveshareEsp32s3TouchAMOLED1inch75"

#if CONFIG_BOARD_TYPE_WAVESHARE_ESP32_S3_TOUCH_AMOLED_1_75C
#include <atomic>

#include "zongzhu/eye_display.h"
#include "zongzhu/qmi8658_motion.h"
#include "zongzhu/ota_default.h"
using BoardLcdDisplay = EyeDisplay;
#else
using BoardLcdDisplay = SpiLcdDisplay;
#endif

class Pmic : public Axp2101 {
public:
    Pmic(i2c_master_bus_handle_t i2c_bus, uint8_t addr) : Axp2101(i2c_bus, addr) {
        WriteReg(0x22, 0b110); // PWRON > OFFLEVEL as POWEROFF Source enable
        WriteReg(0x27, 0x10);  // hold 4s to power off

        // Disable All DCs but DC1
        WriteReg(0x80, 0x01);
        // Disable All LDOs
        WriteReg(0x90, 0x00);
        WriteReg(0x91, 0x00);

        // Set DC1 to 3.3V
        WriteReg(0x82, (3300 - 1500) / 100);

        // Set ALDO1 to 3.3V
        WriteReg(0x92, (3300 - 500) / 100);

        // Enable ALDO1(MIC)
        WriteReg(0x90, 0x01);

        WriteReg(0x64, 0x02); // CV charger voltage setting to 4.1V

        WriteReg(0x61, 0x02); // set Main battery precharge current to 50mA
        WriteReg(0x62, 0x08); // set Main battery charger current to 400mA ( 0x08-200mA, 0x09-300mA, 0x0A-400mA )
        WriteReg(0x63, 0x01); // set Main battery term charge current to 25mA

        // Enable AXP2101 PWRON short-press (bit 3) & long-press (bit 2) IRQs (reg 0x41)
        WriteReg(0x41, ReadReg(0x41) | 0x0C);
        WriteReg(0x49, 0x0C);
    }

#if CONFIG_BOARD_TYPE_WAVESHARE_ESP32_S3_TOUCH_AMOLED_1_75C
    struct BatteryStatus {
        int16_t level = -1;
        bool charging = false;
        bool discharging = false;
    };

    static constexpr uint8_t kLongPowerPress = 0x04;
    static constexpr uint8_t kShortPowerPress = 0x08;

    bool PollPowerPress(uint8_t& flags) {
        constexpr uint8_t kIrqStatusRegister = 0x49;
        if (!TryReadRegister(kIrqStatusRegister, flags))
            return false;
        flags &= kLongPowerPress | kShortPowerPress;
        if (!flags)
            return true;
        const uint8_t ack[] = {kIrqStatusRegister, flags};
        return i2c_master_transmit(i2c_device_, ack, sizeof(ack), kPollTimeoutMs) == ESP_OK;
    }

    bool ReadBatteryStatus(BatteryStatus& battery) {
        uint8_t status = 0;
        uint8_t level = 0;
        if (!TryReadRegister(0x01, status) || !TryReadRegister(0xA4, level))
            return false;
        const uint8_t direction = (status >> 5) & 0x03;
        battery.level = level <= 100 ? level : -1;
        battery.charging = direction == 1;
        battery.discharging = direction == 2;
        return true;
    }

private:
    static constexpr int kPollTimeoutMs = 20;

    bool TryReadRegister(uint8_t reg, uint8_t& value) {
        return i2c_master_transmit_receive(i2c_device_, &reg, 1, &value, 1, kPollTimeoutMs) == ESP_OK;
    }
#endif
};

#define LCD_OPCODE_WRITE_CMD (0x02ULL)
#define LCD_OPCODE_READ_CMD (0x03ULL)
#define LCD_OPCODE_WRITE_COLOR (0x32ULL)

static const co5300_lcd_init_cmd_t vendor_specific_init[] = {
    // set display to qspi mode
    {0xFE, (uint8_t[]){0x20}, 1, 0},
    {0x19, (uint8_t[]){0x10}, 1, 0},
    {0x1C, (uint8_t[]){0xA0}, 1, 0},

    {0xFE, (uint8_t[]){0x00}, 1, 0},
    {0xC4, (uint8_t[]){0x80}, 1, 0},
    {0x3A, (uint8_t[]){0x55}, 1, 0},
    {0x35, (uint8_t[]){0x00}, 1, 0},
    {0x53, (uint8_t[]){0x20}, 1, 0},
    {0x51, (uint8_t[]){0xFF}, 1, 0},
    {0x63, (uint8_t[]){0xFF}, 1, 0},
    {0x2A, (uint8_t[]){0x00, 0x06, 0x01, 0xD7}, 4, 0},
    {0x2B, (uint8_t[]){0x00, 0x00, 0x01, 0xD1}, 4, 600},
    {0x11, NULL, 0, 600},
    {0x29, NULL, 0, 0},
};

// 在waveshare_amoled_1_75类之前添加新的显示类
class CustomLcdDisplay : public BoardLcdDisplay {
public:
    static void rounder_event_cb(lv_event_t* e) {
        auto* area = static_cast<lv_area_t*>(lv_event_get_param(e));
        area->x1 = std::max<int32_t>(0, area->x1) & ~1;
        area->y1 = std::max<int32_t>(0, area->y1) & ~1;
        area->x2 = std::min<int32_t>(DISPLAY_WIDTH - 1, area->x2 | 1);
        area->y2 = std::min<int32_t>(DISPLAY_HEIGHT - 1, area->y2 | 1);
    }

    CustomLcdDisplay(esp_lcd_panel_io_handle_t io_handle,
                     esp_lcd_panel_handle_t panel_handle,
                     int width,
                     int height,
                     int offset_x,
                     int offset_y,
                     bool mirror_x,
                     bool mirror_y,
                     bool swap_xy)
        : BoardLcdDisplay(io_handle, panel_handle,
                        width, height, offset_x, offset_y, mirror_x, mirror_y, swap_xy) {
        // Note: UI customization should be done in SetupUI(), not in constructor
        // to ensure lvgl objects are created before accessing them
    }

    virtual void SetupUI() override {
        // Call parent SetupUI() first to create all lvgl objects
        BoardLcdDisplay::SetupUI();

        DisplayLockGuard lock(this);
#if !CONFIG_BOARD_TYPE_WAVESHARE_ESP32_S3_TOUCH_AMOLED_1_75C
        lv_obj_set_style_pad_left(status_bar_, LV_HOR_RES*  0.1, 0);
        lv_obj_set_style_pad_right(status_bar_, LV_HOR_RES*  0.1, 0);
#endif
        lv_display_add_event_cb(display_, rounder_event_cb, LV_EVENT_INVALIDATE_AREA, NULL);
    }
};

class CustomBacklight : public Backlight {
public:
    CustomBacklight(esp_lcd_panel_io_handle_t panel_io) : Backlight(), panel_io_(panel_io) {}

protected:
    esp_lcd_panel_io_handle_t panel_io_;

    virtual void SetBrightnessImpl(uint8_t brightness) override {
        auto display = Board::GetInstance().GetDisplay();
        DisplayLockGuard lock(display);
        uint8_t data[1] = {((uint8_t)((255*  brightness) / 100))};
        int lcd_cmd = 0x51;
        lcd_cmd &= 0xff;
        lcd_cmd <<= 8;
        lcd_cmd |= LCD_OPCODE_WRITE_CMD << 24;
        esp_lcd_panel_io_tx_param(panel_io_, lcd_cmd, &data, sizeof(data));
    }
};

class WaveshareEsp32s3TouchAMOLED1inch75 : public WifiBoard {
private:
    i2c_master_bus_handle_t i2c_bus_;
    Pmic* pmic_ = nullptr;
    Button boot_button_;
    CustomLcdDisplay* display_;
    CustomBacklight* backlight_;
    esp_io_expander_handle_t io_expander = NULL;
    PowerSaveTimer* power_save_timer_;
#if CONFIG_BOARD_TYPE_WAVESHARE_ESP32_S3_TOUCH_AMOLED_1_75C
    Qmi8658Motion* motion_ = nullptr;
    esp_timer_handle_t pwr_poll_timer_ = nullptr;
    std::atomic<bool> pwr_poll_scheduled_{false};
    int64_t pwr_pending_us_ = 0;
    int64_t last_battery_poll_us_ = 0;
    Pmic::BatteryStatus previous_battery_sample_;
    std::atomic<Pmic::BatteryStatus> battery_status_{Pmic::BatteryStatus{}};
#endif

    void InitializePowerSaveTimer() {
        power_save_timer_ = new PowerSaveTimer(-1, 300, 1800);
        power_save_timer_->OnEnterSleepMode([this]() {
            GetDisplay()->SetPowerSaveMode(true);
            GetBacklight()->SetBrightness(25); });
        power_save_timer_->OnExitSleepMode([this]() {
            GetDisplay()->SetPowerSaveMode(false);
            GetBacklight()->RestoreBrightness(); });
        power_save_timer_->OnShutdownRequest([this](){ 
            pmic_->PowerOff(); });
#if !CONFIG_BOARD_TYPE_WAVESHARE_ESP32_S3_TOUCH_AMOLED_1_75C
        power_save_timer_->SetEnabled(true);
#endif
    }

#if CONFIG_BOARD_TYPE_WAVESHARE_ESP32_S3_TOUCH_AMOLED_1_75C
    void RefreshBatteryStatus() {
        Pmic::BatteryStatus sample;
        if (!pmic_->ReadBatteryStatus(sample))
            return;
        const auto stable = battery_status_.load(std::memory_order_relaxed);
        const bool direction_confirmed = sample.charging == previous_battery_sample_.charging &&
                                         sample.discharging == previous_battery_sample_.discharging;
        previous_battery_sample_ = sample;
        if (!direction_confirmed) {
            sample.charging = stable.charging;
            sample.discharging = stable.discharging;
        }
        battery_status_.store(sample, std::memory_order_relaxed);
        if (sample.discharging != stable.discharging)
            power_save_timer_->SetEnabled(sample.discharging);
    }

    void PollPowerButton() {
        const int64_t now_us = esp_timer_get_time();
        if (now_us - last_battery_poll_us_ >= 1'000'000) {
            last_battery_poll_us_ = now_us;
            RefreshBatteryStatus();
        }

        uint8_t flags = 0;
        if (!pmic_->PollPowerPress(flags))
            return;
        if (flags & Pmic::kLongPowerPress) {
            pwr_pending_us_ = 0;
            power_save_timer_->WakeUp();
            display_->ToggleDecibelScreen();
            return;
        }
        if (flags & Pmic::kShortPowerPress) {
            power_save_timer_->WakeUp();
            if (pwr_pending_us_ && now_us - pwr_pending_us_ <= 360'000) {
                pwr_pending_us_ = 0;
                display_->ToggleMeetingScreen();
            } else {
                pwr_pending_us_ = now_us;
            }
        } else if (pwr_pending_us_ && now_us - pwr_pending_us_ > 360'000) {
            pwr_pending_us_ = 0;
            display_->CyclePwrScreen();
        }
    }
#endif

    void InitializeCodecI2c() {
        // Initialize I2C peripheral
        i2c_master_bus_config_t i2c_bus_cfg = {
            .i2c_port = I2C_NUM_0,
            .sda_io_num = AUDIO_CODEC_I2C_SDA_PIN,
            .scl_io_num = AUDIO_CODEC_I2C_SCL_PIN,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .flags = {
                .enable_internal_pullup = 1,
            },
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_cfg, &i2c_bus_));
    }

    void InitializeTca9554(void) {
        esp_err_t ret = esp_io_expander_new_i2c_tca9554(i2c_bus_, I2C_ADDRESS, &io_expander);
        if (ret != ESP_OK)
            ESP_LOGE(TAG, "TCA9554 create returned error");
        ret = esp_io_expander_set_dir(io_expander, IO_EXPANDER_PIN_NUM_4, IO_EXPANDER_INPUT);
        ESP_ERROR_CHECK(ret);
    }

    void InitializeAxp2101() {
        ESP_LOGI(TAG, "Init AXP2101");
        pmic_ = new Pmic(i2c_bus_, 0x34);
    }

    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        buscfg.sclk_io_num = EXAMPLE_PIN_NUM_LCD_PCLK;
        buscfg.data0_io_num = EXAMPLE_PIN_NUM_LCD_DATA0;
        buscfg.data1_io_num = EXAMPLE_PIN_NUM_LCD_DATA1;
        buscfg.data2_io_num = EXAMPLE_PIN_NUM_LCD_DATA2;
        buscfg.data3_io_num = EXAMPLE_PIN_NUM_LCD_DATA3;
        buscfg.max_transfer_sz = DISPLAY_WIDTH*  DISPLAY_HEIGHT*  sizeof(uint16_t);
        buscfg.flags = SPICOMMON_BUSFLAG_QUAD;
        ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    void InitializeButtons() {
        boot_button_.OnClick([this]() {
#if CONFIG_BOARD_TYPE_WAVESHARE_ESP32_S3_TOUCH_AMOLED_1_75C
            if (display_ && display_->IsPendantMode()) {
                display_->ExitPendantMode();
                return;
            }
#endif
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigMode();
                return;
            }
            app.ToggleChatState();
        });
#if CONFIG_BOARD_TYPE_WAVESHARE_ESP32_S3_TOUCH_AMOLED_1_75C
        // Poll AXP2101 PWR button:
        // - Single click: cycle tools
        // - Double click: toggle Meeting Minutes
        // - Long press: toggle Environment Decibel Meter
        const esp_timer_create_args_t pwr_args = {
            .callback = [](void* arg) {
                auto* self = static_cast<WaveshareEsp32s3TouchAMOLED1inch75*>(arg);
                if (self->pwr_poll_scheduled_.exchange(true))
                    return;
                Application::GetInstance().Schedule([self]() {
                    self->PollPowerButton();
                    self->pwr_poll_scheduled_.store(false);
                });
            },
            .arg = this,
            .name = "pwr_poll",
            .skip_unhandled_events = true,
        };
        if (esp_timer_create(&pwr_args, &pwr_poll_timer_) == ESP_OK) {
            esp_timer_start_periodic(pwr_poll_timer_, 50000);  // 50ms
        }
#endif

#if CONFIG_USE_DEVICE_AEC
        boot_button_.OnDoubleClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateIdle) {
                app.SetAecMode(app.GetAecMode() == kAecOff ? kAecOnDeviceSide : kAecOff);
            }
        });
#endif
    }

    void InitializeDisplay() {
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;

        // 液晶屏控制IO初始化
        ESP_LOGD(TAG, "Install panel IO");
        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = EXAMPLE_PIN_NUM_LCD_CS;
        io_config.dc_gpio_num = GPIO_NUM_NC;
        io_config.spi_mode = 0;
        io_config.pclk_hz = 40 * 1000 * 1000;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 32;
        io_config.lcd_param_bits = 8;
        io_config.flags.quad_mode = true;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI2_HOST, &io_config, &panel_io));

        // 初始化液晶屏驱动芯片
        ESP_LOGD(TAG, "Install LCD driver");
        const co5300_vendor_config_t vendor_config = {
            .init_cmds = &vendor_specific_init[0],
            .init_cmds_size = sizeof(vendor_specific_init) / sizeof(co5300_lcd_init_cmd_t),
            .flags = {
                .use_qspi_interface = 1,
            }};

        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = EXAMPLE_PIN_NUM_LCD_RST;
        panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
        panel_config.bits_per_pixel = 16;
        panel_config.vendor_config = (void* )&vendor_config;
        ESP_ERROR_CHECK(esp_lcd_new_panel_co5300(panel_io, &panel_config, &panel));
        esp_lcd_panel_set_gap(panel, 0x06, 0);
        esp_lcd_panel_reset(panel);
        esp_lcd_panel_init(panel);
        esp_lcd_panel_invert_color(panel, false);
        esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
        esp_lcd_panel_disp_on_off(panel, true);
        display_ = new CustomLcdDisplay(panel_io, panel,
                                        DISPLAY_WIDTH, DISPLAY_HEIGHT, DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
        backlight_ = new CustomBacklight(panel_io);
        backlight_->RestoreBrightness();
    }

    void InitializeTouch() {
        esp_lcd_touch_handle_t tp;
        esp_lcd_touch_config_t tp_cfg = {
            .x_max = DISPLAY_WIDTH - 1,
            .y_max = DISPLAY_HEIGHT - 1,
            .rst_gpio_num = PIN_NUM_TOUCH_RST,
            .int_gpio_num = PIN_NUM_TOUCH_INT,
            .levels = {
                .reset = 0,
                .interrupt = 0,
            },
            .flags = {
                .swap_xy = 0,
                .mirror_x = 1,
                .mirror_y = 1,
            },
        };
        esp_lcd_panel_io_handle_t tp_io_handle = NULL;
        esp_lcd_panel_io_i2c_config_t tp_io_config = ESP_LCD_TOUCH_IO_I2C_CST9217_CONFIG();
        tp_io_config.scl_speed_hz = 400*  1000;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(i2c_bus_, &tp_io_config, &tp_io_handle));
        ESP_LOGI(TAG, "Initialize touch controller");
        ESP_ERROR_CHECK(esp_lcd_touch_new_i2c_cst9217(tp_io_handle, &tp_cfg, &tp));
        const lvgl_port_touch_cfg_t touch_cfg = {
            .disp = lv_display_get_default(),
            .handle = tp,
        };
        lvgl_port_add_touch(&touch_cfg);
        ESP_LOGI(TAG, "Touch panel initialized successfully");
#if CONFIG_BOARD_TYPE_WAVESHARE_ESP32_S3_TOUCH_AMOLED_1_75C
        display_->OnTouch([this]() { power_save_timer_->WakeUp(); });
        display_->OnReconfigureWifi([this]() { EnterWifiConfigMode(); });
#endif
    }

#if CONFIG_BOARD_TYPE_WAVESHARE_ESP32_S3_TOUCH_AMOLED_1_75C
    void InitializeMotion() {
        motion_ = new Qmi8658Motion(i2c_bus_);
        motion_->Start(
            [this](float x, float y) { display_->SetTilt(x, y); },
            [this](bool active) {
                display_->SetDizzy(active);
                if (active)
                    power_save_timer_->WakeUp();
            },
            [this](ImuEvent ev) {
                display_->OnImuEvent(ev);
                if (ev != ImuEvent::FaceDownEnter && ev != ImuEvent::PendantEnter &&
                    ev != ImuEvent::AnswerMotion)
                    power_save_timer_->WakeUp();
            });
        display_->OnPendantMode([this](bool active) {
            Application::GetInstance().GetAudioService().EnableWakeWordDetection(!active);
            if (!active && motion_)
                motion_->ResetPendant();
        });
    }
#endif

    // 初始化工具
    void InitializeTools() {
        auto &mcp_server = McpServer::GetInstance();
        mcp_server.AddTool("self.system.reconfigure_wifi",
            "End this conversation and enter WiFi configuration mode.\n"
            "**CAUTION** You must ask the user to confirm this action.",
            PropertyList(), [this](const PropertyList& properties) {
                EnterWifiConfigMode();
                return true;
            });
#if CONFIG_BOARD_TYPE_WAVESHARE_ESP32_S3_TOUCH_AMOLED_1_75C
        mcp_server.AddTool("self.zongzhu.play_animation",
            "Play Zongzhu eye reactions for 12 seconds. Use when asked to sing, "
            "dance, rap or play basketball. This changes the screen, not the audio. "
            "action must be singing, dancing, rapper or basketball.",
            PropertyList({Property("action", kPropertyTypeString)}),
            [this](const PropertyList& properties) -> ReturnValue {
                const auto action = properties["action"].value<std::string>();
                if (action != "singing" && action != "dancing" && action != "rapper" &&
                    action != "basketball") {
                    return std::string("Unsupported animation action");
                }
                Application::GetInstance().Schedule([this, action]() {
                    display_->PlayPerformance(action);
                });
                return true;
            });

        mcp_server.AddTool("self.reminder.add_after",
            "Set a one-shot local countdown reminder after N minutes (e.g., '15分钟后提醒我关火').",
            PropertyList({Property("minutes", kPropertyTypeInteger, 1, 1440),
                          Property("text", kPropertyTypeString)}),
            [](const PropertyList& props) -> ReturnValue {
                const int mins = props["minutes"].value<int>();
                const auto text = props["text"].value<std::string>();
                zongzhu_reminder::ReminderService::Instance().AddAfterMinutes(mins, text);
                return std::string("已设置 ") + std::to_string(mins) + " 分钟后提醒：" + text;
            });

        mcp_server.AddTool("self.reminder.add_daily",
            "Set a daily recurring reminder at hour:minute (24-hour, e.g., '每天下午3点提醒喝水' -> hour=15, minute=0).",
            PropertyList({Property("hour", kPropertyTypeInteger, 0, 23),
                          Property("minute", kPropertyTypeInteger, 0, 59),
                          Property("text", kPropertyTypeString)}),
            [](const PropertyList& props) -> ReturnValue {
                const int h = props["hour"].value<int>();
                const int m = props["minute"].value<int>();
                const auto text = props["text"].value<std::string>();
                zongzhu_reminder::ReminderService::Instance().AddDaily(h, m, text);
                char buf[96];
                snprintf(buf, sizeof(buf), "已设置每天 %02d:%02d 提醒：%s", h, m, text.c_str());
                return std::string(buf);
            });

        mcp_server.AddTool("self.reminder.list",
            "List all active one-shot and daily reminders.",
            PropertyList(),
            [](const PropertyList&) -> ReturnValue {
                return zongzhu_reminder::ReminderService::Instance().ListJson();
            });

        mcp_server.AddTool("self.reminder.clear",
            "Clear all active reminders.",
            PropertyList(),
            [](const PropertyList&) -> ReturnValue {
                zongzhu_reminder::ReminderService::Instance().ClearAll();
                return true;
            });

        mcp_server.AddTool("self.pomodoro.control",
            "Control the Pomodoro focus timer on the round screen. action must be start, pause, reset, or open.",
            PropertyList({Property("action", kPropertyTypeString),
                          Property("minutes", kPropertyTypeInteger, 1, 90)}),
            [this](const PropertyList& props) -> ReturnValue {
                const auto act = props["action"].value<std::string>();
                const int mins = props["minutes"].value<int>();
                Application::GetInstance().Schedule([this, act, mins]() {
                    display_->ControlPomodoro(act, mins);
                });
                return true;
            });

        mcp_server.AddTool("self.zongzhu.answer_book",
            "Open the Answer Book decision wheel on the round screen and spin it to pick an answer card.",
            PropertyList(),
            [this](const PropertyList&) -> ReturnValue {
                Application::GetInstance().Schedule([this]() {
                    display_->OpenAnswerBookAndSpin();
                });
                return std::string("已打开答案之书并开始旋转抽签");
            });

        mcp_server.AddTool("self.ble_remote.media",
            "Control paired phone media or camera shutter over BLE HID, or open the BLE remote screen. action must be next, prev, play_pause, shutter, vol_up, vol_down, or open.",
            PropertyList({Property("action", kPropertyTypeString)}),
            [this](const PropertyList& props) -> ReturnValue {
                const auto act = props["action"].value<std::string>();
                if (act == "open") {
                    Application::GetInstance().Schedule([this]() {
                        display_->OpenRemoteScreen();
                    });
                    return true;
                }
                auto& ble = zongzhu_ble::BleHidService::Instance();
                if (!ble.IsConnected()) {
                    return std::string("蓝牙遥控尚未连接手机，请在手机蓝牙中配对 Zongzhu-1.75C");
                }
                uint8_t key = zongzhu_ble::kNextTrack;
                if (act == "prev") key = zongzhu_ble::kPrevTrack;
                else if (act == "play_pause") key = zongzhu_ble::kPlayPause;
                else if (act == "shutter" || act == "vol_up") key = zongzhu_ble::kVolUp;
                else if (act == "vol_down") key = zongzhu_ble::kVolDown;
                const bool ok = ble.SendConsumer(key);
                if (ok && display_) {
                    Application::GetInstance().Schedule([this, act]() {
                        display_->FlashRemoteTrigger(act);
                    });
                }
                return ok;
            });

        mcp_server.AddTool("self.meeting.control",
            "Open or control the AI Meeting Minutes recorder on the round screen. action must be open, start, pause, or end.",
            PropertyList({Property("action", kPropertyTypeString)}),
            [this](const PropertyList& props) -> ReturnValue {
                const auto act = props["action"].value<std::string>();
                Application::GetInstance().Schedule([this, act]() {
                    display_->OpenMeetingScreen(act);
                });
                return true;
            });

        mcp_server.AddUserOnlyTool("self.meeting.set_relay_url",
            "[User] Set the base URL of a trusted meeting transcription relay. Pass an empty URL to clear it.",
            PropertyList({Property("url", kPropertyTypeString)}),
            [](const PropertyList& props) -> ReturnValue {
                return zongzhu_meeting::MeetingService::Instance().SetRelayUrl(
                    props["url"].value<std::string>());
            });
#endif
    }

public:
    WaveshareEsp32s3TouchAMOLED1inch75() : boot_button_(BOOT_BUTTON_GPIO) {
#if CONFIG_BOARD_TYPE_WAVESHARE_ESP32_S3_TOUCH_AMOLED_1_75C
        SeedDefaultOtaUrl();
#endif
        InitializePowerSaveTimer();
        InitializeCodecI2c();
#if CONFIG_BOARD_TYPE_WAVESHARE_ESP32_S3_TOUCH_AMOLED_1_75
        InitializeTca9554();
#endif
        InitializeAxp2101();
        InitializeSpi();
        InitializeDisplay();
        InitializeTouch();
#if CONFIG_BOARD_TYPE_WAVESHARE_ESP32_S3_TOUCH_AMOLED_1_75C
        InitializeMotion();
        zongzhu_ble::BleHidService::Instance().Start();
#endif
        InitializeButtons();
        InitializeTools();
    }

    virtual AudioCodec* GetAudioCodec() override {
        static BoxAudioCodec audio_codec(
            i2c_bus_, 
            AUDIO_INPUT_SAMPLE_RATE, 
            AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_GPIO_MCLK, 
            AUDIO_I2S_GPIO_BCLK, 
            AUDIO_I2S_GPIO_WS, 
            AUDIO_I2S_GPIO_DOUT, 
            AUDIO_I2S_GPIO_DIN,
            AUDIO_CODEC_PA_PIN, 
            AUDIO_CODEC_ES8311_ADDR, 
            AUDIO_CODEC_ES7210_ADDR, 
            AUDIO_INPUT_REFERENCE,
            21.0f);
        return &audio_codec;
    }

    virtual Display* GetDisplay() override {
        return display_;
    }

    virtual Backlight* GetBacklight() override {
        return backlight_;
    }

    virtual bool GetBatteryLevel(int &level, bool &charging, bool &discharging) override {
#if CONFIG_BOARD_TYPE_WAVESHARE_ESP32_S3_TOUCH_AMOLED_1_75C
        const auto battery = battery_status_.load(std::memory_order_relaxed);
        if (battery.level < 0)
            return false;
        level = battery.level;
        charging = battery.charging;
        discharging = battery.discharging;
        return true;
#else
        static bool last_discharging = false;
        charging = pmic_->IsCharging();
        discharging = pmic_->IsDischarging();
        if (discharging != last_discharging)
        {
            power_save_timer_->SetEnabled(discharging);
            last_discharging = discharging;
        }

        level = pmic_->GetBatteryLevel();
        return true;
#endif
    }

    virtual void SetPowerSaveLevel(PowerSaveLevel level) override {
        if (level != PowerSaveLevel::LOW_POWER) {
            power_save_timer_->WakeUp();
        }
        WifiBoard::SetPowerSaveLevel(level);
    }
};

DECLARE_BOARD(WaveshareEsp32s3TouchAMOLED1inch75);
