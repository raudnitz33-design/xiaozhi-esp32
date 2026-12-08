#include "drzobot_emoji_display.h"

#include <esp_log.h>
#include <esp_random.h>
#include <esp_timer.h>

#include <cmath>
#include <cstring>

#include "assets/lang_config.h"
#include "display/lvgl_display/lvgl_image.h"
#include "display/lvgl_display/lvgl_theme.h"

#define TAG "DrzobotEmojiDisplay"

// Fallout: New Vegas 风格的琥珀色 HUD
#define AMBER_COLOR lv_color_hex(0xFFB641)
#define EYES_TICK_MS 30
#define EYES_SPACE 22          // 两眼间距
#define EYES_CENTER_Y_OFFSET 8 // 眼睛整体略低于屏幕中心，给顶部状态栏留位置
#define EMOTION_HOLD_MS 8000   // 情绪保持时间，之后回到 neutral

static int64_t NowMs() { return esp_timer_get_time() / 1000; }

static int RandomRange(int min, int max) {
    return min + static_cast<int>(esp_random() % static_cast<uint32_t>(max - min + 1));
}

DrzobotEmojiDisplay::DrzobotEmojiDisplay(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_handle_t panel,
                                   int width, int height, int offset_x, int offset_y, bool mirror_x,
                                   bool mirror_y, bool swap_xy)
    : SpiLcdDisplay(panel_io, panel, width, height, offset_x, offset_y, mirror_x, mirror_y,
                    swap_xy) {}

void DrzobotEmojiDisplay::SetupUI() {
    // Prevent duplicate calls - parent SetupUI() will also check, but check here for early return
    if (setup_ui_called_) {
        ESP_LOGW(TAG, "SetupUI() called multiple times, skipping duplicate call");
        return;
    }

    // Call parent SetupUI() first to create all lvgl objects
    SpiLcdDisplay::SetupUI();

    // UI 对象创建完成后切换主题（SetTheme 中会再套用琥珀色）
    auto* dark_theme = LvglThemeManager::GetInstance().GetTheme("dark");
    if (dark_theme != nullptr) {
        SetTheme(dark_theme);
    }

    // 不显示字幕
    SetHideSubtitle(true);

    {
        DisplayLockGuard lock(this);
        lv_obj_set_size(preview_image_, width_, height_);
        // GIF 表情不再使用，由眼睛代替
        lv_obj_add_flag(emoji_box_, LV_OBJ_FLAG_HIDDEN);
        CreateEyes();
        ApplyAmberColors();
    }
}

