#include "drzobot_emoji_display.h"

#include <esp_log.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <esp_wifi.h>

#include <cmath>
#include <cstring>

#include "assets/lang_config.h"
#include "display/lvgl_display/lvgl_image.h"
#include "display/lvgl_display/lvgl_theme.h"
#include "settings.h"

#define TAG "DrzobotEmojiDisplay"

#define FACE_TICK_MS 30
#define EMOTION_HOLD_MS 8000  // jak dlouho výraz drží, pak zpět do klidu

static int64_t NowMs() { return esp_timer_get_time() / 1000; }

static int RandomRange(int min, int max) {
    return min + static_cast<int>(esp_random() % static_cast<uint32_t>(max - min + 1));
}

static lv_color_t Hex(uint32_t c) { return lv_color_hex(c); }

static int Clamp(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

std::string FaceStyle::ToJson() const {
    char buf[320];
    snprintf(buf, sizeof(buf),
             "{\"screen\":%lu,\"ink\":%lu,\"accent\":%lu,\"frame\":%lu,\"eye_shape\":%d,"
             "\"eye_size\":%d,\"eye_gap\":%d,\"highlight\":%d,\"brows\":%d,\"mouth\":%d,"
             "\"cheeks\":%d,\"frame_width\":%d,\"line\":%d}",
             (unsigned long)screen, (unsigned long)ink, (unsigned long)accent,
             (unsigned long)frame, eye_shape, eye_size, eye_gap, highlight, brows, mouth, cheeks,
             frame_width, line);
    return buf;
}

DrzobotEmojiDisplay::DrzobotEmojiDisplay(esp_lcd_panel_io_handle_t panel_io,
                                         esp_lcd_panel_handle_t panel, int width, int height,
                                         int offset_x, int offset_y, bool mirror_x, bool mirror_y,
                                         bool swap_xy)
    : SpiLcdDisplay(panel_io, panel, width, height, offset_x, offset_y, mirror_x, mirror_y,
                    swap_xy) {}

// ---------- vzhled (NVS) ----------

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
    {
        DisplayLockGuard lock(this);
        style_ = st;
        eye_h_left_.Set(st.eye_size);
        eye_h_right_.Set(st.eye_size);
        ApplyFaceColors();
        if (face_obj_ != nullptr) {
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
    }
}

// ---------- sestavení obrazovky ----------

void DrzobotEmojiDisplay::SetupUI() {
    if (setup_ui_called_) {
        ESP_LOGW(TAG, "SetupUI() called multiple times, skipping duplicate call");
        return;
    }
    SpiLcdDisplay::SetupUI();
    LoadFaceStyle();

    auto* dark_theme = LvglThemeManager::GetInstance().GetTheme("dark");
    if (dark_theme != nullptr) {
        SetTheme(dark_theme);
    }
    SetHideSubtitle(true);

    DisplayLockGuard lock(this);
    lv_obj_set_size(preview_image_, width_, height_);
    // Původní emoji a stavová lišta pryč – zbývá jen obličej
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

    // Popisek dole jen pro systémové zprávy (např. jak nastavit WiFi)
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
    // Volající drží zámek displeje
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

void DrzobotEmojiDisplay::SetTheme(Theme* theme) {
    SpiLcdDisplay::SetTheme(theme);
    DisplayLockGuard lock(this);
    ApplyFaceColors();
}

void DrzobotEmojiDisplay::SetChatMessage(const char* role, const char* content) {
    // Řeč se nepíše, jen systémové zprávy (nastavení WiFi, chyby) dole pod obličejem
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
    hint_end_ms_ = 0;   // systémová zpráva má přednost a nápověda ji neschová
}

void DrzobotEmojiDisplay::SetStatus(const char* status) {
    if (status == nullptr) {
        return;
    }
    DisplayLockGuard lock(this);
    // Stavová lišta není – stav ukazuje ikona vlevo nahoře a obličej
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
        // v klidu napovíme, jak robota oslovit; po 10 s nápověda zmizí
        lv_label_set_text(caption_, Lang::Strings::WAKE_HINT);
        lv_obj_remove_flag(caption_, LV_OBJ_FLAG_HIDDEN);
        hint_end_ms_ = NowMs() + 10000;
    } else if (hint_end_ms_ != 0) {
        lv_obj_add_flag(caption_, LV_OBJ_FLAG_HIDDEN);
        hint_end_ms_ = 0;
    }
}

// ---------- výrazy ----------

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
        case 1: return s;          // kolo
        case 2: return s * 0.85f;  // hranaté
        case 3: return s * 0.5f;   // tečky (výška taky poloviční)
        default: return s * 0.62f; // ovál
    }
}

