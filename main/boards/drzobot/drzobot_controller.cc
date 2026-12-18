/*
    Drzobot robot controller – version with MCP
*/

#include <esp_timer.h>
#include <cJSON.h>
#include <esp_log.h>

#include <cstdlib> 
#include <cstring>

#include "application.h"
#include "board.h"
#include "config.h"
#include "mcp_server.h"
#include "drzobot_movements.h"
#include "drzobot_emoji_display.h"
#include "motor_config.h"
#include "power_manager.h"
#include "robot_language.h"
#include "sdkconfig.h"
#include "settings.h"
#include <wifi_manager.h>
#include <ssid_manager.h>

#define TAG "DrzobotController"

// Drzobot board always has this display (drzobot.cc), hence static_cast
static DrzobotEmojiDisplay* FaceDisplay() {
    return static_cast<DrzobotEmojiDisplay*>(Board::GetInstance().GetDisplay());
}

class DrzobotController {
private:
    Drzobot drzobot_;
    TaskHandle_t action_task_handle_ = nullptr;
    QueueHandle_t action_queue_;
    bool has_hands_ = false;
    bool is_action_in_progress_ = false;
    MotorDetection motor_detect_;  // wiring detection wizard state
    Oscillator probe_;             // temporary servo for wiggling unassigned connectors

    struct DrzobotActionParams {
        int action_type;
        int steps;
        int speed;
        int direction;
        int amount;
        char servo_sequence_json[512];  // JSON string for storing servo sequences
    };

    enum ActionType {
        ACTION_WALK = 1,
        ACTION_TURN = 2,
        ACTION_JUMP = 3,
        ACTION_SWING = 4,
        ACTION_MOONWALK = 5,
        ACTION_BEND = 6,
        ACTION_SHAKE_LEG = 7,
        ACTION_SIT = 25,  // Sit down
        ACTION_RADIO_CALISTHENICS = 26,  // Radio calisthenics
        ACTION_MAGIC_CIRCLE = 27,  // Magic circle of love
        ACTION_UPDOWN = 8,
        ACTION_TIPTOE_SWING = 9,
        ACTION_JITTER = 10,
        ACTION_ASCENDING_TURN = 11,
        ACTION_CRUSAITO = 12,
        ACTION_FLAPPING = 13,
        ACTION_HANDS_UP = 14,
        ACTION_HANDS_DOWN = 15,
        ACTION_HAND_WAVE = 16,
        ACTION_WINDMILL = 20,  // Windmill
        ACTION_TAKEOFF = 21,   // Takeoff
        ACTION_FITNESS = 22,   // Fitness
        ACTION_GREETING = 23,  // Greeting
        ACTION_SHY = 24,        // Shy
        ACTION_SHOWCASE = 28,   // Showcase action
        ACTION_TEST_MOTOR = 29, // Test single motor
        ACTION_TEST_CONNECTOR = 35,  // Detection: wiggle one board connector (regardless of mapping)
        ACTION_HEAD_LOOK = 30,  // Head turn
        ACTION_HEAD_SHAKE = 31, // Shake head
        ACTION_LOOK_AROUND = 32,// Look around
        ACTION_SHOW_TRIM = 33,  // After calibration, moves only the given joint (direction = joint)
        ACTION_TEST_RANGE = 34, // Slow sweep of one joint across its safe range (direction = joint)
        ACTION_HOME = 17,
        ACTION_SERVO_SEQUENCE = 18,  // Servo sequence (user-programmed)
        ACTION_WHIRLWIND_LEG = 19    // Whirlwind leg
    };

    static constexpr int64_t SERVO_VYPNOUT_PO_MS = 5000;
    static constexpr int64_t SERVO_VYPNOUT_KALIBRACE_MS = 60000;

