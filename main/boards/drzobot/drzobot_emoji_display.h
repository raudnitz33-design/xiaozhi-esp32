#pragma once

#include <string>
#include <vector>

#include "display/lcd_display.h"

/**
 * Face appearance. Set from the web (self.drzobot.set_face) and stored in NVS
 * "drzobot_face", so changing the look does not require new firmware.
 * Default: cream screen, ink eyes with highlights, eyebrows and a smile.
 */
struct FaceStyle {
    uint32_t screen = 0xEDE4CF;  // screen (paper)
    uint32_t ink = 0x2A2724;     // ink: eyes, eyebrows, mouth, lines
    uint32_t accent = 0xB4533C;  // cheeks, open mouth
    uint32_t frame = 0x5E7D78;   // frame around the screen
    int eye_shape = 0;           // 0 oval, 1 round, 2 square, 3 dots
    int eye_size = 46;           // eye height (px)
    int eye_gap = 44;            // distance from eye center to face center (px)
    int highlight = 1;           // eye highlight
    int brows = 1;               // eyebrows
    int mouth = 2;               // 0 none, 1 line, 2 smile, 3 wave
    int cheeks = 0;              // cheeks
    int frame_width = 6;         // 0 = no frame
    int line = 5;                // ink line thickness
    int teeth = 0;               // 0 none, 1 side fang, 2 vampire fangs, 3 buck teeth
    int nose = 0;                // 0 none, 1 pig snout, 2 small (cat/bunny), 3 dog/bear, 4 owl beak
    int ears = 0;                // 0 none, 1 cat, 2 pig, 3 bear, 4 bunny, 5 floppy dog, 6 owl tufts
    int whiskers = 0;            // whiskers next to the nose

    std::string ToJson() const;
};

/**
 * Drzobot robot display: face drawn by code (eyes, eyebrows, mouth), without status
 * bar and without GIF emoji. System messages (e.g. WiFi setup) as a caption at the bottom.
 */