void DrzobotEmojiDisplay::CreateEyes() {
    eyes_obj_ = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(eyes_obj_);
    lv_obj_set_size(eyes_obj_, width_, height_);
    lv_obj_align(eyes_obj_, LV_ALIGN_CENTER, 0, 0);
    lv_obj_remove_flag(eyes_obj_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(eyes_obj_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(eyes_obj_, OnDrawEyes, LV_EVENT_DRAW_MAIN, this);
    // 眼睛放在 emoji 层之上、状态栏之下
    lv_obj_move_to_index(eyes_obj_, lv_obj_get_index(emoji_box_) + 1);

    eye_w_.current = eye_w_.target = base_w_;
    eye_h_left_.current = eye_h_left_.target = base_h_;
    eye_h_right_.current = eye_h_right_.target = base_h_;

    int64_t now = NowMs();
    next_blink_ms_ = now + RandomRange(1500, 4000);
    next_look_ms_ = now + RandomRange(1000, 3000);

    eyes_timer_ = lv_timer_create(OnTimer, EYES_TICK_MS, this);
}

void DrzobotEmojiDisplay::ApplyAmberColors() {
    // 调用者需持有显示锁
    lv_obj_set_style_text_color(lv_screen_active(), AMBER_COLOR, 0);
    lv_obj_set_style_bg_color(lv_screen_active(), lv_color_black(), 0);
    if (container_ != nullptr) {
        lv_obj_set_style_bg_image_src(container_, nullptr, 0);
        lv_obj_set_style_bg_color(container_, lv_color_black(), 0);
    }
    if (top_bar_ != nullptr) {
        lv_obj_set_style_bg_color(top_bar_, lv_color_black(), 0);
    }
    lv_obj_t* labels[] = {network_label_, status_label_, notification_label_, mute_label_,
                          battery_label_};
    for (auto* label : labels) {
        if (label != nullptr) {
            lv_obj_set_style_text_color(label, AMBER_COLOR, 0);
        }
    }
}

void DrzobotEmojiDisplay::SetTheme(Theme* theme) {
    SpiLcdDisplay::SetTheme(theme);
    DisplayLockGuard lock(this);
    ApplyAmberColors();
}

void DrzobotEmojiDisplay::SetChatMessage(const char* role, const char* content) {
    // 字幕不显示：说话内容只通过声音和眼睛表达
}

bool DrzobotEmojiDisplay::SetEmotion(const char* emotion) {
    if (emotion == nullptr) {
        return false;
    }
    DisplayLockGuard lock(this);

    Mood mood = Mood::kDefault;
    float w = 70, h = 70;
    bool laughing = false;
    bool curious = false;
    bool wink = false;

    if (strcmp(emotion, "happy") == 0 || strcmp(emotion, "loving") == 0 ||
        strcmp(emotion, "kissy") == 0 || strcmp(emotion, "delicious") == 0 ||
        strcmp(emotion, "relaxed") == 0) {
        mood = Mood::kHappy;
    } else if (strcmp(emotion, "laughing") == 0 || strcmp(emotion, "funny") == 0 ||
               strcmp(emotion, "silly") == 0) {
        mood = Mood::kHappy;
        laughing = true;
    } else if (strcmp(emotion, "angry") == 0) {
        mood = Mood::kAngry;
    } else if (strcmp(emotion, "sad") == 0 || strcmp(emotion, "crying") == 0) {
        mood = Mood::kSad;
    } else if (strcmp(emotion, "sleepy") == 0 || strcmp(emotion, "embarrassed") == 0) {
        mood = Mood::kTired;
    } else if (strcmp(emotion, "surprised") == 0 || strcmp(emotion, "shocked") == 0) {
        w = 80;
        h = 90;
    } else if (strcmp(emotion, "thinking") == 0 || strcmp(emotion, "confused") == 0) {
        curious = true;
    } else if (strcmp(emotion, "winking") == 0) {
        wink = true;
    } else if (strcmp(emotion, "cool") == 0 || strcmp(emotion, "confident") == 0) {
        // 自信：微微眯眼
        mood = Mood::kAngry;
        w = 76;
        h = 56;
    }
    // 其余（neutral、staticstate、启动图标等）保持默认眼睛

    mood_ = mood;
    base_w_ = w;
    base_h_ = h;
    laughing_ = laughing;
    curious_ = curious;
    int64_t now = NowMs();
    if (wink) {
        wink_end_ms_ = now + 700;
    }
    bool neutral = (mood == Mood::kDefault && !laughing && !curious && !wink && w == 70);
    emotion_end_ms_ = neutral ? 0 : now + EMOTION_HOLD_MS;
    return true;
}

void DrzobotEmojiDisplay::OnTimer(lv_timer_t* timer) {
    auto* self = static_cast<DrzobotEmojiDisplay*>(lv_timer_get_user_data(timer));
    self->Tick();
}

void DrzobotEmojiDisplay::Tick() {
    // 在 LVGL 任务中运行，已持有显示锁
    int64_t now = NowMs();

    if (emotion_end_ms_ != 0 && now >= emotion_end_ms_) {
        mood_ = Mood::kDefault;
        base_w_ = 70;
        base_h_ = 70;
        laughing_ = false;
        curious_ = false;
        emotion_end_ms_ = 0;
    }

    // 尺寸：聆听时眼睛稍微睁大
    float w = base_w_ + (listening_ ? 6 : 0);
    float h = base_h_ + (listening_ ? 8 : 0);
    eye_w_.target = w;
    eye_h_left_.target = curious_ ? h * 0.75f : h;
    eye_h_right_.target = h;

    // 眨眼
    if (now >= next_blink_ms_) {
        blink_end_ms_ = now + 110;
        next_blink_ms_ = now + RandomRange(2000, 6000);
    }
    if (now < blink_end_ms_) {
        eye_h_left_.target = 3;
        eye_h_right_.target = 3;
    }
    if (now < wink_end_ms_) {
        eye_h_right_.target = 3;
    }

    // 视线：空闲时随机四处看，聆听时看向前方
    if (listening_) {
        look_x_.target = 0;
        look_y_.target = 0;
    } else if (curious_) {
        look_x_.target = 24;
        look_y_.target = -16;
    } else if (now >= next_look_ms_) {
        look_x_.target = RandomRange(-28, 28);
        look_y_.target = RandomRange(-16, 16);
        next_look_ms_ = now + RandomRange(1500, 4500);
    }
    float look_y_bias = (mood_ == Mood::kSad) ? 14 : 0;

    // 眼睑
    lid_tired_.target = (mood_ == Mood::kTired) ? h * 0.5f : (mood_ == Mood::kSad ? h * 0.4f : 0);
    lid_angry_.target = (mood_ == Mood::kAngry) ? h * 0.42f : 0;
    lid_happy_.target = (mood_ == Mood::kHappy) ? h * 0.5f : 0;

    const float k = 0.35f;
    eye_w_.Step(k);
    eye_h_left_.Step(0.5f);
    eye_h_right_.Step(0.5f);
    look_x_.Step(0.2f);
    look_y_.target += look_y_bias;
    look_y_.Step(0.2f);
    look_y_.target -= look_y_bias;
    lid_tired_.Step(k);
    lid_angry_.Step(k);
    lid_happy_.Step(k);

    if (eyes_obj_ != nullptr && !lv_obj_has_flag(eyes_obj_, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_invalidate(eyes_obj_);
    }
}

void DrzobotEmojiDisplay::OnDrawEyes(lv_event_t* e) {
    auto* self = static_cast<DrzobotEmojiDisplay*>(lv_event_get_user_data(e));
    self->DrawEyes(lv_event_get_layer(e));
}

void DrzobotEmojiDisplay::DrawEyes(lv_layer_t* layer) {
    lv_area_t coords;
    lv_obj_get_coords(eyes_obj_, &coords);
    int32_t cx = (coords.x1 + coords.x2) / 2;
    int32_t cy = (coords.y1 + coords.y2) / 2 + EYES_CENTER_Y_OFFSET;

    int32_t w = static_cast<int32_t>(eye_w_.current);
    int32_t bounce = laughing_ ? static_cast<int32_t>(4 * sinf(NowMs() / 60.0f)) : 0;
    int32_t look_x = static_cast<int32_t>(look_x_.current);
    int32_t look_y = static_cast<int32_t>(look_y_.current) + bounce;

    for (int side = 0; side < 2; side++) {
        bool left = (side == 0);
        int32_t h = static_cast<int32_t>(left ? eye_h_left_.current : eye_h_right_.current);
        if (h < 2) h = 2;
        int32_t x0 = left ? cx - EYES_SPACE / 2 - w + look_x : cx + EYES_SPACE / 2 + look_x;
        int32_t y0 = cy - h / 2 + look_y;

        // 眼睛本体 + CRT 光晕
        lv_draw_rect_dsc_t eye;
        lv_draw_rect_dsc_init(&eye);
        eye.bg_color = AMBER_COLOR;
        eye.bg_opa = LV_OPA_COVER;
        eye.radius = LV_MIN(18, h / 2);
        eye.shadow_color = AMBER_COLOR;
        eye.shadow_width = 16;
        eye.shadow_opa = LV_OPA_40;
        lv_area_t area = {x0, y0, x0 + w - 1, y0 + h - 1};
        lv_draw_rect(layer, &eye, &area);

        // 上眼睑（疲惫：外侧下垂；生气：内侧下垂）
        int32_t tired = static_cast<int32_t>(lid_tired_.current);
        int32_t angry = static_cast<int32_t>(lid_angry_.current);
        if (tired > 1 || angry > 1) {
            lv_draw_triangle_dsc_t lid;
            lv_draw_triangle_dsc_init(&lid);
            lid.color = lv_color_black();
            lid.opa = LV_OPA_COVER;
            lid.p[0] = {x0 - 2, y0 - 2};
            lid.p[1] = {x0 + w + 1, y0 - 2};
            bool outer_drop = tired > angry;
            int32_t depth = outer_drop ? tired : angry;
            // 左眼外侧在左边，右眼外侧在右边
            bool drop_left_corner = (left == outer_drop);
            lid.p[2] = drop_left_corner ? lv_point_precise_t{x0 - 2, y0 + depth}
                                        : lv_point_precise_t{x0 + w + 1, y0 + depth};
            lv_draw_triangle(layer, &lid);
        }

        // 开心：下眼睑上推形成弧形
        int32_t happy = static_cast<int32_t>(lid_happy_.current);
        if (happy > 1) {
            lv_draw_rect_dsc_t cheek;
            lv_draw_rect_dsc_init(&cheek);
            cheek.bg_color = lv_color_black();
            cheek.bg_opa = LV_OPA_COVER;
            cheek.radius = w / 2 + 6;
            lv_area_t cheek_area = {x0 - 6, y0 + h - happy, x0 + w + 5, y0 + h - happy + h};
            lv_draw_rect(layer, &cheek, &cheek_area);
        }
    }
}

LV_FONT_DECLARE(DRZOBOT_ICON_FONT);
void DrzobotEmojiDisplay::SetStatus(const char* status) {
    auto lvgl_theme = static_cast<LvglTheme*>(current_theme_);
    auto text_font = lvgl_theme->text_font()->font();
    DisplayLockGuard lock(this);
    if (!status) {
        ESP_LOGE(TAG, "SetStatus: status is nullptr");
        return;
    }

    listening_ = (strcmp(status, Lang::Strings::LISTENING) == 0);

    if (strcmp(status, Lang::Strings::LISTENING) == 0) {
        lv_obj_set_style_text_font(status_label_, &DRZOBOT_ICON_FONT, 0);
        lv_label_set_text(status_label_, "\xEF\x84\xB0");  // U+F130 麦克风图标
        lv_obj_clear_flag(status_label_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(network_label_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(battery_label_, LV_OBJ_FLAG_HIDDEN);
        return;
    } else if (strcmp(status, Lang::Strings::SPEAKING) == 0) {
        lv_obj_set_style_text_font(status_label_, &DRZOBOT_ICON_FONT, 0);
        lv_label_set_text(status_label_, "\xEF\x80\xA8");  // U+F028 说话图标
        lv_obj_clear_flag(status_label_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(network_label_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(battery_label_, LV_OBJ_FLAG_HIDDEN);
        return;
    } else if (strcmp(status, Lang::Strings::CONNECTING) == 0) {
        lv_obj_set_style_text_font(status_label_, &DRZOBOT_ICON_FONT, 0);
        lv_label_set_text(status_label_, "\xEF\x83\x81");  // U+F0c1 连接图标
        lv_obj_clear_flag(status_label_, LV_OBJ_FLAG_HIDDEN);
        return;
    } else if (strcmp(status, Lang::Strings::STANDBY) == 0) {
        lv_obj_set_style_text_font(status_label_, text_font, 0);
        lv_label_set_text(status_label_, "");
        lv_obj_clear_flag(status_label_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(network_label_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(battery_label_, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    lv_obj_set_style_text_font(status_label_, text_font, 0);
    lv_label_set_text(status_label_, status);
}

void DrzobotEmojiDisplay::SetPreviewImage(std::unique_ptr<LvglImage> image) {
    DisplayLockGuard lock(this);
    if (preview_image_ == nullptr) {
        ESP_LOGE(TAG, "Preview image is not initialized");
        return;
    }

    if (image == nullptr) {
        esp_timer_stop(preview_timer_);
        if (eyes_obj_ != nullptr) {
            lv_obj_remove_flag(eyes_obj_, LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_add_flag(preview_image_, LV_OBJ_FLAG_HIDDEN);
        preview_image_cached_.reset();
        return;
    }

    preview_image_cached_ = std::move(image);
    auto img_dsc = preview_image_cached_->image_dsc();
    // 设置图片源并显示预览图片
    lv_image_set_src(preview_image_, img_dsc);
    // 只有摄像头帧需要旋转；下载的 PNG 图片（解码为 ARGB8888）按原方向显示
    bool from_camera = img_dsc->header.cf != LV_COLOR_FORMAT_ARGB8888;
    lv_image_set_rotation(preview_image_, from_camera ? preview_rotation_ : 0);
    if (img_dsc->header.w > 0 && img_dsc->header.h > 0) {
        // zoom factor 1.0
        lv_image_set_scale(preview_image_, 256 * width_ / img_dsc->header.w);
    }

    // 预览期间隐藏眼睛
    if (eyes_obj_ != nullptr) {
        lv_obj_add_flag(eyes_obj_, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_remove_flag(preview_image_, LV_OBJ_FLAG_HIDDEN);
    esp_timer_stop(preview_timer_);
    ESP_ERROR_CHECK(esp_timer_start_once(preview_timer_, PREVIEW_IMAGE_DURATION_MS * 1000));
}
