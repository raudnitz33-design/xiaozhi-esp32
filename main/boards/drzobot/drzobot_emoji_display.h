#pragma once

#include "display/lcd_display.h"

/**
 * @brief Displej robota Drzobot: jantarové animované oči (ve stylu RoboEyes)
 * 继承SpiLcdDisplay，用两只圆角矩形眼睛 + 眼睑三角形代替 GIF 表情，不显示字幕
 */
class DrzobotEmojiDisplay : public SpiLcdDisplay {
   public:
    /**
     * @brief 构造函数，参数与SpiLcdDisplay相同
     */
    DrzobotEmojiDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel, int width, int height, int offset_x, int offset_y, bool mirror_x, bool mirror_y, bool swap_xy);

    virtual ~DrzobotEmojiDisplay() = default;
    virtual void SetStatus(const char* status) override;
    virtual void SetPreviewImage(std::unique_ptr<LvglImage> image) override;
    virtual void SetupUI() override;
    virtual bool SetEmotion(const char* emotion) override;
    virtual void SetChatMessage(const char* role, const char* content) override;
    virtual void SetTheme(Theme* theme) override;
    void SetPreviewRotation(int rotation) { preview_rotation_ = rotation; }

   private:
    enum class Mood { kDefault, kTired, kAngry, kHappy, kSad };

    // 一个可平滑过渡的数值：每帧向 target 靠近
    struct Smooth {
        float current = 0;
        float target = 0;
        void Step(float k) { current += (target - current) * k; }
    };

    void SetupPreviewImage();
    void CreateEyes();
    void ApplyAmberColors();
    void Tick();
    void DrawEyes(lv_layer_t* layer);
    static void OnTimer(lv_timer_t* timer);
    static void OnDrawEyes(lv_event_t* e);

    lv_obj_t* eyes_obj_ = nullptr;
    lv_timer_t* eyes_timer_ = nullptr;

    // 眼睛几何（单位：像素）
    Smooth eye_w_, eye_h_left_, eye_h_right_, look_x_, look_y_;
    Smooth lid_tired_, lid_angry_, lid_happy_;
    Mood mood_ = Mood::kDefault;
    float base_w_ = 70, base_h_ = 70;  // 当前情绪的眼睛尺寸
    bool listening_ = false;
    bool laughing_ = false;
    bool curious_ = false;    // 思考/疑惑：左眼略小，看向右上
    int64_t next_blink_ms_ = 0;
    int64_t blink_end_ms_ = 0;
    int64_t wink_end_ms_ = 0;
    int64_t next_look_ms_ = 0;
    int64_t emotion_end_ms_ = 0;  // 情绪持续时间结束后回到 neutral

    // Drzobot camera previews are mounted 270 degrees relative to LVGL's default
    // orientation. OV2640/OV3660 and GC2145 share the same preview path.
    int preview_rotation_ = 2700;
};
