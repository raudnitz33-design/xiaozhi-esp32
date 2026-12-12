#include <driver/i2c_master.h>
#include <driver/ledc.h>
#include <driver/spi_common.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_log.h>
#include <esp_rom_sys.h>

#include <new>

#include "application.h"
#include "button.h"
#include "codecs/no_audio_codec.h"
#include "config.h"
#include "display/lcd_display.h"
#include "esp32_camera.h"
#include "lamp_controller.h"
#include "led/single_led.h"
#include "mcp_server.h"
#include "drzobot_emoji_display.h"
#include "power_manager.h"
#include "system_reset.h"
#include "websocket_control_server.h"
#include "server_control_link.h"
#include "wifi_board.h"

#define TAG "Drzobot"

extern void InitializeDrzobotController(const HardwareConfig& hw_config);

// Warning: The board class must not be named just "Drzobot" – that is the movement class
// (drzobot_movements.h). Two classes with the same name are silently merged by the linker,
// causing the board to crash at startup (InstructionFetchError in Application::Initialize).
class DrzobotBoard : public WifiBoard {
private:
    LcdDisplay* display_;
    PowerManager* power_manager_;
    Button boot_button_;
    WebSocketControlServer* ws_control_server_;
    // The robot connects to the server itself – the server then sends commands over this link
    // (macOS does not allow a background server to reach the robot on the local network).
    ServerControlLink ctrl_link_;
    HardwareConfig hw_config_;
    AudioCodec* audio_codec_;
    i2c_master_bus_handle_t i2c_bus_;
    Camera* camera_;
    bool is_camera_board_;
    bool has_camera_;
    DrzobotCameraType camera_type_;

    bool DetectHardwareVersion() {
        constexpr gpio_num_t kDetectGpio15 = GPIO_NUM_15;
        constexpr gpio_num_t kDetectGpio16 = GPIO_NUM_16;
        constexpr int kStableSampleCount = 8;
        constexpr uint32_t kSettleTimeUs = 5000;
        constexpr uint32_t kSampleIntervalUs = 1000;

        gpio_config_t detect_config = {
            .pin_bit_mask = (1ULL << kDetectGpio15) | (1ULL << kDetectGpio16),
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_ENABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        esp_err_t ret = gpio_config(&detect_config);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Board version detection GPIO init failed: %s", esp_err_to_name(ret));
            return false;
        }

        esp_rom_delay_us(kSettleTimeUs);
        for (int sample = 0; sample < kStableSampleCount; ++sample) {
            int gpio15_level = gpio_get_level(kDetectGpio15);
            int gpio16_level = gpio_get_level(kDetectGpio16);
            if (gpio15_level == 0 || gpio16_level == 0) {
                ESP_LOGI(TAG, "Board version detection: GPIO15=%d GPIO16=%d, determined as non-camera version", gpio15_level,
                         gpio16_level);
                return false;
            }
            if (sample + 1 < kStableSampleCount) {
                esp_rom_delay_us(kSampleIntervalUs);
            }
        }

        ESP_LOGI(TAG, "Board version detection: GPIO15/GPIO16 stable high, determined as camera version");
        return true;
    }

    bool DetectGc2145Camera(uint16_t& detected_pid) {
        i2c_device_config_t dev_cfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = DRZOBOT_GC2145_SCCB_ADDR,
            .scl_speed_hz = 100000,
        };
        i2c_master_dev_handle_t dev_handle = nullptr;
        if (i2c_master_bus_add_device(i2c_bus_, &dev_cfg, &dev_handle) != ESP_OK) {
            return false;
        }

        // GC2145 may not respond to SCCB in an abnormal state; soft-reset first (0xfe bit7), then switch to page 0.
        uint8_t reset_cmd[2] = {0xFE, 0x80};
        if (i2c_master_transmit(dev_handle, reset_cmd, sizeof(reset_cmd), 200) == ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }

        uint8_t page0_cmd[2] = {0xFE, 0x00};
        bool found = false;
        if (i2c_master_transmit(dev_handle, page0_cmd, sizeof(page0_cmd), 200) == ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(5));