    static void ActionTask(void* arg) {
        DrzobotController* controller = static_cast<DrzobotController*>(arg);
        DrzobotActionParams params;
        // Drzobot::Init() already attached all servos. Re-attaching here configures the
        // same LEDC channels and reserves the same GPIOs a second time, which can
        // leave the servos without PWM.

        // Servos are turned off after a while without any action: an idle servo still draws
        // current holding its position, which on battery makes the display shimmer, wastes
        // the battery and makes servos at an end stop buzz. The next action turns them on.
        int64_t konec_akce_ms = esp_timer_get_time() / 1000;
        int64_t vypnout_po_ms = SERVO_VYPNOUT_PO_MS;
        bool serva_zapnuta = true;

        while (true) {
            if (xQueueReceive(controller->action_queue_, &params, pdMS_TO_TICKS(500)) != pdTRUE) {
                int64_t ted = esp_timer_get_time() / 1000;
                if (serva_zapnuta && ted - konec_akce_ms >= vypnout_po_ms) {
                    controller->drzobot_.RelaxJoint(-1);
                    serva_zapnuta = false;
                    ESP_LOGI(TAG, "Servos off after %d s idle", (int)(vypnout_po_ms / 1000));
                }
                continue;
            }
            {
                serva_zapnuta = true;
                ESP_LOGI(TAG, "Executing action: %d", params.action_type);
                controller->drzobot_.WakeServos();   // servos turned off from the web come back on
                PowerManager::PauseBatteryUpdate();  // Pause battery updates when action starts
                controller->is_action_in_progress_ = true;
                if (params.action_type == ACTION_SERVO_SEQUENCE) {
                    // Execute servo sequence (user-programmed) - supports short key format only
                    cJSON* json = cJSON_Parse(params.servo_sequence_json);
                    if (json != nullptr) {
                        ESP_LOGD(TAG, "JSON parsed successfully, length=%d", strlen(params.servo_sequence_json));
                        // Use short key "a" for the action array
                        cJSON* actions = cJSON_GetObjectItem(json, "a");
                        if (cJSON_IsArray(actions)) {
                            int array_size = cJSON_GetArraySize(actions);
                            ESP_LOGI(TAG, "Executing servo sequence, %d actions total", array_size);
                            
                            // Get the delay after the sequence completes (short key "d", top-level parameter)
                            int sequence_delay = 0;
                            cJSON* delay_item = cJSON_GetObjectItem(json, "d");
                            if (cJSON_IsNumber(delay_item)) {
                                sequence_delay = delay_item->valueint;
                                if (sequence_delay < 0) sequence_delay = 0;
                            }
                            
                            // Unspecified servos stay where they really are (they used to
                            // snap to home at the start of every sequence).
                            int current_positions[SERVO_COUNT];
                            controller->drzobot_.GetPositions(current_positions);
                            
                            for (int i = 0; i < array_size; i++) {
                                cJSON* action_item = cJSON_GetArrayItem(actions, i);
                                if (cJSON_IsObject(action_item)) {
                                    // Check for oscillator mode (short key "osc")
                                    cJSON* osc_item = cJSON_GetObjectItem(action_item, "osc");
                                    if (cJSON_IsObject(osc_item)) {
                                        // Oscillator mode - uses Execute2, oscillates around absolute center angle
                                        int amplitude[SERVO_COUNT] = {0};
                                        int center_angle[SERVO_COUNT] = {0};
                                        double phase_diff[SERVO_COUNT] = {0};
                                        int period = 300;  // Default period 300 milliseconds
                                        float steps = 8.0;  // Default steps 8.0
                                        
                                        const char* servo_names[] = {"ll", "rl", "lf", "rf", "lh", "rh"};
                                        
                                        // Read amplitude (short key "a"), default 0 degrees
                                        for (int j = 0; j < SERVO_COUNT; j++) {
                                            amplitude[j] = 0;  // Default amplitude 0 degrees
                                        }
                                        cJSON* amp_item = cJSON_GetObjectItem(osc_item, "a");
                                        if (cJSON_IsObject(amp_item)) {
                                            for (int j = 0; j < SERVO_COUNT; j++) {
                                                cJSON* amp_value = cJSON_GetObjectItem(amp_item, servo_names[j]);
                                                if (cJSON_IsNumber(amp_value)) {
                                                    int amp = amp_value->valueint;
                                                    if (amp >= 10 && amp <= 90) {
                                                        amplitude[j] = amp;
                                                    }
                                                }
                                            }
                                        }
                                        
                                        // Read center angle (short key "o"), default 90 degrees (absolute angle 0-180 degrees)
                                        for (int j = 0; j < SERVO_COUNT; j++) {
                                            center_angle[j] = 90;  // Default center angle 90 degrees (midpoint)
                                        }
                                        cJSON* center_item = cJSON_GetObjectItem(osc_item, "o");
                                        if (cJSON_IsObject(center_item)) {
                                            for (int j = 0; j < SERVO_COUNT; j++) {
                                                cJSON* center_value = cJSON_GetObjectItem(center_item, servo_names[j]);
                                                if (cJSON_IsNumber(center_value)) {
                                                    int center = center_value->valueint;
                                                    if (center >= 0 && center <= 180) {
                                                        center_angle[j] = center;
                                                    }
                                                }
                                            }
                                        }
                                        
                                        // Safety check: prevent both left and right legs/feet from oscillating with large amplitude simultaneously (amplitude check)
                                        const int LARGE_AMPLITUDE_THRESHOLD = 40;  // Large amplitude threshold: 40 degrees
                                        bool left_leg_large = amplitude[LEFT_LEG] >= LARGE_AMPLITUDE_THRESHOLD;
                                        bool right_leg_large = amplitude[RIGHT_LEG] >= LARGE_AMPLITUDE_THRESHOLD;
                                        bool left_foot_large = amplitude[LEFT_FOOT] >= LARGE_AMPLITUDE_THRESHOLD;
                                        bool right_foot_large = amplitude[RIGHT_FOOT] >= LARGE_AMPLITUDE_THRESHOLD;
                                        
                                        if (left_leg_large && right_leg_large) {
                                            ESP_LOGW(TAG, "Detected large amplitude on both legs simultaneously, limiting right leg amplitude");
                                            amplitude[RIGHT_LEG] = 0;  // Disable right leg oscillation
                                        }
                                        if (left_foot_large && right_foot_large) {
                                            ESP_LOGW(TAG, "Detected large amplitude on both feet simultaneously, limiting right foot amplitude");
                                            amplitude[RIGHT_FOOT] = 0;  // Disable right foot oscillation
                                        }
                                        
                                        // Read phase difference (short key "ph", in degrees, converted to radians)
                                        cJSON* phase_item = cJSON_GetObjectItem(osc_item, "ph");
                                        if (cJSON_IsObject(phase_item)) {
                                            for (int j = 0; j < SERVO_COUNT; j++) {
                                                cJSON* phase_value = cJSON_GetObjectItem(phase_item, servo_names[j]);
                                                if (cJSON_IsNumber(phase_value)) {
                                                    // Convert degrees to radians
                                                    phase_diff[j] = phase_value->valuedouble * 3.141592653589793 / 180.0;
                                                }
                                            }
                                        }
                                        
                                        // Read period (short key "p"), range 100-3000 milliseconds
                                        cJSON* period_item = cJSON_GetObjectItem(osc_item, "p");
                                        if (cJSON_IsNumber(period_item)) {
                                            period = period_item->valueint;
                                            if (period < 100) period = 100;
                                            if (period > 3000) period = 3000;  // Consistent with description, limit 3000 milliseconds
                                        }
                                        
                                        // Read number of cycles (short key "c"), range 0.1-20.0
                                        cJSON* steps_item = cJSON_GetObjectItem(osc_item, "c");
                                        if (cJSON_IsNumber(steps_item)) {
                                            steps = (float)steps_item->valuedouble;
                                            if (steps < 0.1) steps = 0.1;
                                            if (steps > 20.0) steps = 20.0;  // Consistent with description, limit 20.0
                                        }
                                        
                                        // Execute oscillation - uses Execute2, centered on absolute angle
                                        ESP_LOGI(TAG, "Executing oscillation action %d: period=%d, steps=%.1f", i, period, steps);
                                        controller->drzobot_.Execute2(amplitude, center_angle, period, phase_diff, steps);
                                        
                                        // Update positions after oscillation (use center_angle as final position)
                                        for (int j = 0; j < SERVO_COUNT; j++) {
                                            current_positions[j] = center_angle[j];
                                        }
                                    } else {
                                        // Normal move mode
                                        // Copy from current position array, maintain unspecified servo positions
                                        int servo_target[SERVO_COUNT];
                                        for (int j = 0; j < SERVO_COUNT; j++) {
                                            servo_target[j] = current_positions[j];
                                        }
                                        
                                        // Read servo positions from JSON (short key "s")
                                        cJSON* servos_item = cJSON_GetObjectItem(action_item, "s");
                                        int neck_target = -1;   // -1 = neck stays
                                        if (cJSON_IsObject(servos_item)) {
                                            cJSON* nk = cJSON_GetObjectItem(servos_item, "nk");
                                            if (cJSON_IsNumber(nk) && nk->valueint >= 0 &&
                                                nk->valueint <= 180) {
                                                neck_target = nk->valueint;
                                            }
                                            // Short keys: ll/rl/lf/rf/lh/rh
                                            const char* servo_names[] = {"ll", "rl", "lf", "rf", "lh", "rh"};
                                            
                                            for (int j = 0; j < SERVO_COUNT; j++) {
                                                cJSON* servo_value = cJSON_GetObjectItem(servos_item, servo_names[j]);
                                                if (cJSON_IsNumber(servo_value)) {
                                                    int position = servo_value->valueint;
                                                    // Clamp position range to 0-180 degrees
                                                    if (position >= 0 && position <= 180) {
                                                        servo_target[j] = position;
                                                    }
                                                }
                                            }
                                        }
                                                                                                                    
                                        // Get movement speed (short key "v", default 1000 milliseconds)
                                        int speed = 1000;
                                        cJSON* speed_item = cJSON_GetObjectItem(action_item, "v");
                                        if (cJSON_IsNumber(speed_item)) {
                                            speed = speed_item->valueint;
                                            if (speed < 100) speed = 100;  // Minimum 100 milliseconds
                                            if (speed > 3000) speed = 3000;  // Maximum 3000 milliseconds
                                        }
                                        
                                        // Execute servo movement
                                        ESP_LOGI(TAG, "Executing action %d: ll=%d, rl=%d, lf=%d, rf=%d, v=%d",
                                                 i, servo_target[LEFT_LEG], servo_target[RIGHT_LEG],
                                                 servo_target[LEFT_FOOT], servo_target[RIGHT_FOOT], speed);
                                        controller->drzobot_.MoveServos(speed, servo_target, neck_target);
                                        
                                        // Update current position array for the next action
                                        for (int j = 0; j < SERVO_COUNT; j++) {
                                            current_positions[j] = servo_target[j];
                                        }
                                    }
                                    
                                    // Get delay after action (short key "d")
                                    int delay_after = 0;
                                    cJSON* delay_item = cJSON_GetObjectItem(action_item, "d");
                                    if (cJSON_IsNumber(delay_item)) {
                                        delay_after = delay_item->valueint;
                                        if (delay_after < 0) delay_after = 0;
                                    }
                                    
                                    // Delay after action (no delay after the last action)
                                    if (delay_after > 0 && i < array_size - 1) {
                                        ESP_LOGI(TAG, "Action %d completed, delaying %d milliseconds", i, delay_after);
                                        vTaskDelay(pdMS_TO_TICKS(delay_after));
                                    }
                                }
                            }
                            
                            // Delay after the entire sequence completes (for pausing between sequences)
                            if (sequence_delay > 0) {
                                // Check if there are more sequences waiting in the queue
                                UBaseType_t queue_count = uxQueueMessagesWaiting(controller->action_queue_);
                                if (queue_count > 0) {
                                    ESP_LOGI(TAG, "Sequence completed, delaying %d milliseconds before next sequence (%d sequences remaining in queue)", 
                                             sequence_delay, queue_count);
                                    vTaskDelay(pdMS_TO_TICKS(sequence_delay));
                                }
                            }
                            // Free JSON memory
                            cJSON_Delete(json);
                        } else {
                            ESP_LOGE(TAG, "Servo sequence format error: 'a' is not an array");
                            cJSON_Delete(json);
                        }
                    } else {
                        // Get cJSON error info
                        const char* error_ptr = cJSON_GetErrorPtr();
                        int json_len = strlen(params.servo_sequence_json);
                        ESP_LOGE(TAG, "Failed to parse servo sequence JSON, length=%d, error at: %s", json_len, 
                                 error_ptr ? error_ptr : "unknown");
                        ESP_LOGE(TAG, "JSON content: %s", params.servo_sequence_json);
                    }
                } else {
                    // Execute predefined action
                    switch (params.action_type) {
                        case ACTION_WALK:
                            controller->drzobot_.Walk(params.steps, params.speed, params.direction,
                                                   params.amount);
                            break;
                        case ACTION_TURN:
                            controller->drzobot_.Turn(params.steps, params.speed, params.direction,
                                                   params.amount);
                            break;
                        case ACTION_JUMP:
                            controller->drzobot_.Jump(params.steps, params.speed);
                            break;
                        case ACTION_SWING:
                            controller->drzobot_.Swing(params.steps, params.speed, params.amount);
                            break;
                        case ACTION_MOONWALK:
                            controller->drzobot_.Moonwalker(params.steps, params.speed, params.amount,
                                                         params.direction);
                            break;
                        case ACTION_BEND:
                            controller->drzobot_.Bend(params.steps, params.speed, params.direction);
                            break;
                        case ACTION_SHAKE_LEG:
                            controller->drzobot_.ShakeLeg(params.steps, params.speed, params.direction);
                            break;
                        case ACTION_SIT:
                            controller->drzobot_.Sit();
                            break;
                        case ACTION_RADIO_CALISTHENICS:
                            if (controller->has_hands_) {
                                controller->drzobot_.RadioCalisthenics();
                            }
                            break;
                        case ACTION_MAGIC_CIRCLE:
                            if (controller->has_hands_) {
                                controller->drzobot_.MagicCircle();
                            }
                            break;
                        case ACTION_SHOWCASE:
                            controller->drzobot_.Showcase();
                            break;
                        case ACTION_UPDOWN:
                            controller->drzobot_.UpDown(params.steps, params.speed, params.amount);
                            break;
                        case ACTION_TIPTOE_SWING:
                            controller->drzobot_.TiptoeSwing(params.steps, params.speed, params.amount);
                            break;
                        case ACTION_JITTER:
                            controller->drzobot_.Jitter(params.steps, params.speed, params.amount);
                            break;
                        case ACTION_ASCENDING_TURN:
                            controller->drzobot_.AscendingTurn(params.steps, params.speed, params.amount);
                            break;
                        case ACTION_CRUSAITO:
                            controller->drzobot_.Crusaito(params.steps, params.speed, params.amount,
                                                       params.direction);
                            break;
                        case ACTION_FLAPPING:
                            controller->drzobot_.Flapping(params.steps, params.speed, params.amount,
                                                       params.direction);
                            break;
                        case ACTION_WHIRLWIND_LEG:
                            controller->drzobot_.WhirlwindLeg(params.steps, params.speed, params.amount);
                            break;
                        case ACTION_HANDS_UP:
                            if (controller->has_hands_) {
                                controller->drzobot_.HandsUp(params.speed, params.direction);
                            }
                            break;
                        case ACTION_HANDS_DOWN:
                            if (controller->has_hands_) {
                                controller->drzobot_.HandsDown(params.speed, params.direction);
                            }
                            break;
                        case ACTION_HAND_WAVE:
                            if (controller->has_hands_) {
                                controller->drzobot_.HandWave( params.direction);
                            }
                            break;
                        case ACTION_WINDMILL:
                            if (controller->has_hands_) {
                                controller->drzobot_.Windmill(params.steps, params.speed, params.amount);
                            }
                            break;
                        case ACTION_TAKEOFF:
                            if (controller->has_hands_) {
                                controller->drzobot_.Takeoff(params.steps, params.speed, params.amount);
                            }
                            break;
                        case ACTION_FITNESS:
                            if (controller->has_hands_) {
                                controller->drzobot_.Fitness(params.steps, params.speed, params.amount);
                            }
                            break;
                        case ACTION_GREETING:
                            if (controller->has_hands_) {
                                controller->drzobot_.Greeting(params.direction, params.steps);
                            }
                            break;
                        case ACTION_SHY:
                            if (controller->has_hands_) {
                                controller->drzobot_.Shy(params.direction, params.steps);
                            }
                            break;
                        case ACTION_HOME:
                            controller->drzobot_.Home(true);
                            break;
                        case ACTION_TEST_MOTOR: {
                            int connector = params.direction; // 0..5
                            if (connector >= 0 && connector < POCET_KONEKTORU) {
                                controller->drzobot_.WiggleServoPin((int)controller->konektory_[connector]);
                            }
                            break;
                        }
                        case ACTION_TEST_CONNECTOR: {
                            // Motor detection: wiggle one connector even when it is
                            // not currently mapped to any joint.
                            if (params.direction >= 0 && params.direction < POCET_KONEKTORU) {
                                controller->WiggleConnector(params.direction);
                            }
                            break;
                        }
                        case ACTION_HEAD_LOOK:
                            controller->drzobot_.HeadLook(params.direction, params.speed);
                            break;
                        case ACTION_HEAD_SHAKE:
                            controller->drzobot_.HeadShake(params.steps, params.speed);
                            break;
                        case ACTION_LOOK_AROUND:
                            controller->drzobot_.LookAround(params.speed);
                            break;
                        case ACTION_SHOW_TRIM:
                            controller->drzobot_.ShowTrim(params.direction);
                            break;
                        case ACTION_TEST_RANGE:
                            if (params.direction >= 0 && params.direction < POCET_KLOUBU) {
                                controller->drzobot_.SweepJoint(params.direction,
                                    controller->limity_[params.direction][0],
                                    controller->limity_[params.direction][1]);
                            }
                            break;
                    }
                    if(params.action_type != ACTION_SIT &&
                       params.action_type != ACTION_TEST_MOTOR &&
                        params.action_type != ACTION_TEST_CONNECTOR &&
                       params.action_type != ACTION_HEAD_LOOK &&
                       params.action_type != ACTION_SHOW_TRIM &&
                       params.action_type != ACTION_TEST_RANGE){
                        if (params.action_type != ACTION_HOME && params.action_type != ACTION_SERVO_SEQUENCE) {
                            UBaseType_t pending_actions =
                                uxQueueMessagesWaiting(controller->action_queue_);
                            // If there are more actions queued, don't return to home yet, to avoid "abrupt stop at end of action + immediate restart"
                            if (pending_actions == 0) {
                                controller->drzobot_.Home(params.action_type != ACTION_HANDS_UP);
                            }
                        }
                    }
                }
                controller->is_action_in_progress_ = false;
                konec_akce_ms = esp_timer_get_time() / 1000;
                // Calibration previews keep the joint held longer, so it can be looked at.
                vypnout_po_ms = (params.action_type == ACTION_SHOW_TRIM ||
                                 params.action_type == ACTION_TEST_MOTOR ||
                                 params.action_type == ACTION_TEST_CONNECTOR)
                                    ? SERVO_VYPNOUT_KALIBRACE_MS
                                    : SERVO_VYPNOUT_PO_MS;
                PowerManager::ResumeBatteryUpdate();  // Resume battery updates when action ends
                vTaskDelay(pdMS_TO_TICKS(20));
            }
        }
    }

