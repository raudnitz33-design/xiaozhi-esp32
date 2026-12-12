#ifndef __POWER_MANAGER_H__
#define __POWER_MANAGER_H__

#include <driver/gpio.h>
#include <esp_adc/adc_cali.h>
#include <esp_adc/adc_cali_scheme.h>
#include <esp_adc/adc_oneshot.h>
#include <esp_log.h>
#include <esp_timer.h>

#if CONFIG_IDF_TARGET_ESP32S3
#include <driver/usb_serial_jtag.h>
#endif

class PowerManager {
private:
    // Battery voltage divider consists of two 100k resistors; battery voltage = ADC pin voltage x 2
    static constexpr float VOLTAGE_DIVIDER_RATIO = 2.0f;

    // Li-ion battery OCV-SOC curve (mV -> %), more accurate than the original two-point linear mapping
    static constexpr struct {
        uint32_t millivolts;
        uint8_t level;
    } BATTERY_LEVELS[] = {
        {3300, 0}, {3500, 15}, {3700, 40}, {3850, 60}, {4000, 80}, {4200, 100},
    };
    static constexpr size_t BATTERY_LEVELS_COUNT = 6;

    // 10-sample slow average as the charging detection baseline, last 2 samples as the fast average
    static constexpr size_t ADC_VALUES_COUNT = 10;
    static constexpr size_t FAST_AVG_COUNT = 2;

    // Charge/removal detection thresholds and confirmation time. When a charger is plugged in or removed,
    // the battery terminal voltage shows a clear step. Confirming over 2 consecutive sampling periods
    // (approx. 2 seconds) balances responsiveness and debouncing.
    static constexpr int CHARGE_DELTA_MV = 25;
    static constexpr int DISCHARGE_DELTA_MV = 25;
    static constexpr int CHARGE_CONFIRM_TICKS = 2;
    static constexpr int DISCHARGE_CONFIRM_TICKS = 2;
    static constexpr int RESUME_GRACE_TICKS = 3;

    esp_timer_handle_t timer_handle_ = nullptr;
    gpio_num_t charging_pin_;
    adc_unit_t adc_unit_;
    adc_channel_t adc_channel_;

    // Stores battery voltage (mV), not raw ADC values
    uint32_t adc_values_[ADC_VALUES_COUNT] = {};
    size_t adc_values_index_ = 0;
    size_t adc_values_count_ = 0;

    uint8_t battery_level_ = 100;
    bool is_charging_ = false;
    bool usb_was_connected_ = false;
    int charge_confirm_ticks_ = 0;
    int discharge_confirm_ticks_ = 0;
    int log_tick_ = 0;

    inline static bool battery_update_paused_ = false;
    inline static int resume_grace_ticks_ = 0;

    adc_oneshot_unit_handle_t adc_handle_ = nullptr;
    adc_cali_handle_t adc_cali_handle_ = nullptr;

    uint32_t RawAdcToBatteryMillivolts(int raw_adc) {
        int calibrated_mv = 0;
        if (adc_cali_handle_ != nullptr &&
            adc_cali_raw_to_voltage(adc_cali_handle_, raw_adc, &calibrated_mv) == ESP_OK) {
            return static_cast<uint32_t>(calibrated_mv * VOLTAGE_DIVIDER_RATIO);
        }
        // Fallback to estimation based on 3.3V full scale when calibration is unavailable
        return static_cast<uint32_t>((static_cast<float>(raw_adc) * 3300.0f / 4095.0f) *
                                     VOLTAGE_DIVIDER_RATIO);
    }

    uint32_t AverageMillivolts(size_t count) {
        if (count > adc_values_count_) {
            count = adc_values_count_;
        }
        if (count == 0) {
            return 0;
        }
        uint64_t sum = 0;
        for (size_t i = 0; i < count; i++) {
            size_t index = (adc_values_index_ + ADC_VALUES_COUNT - 1 - i) % ADC_VALUES_COUNT;
            sum += adc_values_[index];
        }
        return static_cast<uint32_t>(sum / count);
    }

    uint32_t FastAverageMillivolts() { return AverageMillivolts(FAST_AVG_COUNT); }

