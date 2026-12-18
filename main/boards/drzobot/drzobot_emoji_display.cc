#include "drzobot_emoji_display.h"

#include <vector>

#include <esp_lcd_panel_io.h>
#include <esp_log.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <esp_wifi.h>

#include "robot_language.h"

#include <cmath>
#include <cstring>

#include "assets/lang_config.h"
#include "display/lvgl_display/lvgl_image.h"
#include "display/lvgl_display/lvgl_theme.h"
#include "settings.h"

#define TAG "DrzobotEmojiDisplay"

#define FACE_TICK_MS 30
#define EMOTION_HOLD_MS 8000  // how long an emotion is held before returning to neutral

static int64_t NowMs() { return esp_timer_get_time() / 1000; }

static int RandomRange(int min, int max) {
    return min + static_cast<int>(esp_random() % static_cast<uint32_t>(max - min + 1));
}

// Color saturation: the robot's display renders colors paler than a monitor,
// so they can be boosted (1.0 = no change). Hue stays the same, only the distance from gray changes.
static float g_sytost = 1.0f;

static lv_color_t Hex(uint32_t c) {
    if (g_sytost == 1.0f) return lv_color_hex(c);
    float r = (c >> 16) & 0xFF, g = (c >> 8) & 0xFF, b = c & 0xFF;
    float l = 0.299f * r + 0.587f * g + 0.114f * b;
    auto k = [l](float v) {
        float x = l + (v - l) * g_sytost;
        return (uint32_t)(x < 0 ? 0 : (x > 255 ? 255 : x + 0.5f));
    };
    return lv_color_hex((k(r) << 16) | (k(g) << 8) | k(b));
}