    void StartActionTaskIfNeeded() {
        if (action_task_handle_ == nullptr) {
            xTaskCreate(ActionTask, "drzobot_action", 1024 * 3, this, configMAX_PRIORITIES - 1,
                        &action_task_handle_);
        }
    }

    void QueueAction(int action_type, int steps, int speed, int direction, int amount) {
        // Check hand actions
        if ((action_type >= ACTION_HANDS_UP && action_type <= ACTION_HAND_WAVE) || 
            (action_type == ACTION_WINDMILL) || (action_type == ACTION_TAKEOFF) || 
            (action_type == ACTION_FITNESS) || (action_type == ACTION_GREETING) ||
            (action_type == ACTION_SHY) || (action_type == ACTION_RADIO_CALISTHENICS) ||
            (action_type == ACTION_MAGIC_CIRCLE)) {
            if (!has_hands_) {
                ESP_LOGW(TAG, "Attempted to execute hand action, but robot has no hand servos configured");
                return;
            }
        }

        ESP_LOGI(TAG, "Action control: type=%d, steps=%d, speed=%d, direction=%d, amount=%d", action_type, steps,
                 speed, direction, amount);

        DrzobotActionParams params = {action_type, steps, speed, direction, amount, ""};
        // Never block the MCP handler: with a full queue it would stop answering everything.
        if (xQueueSend(action_queue_, &params, pdMS_TO_TICKS(200)) != pdTRUE) {
            ESP_LOGW(TAG, "Action queue full, dropping action %d", action_type);
        }
        StartActionTaskIfNeeded();
    }

    // Servo angle of a joint in its home position (must match Drzobot::Home / ShowTrim).
    static int HomeAngle(const std::string& kloub) {
        constexpr int kHandHome = 45;   // HAND_HOME_POSITION in drzobot_movements.cc
        if (kloub == "left_hand") return kHandHome;
        if (kloub == "right_hand") return 180 - kHandHome;
        return 90;
    }

    // Setup commands from the web (motor test, calibration) must respond at once,
    // not after a dance the model queued while talking.
    void PreemptActions() {
        if (!is_action_in_progress_ && uxQueueMessagesWaiting(action_queue_) == 0) {
            return;
        }
        ESP_LOGI(TAG, "Setup command: dropping running and queued actions");
        if (action_task_handle_ != nullptr) {
            vTaskDelete(action_task_handle_);
            action_task_handle_ = nullptr;
        }
        is_action_in_progress_ = false;
        PowerManager::ResumeBatteryUpdate();
        xQueueReset(action_queue_);
    }

    // Motor detection helper: wiggles one board connector. If the connector is
    // currently assigned to a joint, use its servo (keeps trim and limits);
    // otherwise attach a short-lived probe servo so a motor on an unmapped
    // connector still moves during detection.
    void WiggleConnector(int connector) {
        int pin = static_cast<int>(konektory_[connector]);
        if (pin < 0)
            return;
        if (drzobot_.HasPin(pin)) {
            drzobot_.WiggleServoPin(pin);
            return;
        }
        probe_.Detach();
        probe_.Attach(pin);
        probe_.SetTrim(0);
        probe_.SetLimits(60, 120);
        probe_.SetPosition(90);
        vTaskDelay(pdMS_TO_TICKS(500));
        probe_.SetPosition(115);
        vTaskDelay(pdMS_TO_TICKS(300));
        probe_.SetPosition(65);
        vTaskDelay(pdMS_TO_TICKS(300));
        probe_.SetPosition(90);
        vTaskDelay(pdMS_TO_TICKS(300));
        probe_.Detach();
    }

    // Returns "" when queued, otherwise an error for the caller (the model or the server
    // must know the movement will not happen – it used to answer true even when dropped).
    std::string QueueServoSequence(const char* servo_sequence_json) {
        if (servo_sequence_json == nullptr || servo_sequence_json[0] == '\0') {
            return "Error: empty sequence.";
        }
        int input_len = strlen(servo_sequence_json);
        constexpr int buffer_size = sizeof(DrzobotActionParams::servo_sequence_json);
        if (input_len >= buffer_size) {
            ESP_LOGE(TAG, "Sequence too long: %d, max %d", input_len, buffer_size - 1);
            return "Error: sequence is too long (max " + std::to_string(buffer_size - 1) +
                   " characters); split it into more calls.";
        }
        cJSON* json = cJSON_Parse(servo_sequence_json);
        bool ok = json != nullptr && cJSON_IsArray(cJSON_GetObjectItem(json, "a"));
        cJSON_Delete(json);
        if (!ok) {
            return "Error: sequence must be a JSON object with an 'a' array.";
        }

        DrzobotActionParams params = {ACTION_SERVO_SEQUENCE, 0, 0, 0, 0, ""};
        strncpy(params.servo_sequence_json, servo_sequence_json, sizeof(params.servo_sequence_json) - 1);
        params.servo_sequence_json[sizeof(params.servo_sequence_json) - 1] = '\0';
        ESP_LOGD(TAG, "Sequence queued: %s", params.servo_sequence_json);

        if (xQueueSend(action_queue_, &params, pdMS_TO_TICKS(200)) != pdTRUE) {
            ESP_LOGW(TAG, "Action queue full, dropping servo sequence");
            StartActionTaskIfNeeded();
            return "Error: movement queue is full, try again after the current movement.";
        }
        StartActionTaskIfNeeded();
        return "";
    }

    // ---- Servo-to-joint assignment (configured from the web UI, not by swapping wires) ----
    // Konektory = servo pins on the board in default wiring order. For each joint,
    // the connector number 0–5 is stored in NVS "drzobot_servo". If missing, defaults apply.
    static constexpr int POCET_KONEKTORU = 6;
    static constexpr int POCET_KLOUBU = 7;
    static constexpr const char* KLOUBY[POCET_KLOUBU] = {
        "left_leg", "right_leg", "left_foot", "right_foot", "left_hand", "right_hand", "neck"};
    gpio_num_t konektory_[POCET_KONEKTORU];
    int prirazeni_[POCET_KLOUBU];       // connector number, -1 = joint has no motor
    int pocet_serv_ = 6;                // number of connectors in use (1..max_serv_)
    int max_serv_ = 6;                  // how many connectors the board has

    // Each assigned connector 0..pocet-1 may be used at most once.
    static bool JePlatne(const int* p, int pocet) {
        bool videno[POCET_KONEKTORU] = {};
        for (int i = 0; i < POCET_KLOUBU; i++) {
            int c = p[i];
            if (c < -1 || c >= pocet) return false;
            if (c >= 0) {
                if (videno[c]) return false;
                videno[c] = true;
            }
        }
        return true;
    }

    void NactiPrirazeni(const HardwareConfig& hw) {
        const gpio_num_t piny[POCET_KONEKTORU] = {hw.left_leg_pin, hw.right_leg_pin, hw.left_foot_pin,
                                                  hw.right_foot_pin, hw.left_hand_pin, hw.right_hand_pin};
        bool vsechny_zapojene = true;
        for (int i = 0; i < POCET_KONEKTORU; i++) {
            konektory_[i] = piny[i];
            vsechny_zapojene = vsechny_zapojene && piny[i] != GPIO_NUM_NC;
        }
        // Default assignment: joints 0..5 = connector i, neck = -1
        for (int i = 0; i < POCET_KLOUBU; i++) {
            prirazeni_[i] = (i < POCET_KONEKTORU && piny[i] != GPIO_NUM_NC) ? i : -1;
        }
        if (!vsechny_zapojene) {
            // board missing some servos – reassignment not possible, defaults apply
            max_serv_ = pocet_serv_ = prirazeni_[4] < 0 || prirazeni_[5] < 0 ? 4 : 6;
            return;
        }
        Settings settings("drzobot_servo", false);
        int verze = settings.GetInt("verze", 0);
        if (verze == 2) {
            int pocet = settings.GetInt("pocet", 6);
            if (pocet < 0 || pocet > max_serv_) pocet = max_serv_;
            int ulozene[POCET_KLOUBU];
            for (int i = 0; i < POCET_KLOUBU; i++) {
                ulozene[i] = settings.GetInt(KLOUBY[i], i < POCET_KONEKTORU ? i : -1);
            }
            if (JePlatne(ulozene, pocet)) {
                memcpy(prirazeni_, ulozene, sizeof(prirazeni_));
                pocet_serv_ = pocet;
            } else {
                ESP_LOGW(TAG, "Servo assignment in NVS is invalid, using defaults");
            }
        } else {
            // Old format: pocet 4 or 6, joints 0..5 default i, hands -1 when pocet==4
            int pocet = settings.GetInt("pocet", 6);
            if (pocet != 4 && pocet != 6) pocet = 6;
            // (back then it was the number of joints, connectors could be any 0–5)
            int ulozene[POCET_KLOUBU];
            for (int i = 0; i < POCET_KLOUBU; i++) {
                ulozene[i] = i < POCET_KONEKTORU ? settings.GetInt(KLOUBY[i], i) : -1;
            }
            if (pocet == 4) {
                ulozene[4] = ulozene[5] = -1;       // hands were not present
            }
            if (JePlatne(ulozene, POCET_KONEKTORU)) {
                memcpy(prirazeni_, ulozene, sizeof(prirazeni_));
                // in the new sense: motors 1..N such that all used connectors are visible
                int nejvyssi = 0;
                for (int i = 0; i < POCET_KLOUBU; i++) {
                    nejvyssi = std::max(nejvyssi, prirazeni_[i] + 1);
                }
                pocet_serv_ = std::max(1, nejvyssi);
            } else {
                ESP_LOGW(TAG, "Servo assignment in NVS is invalid, using defaults");
            }
        }
    }

