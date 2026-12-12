#pragma once

#include <string>

#include "display/lcd_display.h"

/**
 * Vzhled obličeje. Nastavuje se z webu (self.drzobot.set_face) a drží v NVS
 * „drzobot_face“, takže změna vzhledu nepotřebuje nový firmware.
 * Výchozí: krémová obrazovka, tušové oči s odlesky, obočí a úsměv.
 */
struct FaceStyle {
    uint32_t screen = 0xEDE4CF;  // obrazovka (papír)
    uint32_t ink = 0x2A2724;     // tuš: oči, obočí, pusa, linky
    uint32_t accent = 0xB4533C;  // tváře, otevřená pusa
    uint32_t frame = 0x5E7D78;   // rámeček kolem obrazovky
    int eye_shape = 0;           // 0 ovál, 1 kolo, 2 hranaté, 3 tečky
    int eye_size = 46;           // výška oka (px)
    int eye_gap = 44;            // vzdálenost středu oka od středu obličeje (px)
    int highlight = 1;           // odlesk v oku
    int brows = 1;               // obočí
    int mouth = 2;               // 0 žádná, 1 čárka, 2 úsměv, 3 vlnka
    int cheeks = 0;              // tváře
    int frame_width = 6;         // 0 = bez rámečku
    int line = 5;                // tloušťka tušové linky

    std::string ToJson() const;
};

/**
 * Displej robota Drzobot: obličej kreslený kódem (oči, obočí, pusa), bez stavové
 * lišty a bez GIF emoji. Systémové zprávy (např. nastavení WiFi) jako popisek dole.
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
    void SetPreviewRotation(int rotation) { preview_rotation_ = rotation; }

    FaceStyle GetFaceStyle();
    // Nastaví vzhled hned; save = zapsat do NVS, aby platil i po restartu
    void SetFaceStyle(const FaceStyle& style, bool save);

   private:
    enum class Mood { kNeutral, kHappy, kLaughing, kSad, kAngry, kTired, kSurprised, kThinking };

    // Hodnota, která se každý snímek plynule blíží cíli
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
    lv_timer_t* face_timer_ = nullptr;

    Smooth eye_h_left_, eye_h_right_, look_x_, look_y_;
    Smooth lid_tired_, lid_angry_, lid_sad_, brow_raise_, mouth_open_;
    Mood mood_ = Mood::kNeutral;
    enum class StatusIcon { kIdle, kListening, kSpeaking, kBusy, kOffline };
    StatusIcon status_icon_ = StatusIcon::kBusy;   // ikona vlevo nahoře
    int64_t hint_end_ms_ = 0;                       // kdy schovat nápovědu „Řekni Hi ESP“
    bool listening_ = false;
    bool speaking_ = false;
    int64_t next_blink_ms_ = 0;
    int64_t blink_end_ms_ = 0;
    int64_t wink_end_ms_ = 0;
    int64_t next_look_ms_ = 0;
    int64_t next_mouth_ms_ = 0;
    int64_t next_wifi_ms_ = 0;
    int wifi_bars_ = 0;           // 0 = bez WiFi, 1–3 = síla signálu
    int64_t emotion_end_ms_ = 0;  // po uplynutí se obličej vrátí do klidu

    // Drzobot camera previews are mounted 270 degrees relative to LVGL's default
    // orientation. OV2640/OV3660 and GC2145 share the same preview path.
    int preview_rotation_ = 2700;
};