            const uint8_t reg_high = 0xF0;
            const uint8_t reg_low = 0xF1;
            uint8_t pid_high = 0;
            uint8_t pid_low = 0;
            if (i2c_master_transmit_receive(dev_handle, &reg_high, 1, &pid_high, 1, 200) ==
                    ESP_OK &&
                i2c_master_transmit_receive(dev_handle, &reg_low, 1, &pid_low, 1, 200) == ESP_OK) {
                uint16_t pid = (pid_high << 8) | pid_low;
                ESP_LOGD(TAG, "GC2145 probe PID=0x%04X", pid);
                if (pid == DRZOBOT_GC2145_PID) {
                    detected_pid = pid;
                    found = true;
                }
            }
        }

        i2c_master_bus_rm_device(dev_handle);
        return found;
    }

    bool DetectCamera() {
        ledc_timer_config_t ledc_timer = {
            .speed_mode = LEDC_LOW_SPEED_MODE,
            .duty_resolution = LEDC_TIMER_2_BIT,
            .timer_num = LEDC_TIMER,
            .freq_hz = CAMERA_XCLK_FREQ,
            .clk_cfg = LEDC_AUTO_CLK,
        };
        esp_err_t ret = ledc_timer_config(&ledc_timer);
        if (ret != ESP_OK) {
            return false;
        }

        ledc_channel_config_t ledc_channel = {
            .gpio_num = CAMERA_XCLK,
            .speed_mode = LEDC_LOW_SPEED_MODE,
            .channel = LEDC_CHANNEL,
            .intr_type = LEDC_INTR_DISABLE,
            .timer_sel = LEDC_TIMER,
            .duty = 2,
            .hpoint = 0,
        };
        ret = ledc_channel_config(&ledc_channel);
        if (ret != ESP_OK) {
            return false;
        }

        vTaskDelay(pdMS_TO_TICKS(100));
        i2c_master_bus_config_t i2c_bus_cfg = {
            .i2c_port = I2C_NUM_0,
            .sda_io_num = CAMERA_VERSION_CONFIG.i2c_sda_pin,
            .scl_io_num = CAMERA_VERSION_CONFIG.i2c_scl_pin,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,
            .trans_queue_depth = 0,
            .flags =
                {
                    .enable_internal_pullup = 1,
                },
        };

        ret = i2c_new_master_bus(&i2c_bus_cfg, &i2c_bus_);
        if (ret != ESP_OK) {
            ledc_stop(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL, 0);
            return false;
        }
        const uint8_t camera_addresses[] = {0x30, 0x3C, 0x21, 0x60};
        bool camera_found = false;
        bool unknown_camera_found = false;
        uint16_t detected_pid = 0;
        uint16_t unknown_pid = 0;

        for (size_t i = 0; i < sizeof(camera_addresses); i++) {
            uint8_t addr = camera_addresses[i];
            i2c_device_config_t dev_cfg = {
                .dev_addr_length = I2C_ADDR_BIT_LEN_7,
                .device_address = addr,
                .scl_speed_hz = 100000,
            };

            i2c_master_dev_handle_t dev_handle;
            ret = i2c_master_bus_add_device(i2c_bus_, &dev_cfg, &dev_handle);
            if (ret == ESP_OK) {
                uint8_t data[2] = {0, 0};

                uint8_t reg_addr_8bit = 0x0A;
                ret = i2c_master_transmit_receive(dev_handle, &reg_addr_8bit, 1, data, 2, 200);
                if (ret == ESP_OK && (data[0] != 0 || data[1] != 0)) {
                    uint16_t pid = (data[0] << 8) | data[1];
                    if (pid == DRZOBOT_OV2640_PID_1 || pid == DRZOBOT_OV2640_PID_2) {
                        detected_pid = pid;
                        ESP_LOGI(TAG, "Camera detected (OV2640 method) PID=0x%04X (address=0x%02X)",
                                 detected_pid, addr);
                        camera_found = true;
                        i2c_master_bus_rm_device(dev_handle);
                        break;
                    }
                    unknown_pid = pid;
                    unknown_camera_found = true;
                }

                uint8_t reg_addr_high[2] = {0x30, 0x0A};
                uint8_t reg_addr_low[2] = {0x30, 0x0B};
                uint8_t pid_high = 0, pid_low = 0;

                ret = i2c_master_transmit_receive(dev_handle, reg_addr_high, 2, &pid_high, 1, 200);
                if (ret == ESP_OK) {
                    ret =
                        i2c_master_transmit_receive(dev_handle, reg_addr_low, 2, &pid_low, 1, 200);
                    if (ret == ESP_OK) {
                        uint16_t pid = (pid_high << 8) | pid_low;
                        if (pid != 0) {
                            if (pid == DRZOBOT_OV3660_PID) {
                                detected_pid = pid;
                                ESP_LOGI(TAG, "Camera detected (OV3660 method) PID=0x%04X (address=0x%02X)",
                                         detected_pid, addr);
                                camera_found = true;
                                i2c_master_bus_rm_device(dev_handle);
                                break;
                            }
                            unknown_pid = pid;
                            unknown_camera_found = true;
                        }
                    }
                }

                i2c_master_bus_rm_device(dev_handle);
            }
        }

        // OV2640/OV3660 and GC2145 have different register protocols; probe each using its own method first.
        // Only try GC2145 if neither OV sensor was found, to avoid the soft reset disturbing an already identified OV sensor.
        if (!camera_found) {
            uint16_t gc2145_pid = 0;
            if (DetectGc2145Camera(gc2145_pid)) {
                detected_pid = gc2145_pid;
                camera_found = true;
                ESP_LOGI(TAG, "Camera detected (GC2145 method) PID=0x%04X", detected_pid);
            } else if (unknown_camera_found) {
                detected_pid = unknown_pid;
                camera_found = true;
                ESP_LOGW(TAG, "Camera PID not recognized, continuing initialization as unknown model: PID=0x%04X", detected_pid);
            }
        }

        if (!camera_found) {
            i2c_del_master_bus(i2c_bus_);
            i2c_bus_ = nullptr;
            ledc_stop(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL, 0);
            camera_type_ = DRZOBOT_CAMERA_NONE;
        } else {
            // Determine camera type based on PID
            if (detected_pid == DRZOBOT_OV2640_PID_1 || detected_pid == DRZOBOT_OV2640_PID_2) {
                camera_type_ = DRZOBOT_CAMERA_OV2640;
                ESP_LOGI(TAG, "Camera type: OV2640 (PID=0x%04X)", detected_pid);
            } else if (detected_pid == DRZOBOT_OV3660_PID) {
                camera_type_ = DRZOBOT_CAMERA_OV3660;
                ESP_LOGI(TAG, "Camera type: OV3660 (PID=0x%04X)", detected_pid);
            } else if (detected_pid == DRZOBOT_GC2145_PID) {
                camera_type_ = DRZOBOT_CAMERA_GC2145;
                ESP_LOGI(TAG, "Camera type: GC2145 (PID=0x%04X)", detected_pid);
            } else {
                camera_type_ = DRZOBOT_CAMERA_UNKNOWN;
                ESP_LOGW(TAG, "Unknown camera type, PID=0x%04X", detected_pid);
            }
        }
        return camera_found;
    }

    void InitializePowerManager() {
        power_manager_ = new PowerManager(hw_config_.power_charge_detect_pin,
                                          hw_config_.power_adc_unit, hw_config_.power_adc_channel);
    }

    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = hw_config_.display_mosi_pin;
        buscfg.miso_io_num = GPIO_NUM_NC;
        buscfg.sclk_io_num = hw_config_.display_clk_pin;
        buscfg.quadwp_io_num = GPIO_NUM_NC;
        buscfg.quadhd_io_num = GPIO_NUM_NC;
        buscfg.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    void InitializeLcdDisplay() {
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;
        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = hw_config_.display_cs_pin;
        io_config.dc_gpio_num = hw_config_.display_dc_pin;
        io_config.spi_mode = DISPLAY_SPI_MODE;
        io_config.pclk_hz = 40 * 1000 * 1000;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI3_HOST, &io_config, &panel_io));

        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = hw_config_.display_rst_pin;
        panel_config.rgb_ele_order = DISPLAY_RGB_ORDER;
        panel_config.bits_per_pixel = 16;

        ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(panel_io, &panel_config, &panel));

        esp_lcd_panel_reset(panel);

        esp_lcd_panel_init(panel);
        esp_lcd_panel_invert_color(panel, DISPLAY_INVERT_COLOR);
        esp_lcd_panel_swap_xy(panel, DISPLAY_SWAP_XY);
        esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);

        display_ = new DrzobotEmojiDisplay(panel_io, panel, DISPLAY_WIDTH, DISPLAY_HEIGHT,
                                        DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y, DISPLAY_MIRROR_X,
                                        DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
    }

    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigMode();
                return;
            }
            app.ToggleChatState();
        });
    }

    void InitializeDrzobotController() { ::InitializeDrzobotController(hw_config_); }