    gpio_num_t PinKloubu(int kloub) const {
        if (kloub < 0 || kloub >= POCET_KLOUBU) return GPIO_NUM_NC;
        return prirazeni_[kloub] < 0 ? GPIO_NUM_NC : konektory_[prirazeni_[kloub]];
    }

    // Properties one by one, so the large list doesn't sit entirely on the stack
    static PropertyList ServoProperties() {
        PropertyList pl;
        pl.AddProperty(Property("pocet", kPropertyTypeInteger, 6, 1, 6));
        for (int i = 0; i < POCET_KLOUBU; i++) {
            int def = (i == 6) ? -1 : i;
            pl.AddProperty(Property(KLOUBY[i], kPropertyTypeInteger, def, -1, 5));
        }
        return pl;
    }

    // Safe range of each joint's final servo angle (index as KLOUBY), default the full 0-180.
    int limity_[POCET_KLOUBU][2];

    void LoadLimitsFromNVS() {
        Settings settings("drzobot_limits", false);
        for (int i = 0; i < POCET_KLOUBU; i++) {
            int lo = settings.GetInt(std::string(KLOUBY[i]) + "_min", 0);
            int hi = settings.GetInt(std::string(KLOUBY[i]) + "_max", 180);
            if (lo < 0 || hi > 180 || hi - lo < 10) { lo = 0; hi = 180; }
            limity_[i][0] = lo;
            limity_[i][1] = hi;
            drzobot_.SetJointLimits(i, lo, hi);
        }
    }

    // Current trims of all joints (index as KLOUBY), including unsaved tries from the web.
    int trimy_[POCET_KLOUBU] = {0};

    void LoadTrimsFromNVS() {
        Settings settings("otto_trims", false);
        for (int i = 0; i < POCET_KLOUBU; i++) {
            trimy_[i] = settings.GetInt(KLOUBY[i], 0);
        }

        int left_leg = settings.GetInt("left_leg", 0);
        int right_leg = settings.GetInt("right_leg", 0);
        int left_foot = settings.GetInt("left_foot", 0);
        int right_foot = settings.GetInt("right_foot", 0);
        int left_hand = settings.GetInt("left_hand", 0);
        int right_hand = settings.GetInt("right_hand", 0);
        int neck = settings.GetInt("neck", 0);

        ESP_LOGI(TAG, "Loading trim settings from NVS: left_leg=%d, right_leg=%d, left_foot=%d, right_foot=%d, left_hand=%d, right_hand=%d, neck=%d",
                 left_leg, right_leg, left_foot, right_foot, left_hand, right_hand, neck);

        drzobot_.SetTrims(left_leg, right_leg, left_foot, right_foot, left_hand, right_hand);
        drzobot_.SetNeckTrim(neck);
    }

public:
    DrzobotController(const HardwareConfig& hw_config) {
        NactiPrirazeni(hw_config);
        drzobot_.Init(PinKloubu(0), PinKloubu(1), PinKloubu(2),
                      PinKloubu(3), PinKloubu(4), PinKloubu(5));
        drzobot_.InitNeck(PinKloubu(6));

        has_hands_ = (PinKloubu(4) != GPIO_NUM_NC && PinKloubu(5) != GPIO_NUM_NC);
        ESP_LOGI(TAG, "Drzobot: initialized %s hands, %s neck",
                 has_hands_ ? "with" : "without",
                 drzobot_.HasNeck() ? "with" : "without");
        ESP_LOGI(TAG, "Servo wiring (GPIO): LL=%d, RL=%d, LF=%d, RF=%d, LH=%d, RH=%d, Neck=%d",
                 PinKloubu(0), PinKloubu(1), PinKloubu(2),
                 PinKloubu(3), PinKloubu(4), PinKloubu(5), PinKloubu(6));

        LoadTrimsFromNVS();
        LoadLimitsFromNVS();

        action_queue_ = xQueueCreate(10, sizeof(DrzobotActionParams));

        QueueAction(ACTION_HOME, 1, 1000, 1, 0);  // direction=1 means reset hands

        RegisterMcpTools();
    }

    // Separate, so RegisterMcpTools doesn't exceed stack size limit
    // Properties one by one, so the large list doesn't sit entirely on the stack
    static PropertyList FaceProperties() {
        PropertyList pl;
        pl.AddProperty(Property("screen", kPropertyTypeInteger, 0xEDE4CF, 0, 0xFFFFFF));
        pl.AddProperty(Property("ink", kPropertyTypeInteger, 0x2A2724, 0, 0xFFFFFF));
        pl.AddProperty(Property("accent", kPropertyTypeInteger, 0xB4533C, 0, 0xFFFFFF));
        pl.AddProperty(Property("frame", kPropertyTypeInteger, 0x5E7D78, 0, 0xFFFFFF));
        pl.AddProperty(Property("eye_shape", kPropertyTypeInteger, 0, 0, 3));
        pl.AddProperty(Property("eye_size", kPropertyTypeInteger, 46, 16, 80));
        pl.AddProperty(Property("eye_gap", kPropertyTypeInteger, 44, 24, 80));
        pl.AddProperty(Property("highlight", kPropertyTypeInteger, 1, 0, 1));
        pl.AddProperty(Property("brows", kPropertyTypeInteger, 1, 0, 1));
        pl.AddProperty(Property("mouth", kPropertyTypeInteger, 2, 0, 3));
        pl.AddProperty(Property("cheeks", kPropertyTypeInteger, 0, 0, 1));
        pl.AddProperty(Property("frame_width", kPropertyTypeInteger, 6, 0, 16));
        pl.AddProperty(Property("line", kPropertyTypeInteger, 5, 2, 10));
        pl.AddProperty(Property("teeth", kPropertyTypeInteger, 0, 0, 3));
        pl.AddProperty(Property("nose", kPropertyTypeInteger, 0, 0, 4));
        pl.AddProperty(Property("ears", kPropertyTypeInteger, 0, 0, 6));
        pl.AddProperty(Property("whiskers", kPropertyTypeInteger, 0, 0, 1));
        pl.AddProperty(Property("ulozit", kPropertyTypeBoolean, false));
        return pl;
    }

    // ---------- Wi-Fi networks ----------
    // The robot remembers up to 10 networks and connects to the strongest known one in range
    // (the order in the list does not affect connection). Passwords are never returned.
    static int NajdiSit(const std::string& ssid) {
        const auto& seznam = SsidManager::GetInstance().GetSsidList();
        for (size_t i = 0; i < seznam.size(); i++) {
            if (seznam[i].ssid == ssid) return (int)i;
        }
        return -1;
    }

    int IndexKloubu(const std::string& jmeno) {
        for (int i = 0; i < POCET_KLOUBU; i++) {
            if (jmeno == KLOUBY[i]) return i;
        }
        return -1;
    }

    __attribute__((noinline)) void RegisterLimitTools(McpServer& mcp_server) {
        PropertyList pl;
        pl.AddProperty(Property("servo_type", kPropertyTypeString, "left_leg"));
        pl.AddProperty(Property("min", kPropertyTypeInteger, 0, 0, 180));
        pl.AddProperty(Property("max", kPropertyTypeInteger, 180, 0, 180));
        mcp_server.AddUserOnlyTool("self.drzobot.set_limits",
            "Saves the safe range (final servo angle 0-180) of one joint; no movement goes outside it.",
            pl,
            [this](const PropertyList& properties) -> ReturnValue {
                int i = IndexKloubu(properties["servo_type"].value<std::string>());
                if (i < 0) return "Error: unknown joint.";
                int lo = properties["min"].value<int>();
                int hi = properties["max"].value<int>();
                if (hi - lo < 10) return "Error: the range must be at least 10 degrees wide.";
                {
                    Settings settings("drzobot_limits", true);
                    settings.SetInt(std::string(KLOUBY[i]) + "_min", lo);
                    settings.SetInt(std::string(KLOUBY[i]) + "_max", hi);
                }
                limity_[i][0] = lo;
                limity_[i][1] = hi;
                drzobot_.SetJointLimits(i, lo, hi);
                ESP_LOGI(TAG, "Range of %s set to %d-%d", KLOUBY[i], lo, hi);
                return "Range saved.";
            });

        mcp_server.AddUserOnlyTool("self.drzobot.relax",
            "Turns a joint's servo off (no force, stops buzzing); servo_type 'all' = every servo. "
            "It turns on again with the next movement.",
            PropertyList({Property("servo_type", kPropertyTypeString, "all")}),
            [this](const PropertyList& properties) -> ReturnValue {
                std::string jmeno = properties["servo_type"].value<std::string>();
                int i = jmeno == "all" ? -1 : IndexKloubu(jmeno);
                if (jmeno != "all" && i < 0) return "Error: unknown joint.";
                PreemptActions();
                drzobot_.RelaxJoint(i);
                ESP_LOGI(TAG, "Servo off: %s", jmeno.c_str());
                return "Motor off.";
            });

        mcp_server.AddUserOnlyTool("self.drzobot.test_range",
            "Slowly moves one joint to both ends of its safe range and back, to check for rubbing.",
            PropertyList({Property("servo_type", kPropertyTypeString, "left_leg")}),
            [this](const PropertyList& properties) -> ReturnValue {
                int i = IndexKloubu(properties["servo_type"].value<std::string>());
                if (i < 0) return "Error: unknown joint.";
                if (prirazeni_[i] < 0) return "Error: this joint has no motor.";
                PreemptActions();
                QueueAction(ACTION_TEST_RANGE, 1, 0, i, 0);
                return "Testing range.";
            });
    }