void DrzobotEmojiDisplay::Tick() {
    // Běží v úloze LVGL se zámkem displeje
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

    // Mrkání a mrknutí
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

    // Pohled: v klidu se rozhlíží, když poslouchá, kouká dopředu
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

    // Pusa se při řeči otvírá a zavírá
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

    if (hint_end_ms_ != 0 && now >= hint_end_ms_ && caption_ != nullptr) {
        lv_obj_add_flag(caption_, LV_OBJ_FLAG_HIDDEN);
        hint_end_ms_ = 0;
    }

    if (face_obj_ != nullptr && !lv_obj_has_flag(face_obj_, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_invalidate(face_obj_);
    }
}

// ---------- kreslení ----------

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

// Malé tušové ikony v horních rozích: vlevo mikrofon (poslouchá) / reproduktor
// (mluví), vpravo WiFi – plná se sílou signálu, nebo bledá přeškrtnutá bez spojení.
// Čára s průhledností (Line() kreslí jen plně)
static void LineOpa(lv_layer_t* layer, int32_t x1, int32_t y1, int32_t x2, int32_t y2, uint32_t color,
                    int32_t width, lv_opa_t opa) {
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.p1 = {(lv_value_precise_t)x1, (lv_value_precise_t)y1};
    d.p2 = {(lv_value_precise_t)x2, (lv_value_precise_t)y2};
    d.color = lv_color_hex(color);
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

// a·p % + b·(100 − p) % po složkách RGB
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

// Ikony v horních rozích: vlevo stav robota (vždy vidět), vpravo WiFi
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

    // ---- stav ----
    int32_t sx = x1 + 26, sy = y1 + 26;
    switch (status_icon_) {
    case StatusIcon::kIdle: {
        // „zzz“ – čeká, až ho někdo osloví; jemně se vznáší
        int32_t dy = (int32_t)lroundf(2.0f * sinf(t / 600.0f));
        PismenoZ(layer, sx - 11, sy - 1 + dy, 10, ink, 3, Opa(0.55f));
        PismenoZ(layer, sx + 1, sy - 8 + dy, 7, ink, 2, Opa(0.55f));
        PismenoZ(layer, sx + 9, sy - 13 + dy, 5, ink, 2, Opa(0.55f));
        break;
    }
    case StatusIcon::kListening: {
        // mikrofon v barvě zvýraznění + pulzující kroužek: teď mluv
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
        // mráček v namíchané barvě (průhledné tvary by se v překryvech ztmavily)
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

    // Rámeček: vyplněný až do krajů displeje, uvnitř zaoblená obrazovka s tušovou linkou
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
    for (int side = 0; side < 2; side++) {
        bool left = side == 0;
        int32_t ex = cx + (left ? -style_.eye_gap : style_.eye_gap) + ex_off;
        DrawEye(layer, left, ex, ey);
        if (style_.brows) {
            DrawBrow(layer, left, ex, ey);
        }
    }
    DrawMouth(layer, cx + ex_off / 3, cy + 40 + (int32_t)look_y_.current / 3 + bounce);
}

void DrzobotEmojiDisplay::DrawEye(lv_layer_t* layer, bool left, int32_t ex, int32_t ey) {
    int32_t w = (int32_t)EyeWidth();
    if (listening_) w = w * 112 / 100;
    int32_t h = (int32_t)(left ? eye_h_left_.current : eye_h_right_.current);
    uint32_t ink = style_.ink;

    // Radost a smích: zavřené oči do obloučku
    if (mood_ == Mood::kHappy || mood_ == Mood::kLaughing) {
        int32_t r = w / 2 + 4;
        Arc(layer, ex, ey + r / 2, r, 205, 335, ink, style_.line + 1);
        if (style_.cheeks) {
            Rect(layer, ex - 9, ey + r + 4, ex + 9, ey + r + 11, 4, style_.accent, LV_OPA_70);
        }
        return;
    }

    if (h < 4) {  // mrknutí: jen čárka
        Line(layer, ex - w / 2, ey, ex + w / 2, ey, ink, style_.line);
        return;
    }

    int32_t radius = style_.eye_shape == 2 ? w / 4 : LV_RADIUS_CIRCLE;
    int32_t x1 = ex - w / 2, y1 = ey - h / 2, x2 = x1 + w - 1, y2 = y1 + h - 1;
    Rect(layer, x1, y1, x2, y2, radius, ink);

    // Odlesk – světlá tečka nahoře u vnější strany
    if (style_.highlight && h > w / 2 && w >= 10) {
        int32_t r = LV_MAX(2, w / 6);
        int32_t hx = ex + (left ? -w / 6 : w / 6) + w / 10;
        int32_t hy = y1 + h / 4;
        Rect(layer, hx - r, hy - r, hx + r, hy + r, LV_RADIUS_CIRCLE, style_.screen);
    }

    // Víčka barvou obrazovky + tušová linka po hraně (unavený, smutný, naštvaný)
    int32_t tired = (int32_t)lid_tired_.current;
    if (tired > 1) {
        Rect(layer, x1 - 3, y1 - 3, x2 + 3, y1 + tired, 0, style_.screen);
        Line(layer, x1 - 2, y1 + tired, x2 + 2, y1 + tired, ink, style_.line - 1);
    }
    int32_t sad = (int32_t)lid_sad_.current;
    int32_t angry = (int32_t)lid_angry_.current;
    if (sad > 1 || angry > 1) {
        // smutek: klesá vnější roh, zlost: vnitřní roh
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
    // vnitřní konec (blíž ke středu) a vnější konec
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
        return;
    }
    switch (mood_) {
        case Mood::kLaughing:
            // otevřená pusa: barevný půlměsíc s tušovým obrysem
            Arc(layer, mx, my - 6, 16, 0, 180, style_.accent, 16);
            Arc(layer, mx, my - 6, 16, 0, 180, ink, lw - 1);
            Line(layer, mx - 16, my - 6, mx + 16, my - 6, ink, lw - 1);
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
}

// ---------- obrázky z serveru ----------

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
    // Jen snímky z kamery se otáčí; stažené PNG (ARGB8888) se ukazují, jak jsou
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