    uint32_t SlowAverageMillivolts() { return AverageMillivolts(adc_values_count_); }

    bool UsbHostConnected() {
#if CONFIG_IDF_TARGET_ESP32S3
        return usb_serial_jtag_is_connected();
#else
        return false;
#endif
    }

    void SetCharging(bool charging) {
        if (is_charging_ == charging) {
            return;
        }
        is_charging_ = charging;
        ESP_LOGI("PowerManager", "Charging state: %s", charging ? "CHARGING" : "DISCHARGING");
    }

    void CalculateBatteryLevel(uint32_t millivolts) {
        if (millivolts == 0) {
            return;
        }
        if (millivolts <= BATTERY_LEVELS[0].millivolts) {
            battery_level_ = 0;
            return;
        }
        if (millivolts >= BATTERY_LEVELS[BATTERY_LEVELS_COUNT - 1].millivolts) {
            battery_level_ = 100;
            return;
        }
        for (size_t i = 0; i < BATTERY_LEVELS_COUNT - 1; i++) {
            if (millivolts >= BATTERY_LEVELS[i].millivolts &&
                millivolts < BATTERY_LEVELS[i + 1].millivolts) {
                float ratio = static_cast<float>(millivolts - BATTERY_LEVELS[i].millivolts) /
                              (BATTERY_LEVELS[i + 1].millivolts - BATTERY_LEVELS[i].millivolts);
                battery_level_ = BATTERY_LEVELS[i].level +
                                 ratio * (BATTERY_LEVELS[i + 1].level - BATTERY_LEVELS[i].level);
                return;
            }
        }
    }

    void ReadBatteryAdcData() {
        int raw_adc = 0;
        if (adc_oneshot_read(adc_handle_, adc_channel_, &raw_adc) != ESP_OK) {
            return;
        }
        adc_values_[adc_values_index_] = RawAdcToBatteryMillivolts(raw_adc);
        adc_values_index_ = (adc_values_index_ + 1) % ADC_VALUES_COUNT;
        if (adc_values_count_ < ADC_VALUES_COUNT) {
            adc_values_count_++;
        }
    }

    void CheckBatteryStatus() {
        if (battery_update_paused_) {
            return;
        }

        ReadBatteryAdcData();

        uint32_t fast_mv = FastAverageMillivolts();
        uint32_t slow_mv = SlowAverageMillivolts();
        int delta_mv = static_cast<int>(fast_mv) - static_cast<int>(slow_mv);
        CalculateBatteryLevel(fast_mv);

        if (charging_pin_ != GPIO_NUM_NC) {
            charge_confirm_ticks_ = 0;
            discharge_confirm_ticks_ = 0;
            SetCharging(gpio_get_level(charging_pin_) == 0);
        } else if (UsbHostConnected()) {
            // Successful USB enumeration means a host/computer is connected; VBUS must be present
            usb_was_connected_ = true;
            charge_confirm_ticks_ = 0;
            discharge_confirm_ticks_ = 0;
            SetCharging(true);
        } else if (usb_was_connected_) {
            // Disconnected from USB host, VBUS is gone; immediately revert to discharging state
            usb_was_connected_ = false;
            charge_confirm_ticks_ = 0;
            discharge_confirm_ticks_ = 0;
            SetCharging(false);
        } else if (resume_grace_ticks_ > 0) {
            // Voltage rebounds after servo movement ends; skip a few seconds to avoid false charger detection
            resume_grace_ticks_--;
            charge_confirm_ticks_ = 0;
            discharge_confirm_ticks_ = 0;
        } else if (!is_charging_) {
            if (delta_mv >= CHARGE_DELTA_MV) {
                charge_confirm_ticks_++;
                if (charge_confirm_ticks_ >= CHARGE_CONFIRM_TICKS) {
                    charge_confirm_ticks_ = 0;
                    SetCharging(true);
                }
            } else {
                charge_confirm_ticks_ = 0;
            }
        } else {
            if (delta_mv <= -DISCHARGE_DELTA_MV) {
                discharge_confirm_ticks_++;
                if (discharge_confirm_ticks_ >= DISCHARGE_CONFIRM_TICKS) {
                    discharge_confirm_ticks_ = 0;
                    SetCharging(false);
                }
            } else {
                discharge_confirm_ticks_ = 0;
            }
        }

        if (++log_tick_ >= 10) {
            log_tick_ = 0;
            ESP_LOGD("PowerManager",
                     "Battery: fast=%lumV slow=%lumV delta=%dmV level=%u%% charging=%d", fast_mv,
                     slow_mv, delta_mv, battery_level_, is_charging_);
        }
    }

public:
    PowerManager(gpio_num_t charging_pin, adc_unit_t adc_unit = ADC_UNIT_2,
                 adc_channel_t adc_channel = ADC_CHANNEL_3)
        : charging_pin_(charging_pin), adc_unit_(adc_unit), adc_channel_(adc_channel) {
        if (charging_pin_ != GPIO_NUM_NC) {
            gpio_config_t io_conf = {};
            io_conf.intr_type = GPIO_INTR_DISABLE;
            io_conf.mode = GPIO_MODE_INPUT;
            io_conf.pin_bit_mask = (1ULL << charging_pin_);
            io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
            io_conf.pull_up_en = GPIO_PULLUP_ENABLE;
            gpio_config(&io_conf);
            ESP_LOGI("PowerManager", "Charge detection pin configured: GPIO%d", charging_pin_);
        } else {
            ESP_LOGI("PowerManager", "Charge detection pin not configured, using USB + battery voltage trend to detect charging state");
        }

        esp_timer_create_args_t timer_args = {
            .callback =
                [](void* arg) {
                    PowerManager* self = static_cast<PowerManager*>(arg);
                    self->CheckBatteryStatus();
                },
            .arg = this,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "battery_check_timer",
            .skip_unhandled_events = true,
        };
        ESP_ERROR_CHECK(esp_timer_create(&timer_args, &timer_handle_));
        ESP_ERROR_CHECK(esp_timer_start_periodic(timer_handle_, 1000000));

        InitializeAdc();
    }