    __attribute__((noinline)) void RegisterMotorTools(McpServer& mcp_server) {
        mcp_server.AddUserOnlyTool("self.drzobot.test_motor",
            "Tests one motor (connector 0-5).",
            PropertyList({Property("motor", kPropertyTypeInteger, 0, 0, 5)}),
            [this](const PropertyList& properties) -> ReturnValue {
                int motor = properties["motor"].value<int>();
                if (motor >= max_serv_) {
                    return "Error: board only has " + std::to_string(max_serv_) + " connectors.";
                }
                PreemptActions();
                QueueAction(ACTION_TEST_MOTOR, 1, 0, motor, 0);
                return "Moving motor " + std::to_string(motor + 1) + ".";
            });
    }

    __attribute__((noinline)) void RegisterMotorDetectTools(McpServer& mcp_server) {
        // Motor wiring detection wizard (web UI only, not for the model):
        // start -> wiggle connector 0; next -> save the answer for the previous
        // connector and wiggle the next one; save -> validate, write NVS mapping,
        // restart. Three arg-name spellings are accepted where relevant because
        // callers differ (web sends "answer"/"assignments", the docs use "zapojeni").
        mcp_server.AddUserOnlyTool(
            "self.drzobot.motor_detect_start",
            "Starts motor wiring detection: wiggles connector 0 and asks what part moved. " +
                std::string("Answer each prompt with motor_detect_next."),
            PropertyList(), [this](const PropertyList&) -> ReturnValue {
                PreemptActions();
                std::string result = motor_detect_.Start(max_serv_);
                if (motor_detect_.Hybat() >= 0) {
                    QueueAction(ACTION_TEST_CONNECTOR, 1, 0, motor_detect_.Hybat(), 0);
                }
                return result;
            });

        PropertyList next_props;
        next_props.AddProperty(Property("connector", kPropertyTypeInteger, 0, 6));
        next_props.AddProperty(Property("answer", kPropertyTypeString, std::string("")));
        next_props.AddProperty(Property("zapojeni", kPropertyTypeString, std::string("")));
        mcp_server.AddUserOnlyTool(
            "self.drzobot.motor_detect_next",
            "Saves the answer for the previous prompt and moves the connector whose index is "
            "given. " +
                std::string(
                    "Answer options: leva_noha, prava_noha, leve_chodidlo, prave_chodidlo, "
                    "leva_ruka, prava_ruka, hlava, nic. Re-sending the same connector re-runs "
                    "that wiggle."),
            next_props, [this](const PropertyList& properties) -> ReturnValue {
                int connector = properties["connector"].value<int>();
                std::string answer = properties["answer"].value<std::string>();
                if (answer.empty())
                    answer = properties["zapojeni"].value<std::string>();
                std::string result = motor_detect_.Dalsi(connector, answer);
                // Wiggle whichever connector the state machine selected: the next
                // one after an accepted answer, or the re-asked one on a retry.
                if (result.rfind("Error", 0) != 0 && motor_detect_.Hybat() >= 0) {
                    PreemptActions();
                    QueueAction(ACTION_TEST_CONNECTOR, 1, 0, motor_detect_.Hybat(), 0);
                }
                return result;
            });

        PropertyList save_props;
        save_props.AddProperty(Property("pocet", kPropertyTypeInteger, -1, -1, 6));
        save_props.AddProperty(
            Property("assignments", kPropertyTypeString, std::string("")).SetMaxLength(2048));
        save_props.AddProperty(
            Property("zapojeni", kPropertyTypeString, std::string("")).SetMaxLength(2048));
        mcp_server.AddUserOnlyTool(
            "self.drzobot.motor_detect_save",
            "Validates the detected wiring and saves the motor mapping permanently, " +
                std::string("then restarts the robot. Pass either the assignments object ") +
                "{\"left_leg\":0,...} or the zapojeni object from the final answer.",
            save_props, [this](const PropertyList& properties) -> ReturnValue {
                return motor_detect_.Ulozit(
                    properties["zapojeni"].value<std::string>(),
                    properties["assignments"].value<std::string>(), properties["pocet"].value<int>(),
                    max_serv_);
            });
    }

    __attribute__((noinline)) void RegisterWakeTools(McpServer& mcp_server) {
        mcp_server.AddUserOnlyTool("self.drzobot.get_wake_sensitivity",
            "Returns wake word sensitivity 1-5 (3 = model default).",
            PropertyList(),
            [](const PropertyList&) -> ReturnValue {
                Settings wake("drzobot_wake", false);
                return "{\"citlivost\":" + std::to_string(wake.GetInt("citlivost", 3)) + "}";
            });
        PropertyList pl;
        pl.AddProperty(Property("citlivost", kPropertyTypeInteger, 3, 1, 5));
        mcp_server.AddUserOnlyTool("self.drzobot.set_wake_sensitivity",
            "Sets wake word sensitivity 1 (fewer false wakes) - 5 (wakes easiest); "
            "applied immediately and remembered.",
            pl,
            [](const PropertyList& properties) -> ReturnValue {
                int level = properties["citlivost"].value<int>();
                {
                    Settings wake("drzobot_wake", true);
                    wake.SetInt("citlivost", level);
                }
                bool hned = Application::GetInstance().GetAudioService().SetWakeWordSensitivity(level);
                return hned ? "Wake word sensitivity set." : "Saved; applies after wake word starts.";
            });
    }

    __attribute__((noinline)) void RegisterColorTools(McpServer& mcp_server) {
        mcp_server.AddUserOnlyTool("self.drzobot.get_display_colors",
            "Returns display color settings: gamma 0-3, table 0-2, saturation in %.",
            PropertyList(),
            [this](const PropertyList&) -> ReturnValue {
                auto t = FaceDisplay()->GetColorTuning();
                return "{\"gamma\":" + std::to_string(t.gamma) + ",\"tabulka\":" +
                       std::to_string(t.tabulka) + ",\"sytost\":" + std::to_string(t.sytost) +
                       ",\"obnova\":" + std::to_string(t.obnova) + "}";
            });

        PropertyList pl;
        pl.AddProperty(Property("gamma", kPropertyTypeInteger, 2, 0, 3));
        pl.AddProperty(Property("tabulka", kPropertyTypeInteger, 0, 0, 2));
        pl.AddProperty(Property("sytost", kPropertyTypeInteger, 100, 50, 200));
        pl.AddProperty(Property("obnova", kPropertyTypeInteger, 111, 39, 119));
        pl.AddProperty(Property("save", kPropertyTypeBoolean, false));
        mcp_server.AddUserOnlyTool("self.drzobot.set_display_colors",
            "Sets display colors immediately (gamma 0-3, table 0-2, saturation 50-200 %, "
            "refresh 39-119 Hz); "
            "save = remember after restart.",
            pl,
            [this](const PropertyList& properties) -> ReturnValue {
                DrzobotEmojiDisplay::ColorTuning t;
                t.gamma = properties["gamma"].value<int>();
                t.tabulka = properties["tabulka"].value<int>();
                t.sytost = properties["sytost"].value<int>();
                t.obnova = properties["obnova"].value<int>();
                bool save = properties["save"].value<bool>();
                bool restart = FaceDisplay()->SetColorTuning(t, save);
                if (restart) return "Default display table will return after robot restart.";
                return save ? "Colors saved." : "Colors set (not saved yet).";
            });
    }

    __attribute__((noinline)) void RegisterLanguageTools(McpServer& mcp_server) {
        // Robot conversation language (which language the robot talks in, set on
        // the server web UI). The idle wake-hint label follows this language.
        mcp_server.AddUserOnlyTool(
            "self.drzobot.get_language",
            "Returns the robot conversation language as {\"jazyk\":\"cs-CZ\"}; "
            "an empty jazyk means the firmware build locale is used.",
            PropertyList(), [](const PropertyList&) -> ReturnValue {
                return "{\"jazyk\":\"" + RobotLanguage::Instance().Get() + "\"}";
            });

        PropertyList pl;
        pl.AddProperty(Property("jazyk", kPropertyTypeString, std::string("")));
        pl.AddProperty(Property("save", kPropertyTypeBoolean, true));
        mcp_server.AddUserOnlyTool(
            "self.drzobot.set_language",
            "Sets the robot conversation language: 'cs-CZ' or 'en-US' (a language "
            "name like 'czech' or 'english' also works); empty = follow firmware "
            "locale. Affects the idle hint label immediately; save = remember after restart.",
            pl, [this](const PropertyList& properties) -> ReturnValue {
                std::string jazyk = properties["jazyk"].value<std::string>();
                bool save = properties["save"].value<bool>();
                bool changed = RobotLanguage::Instance().Set(jazyk, save);
                if (changed) {
                    auto* display = FaceDisplay();
                    if (display != nullptr) {
                        display->RefreshIdleLabel();
                    }
                }
                if (!changed) {
                    return "Language unchanged.";
                }
                std::string current = RobotLanguage::Instance().Get();
                if (current.empty()) {
                    return "Language cleared; firmware build locale is used.";
                }
                return "Conversation language set to " + current +
                       (save ? " and saved." : " (not saved yet).");
            });
    }