class DrzobotEmojiDisplay : public SpiLcdDisplay {
   public:
    DrzobotEmojiDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel, int width,
                        int height, int offset_x, int offset_y, bool mirror_x, bool mirror_y,
                        bool swap_xy);

    virtual ~DrzobotEmojiDisplay() = default;
    virtual void SetStatus(const char* status) override;
    virtual void SetPreviewImage(std::unique_ptr<LvglImage> image) override;
    virtual void SetupUI() override;
    virtual bool SetEmotion(const char* emotion) override;
    virtual void SetChatMessage(const char* role, const char* content) override;
    virtual void SetTheme(Theme* theme) override;
    virtual bool ShowQrCode(const std::string& text, const std::string& caption, int duration_ms) override;
    virtual void HideQrCode() override;
    void SetPreviewRotation(int rotation) { preview_rotation_ = rotation; }

    FaceStyle GetFaceStyle();
    // Set appearance immediately; save = write to NVS so it persists after restart
    void SetFaceStyle(const FaceStyle& style, bool save);

    // Re-renders the idle wake-hint label with the current runtime conversation
    // language. Shows the hint with a fresh 10 s window when the robot is idle,
    // so a language change made from the web UI is immediately visible; does
    // nothing while the robot is listening / speaking.
    void RefreshIdleLabel();

    // Display colors: panel gamma curve (0 = 1.0, 1 = 1.8, 2 = 2.2 default, 3 = 2.5),
    // gamma table (0 = from panel, 1 and 2 = more saturated) and color saturation in %.
    struct ColorTuning {
        int gamma = 2;
        int tabulka = 0;
        int sytost = 100;
        int obnova = 111;  // panel refresh in Hz (ST7789 FRCTRL2), 39–119
    };
    ColorTuning GetColorTuning() const { return tuning_; }
    // Returns true when the change takes effect only after restart (return to panel table)
    bool SetColorTuning(const ColorTuning& tuning, bool save);

   private:
    ColorTuning tuning_;
    bool tabulka_poslana_ = false;
    void LoadColorTuning();
    void ApplyPanelTuning();
    enum class Mood { kNeutral, kHappy, kLaughing, kSad, kAngry, kTired, kSurprised, kThinking };

    // Value that smoothly approaches the target each frame
    struct Smooth {
        float current = 0;
        float target = 0;
        void Step(float k) { current += (target - current) * k; }
        void Set(float v) { current = target = v; }
    };

    void CreateFace();
    void ApplyFaceColors();
    void LoadFaceStyle();
    void Tick();
    void DrawFace(lv_layer_t* layer);
    void DrawEye(lv_layer_t* layer, bool left, int32_t ex, int32_t ey);
    void DrawBrow(lv_layer_t* layer, bool left, int32_t ex, int32_t ey);
    void DrawMouth(lv_layer_t* layer, int32_t mx, int32_t my);
    void DrawAnimal(lv_layer_t* layer, int32_t cx, int32_t cy, int32_t ey, int32_t my);
    void DrawTeeth(lv_layer_t* layer, int32_t mx, int32_t lip);
    void Line(lv_layer_t* layer, int32_t x1, int32_t y1, int32_t x2, int32_t y2, uint32_t color,
              int32_t width);
    void Arc(lv_layer_t* layer, int32_t x, int32_t y, int32_t r, int32_t a1, int32_t a2,
             uint32_t color, int32_t width, lv_opa_t opa = LV_OPA_COVER);
    void DrawIcons(lv_layer_t* layer, int32_t x1, int32_t y1, int32_t x2);
    void Rect(lv_layer_t* layer, int32_t x1, int32_t y1, int32_t x2, int32_t y2, int32_t radius,
              uint32_t color, lv_opa_t opa = LV_OPA_COVER);
    float EyeWidth() const;
    static void OnTimer(lv_timer_t* timer);
    static void OnDrawFace(lv_event_t* e);

    FaceStyle style_;
    lv_obj_t* face_obj_ = nullptr;
    lv_obj_t* caption_ = nullptr;
    lv_obj_t* qr_panel_ = nullptr;   // white square with the QR code and a short caption
    lv_obj_t* qr_caption_ = nullptr;
    std::vector<uint8_t> qr_data_;   // encoded QR (qrcodegen), empty = nothing to draw
    bool qr_has_caption_ = false;
    static void OnDrawQr(lv_event_t* e);
    void DrawQr(lv_layer_t* layer);
    int64_t qr_end_ms_ = 0;          // 0 = shown until HideQrCode()
    void HideQrLocked();
    lv_timer_t* face_timer_ = nullptr;

    Smooth eye_h_left_, eye_h_right_, look_x_, look_y_;
    Smooth lid_tired_, lid_angry_, lid_sad_, brow_raise_, mouth_open_;
    Mood mood_ = Mood::kNeutral;
    enum class StatusIcon { kIdle, kListening, kSpeaking, kBusy, kOffline };
    StatusIcon status_icon_ = StatusIcon::kBusy;   // icon top left
    int64_t hint_end_ms_ = 0;                       // when to hide the "Say Hi ESP" hint
    bool listening_ = false;
    bool speaking_ = false;
    int64_t next_blink_ms_ = 0;
    int64_t blink_end_ms_ = 0;
    int64_t wink_end_ms_ = 0;
    int64_t next_look_ms_ = 0;
    int64_t next_mouth_ms_ = 0;
    int64_t next_wifi_ms_ = 0;
    uint32_t last_frame_sig_ = 0;  // signature of the last drawn face; redraw only on change
    int wifi_bars_ = 0;           // 0 = no WiFi, 1–3 = signal strength
    int64_t emotion_end_ms_ = 0;  // after expiry the face returns to neutral

    // Drzobot camera previews are mounted 270 degrees relative to LVGL's default
    // orientation. OV2640/OV3660 and GC2145 share the same preview path.
    int preview_rotation_ = 2700;
};