    void InitializeAdc() {
        adc_oneshot_unit_init_cfg_t init_config = {
            .unit_id = adc_unit_,
            .clk_src = ADC_RTC_CLK_SRC_DEFAULT,
            .ulp_mode = ADC_ULP_MODE_DISABLE,
        };
        ESP_ERROR_CHECK(adc_oneshot_new_unit(&init_config, &adc_handle_));

        adc_oneshot_chan_cfg_t chan_config = {
            .atten = ADC_ATTEN_DB_12,
            .bitwidth = ADC_BITWIDTH_12,
        };
        ESP_ERROR_CHECK(adc_oneshot_config_channel(adc_handle_, adc_channel_, &chan_config));

        adc_cali_curve_fitting_config_t cali_config = {
            .unit_id = adc_unit_,
            .atten = ADC_ATTEN_DB_12,
            .bitwidth = ADC_BITWIDTH_12,
        };
        esp_err_t ret = adc_cali_create_scheme_curve_fitting(&cali_config, &adc_cali_handle_);
        if (ret == ESP_OK) {
            ESP_LOGI("PowerManager", "ADC calibration initialized successfully");
        } else {
            ESP_LOGW("PowerManager", "ADC calibration initialization failed, using rough estimation");
            adc_cali_handle_ = nullptr;
        }
    }

    ~PowerManager() {
        if (timer_handle_) {
            esp_timer_stop(timer_handle_);
            esp_timer_delete(timer_handle_);
        }
        if (adc_cali_handle_) {
            adc_cali_delete_scheme_curve_fitting(adc_cali_handle_);
        }
        if (adc_handle_) {
            adc_oneshot_del_unit(adc_handle_);
        }
    }

    bool IsCharging() { return is_charging_; }

    uint8_t GetBatteryLevel() { return battery_level_; }

    // Pause/resume battery updates (used to suppress updates during movement execution)
    static void PauseBatteryUpdate() { battery_update_paused_ = true; }

    static void ResumeBatteryUpdate() {
        battery_update_paused_ = false;
        resume_grace_ticks_ = RESUME_GRACE_TICKS;
    }
};

#endif  // __POWER_MANAGER_H__