    __attribute__((noinline)) void RegisterWifiTools(McpServer& mcp_server) {
        mcp_server.AddUserOnlyTool("self.drzobot.wifi_list",
            "List of saved Wi-Fi networks (without passwords) and the network the robot is connected to.",
            PropertyList(),
            [](const PropertyList&) -> ReturnValue {
                auto& wifi = WifiManager::GetInstance();
                cJSON* koren = cJSON_CreateObject();
                cJSON* site = cJSON_AddArrayToObject(koren, "site");
                for (const auto& sit : SsidManager::GetInstance().GetSsidList()) {
                    cJSON* p = cJSON_CreateObject();
                    cJSON_AddStringToObject(p, "ssid", sit.ssid.c_str());
                    cJSON_AddBoolToObject(p, "heslo", !sit.password.empty());
                    cJSON_AddNumberToObject(p, "kanal", sit.channel);
                    cJSON_AddItemToArray(site, p);
                }
                if (wifi.IsConnected()) {
                    cJSON_AddStringToObject(koren, "pripojeno", wifi.GetSsid().c_str());
                }
                cJSON_AddNumberToObject(koren, "max", 10);
                char* text = cJSON_PrintUnformatted(koren);
                std::string vysledek = text ? text : "{}";
                cJSON_free(text);
                cJSON_Delete(koren);
                return vysledek;
            });

        mcp_server.AddUserOnlyTool("self.drzobot.wifi_scan",
            "Scans Wi-Fi networks around the robot (2.4 GHz only, takes about 2 seconds). "
            "Strongest first; 'ulozena' marks networks the robot already knows.",
            PropertyList(),
            [](const PropertyList&) -> ReturnValue {
                auto& wifi = WifiManager::GetInstance();
                if (!wifi.IsConnected()) {
                    return "Error: robot is not connected to Wi-Fi, scanning is not possible now.";
                }
                auto okoli = wifi.ScanNearby();
                cJSON* koren = cJSON_CreateObject();
                cJSON* site = cJSON_AddArrayToObject(koren, "site");
                for (const auto& sit : okoli) {
                    cJSON* p = cJSON_CreateObject();
                    cJSON_AddStringToObject(p, "ssid", sit.ssid.c_str());
                    cJSON_AddNumberToObject(p, "rssi", sit.rssi);
                    cJSON_AddNumberToObject(p, "kanal", sit.channel);
                    cJSON_AddBoolToObject(p, "otevrena", sit.open);
                    cJSON_AddBoolToObject(p, "ulozena", NajdiSit(sit.ssid) >= 0);
                    cJSON_AddItemToArray(site, p);
                }
                char* text = cJSON_PrintUnformatted(koren);
                std::string vysledek = text ? text : "{}";
                cJSON_free(text);
                cJSON_Delete(koren);
                ESP_LOGI(TAG, "Wi-Fi scan: %d networks", (int)okoli.size());
                return vysledek;
            });

        PropertyList pridat;
        pridat.AddProperty(Property("ssid", kPropertyTypeString));
        pridat.AddProperty(Property("password", kPropertyTypeString, std::string("")));
        mcp_server.AddUserOnlyTool("self.drzobot.wifi_add",
            "Saves a Wi-Fi network (or changes the password of an already saved one). When the list is full (10), "
            "it forgets the oldest added one.",
            pridat,
            [](const PropertyList& properties) -> ReturnValue {
                std::string ssid = properties["ssid"].value<std::string>();
                std::string heslo = properties["password"].value<std::string>();
                if (ssid.empty() || ssid.size() > 32) {
                    return "Error: network name must be 1 to 32 characters.";
                }
                if (!heslo.empty() && (heslo.size() < 8 || heslo.size() > 63)) {
                    return "Error: Wi-Fi password must be 8 to 63 characters (leave empty for open network).";
                }
                bool nova = NajdiSit(ssid) < 0;
                SsidManager::GetInstance().AddSsid(ssid, heslo);
                ESP_LOGI(TAG, "Wi-Fi %s: %s", nova ? "added" : "changed", ssid.c_str());
                return nova ? "Network saved." : "Network password changed.";
            });

        PropertyList zapomenout;
        zapomenout.AddProperty(Property("ssid", kPropertyTypeString));
        mcp_server.AddUserOnlyTool("self.drzobot.wifi_forget",
            "Forgets a saved Wi-Fi network. The last saved network cannot be forgotten.",
            zapomenout,
            [](const PropertyList& properties) -> ReturnValue {
                std::string ssid = properties["ssid"].value<std::string>();
                auto& spravce = SsidManager::GetInstance();
                int i = NajdiSit(ssid);
                if (i < 0) {
                    return "Error: robot does not know this network.";
                }
                if (spravce.GetSsidList().size() <= 1) {
                    return "Error: it is the only saved network – without it the robot would not connect anymore.";
                }
                spravce.RemoveSsid(i);
                ESP_LOGI(TAG, "Wi-Fi forgotten: %s", ssid.c_str());
                return "Network forgotten.";
            });
    }

    __attribute__((noinline)) void RegisterFaceTools(McpServer& mcp_server) {
        // Face appearance – only for web (server does not offer it to the model)
        mcp_server.AddTool("self.drzobot.get_face", "Returns face appearance settings (JSON).",
            PropertyList(),
            [](const PropertyList& properties) -> ReturnValue {
                return FaceDisplay()->GetFaceStyle().ToJson();
            });

        mcp_server.AddTool("self.drzobot.set_face",
            "Sets face appearance. Colors as number 0xRRGGBB. ulozit=true saves it permanently.",
            FaceProperties(),
            [](const PropertyList& properties) -> ReturnValue {
                FaceStyle st;
                st.screen = properties["screen"].value<int>();
                st.ink = properties["ink"].value<int>();
                st.accent = properties["accent"].value<int>();
                st.frame = properties["frame"].value<int>();
                st.eye_shape = properties["eye_shape"].value<int>();
                st.eye_size = properties["eye_size"].value<int>();
                st.eye_gap = properties["eye_gap"].value<int>();
                st.highlight = properties["highlight"].value<int>();
                st.brows = properties["brows"].value<int>();
                st.mouth = properties["mouth"].value<int>();
                st.cheeks = properties["cheeks"].value<int>();
                st.frame_width = properties["frame_width"].value<int>();
                st.line = properties["line"].value<int>();
                st.teeth = properties["teeth"].value<int>();
                st.nose = properties["nose"].value<int>();
                st.ears = properties["ears"].value<int>();
                st.whiskers = properties["whiskers"].value<int>();
                bool ulozit = properties["ulozit"].value<bool>();
                FaceDisplay()->SetFaceStyle(st, ulozit);
                return ulozit ? "Face saved." : "Face set (not saved).";
            });

        // QR on the display – only for web (e.g. the address of the settings page for a phone)
        mcp_server.AddTool("self.drzobot.show_qr",
            "Shows a QR code over the face. text = what the QR contains (empty hides it), caption = "
            "short line below it, seconds = how long (0 = until hidden).",
            PropertyList({Property("text", kPropertyTypeString, std::string("")),
                          Property("caption", kPropertyTypeString, std::string("")),
                          Property("seconds", kPropertyTypeInteger, 60, 0, 600)}),
            [](const PropertyList& properties) -> ReturnValue {
                auto text = properties["text"].value<std::string>();
                auto caption = properties["caption"].value<std::string>();
                int seconds = properties["seconds"].value<int>();
                if (text.size() > 200) return "Error: text is too long for a QR code (max 200).";
                if (text.empty()) {
                    FaceDisplay()->HideQrCode();
                    return "QR hidden.";
                }
                if (!FaceDisplay()->ShowQrCode(text, caption, seconds * 1000)) {
                    return "Error: this firmware cannot draw QR codes.";
                }
                return "QR shown.";
            });

        mcp_server.AddTool("self.drzobot.face_emotion",
            "Shows an expression on the face: neutral, happy, laughing, sad, angry, sleepy, surprised, "
            "thinking, winking.",
            PropertyList({Property("emotion", kPropertyTypeString, std::string("neutral"))}),
            [](const PropertyList& properties) -> ReturnValue {
                auto e = properties["emotion"].value<std::string>();
                FaceDisplay()->SetEmotion(e.c_str());
                return true;
            });
    }