static int Clamp(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

std::string FaceStyle::ToJson() const {
    char buf[400];
    snprintf(buf, sizeof(buf),
             "{\"screen\":%lu,\"ink\":%lu,\"accent\":%lu,\"frame\":%lu,\"eye_shape\":%d,"
             "\"eye_size\":%d,\"eye_gap\":%d,\"highlight\":%d,\"brows\":%d,\"mouth\":%d,"
             "\"cheeks\":%d,\"frame_width\":%d,\"line\":%d,\"teeth\":%d,\"nose\":%d,"
             "\"ears\":%d,\"whiskers\":%d}",
             (unsigned long)screen, (unsigned long)ink, (unsigned long)accent,
             (unsigned long)frame, eye_shape, eye_size, eye_gap, highlight, brows, mouth, cheeks,
             frame_width, line, teeth, nose, ears, whiskers);
    return buf;
}

DrzobotEmojiDisplay::DrzobotEmojiDisplay(esp_lcd_panel_io_handle_t panel_io,
                                         esp_lcd_panel_handle_t panel, int width, int height,
                                         int offset_x, int offset_y, bool mirror_x, bool mirror_y,
                                         bool swap_xy)
    : SpiLcdDisplay(panel_io, panel, width, height, offset_x, offset_y, mirror_x, mirror_y,
                    swap_xy) {}

// ---------- appearance (NVS) ----------

void DrzobotEmojiDisplay::LoadFaceStyle() {
    Settings s("drzobot_face", false);
    FaceStyle d;
    style_.screen = (uint32_t)s.GetInt("scr", d.screen) & 0xFFFFFF;
    style_.ink = (uint32_t)s.GetInt("ink", d.ink) & 0xFFFFFF;
    style_.accent = (uint32_t)s.GetInt("acc", d.accent) & 0xFFFFFF;
    style_.frame = (uint32_t)s.GetInt("frm", d.frame) & 0xFFFFFF;
    style_.eye_shape = Clamp(s.GetInt("eye", d.eye_shape), 0, 3);
    style_.eye_size = Clamp(s.GetInt("esz", d.eye_size), 16, 80);
    style_.eye_gap = Clamp(s.GetInt("egap", d.eye_gap), 24, 80);
    style_.highlight = Clamp(s.GetInt("hil", d.highlight), 0, 1);
    style_.brows = Clamp(s.GetInt("brw", d.brows), 0, 1);
    style_.mouth = Clamp(s.GetInt("mou", d.mouth), 0, 3);
    style_.cheeks = Clamp(s.GetInt("chk", d.cheeks), 0, 1);
    style_.frame_width = Clamp(s.GetInt("fw", d.frame_width), 0, 16);
    style_.line = Clamp(s.GetInt("line", d.line), 2, 10);
    style_.teeth = Clamp(s.GetInt("tth", d.teeth), 0, 3);
    style_.nose = Clamp(s.GetInt("nos", d.nose), 0, 4);
    style_.ears = Clamp(s.GetInt("ear", d.ears), 0, 6);
    style_.whiskers = Clamp(s.GetInt("whs", d.whiskers), 0, 1);
}

FaceStyle DrzobotEmojiDisplay::GetFaceStyle() {
    DisplayLockGuard lock(this);
    return style_;
}

void DrzobotEmojiDisplay::SetFaceStyle(const FaceStyle& in, bool save) {
    FaceStyle st = in;
    st.screen &= 0xFFFFFF;
    st.ink &= 0xFFFFFF;
    st.accent &= 0xFFFFFF;
    st.frame &= 0xFFFFFF;
    st.eye_shape = Clamp(st.eye_shape, 0, 3);
    st.eye_size = Clamp(st.eye_size, 16, 80);
    st.eye_gap = Clamp(st.eye_gap, 24, 80);
    st.highlight = Clamp(st.highlight, 0, 1);
    st.brows = Clamp(st.brows, 0, 1);
    st.mouth = Clamp(st.mouth, 0, 3);
    st.cheeks = Clamp(st.cheeks, 0, 1);
    st.frame_width = Clamp(st.frame_width, 0, 16);
    st.line = Clamp(st.line, 2, 10);
    st.teeth = Clamp(st.teeth, 0, 3);
    st.nose = Clamp(st.nose, 0, 4);
    st.ears = Clamp(st.ears, 0, 6);
    st.whiskers = Clamp(st.whiskers, 0, 1);
    {
        DisplayLockGuard lock(this);
        style_ = st;
        eye_h_left_.Set(st.eye_size);
        eye_h_right_.Set(st.eye_size);
        ApplyFaceColors();
        if (face_obj_ != nullptr) {
            last_frame_sig_ = 0;
            lv_obj_invalidate(face_obj_);
        }
    }
    if (save) {
        Settings s("drzobot_face", true);
        s.SetInt("scr", st.screen);
        s.SetInt("ink", st.ink);
        s.SetInt("acc", st.accent);
        s.SetInt("frm", st.frame);
        s.SetInt("eye", st.eye_shape);
        s.SetInt("esz", st.eye_size);
        s.SetInt("egap", st.eye_gap);
        s.SetInt("hil", st.highlight);
        s.SetInt("brw", st.brows);
        s.SetInt("mou", st.mouth);
        s.SetInt("chk", st.cheeks);
        s.SetInt("fw", st.frame_width);
        s.SetInt("line", st.line);
        s.SetInt("tth", st.teeth);
        s.SetInt("nos", st.nose);
        s.SetInt("ear", st.ears);
        s.SetInt("whs", st.whiskers);
    }
}

// ---------- screen layout ----------

void DrzobotEmojiDisplay::SetupUI() {
    if (setup_ui_called_) {
        ESP_LOGW(TAG, "SetupUI() called multiple times, skipping duplicate call");
        return;
    }
    SpiLcdDisplay::SetupUI();
    LoadColorTuning();
    LoadFaceStyle();

    auto* dark_theme = LvglThemeManager::GetInstance().GetTheme("dark");
    if (dark_theme != nullptr) {
        SetTheme(dark_theme);
    }
    SetHideSubtitle(true);

    DisplayLockGuard lock(this);
    lv_obj_set_size(preview_image_, width_, height_);
    // Original emoji and status bar removed – only the face remains
    lv_obj_add_flag(emoji_box_, LV_OBJ_FLAG_HIDDEN);
    if (top_bar_ != nullptr) lv_obj_add_flag(top_bar_, LV_OBJ_FLAG_HIDDEN);
    if (status_bar_ != nullptr) lv_obj_add_flag(status_bar_, LV_OBJ_FLAG_HIDDEN);
    CreateFace();
    ApplyFaceColors();
}

void DrzobotEmojiDisplay::CreateFace() {
    face_obj_ = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(face_obj_);
    lv_obj_set_size(face_obj_, width_, height_);
    lv_obj_align(face_obj_, LV_ALIGN_CENTER, 0, 0);
    lv_obj_remove_flag(face_obj_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(face_obj_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(face_obj_, OnDrawFace, LV_EVENT_DRAW_MAIN, this);

    // Caption at the bottom only for system messages (e.g. how to set up WiFi)
    caption_ = lv_label_create(lv_screen_active());
    lv_obj_set_width(caption_, width_ - 48);
    lv_label_set_long_mode(caption_, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(caption_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(caption_, LV_ALIGN_BOTTOM_MID, 0, -22);
    lv_obj_add_flag(caption_, LV_OBJ_FLAG_HIDDEN);

    eye_h_left_.Set(style_.eye_size);
    eye_h_right_.Set(style_.eye_size);
    int64_t now = NowMs();
    next_blink_ms_ = now + RandomRange(1500, 4000);
    next_look_ms_ = now + RandomRange(1000, 3000);
    face_timer_ = lv_timer_create(OnTimer, FACE_TICK_MS, this);
}

void DrzobotEmojiDisplay::ApplyFaceColors() {
    // Caller holds the display lock
    lv_color_t screen = Hex(style_.screen);
    lv_obj_set_style_bg_color(lv_screen_active(), screen, 0);
    lv_obj_set_style_bg_opa(lv_screen_active(), LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(lv_screen_active(), Hex(style_.ink), 0);
    if (container_ != nullptr) {
        lv_obj_set_style_bg_image_src(container_, nullptr, 0);
        lv_obj_set_style_bg_color(container_, screen, 0);
    }
    if (content_ != nullptr) {
        lv_obj_set_style_bg_color(content_, screen, 0);
    }
    if (caption_ != nullptr) {
        lv_obj_set_style_text_color(caption_, Hex(style_.ink), 0);
    }
}

// ---------- QR code ----------
// White panel with a black QR in the middle and the network name below. Black on white
// with a quiet zone is what phone cameras read best; the panel keeps 22 px from the edge,
// because the display may be partly covered by the plastic case.
//
// The encoder is qrcodegen (Nayuki), already linked through esp_emote_gfx; LVGL's own copy
// (CONFIG_LV_USE_QRCODE) cannot be enabled, it would define the same symbols twice. The
// header is private to that component, so the three functions used are declared here.
extern "C" {
bool qrcodegen_encodeText(const char* text, uint8_t tempBuffer[], uint8_t qrcode[], int ecl,
                          int minVersion, int maxVersion, int mask, bool boostEcl);
int qrcodegen_getSize(const uint8_t qrcode[]);
bool qrcodegen_getModule(const uint8_t qrcode[], int x, int y);
}
static constexpr int QR_MAX_VERSION = 10;   // 57×57 modules, ~170 bytes – enough for an address
static constexpr size_t QR_BUFFER_LEN = ((QR_MAX_VERSION * 4 + 17) * (QR_MAX_VERSION * 4 + 17) + 7) / 8 + 1;
bool DrzobotEmojiDisplay::ShowQrCode(const std::string& text, const std::string& caption,
                                     int duration_ms) {
    if (text.empty()) {
        HideQrCode();
        return true;
    }
    // Encode outside the display lock (a few ms of CPU)
    std::vector<uint8_t> temp(QR_BUFFER_LEN), qr(QR_BUFFER_LEN);
    if (!qrcodegen_encodeText(text.c_str(), temp.data(), qr.data(), 1 /* MEDIUM */, 1, QR_MAX_VERSION,
                              -1 /* AUTO mask */, true)) {
        ESP_LOGW(TAG, "QR code too long (%u bytes)", (unsigned)text.size());
        return false;
    }

    DisplayLockGuard lock(this);
    const int32_t panel = LV_MIN(width_, height_) - 44;
    if (qr_panel_ == nullptr) {
        qr_panel_ = lv_obj_create(lv_screen_active());
        lv_obj_remove_style_all(qr_panel_);
        lv_obj_set_size(qr_panel_, panel, panel);
        lv_obj_center(qr_panel_);
        lv_obj_set_style_bg_color(qr_panel_, lv_color_white(), 0);
        lv_obj_set_style_bg_opa(qr_panel_, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(qr_panel_, 14, 0);
        lv_obj_remove_flag(qr_panel_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(qr_panel_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(qr_panel_, OnDrawQr, LV_EVENT_DRAW_MAIN_END, this);

        qr_caption_ = lv_label_create(qr_panel_);
        lv_obj_set_width(qr_caption_, panel - 16);
        lv_label_set_long_mode(qr_caption_, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(qr_caption_, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(qr_caption_, lv_color_black(), 0);
        lv_obj_align(qr_caption_, LV_ALIGN_BOTTOM_MID, 0, -6);
    }
    qr_data_ = std::move(qr);
    qr_has_caption_ = !caption.empty();
    lv_label_set_text(qr_caption_, caption.c_str());
    if (qr_has_caption_) {
        lv_obj_remove_flag(qr_caption_, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(qr_caption_, LV_OBJ_FLAG_HIDDEN);
    }
    if (caption_ != nullptr) {
        lv_obj_add_flag(caption_, LV_OBJ_FLAG_HIDDEN);   // the long text would sit under the QR
    }
    lv_obj_remove_flag(qr_panel_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(qr_panel_);
    lv_obj_invalidate(qr_panel_);
    qr_end_ms_ = duration_ms > 0 ? NowMs() + duration_ms : 0;
    return true;
}

void DrzobotEmojiDisplay::OnDrawQr(lv_event_t* e) {
    auto* self = static_cast<DrzobotEmojiDisplay*>(lv_event_get_user_data(e));
    self->DrawQr(lv_event_get_layer(e));
}

// Black modules on the white panel, whole pixels per module (sharp for the camera),
// one rectangle per horizontal run of black modules.
void DrzobotEmojiDisplay::DrawQr(lv_layer_t* layer) {
    if (qr_data_.empty()) return;
    int n = qrcodegen_getSize(qr_data_.data());
    if (n <= 0) return;
    lv_area_t c;
    lv_obj_get_coords(qr_panel_, &c);
    int32_t w = c.x2 - c.x1 + 1;
    int32_t area = w - 16 - (qr_has_caption_ ? 26 : 0);   // room for the QR inside the panel
    int32_t m = LV_MAX(1, area / n);                       // pixels per module
    int32_t size = m * n;
    int32_t x0 = c.x1 + (w - size) / 2;
    int32_t y0 = c.y1 + (qr_has_caption_ ? 8 : (w - size) / 2);
    for (int y = 0; y < n; y++) {
        int x = 0;
        while (x < n) {
            if (!qrcodegen_getModule(qr_data_.data(), x, y)) { x++; continue; }
            int start = x;
            while (x < n && qrcodegen_getModule(qr_data_.data(), x, y)) x++;
            Rect(layer, x0 + start * m, y0 + y * m, x0 + x * m - 1, y0 + (y + 1) * m - 1, 0, 0x000000);
        }
    }
}

void DrzobotEmojiDisplay::HideQrCode() {
    DisplayLockGuard lock(this);
    HideQrLocked();
}

void DrzobotEmojiDisplay::HideQrLocked() {
    qr_end_ms_ = 0;
    qr_data_.clear();
    if (qr_panel_ != nullptr) {
        lv_obj_add_flag(qr_panel_, LV_OBJ_FLAG_HIDDEN);
    }
}

void DrzobotEmojiDisplay::SetTheme(Theme* theme) {
    SpiLcdDisplay::SetTheme(theme);
    DisplayLockGuard lock(this);
    ApplyFaceColors();
}

void DrzobotEmojiDisplay::SetChatMessage(const char* role, const char* content) {
    // Speech is not displayed, only system messages (WiFi setup, errors) below the face
    if (role == nullptr || strcmp(role, "system") != 0) {
        return;
    }
    DisplayLockGuard lock(this);
    if (caption_ == nullptr) {
        return;
    }
    if (content == nullptr || content[0] == '\0') {
        lv_obj_add_flag(caption_, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_label_set_text(caption_, content);
    lv_obj_remove_flag(caption_, LV_OBJ_FLAG_HIDDEN);
    hint_end_ms_ = 0;   // system message takes priority and the hint won't hide it
}

void DrzobotEmojiDisplay::SetStatus(const char* status) {
    if (status == nullptr) {
        return;
    }
    DisplayLockGuard lock(this);
    // There is no status bar – status is shown by the icon top-left and the face
    listening_ = strcmp(status, Lang::Strings::LISTENING) == 0;
    speaking_ = strcmp(status, Lang::Strings::SPEAKING) == 0;
    bool klid = strcmp(status, Lang::Strings::STANDBY) == 0;
    StatusIcon novy = listening_ ? StatusIcon::kListening
                    : speaking_ ? StatusIcon::kSpeaking
                    : klid ? StatusIcon::kIdle
                    : strcmp(status, Lang::Strings::ERROR) == 0 ? StatusIcon::kOffline
                    : StatusIcon::kBusy;
    if (novy == status_icon_) {
        return;
    }
    status_icon_ = novy;
    if (caption_ == nullptr) {
        return;
    }
    if (klid) {
        // when idle, hint how to address the robot; hint disappears after 10 s.
        // Wording follows the runtime conversation language (from web UI),
        // falling back to the build-locale string.
        lv_label_set_text(caption_, RobotLanguage::Instance().WakeHint());
        lv_obj_remove_flag(caption_, LV_OBJ_FLAG_HIDDEN);
        hint_end_ms_ = NowMs() + 10000;
    } else if (hint_end_ms_ != 0) {
        lv_obj_add_flag(caption_, LV_OBJ_FLAG_HIDDEN);
        hint_end_ms_ = 0;
    }
}

void DrzobotEmojiDisplay::RefreshIdleLabel() {
    DisplayLockGuard lock(this);
    if (caption_ == nullptr || status_icon_ != StatusIcon::kIdle) {
        return;
    }
    bool hint_was_visible = hint_end_ms_ != 0 && NowMs() < hint_end_ms_;
    lv_label_set_text(caption_, RobotLanguage::Instance().WakeHint());
    lv_obj_remove_flag(caption_, LV_OBJ_FLAG_HIDDEN);
    if (!hint_was_visible) {
        hint_end_ms_ = NowMs() + 10000;
    }
}

// ---------- expressions ----------

bool DrzobotEmojiDisplay::SetEmotion(const char* emotion) {
    if (emotion == nullptr) {
        return false;
    }
    DisplayLockGuard lock(this);
    auto is = [emotion](const char* e) { return strcmp(emotion, e) == 0; };

    Mood mood = Mood::kNeutral;
    if (is("happy") || is("loving") || is("kissy") || is("delicious") || is("relaxed") ||
        is("cool") || is("confident")) {
        mood = Mood::kHappy;
    } else if (is("laughing") || is("funny") || is("silly")) {
        mood = Mood::kLaughing;
    } else if (is("angry")) {
        mood = Mood::kAngry;
    } else if (is("sad") || is("crying")) {
        mood = Mood::kSad;
    } else if (is("sleepy") || is("embarrassed")) {
        mood = Mood::kTired;
    } else if (is("surprised") || is("shocked")) {
        mood = Mood::kSurprised;
    } else if (is("thinking") || is("confused")) {
        mood = Mood::kThinking;
    } else if (is("winking")) {
        wink_end_ms_ = NowMs() + 700;
    }
    mood_ = mood;
    emotion_end_ms_ = mood == Mood::kNeutral ? 0 : NowMs() + EMOTION_HOLD_MS;
    return true;
}

void DrzobotEmojiDisplay::OnTimer(lv_timer_t* timer) {
    static_cast<DrzobotEmojiDisplay*>(lv_timer_get_user_data(timer))->Tick();
}

float DrzobotEmojiDisplay::EyeWidth() const {
    float s = style_.eye_size;
    switch (style_.eye_shape) {
        case 1: return s;          // circle
        case 2: return s * 0.85f;  // square-ish
        case 3: return s * 0.5f;   // dots (height also halved)
        default: return s * 0.62f; // oval
    }
}

void DrzobotEmojiDisplay::Tick() {
    // Runs in the LVGL task with the display lock held
    int64_t now = NowMs();
    if (now >= next_wifi_ms_) {
        next_wifi_ms_ = now + 1000;
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK) {
            wifi_bars_ = 0;
        } else {
            wifi_bars_ = ap.rssi > -60 ? 3 : (ap.rssi > -72 ? 2 : 1);
        }
    }
    if (emotion_end_ms_ != 0 && now >= emotion_end_ms_) {
        mood_ = Mood::kNeutral;
        emotion_end_ms_ = 0;
    }

    float h = style_.eye_shape == 3 ? style_.eye_size * 0.5f : style_.eye_size;
    if (listening_) h *= 1.12f;
    if (mood_ == Mood::kSurprised) h *= 1.2f;
    eye_h_left_.target = mood_ == Mood::kThinking ? h * 0.72f : h;
    eye_h_right_.target = h;

    // Blinking and winking
    if (now >= next_blink_ms_) {
        blink_end_ms_ = now + 120;
        next_blink_ms_ = now + RandomRange(2200, 6000);
    }
    if (now < blink_end_ms_) {
        eye_h_left_.target = 2;
        eye_h_right_.target = 2;
    }
    if (now < wink_end_ms_) {
        eye_h_right_.target = 2;
    }

    // Gaze: looks around when idle, looks forward when listening
    if (listening_ || speaking_) {
        look_x_.target = 0;
        look_y_.target = 0;
    } else if (mood_ == Mood::kThinking) {
        look_x_.target = 14;
        look_y_.target = -10;
    } else if (now >= next_look_ms_) {
        look_x_.target = RandomRange(-16, 16);
        look_y_.target = RandomRange(-9, 9);
        next_look_ms_ = now + RandomRange(1500, 4500);
    }

    lid_tired_.target = mood_ == Mood::kTired ? h * 0.5f : 0;
    lid_angry_.target = mood_ == Mood::kAngry ? h * 0.4f : 0;
    lid_sad_.target = mood_ == Mood::kSad ? h * 0.38f : 0;
    brow_raise_.target = (mood_ == Mood::kSurprised || listening_) ? 7 : 0;

    // Mouth opens and closes while speaking
    if (speaking_) {
        if (now >= next_mouth_ms_) {
            mouth_open_.target = RandomRange(2, 13);
            next_mouth_ms_ = now + RandomRange(70, 140);
        }
    } else {
        mouth_open_.target = 0;
    }

    eye_h_left_.Step(0.5f);
    eye_h_right_.Step(0.5f);
    look_x_.Step(0.2f);
    look_y_.Step(0.2f);
    lid_tired_.Step(0.3f);
    lid_angry_.Step(0.3f);
    lid_sad_.Step(0.3f);
    brow_raise_.Step(0.3f);
    mouth_open_.Step(0.5f);

    if (qr_end_ms_ != 0 && now >= qr_end_ms_) {
        HideQrLocked();
    }

    if (hint_end_ms_ != 0 && now >= hint_end_ms_ && caption_ != nullptr) {
        lv_obj_add_flag(caption_, LV_OBJ_FLAG_HIDDEN);
        hint_end_ms_ = 0;
    }

    // Redraw only when the picture actually changes. Invalidating the whole face every tick
    // sent the full 240x240 frame over SPI ~33x per second in 20-line strips, which showed
    // as constant flicker/tearing even when the face was still.
    if (face_obj_ != nullptr && !lv_obj_has_flag(face_obj_, LV_OBJ_FLAG_HIDDEN)) {
        const float hodnoty[] = {eye_h_left_.current, eye_h_right_.current, look_x_.current,
                                 look_y_.current,     lid_tired_.current,   lid_angry_.current,
                                 lid_sad_.current,    brow_raise_.current,  mouth_open_.current};
        uint32_t sig = 2166136261u;
        auto mix = [&sig](int32_t v) { sig = (sig ^ (uint32_t)v) * 16777619u; };
        for (float v : hodnoty) mix((int32_t)lroundf(v * 2.0f));  // half-pixel steps
        mix((int32_t)mood_);
        mix(wifi_bars_);
        mix(listening_ ? 1 : 0);
        mix(speaking_ ? 1 : 0);
        if (sig != last_frame_sig_) {
            last_frame_sig_ = sig;
            lv_obj_invalidate(face_obj_);
        } else if (status_icon_ == StatusIcon::kIdle || status_icon_ == StatusIcon::kListening ||
                   status_icon_ == StatusIcon::kSpeaking || status_icon_ == StatusIcon::kBusy) {
            // Animated status icon (top left, see DrawIcons): redraw just its small area.
            lv_area_t c;
            lv_obj_get_coords(face_obj_, &c);
            int32_t fw = style_.frame_width;
            lv_area_t a = {c.x1 + fw, c.y1 + fw, c.x1 + fw + 56, c.y1 + fw + 56};
            lv_obj_invalidate_area(face_obj_, &a);
        }
    }
}

// ---------- drawing ----------

void DrzobotEmojiDisplay::Line(lv_layer_t* layer, int32_t x1, int32_t y1, int32_t x2, int32_t y2,
                               uint32_t color, int32_t width) {
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.color = Hex(color);
    d.width = width;
    d.round_start = 1;
    d.round_end = 1;
    d.p1 = {(lv_value_precise_t)x1, (lv_value_precise_t)y1};
    d.p2 = {(lv_value_precise_t)x2, (lv_value_precise_t)y2};
    lv_draw_line(layer, &d);
}

void DrzobotEmojiDisplay::Arc(lv_layer_t* layer, int32_t x, int32_t y, int32_t r, int32_t a1,
                              int32_t a2, uint32_t color, int32_t width, lv_opa_t opa) {
    lv_draw_arc_dsc_t d;
    lv_draw_arc_dsc_init(&d);
    d.color = Hex(color);
    d.opa = opa;
    d.width = width;
    d.center = {x, y};
    d.radius = r;
    d.start_angle = a1;
    d.end_angle = a2;
    d.rounded = 1;
    lv_draw_arc(layer, &d);
}

void DrzobotEmojiDisplay::Rect(lv_layer_t* layer, int32_t x1, int32_t y1, int32_t x2, int32_t y2,
                               int32_t radius, uint32_t color, lv_opa_t opa) {
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = Hex(color);
    d.bg_opa = opa;
    d.radius = radius;
    lv_area_t a = {x1, y1, x2, y2};
    lv_draw_rect(layer, &d, &a);
}

// ---------- animal features and teeth (style_.ears / nose / whiskers / teeth) ----------

static void Trojuhelnik(lv_layer_t* layer, int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t x2,
                        int32_t y2, uint32_t color) {
    lv_draw_triangle_dsc_t t;
    lv_draw_triangle_dsc_init(&t);
    t.color = Hex(color);
    t.opa = LV_OPA_COVER;
    t.p[0] = {(lv_value_precise_t)x0, (lv_value_precise_t)y0};
    t.p[1] = {(lv_value_precise_t)x1, (lv_value_precise_t)y1};
    t.p[2] = {(lv_value_precise_t)x2, (lv_value_precise_t)y2};
    lv_draw_triangle(layer, &t);
}

void DrzobotEmojiDisplay::DrawAnimal(lv_layer_t* layer, int32_t cx, int32_t cy, int32_t ey, int32_t my) {
    const uint32_t ink = style_.ink, acc = style_.accent, scr = style_.screen;
    const int32_t ln = LV_MAX(style_.line - 1, 2);
    // Ears sit in the band between the screen top and the eyebrows; the top corners
    // belong to the status and WiFi icons, so ears stay above the eyes.
    const int32_t band_top = cy - 120 + style_.frame_width + 6;
    const int32_t band_bot = LV_MAX(ey - style_.eye_size / 2 - 20, band_top + 18);
    const int32_t ear_h = LV_MIN(band_bot - band_top, 32);
    const int32_t inner_edge = 120 - style_.frame_width - 12;  // half width usable for floppy ears

    for (int side = -1; side <= 1; side += 2) {
        int32_t ex = cx + side * (style_.eye_gap + 6);
        int32_t by = band_bot, ty = band_bot - ear_h;
        switch (style_.ears) {
            case 1:  // cat: pointy ear with a pink inside
                Trojuhelnik(layer, ex - 15, by, ex + 15, by, ex + side * 4, ty, ink);
                Trojuhelnik(layer, ex - 8, by - 3, ex + 8, by - 3, ex + side * 3, ty + 10, acc);
                break;
            case 2:  // pig: small ear tilted outward
                Trojuhelnik(layer, ex - 16 * side, by, ex + 12 * side, by, ex + 14 * side, by - 28, ink);
                Trojuhelnik(layer, ex - 9 * side, by - 4, ex + 7 * side, by - 4, ex + 10 * side, by - 20, acc);
                break;
            case 3:  // bear: round ear
                Rect(layer, ex - 16, by - 30, ex + 16, by + 2, LV_RADIUS_CIRCLE, ink);
                Rect(layer, ex - 10, by - 24, ex + 10, by - 4, LV_RADIUS_CIRCLE, acc);
                break;
            case 4: {  // bunny: tall ear, may reach the screen top
                int32_t top = band_top;
                Rect(layer, ex - 9, top, ex + 9, by + 4, LV_RADIUS_CIRCLE, ink);
                Rect(layer, ex - 5, top + 5, ex + 5, by - 2, LV_RADIUS_CIRCLE, acc);
                break;
            }
            case 5: {  // dog: floppy ear hanging beside the eye
                int32_t off = LV_MIN(style_.eye_gap + (int32_t)EyeWidth() / 2 + 16, inner_edge);
                int32_t fx = cx + side * off;
                Rect(layer, fx - 10, ey - 32, fx + 10, ey + 26, LV_RADIUS_CIRCLE, ink);
                break;
            }
            case 6:  // owl: feather tuft
                Line(layer, ex - side * 2, by, ex + side * 12, by - 24, ink, ln + 2);
                Line(layer, ex - side * 10, by, ex + side * 4, by - 20, ink, ln + 2);
                break;
            default:
                break;
        }
    }

    const int32_t ny = (ey + my) / 2 + 4;
    switch (style_.nose) {
        case 1:  // pig snout
            Rect(layer, cx - 19, ny - 13, cx + 19, ny + 13, LV_RADIUS_CIRCLE, ink);
            Rect(layer, cx - 16, ny - 10, cx + 16, ny + 10, LV_RADIUS_CIRCLE, acc);
            Rect(layer, cx - 9, ny - 4, cx - 3, ny + 5, LV_RADIUS_CIRCLE, ink);
            Rect(layer, cx + 3, ny - 4, cx + 9, ny + 5, LV_RADIUS_CIRCLE, ink);
            break;
        case 2:  // small triangle nose (cat, bunny)
            Trojuhelnik(layer, cx - 8, ny - 5, cx + 8, ny - 5, cx, ny + 6, ink);
            Trojuhelnik(layer, cx - 5, ny - 3, cx + 5, ny - 3, cx, ny + 3, acc);
            break;
        case 3:  // big dog/bear nose with a highlight
            Rect(layer, cx - 12, ny - 8, cx + 12, ny + 8, LV_RADIUS_CIRCLE, ink);
            Rect(layer, cx - 6, ny - 5, cx - 1, ny - 1, LV_RADIUS_CIRCLE, scr);
            break;
        case 4:  // owl beak
            Trojuhelnik(layer, cx - 8, ny - 8, cx + 8, ny - 8, cx, ny + 8, ink);
            break;
        default:
            break;
    }

    if (style_.whiskers) {
        for (int side = -1; side <= 1; side += 2) {
            int32_t sx = cx + side * 16;
            for (int f = -1; f <= 1; f++) {
                Line(layer, sx, ny + 2 + f * 3, sx + side * 28, ny + 2 + f * 8, ink, 2);
            }
        }
    }
}

// Teeth hang from the upper lip at height `lip`.
void DrzobotEmojiDisplay::DrawTeeth(lv_layer_t* layer, int32_t mx, int32_t lip) {
    const uint32_t ink = style_.ink, scr = style_.screen;
    auto fang = [&](int32_t fx) {
        Trojuhelnik(layer, fx - 6, lip - 1, fx + 6, lip - 1, fx, lip + 12, ink);
        Trojuhelnik(layer, fx - 3, lip + 1, fx + 3, lip + 1, fx, lip + 8, scr);
    };
    switch (style_.teeth) {
        case 1: fang(mx + 9); break;
        case 2: fang(mx - 9); fang(mx + 9); break;
        case 3:  // two big front teeth
            Rect(layer, mx - 9, lip - 1, mx + 9, lip + 12, 3, ink);
            Rect(layer, mx - 7, lip + 1, mx - 1, lip + 10, 2, scr);
            Rect(layer, mx + 1, lip + 1, mx + 7, lip + 10, 2, scr);
            break;
        default:
            break;
    }
}

// Small ink icons in the top corners: left – microphone (listening) / speaker
// (speaking), right – WiFi – solid with signal strength, or pale crossed out when disconnected.
// Line with transparency (Line() draws only fully opaque)
static void LineOpa(lv_layer_t* layer, int32_t x1, int32_t y1, int32_t x2, int32_t y2, uint32_t color,
                    int32_t width, lv_opa_t opa) {
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.p1 = {(lv_value_precise_t)x1, (lv_value_precise_t)y1};
    d.p2 = {(lv_value_precise_t)x2, (lv_value_precise_t)y2};
    d.color = Hex(color);
    d.width = width;
    d.opa = opa;
    d.round_start = 1;
    d.round_end = 1;
    lv_draw_line(layer, &d);
}

static void PismenoZ(lv_layer_t* layer, int32_t x, int32_t y, int32_t s, uint32_t color, int32_t w,
                     lv_opa_t opa) {
    LineOpa(layer, x, y, x + s, y, color, w, opa);
    LineOpa(layer, x + s, y, x, y + s, color, w, opa);
    LineOpa(layer, x, y + s, x + s, y + s, color, w, opa);
}

// a·p % + b·(100 − p) % per RGB component
static uint32_t Smichej(uint32_t a, uint32_t b, int p) {
    uint32_t r = 0;
    for (int sh = 0; sh <= 16; sh += 8) {
        uint32_t ca = (a >> sh) & 0xFF, cb = (b >> sh) & 0xFF;
        r |= ((ca * p + cb * (100 - p)) / 100) << sh;
    }
    return r;
}

static lv_opa_t Opa(float f) {
    if (f < 0) f = 0;
    if (f > 1) f = 1;
    return (lv_opa_t)(255 * f);
}

// Icons in the top corners: left – robot status (always visible), right – WiFi
void DrzobotEmojiDisplay::DrawIcons(lv_layer_t* layer, int32_t x1, int32_t y1, int32_t x2) {
    const uint32_t ink = style_.ink;
    const uint32_t acc = style_.accent;
    const float t = (float)NowMs();
    const float pi2 = 6.2831853f;

    // ---- WiFi ----
    int32_t wx = x2 - 26, wy = y1 + 33;
    Rect(layer, wx - 3, wy - 3, wx + 3, wy + 3, LV_RADIUS_CIRCLE, ink, wifi_bars_ > 0 ? LV_OPA_COVER : LV_OPA_40);
    for (int i = 1; i <= 3; i++) {
        Arc(layer, wx, wy, 5 + 6 * i, 225, 315, ink, 3, (wifi_bars_ > 0 && i <= wifi_bars_) ? LV_OPA_COVER : LV_OPA_30);
    }
    if (wifi_bars_ == 0) {
        Line(layer, wx - 13, wy - 20, wx + 11, wy + 1, acc, 3);
    }

    // ---- status ----
    int32_t sx = x1 + 26, sy = y1 + 26;
    switch (status_icon_) {
    case StatusIcon::kIdle: {
        // "zzz" – waiting to be addressed; gently floating
        int32_t dy = (int32_t)lroundf(2.0f * sinf(t / 600.0f));
        PismenoZ(layer, sx - 11, sy - 1 + dy, 10, ink, 3, Opa(0.55f));
        PismenoZ(layer, sx + 1, sy - 8 + dy, 7, ink, 2, Opa(0.55f));
        PismenoZ(layer, sx + 9, sy - 13 + dy, 5, ink, 2, Opa(0.55f));
        break;
    }
    case StatusIcon::kListening: {
        // microphone in accent color + pulsing ring: speak now
        Arc(layer, sx, sy, 19, 0, 360, acc, 2, Opa(0.15f + 0.35f * (0.5f + 0.5f * sinf(t * pi2 / 1200.0f))));
        Rect(layer, sx - 5, sy - 13, sx + 5, sy + 5, LV_RADIUS_CIRCLE, acc);
        Arc(layer, sx, sy - 2, 11, 0, 180, acc, 3);
        Line(layer, sx, sy + 9, sx, sy + 14, acc, 3);
        Line(layer, sx - 6, sy + 14, sx + 6, sy + 14, acc, 3);
        break;
    }
    case StatusIcon::kSpeaking: {
        Rect(layer, sx - 12, sy - 5, sx - 6, sy + 5, 1, ink);
        lv_draw_triangle_dsc_t tr;
        lv_draw_triangle_dsc_init(&tr);
        tr.color = Hex(ink);
        tr.opa = LV_OPA_COVER;
        tr.p[0] = {(lv_value_precise_t)(sx - 7), (lv_value_precise_t)sy};
        tr.p[1] = {(lv_value_precise_t)(sx + 3), (lv_value_precise_t)(sy - 12)};
        tr.p[2] = {(lv_value_precise_t)(sx + 3), (lv_value_precise_t)(sy + 12)};
        lv_draw_triangle(layer, &tr);
        Arc(layer, sx + 3, sy, 8, 315, 45, ink, 3);
        Arc(layer, sx + 3, sy, 14, 315, 45, ink, 3, (((int64_t)t / 300) % 2) ? LV_OPA_40 : LV_OPA_COVER);
        break;
    }
    case StatusIcon::kBusy: {
        for (int i = 0; i < 3; i++) {
            float v = sinf(t * pi2 / 900.0f - i * 0.9f);
            int32_t dx = sx - 8 + 8 * i;
            Rect(layer, dx - 3, sy - 3, dx + 3, sy + 3, LV_RADIUS_CIRCLE, ink, Opa(0.3f + 0.7f * (v > 0 ? v : 0)));
        }
        break;
    }
    case StatusIcon::kOffline: {
        // cloud in a blended color (transparent shapes would darken where they overlap)
        uint32_t m = Smichej(ink, style_.screen, 45);
        Rect(layer, sx - 11, sy - 5, sx + 1, sy + 7, LV_RADIUS_CIRCLE, m);
        Rect(layer, sx - 5, sy - 10, sx + 11, sy + 6, LV_RADIUS_CIRCLE, m);
        Rect(layer, sx - 11, sy + 1, sx + 11, sy + 7, 3, m);
        Line(layer, sx - 12, sy - 10, sx + 12, sy + 10, acc, 3);
        break;
    }
    }
}

void DrzobotEmojiDisplay::OnDrawFace(lv_event_t* e) {
    auto* self = static_cast<DrzobotEmojiDisplay*>(lv_event_get_user_data(e));
    self->DrawFace(lv_event_get_layer(e));
}

void DrzobotEmojiDisplay::DrawFace(lv_layer_t* layer) {
    lv_area_t c;
    lv_obj_get_coords(face_obj_, &c);
    int32_t cx = (c.x1 + c.x2) / 2;
    int32_t cy = (c.y1 + c.y2) / 2;

    // Frame: filled to the display edges, inside a rounded screen with an ink outline
    int32_t fw = style_.frame_width;
    if (fw > 0) {
        Rect(layer, c.x1, c.y1, c.x2, c.y2, 0, style_.frame);
        Rect(layer, c.x1 + fw, c.y1 + fw, c.x2 - fw, c.y2 - fw, 26, style_.screen);
        lv_draw_rect_dsc_t f;
        lv_draw_rect_dsc_init(&f);
        f.bg_opa = LV_OPA_TRANSP;
        f.border_color = Hex(style_.ink);
        f.border_width = 2;
        f.border_opa = LV_OPA_COVER;
        f.radius = 26;
        lv_area_t b = {c.x1 + fw, c.y1 + fw, c.x2 - fw, c.y2 - fw};
        lv_draw_rect(layer, &f, &b);
    }
    DrawIcons(layer, c.x1 + fw, c.y1 + fw, c.x2 - fw);

    int32_t bounce = mood_ == Mood::kLaughing ? (int32_t)(3 * sinf(NowMs() / 70.0f)) : 0;
    int32_t ex_off = (int32_t)look_x_.current;
    int32_t ey = cy - 14 + (int32_t)look_y_.current + bounce;
    int32_t my = cy + 40 + (int32_t)look_y_.current / 3 + bounce;
    DrawAnimal(layer, cx + ex_off / 2, cy, ey, my);
    for (int side = 0; side < 2; side++) {
        bool left = side == 0;
        int32_t ex = cx + (left ? -style_.eye_gap : style_.eye_gap) + ex_off;
        DrawEye(layer, left, ex, ey);
        if (style_.brows) {
            DrawBrow(layer, left, ex, ey);
        }
    }
    DrawMouth(layer, cx + ex_off / 3, my);
}

void DrzobotEmojiDisplay::DrawEye(lv_layer_t* layer, bool left, int32_t ex, int32_t ey) {
    int32_t w = (int32_t)EyeWidth();
    if (listening_) w = w * 112 / 100;
    int32_t h = (int32_t)(left ? eye_h_left_.current : eye_h_right_.current);
    uint32_t ink = style_.ink;

    // Happy and laughing: eyes closed in an arc
    if (mood_ == Mood::kHappy || mood_ == Mood::kLaughing) {
        int32_t r = w / 2 + 4;
        Arc(layer, ex, ey + r / 2, r, 205, 335, ink, style_.line + 1);
        if (style_.cheeks) {
            Rect(layer, ex - 9, ey + r + 4, ex + 9, ey + r + 11, 4, style_.accent, LV_OPA_70);
        }
        return;
    }

    if (h < 4) {  // blink: just a line
        Line(layer, ex - w / 2, ey, ex + w / 2, ey, ink, style_.line);
        return;
    }

    int32_t radius = style_.eye_shape == 2 ? w / 4 : LV_RADIUS_CIRCLE;
    int32_t x1 = ex - w / 2, y1 = ey - h / 2, x2 = x1 + w - 1, y2 = y1 + h - 1;
    Rect(layer, x1, y1, x2, y2, radius, ink);

    // Highlight – a light dot at the top outer side
    if (style_.highlight && h > w / 2 && w >= 10) {
        int32_t r = LV_MAX(2, w / 6);
        int32_t hx = ex + (left ? -w / 6 : w / 6) + w / 10;
        int32_t hy = y1 + h / 4;
        Rect(layer, hx - r, hy - r, hx + r, hy + r, LV_RADIUS_CIRCLE, style_.screen);
    }

    // Eyelids in screen color + ink line along the edge (tired, sad, angry)
    int32_t tired = (int32_t)lid_tired_.current;
    if (tired > 1) {
        Rect(layer, x1 - 3, y1 - 3, x2 + 3, y1 + tired, 0, style_.screen);
        Line(layer, x1 - 2, y1 + tired, x2 + 2, y1 + tired, ink, style_.line - 1);
    }
    int32_t sad = (int32_t)lid_sad_.current;
    int32_t angry = (int32_t)lid_angry_.current;
    if (sad > 1 || angry > 1) {
        // sadness: outer corner drops, anger: inner corner drops
        bool outer = sad > angry;
        int32_t depth = outer ? sad : angry;
        bool drop_left = left == outer;
        lv_draw_triangle_dsc_t t;
        lv_draw_triangle_dsc_init(&t);
        t.color = Hex(style_.screen);
        t.opa = LV_OPA_COVER;
        t.p[0] = {(lv_value_precise_t)(x1 - 4), (lv_value_precise_t)(y1 - 4)};
        t.p[1] = {(lv_value_precise_t)(x2 + 4), (lv_value_precise_t)(y1 - 4)};
        t.p[2] = drop_left ? lv_point_precise_t{(lv_value_precise_t)(x1 - 4), (lv_value_precise_t)(y1 + depth)}
                           : lv_point_precise_t{(lv_value_precise_t)(x2 + 4), (lv_value_precise_t)(y1 + depth)};
        lv_draw_triangle(layer, &t);
        Line(layer, x1 - 2, drop_left ? y1 + depth : y1 - 2, x2 + 2, drop_left ? y1 - 2 : y1 + depth,
             ink, style_.line - 1);
    }

    if (style_.cheeks) {
        Rect(layer, ex - 9, y2 + 8, ex + 9, y2 + 15, 4, style_.accent, LV_OPA_70);
    }
}

void DrzobotEmojiDisplay::DrawBrow(lv_layer_t* layer, bool left, int32_t ex, int32_t ey) {
    int32_t w = (int32_t)EyeWidth();
    int32_t half = LV_MAX(9, w * 6 / 10);
    float eye_h = style_.eye_shape == 3 ? style_.eye_size * 0.5f : style_.eye_size;
    int32_t y = ey - (int32_t)(eye_h / 2) - 12 - (int32_t)brow_raise_.current;
    // inner end (closer to center) and outer end
    int32_t inner_dy = 0, outer_dy = 0;
    switch (mood_) {
        case Mood::kAngry: inner_dy = 9; outer_dy = -3; break;
        case Mood::kSad: inner_dy = -7; outer_dy = 3; break;
        case Mood::kTired: inner_dy = 2; outer_dy = 4; break;
        case Mood::kThinking: if (left) { inner_dy = -3; outer_dy = -6; } break;
        case Mood::kHappy:
        case Mood::kLaughing: inner_dy = -3; outer_dy = -3; break;
        default: inner_dy = 0; outer_dy = 2; break;
    }
    int32_t xi = left ? ex + half : ex - half;
    int32_t xo = left ? ex - half : ex + half;
    Line(layer, xo, y + outer_dy, xi, y + inner_dy, style_.ink, style_.line);
}

void DrzobotEmojiDisplay::DrawMouth(lv_layer_t* layer, int32_t mx, int32_t my) {
    uint32_t ink = style_.ink;
    int32_t lw = style_.line;
    int32_t open = (int32_t)mouth_open_.current;

    if (speaking_ && style_.mouth != 0 && open > 2) {
        Rect(layer, mx - 11, my - open / 2, mx + 11, my + open / 2, LV_RADIUS_CIRCLE, ink);
        DrawTeeth(layer, mx, my - open / 2);
        return;
    }
    switch (mood_) {
        case Mood::kLaughing:
            // open mouth: colored crescent with ink outline
            Arc(layer, mx, my - 6, 16, 0, 180, style_.accent, 16);
            Arc(layer, mx, my - 6, 16, 0, 180, ink, lw - 1);
            Line(layer, mx - 16, my - 6, mx + 16, my - 6, ink, lw - 1);
            DrawTeeth(layer, mx, my - 6);
            return;
        case Mood::kSurprised:
            Arc(layer, mx, my, 7, 0, 360, ink, lw - 1);
            return;
        case Mood::kSad:
            Arc(layer, mx, my + 14, 13, 215, 325, ink, lw);
            return;
        case Mood::kAngry:
        case Mood::kTired:
            Line(layer, mx - 10, my, mx + 10, my, ink, lw);
            return;
        case Mood::kThinking:
            Line(layer, mx - 8, my + 2, mx + 9, my - 2, ink, lw);
            return;
        case Mood::kHappy:
            Arc(layer, mx, my - 12, 17, 25, 155, ink, lw);
            DrawTeeth(layer, mx, my + 2);
            return;
        default:
            break;
    }
    switch (style_.mouth) {
        case 1: Line(layer, mx - 10, my, mx + 10, my, ink, lw); break;
        case 2: Arc(layer, mx, my - 10, 13, 35, 145, ink, lw); break;
        case 3:
            Arc(layer, mx - 7, my - 4, 7, 20, 160, ink, lw - 1);
            Arc(layer, mx + 7, my - 4, 7, 20, 160, ink, lw - 1);
            break;
        default: break;
    }
    if (style_.mouth != 0) {
        DrawTeeth(layer, mx, my);
    }
}

// ---------- images from server ----------

void DrzobotEmojiDisplay::SetPreviewImage(std::unique_ptr<LvglImage> image) {
    DisplayLockGuard lock(this);
    if (preview_image_ == nullptr) {
        ESP_LOGE(TAG, "Preview image is not initialized");
        return;
    }

    if (image == nullptr) {
        esp_timer_stop(preview_timer_);
        if (face_obj_ != nullptr) {
            lv_obj_remove_flag(face_obj_, LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_add_flag(preview_image_, LV_OBJ_FLAG_HIDDEN);
        preview_image_cached_.reset();
        return;
    }

    preview_image_cached_ = std::move(image);
    auto img_dsc = preview_image_cached_->image_dsc();
    lv_image_set_src(preview_image_, img_dsc);
    // Only camera frames are rotated; downloaded PNGs (ARGB8888) are shown as-is
    bool from_camera = img_dsc->header.cf != LV_COLOR_FORMAT_ARGB8888;
    lv_image_set_rotation(preview_image_, from_camera ? preview_rotation_ : 0);
    if (img_dsc->header.w > 0 && img_dsc->header.h > 0) {
        lv_image_set_scale(preview_image_, 256 * width_ / img_dsc->header.w);
    }

    if (face_obj_ != nullptr) {
        lv_obj_add_flag(face_obj_, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_remove_flag(preview_image_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(preview_image_);
    esp_timer_stop(preview_timer_);
    ESP_ERROR_CHECK(esp_timer_start_once(preview_timer_, PREVIEW_IMAGE_DURATION_MS * 1000));
}


// ---------- display colors ----------
// ST7789: GAMSET (0x26) selects one of 4 built-in curves, PVGAMCTRL/NVGAMCTRL
// (0xE0/0xE1) set the gamma table. The factory table cannot be read back
// (the display has no MISO), so returning to it requires a restart.
static const uint8_t kGamset[4] = {0x08, 0x02, 0x01, 0x04};  // 1.0, 1.8, 2.2, 2.5
static const uint8_t kGamaPlus[2][14] = {
    {0xD0, 0x00, 0x05, 0x0E, 0x15, 0x0D, 0x37, 0x43, 0x47, 0x09, 0x15, 0x12, 0x16, 0x19},
    {0xD0, 0x04, 0x0D, 0x11, 0x13, 0x2B, 0x3F, 0x54, 0x4C, 0x18, 0x0D, 0x0B, 0x1F, 0x23},
};
static const uint8_t kGamaMinus[2][14] = {
    {0xD0, 0x00, 0x05, 0x0D, 0x0C, 0x06, 0x2D, 0x44, 0x40, 0x0E, 0x1C, 0x18, 0x16, 0x19},
    {0xD0, 0x04, 0x0C, 0x11, 0x13, 0x2C, 0x3F, 0x44, 0x51, 0x2F, 0x1F, 0x1F, 0x20, 0x23},
};

void DrzobotEmojiDisplay::LoadColorTuning() {
    Settings s("drzobot_disp", false);
    tuning_.gamma = Clamp(s.GetInt("gama", 2), 0, 3);
    tuning_.tabulka = Clamp(s.GetInt("tab", 0), 0, 2);
    tuning_.sytost = Clamp(s.GetInt("syt", 100), 50, 200);
    tuning_.obnova = Clamp(s.GetInt("fr", 111), 39, 119);
    g_sytost = tuning_.sytost / 100.0f;
    ApplyPanelTuning();
}

void DrzobotEmojiDisplay::ApplyPanelTuning() {
    if (panel_io_ == nullptr) return;
    uint8_t g = kGamset[tuning_.gamma];
    esp_lcd_panel_io_tx_param(panel_io_, 0x26, &g, 1);
    // ST7789 FRCTRL2: panel refresh rate chosen on the web (default 111 Hz instead of the
    // panel's 60 Hz). Nearest supported rate not above the requested one.
    static const struct { int hz; uint8_t kod; } kObnova[] = {
        {119, 0x00}, {111, 0x01}, {99, 0x03}, {90, 0x05}, {82, 0x07},
        {75, 0x09},  {69, 0x0B},  {60, 0x0F}, {50, 0x15}, {39, 0x1F}};
    uint8_t fr = 0x1F;
    for (const auto& o : kObnova) {
        if (o.hz <= tuning_.obnova) { fr = o.kod; break; }
    }
    esp_lcd_panel_io_tx_param(panel_io_, 0xC6, &fr, 1);
    if (tuning_.tabulka > 0) {
        esp_lcd_panel_io_tx_param(panel_io_, 0xE0, kGamaPlus[tuning_.tabulka - 1], 14);
        esp_lcd_panel_io_tx_param(panel_io_, 0xE1, kGamaMinus[tuning_.tabulka - 1], 14);
        tabulka_poslana_ = true;
    }
}

bool DrzobotEmojiDisplay::SetColorTuning(const ColorTuning& in, bool save) {
    ColorTuning t;
    t.gamma = Clamp(in.gamma, 0, 3);
    t.tabulka = Clamp(in.tabulka, 0, 2);
    t.sytost = Clamp(in.sytost, 50, 200);
    t.obnova = Clamp(in.obnova, 39, 119);
    bool restart = t.tabulka == 0 && tabulka_poslana_;
    {
        DisplayLockGuard lock(this);
        tuning_ = t;
        g_sytost = t.sytost / 100.0f;
        ApplyPanelTuning();
        ApplyFaceColors();
        if (face_obj_ != nullptr) {
            last_frame_sig_ = 0;
            lv_obj_invalidate(face_obj_);
        }
    }
    if (save) {
        Settings s("drzobot_disp", true);
        s.SetInt("gama", t.gamma);
        s.SetInt("tab", t.tabulka);
        s.SetInt("syt", t.sytost);
        s.SetInt("fr", t.obnova);
    }
    return restart;
}