public:
    const HardwareConfig& GetHardwareConfig() const { return hw_config_; }

    DrzobotCameraType GetCameraType() const { return camera_type_; }

private:
    void InitializeWebSocketControlServer() {
        ws_control_server_ = new WebSocketControlServer();
        if (!ws_control_server_->Start(8080)) {
            delete ws_control_server_;
            ws_control_server_ = nullptr;
            return;
        }
    }

    void StartNetwork() override {
        WifiBoard::StartNetwork();
        vTaskDelay(pdMS_TO_TICKS(1000));

        InitializeWebSocketControlServer();
        ctrl_link_.Start();
    }

    bool InitializeCamera() {
        if (!has_camera_ || i2c_bus_ == nullptr) {
            return false;
        }

        // Release I2C resources used during the detection phase to avoid conflicts with esp_camera initialization.
        i2c_del_master_bus(i2c_bus_);
        i2c_bus_ = nullptr;
        // Stop the XCLK output from the detection phase; esp_camera will take over.
        ledc_stop(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL, 0);

        camera_config_t config = {};
        config.ledc_channel = LEDC_CHANNEL_0;
        config.ledc_timer = LEDC_TIMER_0;
        config.pin_d0 = CAMERA_D0;
        config.pin_d1 = CAMERA_D1;
        config.pin_d2 = CAMERA_D2;
        config.pin_d3 = CAMERA_D3;
        config.pin_d4 = CAMERA_D4;
        config.pin_d5 = CAMERA_D5;
        config.pin_d6 = CAMERA_D6;
        config.pin_d7 = CAMERA_D7;
        config.pin_xclk = CAMERA_XCLK;
        config.pin_pclk = CAMERA_PCLK;
        config.pin_vsync = CAMERA_VSYNC;
        config.pin_href = CAMERA_HSYNC;
        config.pin_sccb_sda = CAMERA_VERSION_CONFIG.i2c_sda_pin;
        config.pin_sccb_scl = CAMERA_VERSION_CONFIG.i2c_scl_pin;
        config.sccb_i2c_port = 0;
        config.pin_pwdn = CAMERA_PWDN;
        config.pin_reset = CAMERA_RESET;
        config.xclk_freq_hz = CAMERA_XCLK_FREQ;
        config.pixel_format = PIXFORMAT_RGB565;
        config.frame_size = FRAMESIZE_240X240;
        config.jpeg_quality = 12;
        config.fb_count = 1;
        config.fb_location = CAMERA_FB_IN_PSRAM;
        config.grab_mode = CAMERA_GRAB_WHEN_EMPTY;

        camera_ = new (std::nothrow) Esp32Camera(config);
        if (camera_ != nullptr && camera_type_ == DRZOBOT_CAMERA_GC2145) {
            // The GC2145 module is mounted 180 degrees relative to the OV sensors.
            // Undo the board-wide hmirror/vflip for this sensor only. Preview
            // rotation is shared by all Drzobot camera modules (see DrzobotEmojiDisplay).
            camera_->SetHMirror(false);
            camera_->SetVFlip(false);
            ESP_LOGI(TAG, "GC2145 orientation corrected (hmirror=0, vflip=0)");
        }
        return camera_ != nullptr;
    }

    void InitializeAudioCodec() {
        if (hw_config_.audio_use_simplex) {
            audio_codec_ = new NoAudioCodecSimplex(
                hw_config_.audio_input_sample_rate, hw_config_.audio_output_sample_rate,
                hw_config_.audio_i2s_spk_gpio_bclk, hw_config_.audio_i2s_spk_gpio_lrck,
                hw_config_.audio_i2s_spk_gpio_dout, hw_config_.audio_i2s_mic_gpio_sck,
                hw_config_.audio_i2s_mic_gpio_ws, hw_config_.audio_i2s_mic_gpio_din);
        } else {
            audio_codec_ = new NoAudioCodecDuplex(
                hw_config_.audio_input_sample_rate, hw_config_.audio_output_sample_rate,
                hw_config_.audio_i2s_gpio_bclk, hw_config_.audio_i2s_gpio_ws,
                hw_config_.audio_i2s_gpio_dout, hw_config_.audio_i2s_gpio_din);
        }
    }