    void RegisterMcpTools() {
        auto& mcp_server = McpServer::GetInstance();

        ESP_LOGI(TAG, "Starting MCP tool registration...");

        // One tool for all movements (except custom sequences)
        mcp_server.AddTool("self.drzobot.action",
                           "Execute robot action. action: action name; provide corresponding parameters based on action type: direction: direction, 1=forward/left, -1=backward/right; 0=both sides simultaneously"
                           "steps: number of steps, 1-100; speed: action speed, 100-3000, smaller value is faster; amount: action amplitude, 0-170; arm_swing: arm swing amplitude, 0-170;"
                           "Basic actions: walk(requires steps/speed/direction/arm_swing), turn(requires steps/speed/direction/arm_swing), jump(requires steps/speed), "
                           "swing(requires steps/speed/amount), moonwalk(requires steps/speed/direction/amount), bend(requires steps/speed/direction), "
                           "shake_leg(requires steps/speed/direction), updown(requires steps/speed/amount), whirlwind_leg(requires steps/speed/amount);"
                           "Fixed actions: sit, showcase, home;"
                           "Head actions(requires neck servo): look_left, look_right, look_center, head_shake(requires steps/speed), look_around(requires speed);"
                           "Hand actions(requires hand servos): hands_up(requires speed/direction), hands_down(requires speed/direction), hand_wave(requires direction), "
                           "windmill(requires steps/speed/amount), takeoff(requires steps/speed/amount), fitness(requires steps/speed/amount), "
                           "greeting(requires direction/steps), shy(requires direction/steps), radio_calisthenics, magic_circle",
                           PropertyList({
                               Property("action", kPropertyTypeString, "sit"),
                               Property("steps", kPropertyTypeInteger, 3, 1, 100),
                               Property("speed", kPropertyTypeInteger, 700, 100, 3000),
                               Property("direction", kPropertyTypeInteger, 1, -1, 1),
                               Property("amount", kPropertyTypeInteger, 30, 0, 170),
                               Property("arm_swing", kPropertyTypeInteger, 50, 0, 170)
                           }),
                           [this](const PropertyList& properties) -> ReturnValue {
                               std::string action = properties["action"].value<std::string>();
                               // All parameters have default values, can be accessed directly
                               int steps = properties["steps"].value<int>();
                               int speed = properties["speed"].value<int>();
                               int direction = properties["direction"].value<int>();
                               int amount = properties["amount"].value<int>();
                               int arm_swing = properties["arm_swing"].value<int>();

                               // Basic movement actions (require legs)
                               if (action == "walk") {
                                   if (!drzobot_.HasLegs()) return "Error: robot does not have legs and feet connected.";
                                   QueueAction(ACTION_WALK, steps, speed, direction, arm_swing);
                                   return true;
                               } else if (action == "turn") {
                                   if (!drzobot_.HasLegs()) return "Error: robot does not have legs and feet connected.";
                                   QueueAction(ACTION_TURN, steps, speed, direction, arm_swing);
                                   return true;
                               } else if (action == "jump") {
                                   if (!drzobot_.HasLegs()) return "Error: robot does not have legs and feet connected.";
                                   QueueAction(ACTION_JUMP, steps, speed, 0, 0);
                                   return true;
                               } else if (action == "swing") {
                                   if (!drzobot_.HasLegs()) return "Error: robot does not have legs and feet connected.";
                                   QueueAction(ACTION_SWING, steps, speed, 0, amount);
                                   return true;
                               } else if (action == "moonwalk") {
                                   if (!drzobot_.HasLegs()) return "Error: robot does not have legs and feet connected.";
                                   QueueAction(ACTION_MOONWALK, steps, speed, direction, amount);
                                   return true;
                               } else if (action == "bend") {
                                   if (!drzobot_.HasLegs()) return "Error: robot does not have legs and feet connected.";
                                   QueueAction(ACTION_BEND, steps, speed, direction, 0);
                                   return true;
                               } else if (action == "shake_leg") {
                                   if (!drzobot_.HasLegs()) return "Error: robot does not have legs and feet connected.";
                                   QueueAction(ACTION_SHAKE_LEG, steps, speed, direction, 0);
                                   return true;
                               } else if (action == "updown") {
                                   if (!drzobot_.HasLegs()) return "Error: robot does not have legs and feet connected.";
                                   QueueAction(ACTION_UPDOWN, steps, speed, 0, amount);
                                   return true;
                               } else if (action == "whirlwind_leg") {
                                   if (!drzobot_.HasLegs()) return "Error: robot does not have legs and feet connected.";
                                   QueueAction(ACTION_WHIRLWIND_LEG, steps, speed, 0, amount);
                                   return true;
                               }
                               // Fixed actions
                               else if (action == "sit") {
                                   if (!drzobot_.HasLegs()) return "Error: robot does not have legs and feet connected.";
                                   QueueAction(ACTION_SIT, 1, 0, 0, 0);
                                   return true;
                               } else if (action == "showcase") {
                                   if (!drzobot_.HasLegs()) return "Error: robot does not have legs and feet connected.";
                                   QueueAction(ACTION_SHOWCASE, 1, 0, 0, 0);
                                   return true;
                               } else if (action == "home") {
                                   QueueAction(ACTION_HOME, 1, 1000, 1, 0);
                                   return true;
                               }
                               // Head actions
                               else if (action == "look_left") {
                                   if (!drzobot_.HasNeck()) return "Error: robot does not have a neck.";
                                   QueueAction(ACTION_HEAD_LOOK, 1, 600, LEFT, 0);
                                   return true;
                               } else if (action == "look_right") {
                                   if (!drzobot_.HasNeck()) return "Error: robot does not have a neck.";
                                   QueueAction(ACTION_HEAD_LOOK, 1, 600, RIGHT, 0);
                                   return true;
                               } else if (action == "look_center") {
                                   if (!drzobot_.HasNeck()) return "Error: robot does not have a neck.";
                                   QueueAction(ACTION_HEAD_LOOK, 1, 600, 0, 0);
                                   return true;
                               } else if (action == "head_shake") {
                                   if (!drzobot_.HasNeck()) return "Error: robot does not have a neck.";
                                   QueueAction(ACTION_HEAD_SHAKE, steps, speed, 0, 0);
                                   return true;
                               } else if (action == "look_around") {
                                   if (!drzobot_.HasNeck()) return "Error: robot does not have a neck.";
                                   QueueAction(ACTION_LOOK_AROUND, 1, speed, 0, 0);
                                   return true;
                               }
                               // Hand actions
                               else if (action == "hands_up") {
                                   if (!has_hands_) {
                                       return "Error: this action requires hand servos.";
                                   }
                                   QueueAction(ACTION_HANDS_UP, 1, speed, direction, 0);
                                   return true;
                               } else if (action == "hands_down") {
                                   if (!has_hands_) {
                                       return "Error: this action requires hand servos.";
                                   }
                                   QueueAction(ACTION_HANDS_DOWN, 1, speed, direction, 0);
                                   return true;
                               } else if (action == "hand_wave") {
                                   if (!has_hands_) {
                                       return "Error: this action requires hand servos.";
                                   }
                                   QueueAction(ACTION_HAND_WAVE, 1, 0, 0, direction);
                                   return true;
                               } else if (action == "windmill") {
                                   if (!has_hands_) {
                                       return "Error: this action requires hand servos.";
                                   }
                                   QueueAction(ACTION_WINDMILL, steps, speed, 0, amount);
                                   return true;
                               } else if (action == "takeoff") {
                                   if (!has_hands_) {
                                       return "Error: this action requires hand servos.";
                                   }
                                   QueueAction(ACTION_TAKEOFF, steps, speed, 0, amount);
                                   return true;
                               } else if (action == "fitness") {
                                   if (!has_hands_) {
                                       return "Error: this action requires hand servos.";
                                   }
                                   QueueAction(ACTION_FITNESS, steps, speed, 0, amount);
                                   return true;
                               } else if (action == "greeting") {
                                   if (!has_hands_) {
                                       return "Error: this action requires hand servos.";
                                   }
                                   QueueAction(ACTION_GREETING, steps, 0, direction, 0);
                                   return true;
                               } else if (action == "shy") {
                                   if (!has_hands_) {
                                       return "Error: this action requires hand servos.";
                                   }
                                   QueueAction(ACTION_SHY, steps, 0, direction, 0);
                                   return true;
                               } else if (action == "radio_calisthenics") {
                                   if (!drzobot_.HasLegs()) return "Error: robot does not have legs and feet connected.";
                                   if (!has_hands_) {
                                       return "Error: this action requires hand servos.";
                                   }
                                   QueueAction(ACTION_RADIO_CALISTHENICS, 1, 0, 0, 0);
                                   return true;
                               } else if (action == "magic_circle") {
                                   if (!drzobot_.HasLegs()) return "Error: robot does not have legs and feet connected.";
                                   if (!has_hands_) {
                                       return "Error: this action requires hand servos.";
                                   }
                                   QueueAction(ACTION_MAGIC_CIRCLE, 1, 0, 0, 0);
                                   return true;
                               } else {
                                   return "Error: invalid action name. Available actions: walk, turn, jump, swing, moonwalk, bend, shake_leg, updown, whirlwind_leg, sit, showcase, home, look_left, look_right, look_center, head_shake, look_around, hands_up, hands_down, hand_wave, windmill, takeoff, fitness, greeting, shy, radio_calisthenics, magic_circle";
                               }
                           });


        // Servo sequence tool (supports segmented sending, each send is one sequence, auto-queued for execution)
        mcp_server.AddTool(
            "self.drzobot.servo_sequences",
            "AI custom action programming (improvised actions). Supports segmented sequence sending: for more than 5 sequences, AI can call this tool multiple times consecutively, sending one short sequence each time; the system will automatically queue and execute them in order. Supports normal movement and oscillator modes."
            "Robot structure: both hands can swing up/down, both legs can adduct/abduct, both feet can flip up/down."
            "Servo description:"
            "ll(left leg): adduction/abduction, 0°=fully abducted, 90°=neutral, 180°=fully adducted;"
            "rl(right leg): adduction/abduction, 0°=fully adducted, 90°=neutral, 180°=fully abducted;"
            "lf(left foot): up/down flip, 0°=fully up, 90°=horizontal, 180°=fully down;"
            "rf(right foot): up/down flip, 0°=fully down, 90°=horizontal, 180°=fully up;"
            "lh(left hand): up/down swing, 0°=fully down, 90°=horizontal, 180°=fully up;"
            "rh(right hand): up/down swing, 0°=fully up, 90°=horizontal, 180°=fully down;"
            "nk(neck, normal mode only, ignored without a neck servo): head turn, 30°=right, 90°=straight ahead, 150°=left;"
            "Servos not listed in a sequence stay where they are."
            "sequence: a single sequence object, containing an 'a' action array, top-level optional parameter: "
            "'d'(delay in milliseconds after the sequence completes, used for pauses between sequences)."
            "Each action object contains:"
            "Normal mode: 's' servo position object (keys: ll/rl/lf/rf/lh/rh, values: 0-180 degrees), 'v' movement speed 100-3000 milliseconds (default 1000), 'd' post-action delay in milliseconds (default 0);"
            "Oscillator mode: 'osc' oscillator object, containing 'a' amplitude object (each servo amplitude 10-90 degrees, default 20 degrees), 'o' center angle object (each servo oscillation center absolute angle 0-180 degrees, default 90 degrees), 'ph' phase difference object (each servo phase difference, degrees, 0-360 degrees, default 0 degrees), 'p' period 100-3000 milliseconds (default 500), 'c' cycle count 0.1-20.0 (default 5.0);"
            "Usage: AI can call this tool multiple times consecutively, sending one sequence each time; the system will automatically queue and execute them in order."
            "Important: when oscillating left and right legs/feet, one foot must be at 90 degrees, otherwise the robot may be damaged. If sending multiple sequences (sequence count > 1), after completing all sequences, when homing is needed, AI should finally call the self.drzobot.home tool separately for homing; do not set homing parameters within the sequences."
            "Normal mode example: send 3 sequences, finally call home:"
            "1st call {\"sequence\":\"{\\\"a\\\":[{\\\"s\\\":{\\\"ll\\\":100},\\\"v\\\":1000}],\\\"d\\\":500}\"},"
            "2nd call {\"sequence\":\"{\\\"a\\\":[{\\\"s\\\":{\\\"ll\\\":90},\\\"v\\\":800}],\\\"d\\\":500}\"},"
            "3rd call {\"sequence\":\"{\\\"a\\\":[{\\\"s\\\":{\\\"ll\\\":80},\\\"v\\\":800}]}\"},"
            "Finally call the self.drzobot.home tool for homing."
            "Oscillator mode examples:"
            "Example 1 - both arms swinging synchronously: {\"sequence\":\"{\\\"a\\\":[{\\\"osc\\\":{\\\"a\\\":{\\\"lh\\\":30,\\\"rh\\\":30},\\\"o\\\":{\\\"lh\\\":90,\\\"rh\\\":-90},\\\"p\\\":500,\\\"c\\\":5.0}}],\\\"d\\\":0}\"};"
            "Example 2 - legs oscillating alternately (wave effect): {\"sequence\":\"{\\\"a\\\":[{\\\"osc\\\":{\\\"a\\\":{\\\"ll\\\":20,\\\"rl\\\":20},\\\"o\\\":{\\\"ll\\\":90,\\\"rl\\\":-90},\\\"ph\\\":{\\\"rl\\\":180},\\\"p\\\":600,\\\"c\\\":3.0}}],\\\"d\\\":0}\"};"
            "Example 3 - single leg oscillation with fixed foot (safe): {\"sequence\":\"{\\\"a\\\":[{\\\"osc\\\":{\\\"a\\\":{\\\"ll\\\":45},\\\"o\\\":{\\\"ll\\\":90,\\\"lf\\\":90},\\\"p\\\":400,\\\"c\\\":4.0}}],\\\"d\\\":0}\"};"
            "Example 4 - complex multi-servo oscillation (hands and legs): {\"sequence\":\"{\\\"a\\\":[{\\\"osc\\\":{\\\"a\\\":{\\\"lh\\\":25,\\\"rh\\\":25,\\\"ll\\\":15},\\\"o\\\":{\\\"lh\\\":90,\\\"rh\\\":90,\\\"ll\\\":90,\\\"lf\\\":90},\\\"ph\\\":{\\\"rh\\\":180},\\\"p\\\":800,\\\"c\\\":6.0}}],\\\"d\\\":500}\"};"
            "Example 5 - fast sway: {\"sequence\":\"{\\\"a\\\":[{\\\"osc\\\":{\\\"a\\\":{\\\"ll\\\":30,\\\"rl\\\":30},\\\"o\\\":{\\\"ll\\\":90,\\\"rl\\\":90},\\\"ph\\\":{\\\"rl\\\":180},\\\"p\\\":300,\\\"c\\\":10.0}}],\\\"d\\\":0}\"}.",
            PropertyList({Property("sequence", kPropertyTypeString,
                                   "{\"a\":[{\"s\":{\"ll\":90,\"rl\":90},\"v\":1000}]}")}),
            [this](const PropertyList& properties) -> ReturnValue {
                std::string sequence = properties["sequence"].value<std::string>();
                // Check if it is a JSON object (could be string format or already parsed object)
                // If sequence is a JSON string, use it directly; if it's an object string, also use it
                std::string chyba = QueueServoSequence(sequence.c_str());
                if (!chyba.empty()) return chyba;
                return true;
            });


        mcp_server.AddTool("self.drzobot.stop", "Immediately stop all actions and home.", PropertyList(),
                           [this](const PropertyList& properties) -> ReturnValue {
                               if (action_task_handle_ != nullptr) {
                                   vTaskDelete(action_task_handle_);
                                   action_task_handle_ = nullptr;
                               }
                               is_action_in_progress_ = false;
                               PowerManager::ResumeBatteryUpdate();  // Resume battery update when stopping action
                               xQueueReset(action_queue_);

                               QueueAction(ACTION_HOME, 1, 1000, 1, 0);
                               return true;
                           });

        mcp_server.AddTool(
            "self.drzobot.set_trim",
            "Calibrate a single servo position. Sets the trim parameter for the specified servo to adjust the robot's initial standing posture; the setting is saved permanently."
            "servo_type: servo type (left_leg/right_leg/left_foot/right_foot/left_hand/right_hand/neck); "
            "trim_value: shift from the joint's home angle in degrees; home + trim must stay within 0-180",
            PropertyList({Property("servo_type", kPropertyTypeString, "left_leg"),
                          Property("trim_value", kPropertyTypeInteger, 0, -180, 180),
                          Property("save", kPropertyTypeBoolean, true)}),
            [this](const PropertyList& properties) -> ReturnValue {
                std::string servo_type = properties["servo_type"].value<std::string>();
                int trim_value = properties["trim_value"].value<int>();
                // save=false: only try the angle (web preview); kept until restart or the next save.
                bool ulozit = properties["save"].value<bool>();

                ESP_LOGI(TAG, "Setting servo trim: %s = %d degrees", servo_type.c_str(), trim_value);

                // The web sets the absolute servo angle (0-180); the trim is its distance from home.
                int home = HomeAngle(servo_type);
                if (home + trim_value < 0 || home + trim_value > 180) {
                    return "Error: joint angle must be between 0 and 180 degrees.";
                }

                // Other joints keep their current trims (also unsaved tries) – reading them
                // from NVS here used to undo a try on another joint.
                int k = IndexKloubu(servo_type);
                if (k < 0) {
                    return "Error: invalid servo type, please use: left_leg, right_leg, left_foot, "
                           "right_foot, left_hand, right_hand, neck";
                }
                if ((k == 4 || k == 5) && !has_hands_) {
                    return "Error: robot does not have hand servos configured.";
                }
                if (k == 6 && !drzobot_.HasNeck()) {
                    return "Error: robot does not have a neck servo configured.";
                }
                trimy_[k] = trim_value;
                if (ulozit) {
                    Settings settings("otto_trims", true);
                    settings.SetInt(KLOUBY[k], trim_value);
                }
                int left_leg = trimy_[0], right_leg = trimy_[1], left_foot = trimy_[2],
                    right_foot = trimy_[3], left_hand = trimy_[4], right_hand = trimy_[5],
                    neck = trimy_[6];

                drzobot_.SetTrims(left_leg, right_leg, left_foot, right_foot, left_hand, right_hand);
                drzobot_.SetNeckTrim(neck);
                // Shows only the calibrated joint in a straight position (previously the robot jumped
                // and moved other motors as well).
                PreemptActions();
                QueueAction(ACTION_SHOW_TRIM, 1, 0, k, 0);

                if (!ulozit) {
                    return "Servo " + servo_type + " trim set to " + std::to_string(trim_value) +
                           " degrees, not saved yet.";
                }
                return "Servo " + servo_type + " trim set to " + std::to_string(trim_value) +
                       " degrees, saved permanently.";
            });

        // Servo mapping – only used by web (server does not offer it to the model)
        mcp_server.AddTool("self.drzobot.get_servo_map",
            "Returns which connector (0-5) drives which joint, and the GPIO of connectors.",
            PropertyList(),
            [this](const PropertyList& properties) -> ReturnValue {
                std::string json = "{\"prirazeni\":{";
                for (int i = 0; i < POCET_KLOUBU; i++) {
                    json += std::string(i ? "," : "") + "\"" + KLOUBY[i] + "\":" +
                            std::to_string(prirazeni_[i]);
                }
                json += "},\"konektory\":[";
                for (int i = 0; i < POCET_KONEKTORU; i++) {
                    json += std::string(i ? "," : "") + std::to_string((int)konektory_[i]);
                }
                return json + "],\"pocet\":" + std::to_string(pocet_serv_) +
                       ",\"max_pocet\":" + std::to_string(max_serv_) + "}";
            });

        mcp_server.AddTool("self.drzobot.set_servo_map",
            "Saves the number of motors (1-6) and which connector (0-5) drives "
            "which joint (including neck), then restarts the robot. Each connector can only be used once.",
            ServoProperties(),
            [this](const PropertyList& properties) -> ReturnValue {
                int pocet = properties["pocet"].value<int>();
                if (pocet < 1 || pocet > 6) {
                    return "Error: motor count must be 1 to 6.";
                }
                if (pocet > max_serv_) {
                    return "Error: board has only " + std::to_string(max_serv_) + " connectors.";
                }
                int nove[POCET_KLOUBU];
                for (int i = 0; i < POCET_KLOUBU; i++) {
                    nove[i] = properties[KLOUBY[i]].value<int>();
                }
                if (!JePlatne(nove, pocet)) {
                    return "Error: each connector can only drive one joint.";
                }
                {
                    Settings settings("drzobot_servo", true);
                    settings.SetInt("verze", 2);
                    settings.SetInt("pocet", pocet);
                    for (int i = 0; i < POCET_KLOUBU; i++) {
                        settings.SetInt(KLOUBY[i], nove[i]);
                    }
                }
                ESP_LOGI(TAG, "New servo wiring saved, restarting");
                // Servos can only be reconnected at startup – restart shortly after response.
                xTaskCreate([](void*) {
                    vTaskDelay(pdMS_TO_TICKS(800));
                    auto& app = Application::GetInstance();
                    app.Schedule([&app]() { app.Reboot(); });
                    vTaskDelete(nullptr);
                }, "restart_serva", 3072, nullptr, 5, nullptr);
                return "Wiring saved, robot is restarting.";
            });

        RegisterFaceTools(mcp_server);
        RegisterWifiTools(mcp_server);
        RegisterColorTools(mcp_server);
        RegisterLanguageTools(mcp_server);
        RegisterWakeTools(mcp_server);
        RegisterMotorTools(mcp_server);
        RegisterMotorDetectTools(mcp_server);
        RegisterLimitTools(mcp_server);

        mcp_server.AddTool("self.drzobot.get_trims", "Get current servo trim settings.", PropertyList(),
                           [this](const PropertyList& properties) -> ReturnValue {
                               Settings settings("otto_trims", false);

                               int left_leg = settings.GetInt("left_leg", 0);
                               int right_leg = settings.GetInt("right_leg", 0);
                               int left_foot = settings.GetInt("left_foot", 0);
                               int right_foot = settings.GetInt("right_foot", 0);
                               int left_hand = settings.GetInt("left_hand", 0);
                               int right_hand = settings.GetInt("right_hand", 0);
                               int neck = settings.GetInt("neck", 0);

                               std::string result =
                                   "{\"left_leg\":" + std::to_string(left_leg) +
                                   ",\"right_leg\":" + std::to_string(right_leg) +
                                   ",\"left_foot\":" + std::to_string(left_foot) +
                                   ",\"right_foot\":" + std::to_string(right_foot) +
                                   ",\"left_hand\":" + std::to_string(left_hand) +
                                   ",\"right_hand\":" + std::to_string(right_hand) +
                                   ",\"neck\":" + std::to_string(neck) +
                                   // home angle of each joint: absolute angle = home + trim
                                   ",\"home\":{\"left_leg\":90,\"right_leg\":90,\"left_foot\":90,"
                                   "\"right_foot\":90,\"left_hand\":" + std::to_string(HomeAngle("left_hand")) +
                                   ",\"right_hand\":" + std::to_string(HomeAngle("right_hand")) +
                                   ",\"neck\":90}";
                               result += ",\"limits\":{";
                               for (int i = 0; i < POCET_KLOUBU; i++) {
                                   result += std::string(i ? "," : "") + "\"" + KLOUBY[i] + "\":[" +
                                             std::to_string(limity_[i][0]) + "," +
                                             std::to_string(limity_[i][1]) + "]";
                               }
                               result += "}}";

                               ESP_LOGI(TAG, "Get trim settings: %s", result.c_str());
                               return result;
                           });

        mcp_server.AddTool("self.drzobot.get_status", "Get robot status, returns moving or idle.",
                           PropertyList(), [this](const PropertyList& properties) -> ReturnValue {
                               return is_action_in_progress_ ? "moving" : "idle";
                           });

        mcp_server.AddTool("self.battery.get_level", "Get robot battery level and charging status.", PropertyList(),
                           [](const PropertyList& properties) -> ReturnValue {
                               auto& board = Board::GetInstance();
                               int level = 0;
                               bool charging = false;
                               bool discharging = false;
                               board.GetBatteryLevel(level, charging, discharging);

                               std::string status =
                                   "{\"level\":" + std::to_string(level) +
                                   ",\"charging\":" + (charging ? "true" : "false") + "}";
                               return status;
                           });
                           
        mcp_server.AddTool("self.drzobot.get_ip", "Get robot WiFi IP address.", PropertyList(),
                           [](const PropertyList& properties) -> ReturnValue {
                               auto& wifi = WifiManager::GetInstance();
                               std::string ip = wifi.GetIpAddress();
                               if (ip.empty()) {
                                   return "{\"ip\":\"\",\"connected\":false}";
                               }
                               std::string status = "{\"ip\":\"" + ip + "\",\"connected\":true}";
                               return status;
                           });                           

        ESP_LOGI(TAG, "MCP tool registration complete.");
    }

    ~DrzobotController() {
        if (action_task_handle_ != nullptr) {
            vTaskDelete(action_task_handle_);
            action_task_handle_ = nullptr;
        }
        vQueueDelete(action_queue_);
    }
};

static DrzobotController* g_drzobot_controller = nullptr;

void InitializeDrzobotController(const HardwareConfig& hw_config) {
    if (g_drzobot_controller == nullptr) {
        g_drzobot_controller = new DrzobotController(hw_config);
        ESP_LOGI(TAG, "Drzobot controller ready, MCP tools registered.");
    }
}