public:
    DrzobotBoard()
        : boot_button_(BOOT_BUTTON_GPIO),
          audio_codec_(nullptr),
          i2c_bus_(nullptr),
          camera_(nullptr),
          is_camera_board_(false),
          has_camera_(false),
          camera_type_(DRZOBOT_CAMERA_NONE) {
#if DRZOBOT_HARDWARE_VERSION == DRZOBOT_VERSION_AUTO
        // GPIO15/GPIO16 have external pull-ups on the camera version; the non-camera version keeps them low via internal weak pull-downs.
        is_camera_board_ = DetectHardwareVersion();
        ESP_LOGI(TAG, "Auto-detecting hardware version: %s", is_camera_board_ ? "camera version" : "non-camera version");
#elif DRZOBOT_HARDWARE_VERSION == DRZOBOT_VERSION_CAMERA
        is_camera_board_ = true;
        ESP_LOGI(TAG, "Forcing camera version configuration");
#elif DRZOBOT_HARDWARE_VERSION == DRZOBOT_VERSION_NO_CAMERA
        is_camera_board_ = false;
        ESP_LOGI(TAG, "Forcing non-camera version configuration");
#else
#error \
    "Invalid DRZOBOT_HARDWARE_VERSION setting, use DRZOBOT_VERSION_AUTO, DRZOBOT_VERSION_CAMERA or DRZOBOT_VERSION_NO_CAMERA"
#endif

        if (is_camera_board_)
            hw_config_ = CAMERA_VERSION_CONFIG;
        else
            hw_config_ = NON_CAMERA_VERSION_CONFIG;

        if (is_camera_board_) {
            has_camera_ = DetectCamera();
            if (!has_camera_) {
                ESP_LOGW(TAG, "Camera version board detected but no camera found, skipping camera initialization");
            }
        }

        InitializeSpi();
        InitializeLcdDisplay();
        InitializeButtons();
        InitializePowerManager();
        InitializeAudioCodec();

        if (has_camera_) {
            if (!InitializeCamera()) {
                has_camera_ = false;
            }
        }

        InitializeDrzobotController();
        ws_control_server_ = nullptr;
        GetBacklight()->RestoreBrightness();
    }

    virtual AudioCodec* GetAudioCodec() override { return audio_codec_; }

    virtual Display* GetDisplay() override { return display_; }

    virtual Backlight* GetBacklight() override {
        static PwmBacklight* backlight = nullptr;
        if (backlight == nullptr) {
            backlight =
                new PwmBacklight(hw_config_.display_backlight_pin, DISPLAY_BACKLIGHT_OUTPUT_INVERT);
        }
        return backlight;
    }

    virtual bool GetBatteryLevel(int& level, bool& charging, bool& discharging) override {
        charging = power_manager_->IsCharging();
        discharging = !charging;
        level = power_manager_->GetBatteryLevel();
        return true;
    }

    virtual Camera* GetCamera() override { return has_camera_ ? camera_ : nullptr; }
};

DECLARE_BOARD(DrzobotBoard);
