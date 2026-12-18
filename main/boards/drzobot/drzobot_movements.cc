#include "drzobot_movements.h"

#include <algorithm>
#include <cmath>

#include "freertos/idf_additions.h"
#include "oscillator.h"

static const char* TAG = "DrzobotMovements";

#define HAND_HOME_POSITION 45

namespace {
float EaseOutCubic(float t) {
    float inv = 1.0f - t;
    return 1.0f - inv * inv * inv;
}
}  // namespace

Drzobot::Drzobot() {
    is_drzobot_resting_ = false;
    has_hands_ = false;
    // Initialize all servo pins to -1 (not connected)
    for (int i = 0; i < SERVO_COUNT; i++) {
        servo_pins_[i] = -1;
        servo_trim_[i] = 0;
    }
}

Drzobot::~Drzobot() {
    DetachServos();
}

unsigned long IRAM_ATTR millis() {
    return (unsigned long)(esp_timer_get_time() / 1000ULL);
}

void Drzobot::Init(int left_leg, int right_leg, int left_foot, int right_foot, int left_hand,
                int right_hand) {
    servo_pins_[LEFT_LEG] = left_leg;
    servo_pins_[RIGHT_LEG] = right_leg;
    servo_pins_[LEFT_FOOT] = left_foot;
    servo_pins_[RIGHT_FOOT] = right_foot;
    servo_pins_[LEFT_HAND] = left_hand;
    servo_pins_[RIGHT_HAND] = right_hand;

    // Check if hand servos are present
    has_hands_ = (left_hand != -1 && right_hand != -1);

    AttachServos();
    is_drzobot_resting_ = false;
}

void Drzobot::InitNeck(int pin) {
    neck_pin_ = pin;
    if (pin != -1) {
        neck_.Attach(pin);
        neck_.SetTrim(neck_trim_);
        neck_.SetPosition(90);
    }
}

bool Drzobot::HasLegs() const {
    return servo_pins_[LEFT_LEG] != -1 && servo_pins_[RIGHT_LEG] != -1 &&
           servo_pins_[LEFT_FOOT] != -1 && servo_pins_[RIGHT_FOOT] != -1;
}

void Drzobot::SetJointLimits(int joint, int min_angle, int max_angle) {
    if (joint == SERVO_COUNT) {
        neck_.SetLimits(min_angle, max_angle);
    } else if (joint >= 0 && joint < SERVO_COUNT) {
        servo_[joint].SetLimits(min_angle, max_angle);
    }
}

void Drzobot::SweepJoint(int joint, int min_angle, int max_angle) {
    Oscillator* servo = nullptr;
    if (joint == SERVO_COUNT) {
        if (neck_pin_ != -1) servo = &neck_;
    } else if (joint >= 0 && joint < SERVO_COUNT && servo_pins_[joint] != -1) {
        servo = &servo_[joint];
    }
    if (servo == nullptr) return;
    if (GetRestState()) SetRestState(false);
    int trim = servo->GetTrim();
    int home = std::min(std::max(servo->GetPosition() + trim, min_angle), max_angle);
    // 2 degrees every 25 ms = about 80 degrees per second, slow enough to see and hear rubbing
    auto move = [&](int from, int to) {
        int step = from < to ? 2 : -2;
        for (int a = from; step > 0 ? a < to : a > to; a += step) {
            servo->SetPosition(a - trim);
            vTaskDelay(pdMS_TO_TICKS(25));
        }
        servo->SetPosition(to - trim);
        vTaskDelay(pdMS_TO_TICKS(400));
    };
    move(home, min_angle);
    move(min_angle, max_angle);
    move(max_angle, home);
}

void Drzobot::SetNeckTrim(int trim) {
    neck_trim_ = trim;
    if (neck_pin_ != -1) {
        neck_.SetTrim(trim);
    }
}

///////////////////////////////////////////////////////////////////
//-- ATTACH & DETACH FUNCTIONS ----------------------------------//
///////////////////////////////////////////////////////////////////
void Drzobot::AttachServos() {
    for (int i = 0; i < SERVO_COUNT; i++) {
        if (servo_pins_[i] != -1) {
            servo_[i].Attach(servo_pins_[i]);
        }
    }
    if (neck_pin_ != -1) {
        neck_.Attach(neck_pin_);
        neck_.SetTrim(neck_trim_);
    }
}

bool Drzobot::HasPin(int pin) const {
    if (pin < 0)
        return false;
    for (int i = 0; i < SERVO_COUNT; i++) {
        if (servo_pins_[i] == pin)
            return true;
    }
    return pin == neck_pin_;
}

void Drzobot::RelaxJoint(int joint) {
    for (int i = 0; i < SERVO_COUNT; i++) {
        if ((joint == -1 || joint == i) && servo_pins_[i] != -1) {
            servo_[i].Detach();
        }
    }
    if ((joint == -1 || joint == SERVO_COUNT) && neck_pin_ != -1) {
        neck_.Detach();
    }
}

// Pause between re-energizing two servos after they were turned off.
static constexpr int SERVO_WAKE_STAGGER_MS = 100;

void Drzobot::WakeServos() {
    // A relaxed servo has sagged; Attach() alone gives it no pulse, so the first move
    // after waking made all of them snap back at full current at once. On a weak
    // battery that dipped the supply into brownout, or just above it into a corrupted
    // heap and a panic (serial log 2026-12-13). So each servo is caught at its last
    // position on its own, a moment apart. Only runs after the idle power-off.
    bool prvni = true;
    auto probud = [&prvni](Oscillator& servo, int pin, int trim) {
        if (pin == -1 || servo.IsAttached()) {
            return;
        }
        if (!prvni) {
            vTaskDelay(pdMS_TO_TICKS(SERVO_WAKE_STAGGER_MS));
        }
        prvni = false;
        servo.Attach(pin);
        servo.SetTrim(trim);
        servo.SetPosition(servo.GetPosition());
    };
    for (int i = 0; i < SERVO_COUNT; i++) {
        probud(servo_[i], servo_pins_[i], servo_trim_[i]);
    }
    probud(neck_, neck_pin_, neck_trim_);
}

void Drzobot::DetachServos() {
    for (int i = 0; i < SERVO_COUNT; i++) {
        if (servo_pins_[i] != -1) {
            servo_[i].Detach();
        }
    }
    if (neck_pin_ != -1) {
        neck_.Detach();
    }
}

///////////////////////////////////////////////////////////////////
//-- OSCILLATORS TRIMS ------------------------------------------//
///////////////////////////////////////////////////////////////////
void Drzobot::SetTrims(int left_leg, int right_leg, int left_foot, int right_foot, int left_hand,
                    int right_hand) {
    servo_trim_[LEFT_LEG] = left_leg;
    servo_trim_[RIGHT_LEG] = right_leg;
    servo_trim_[LEFT_FOOT] = left_foot;
    servo_trim_[RIGHT_FOOT] = right_foot;

    if (has_hands_) {
        servo_trim_[LEFT_HAND] = left_hand;
        servo_trim_[RIGHT_HAND] = right_hand;
    }

    for (int i = 0; i < SERVO_COUNT; i++) {
        if (servo_pins_[i] != -1) {
            servo_[i].SetTrim(servo_trim_[i]);
        }
    }
}

///////////////////////////////////////////////////////////////////
//-- BASIC MOTION FUNCTIONS -------------------------------------//
///////////////////////////////////////////////////////////////////
void Drzobot::GetPositions(int positions[SERVO_COUNT]) {
    for (int i = 0; i < SERVO_COUNT; i++) {
        positions[i] = servo_[i].GetPosition();
    }
}

void Drzobot::MoveServos(int time, int servo_target[], int neck_target) {
    if (GetRestState() == true) {
        SetRestState(false);
    }
    const bool neck = neck_pin_ != -1 && neck_target >= 0;
    if (neck) neck_target = std::min(neck_target, 180);

    if (time <= 10) {
        for (int i = 0; i < SERVO_COUNT; i++) {
            if (servo_pins_[i] != -1) {
                servo_[i].SetPosition(servo_target[i]);
            }
        }
        if (neck) neck_.SetPosition(neck_target);
        vTaskDelay(pdMS_TO_TICKS(time));
        return;
    }

    int start[SERVO_COUNT];
    for (int i = 0; i < SERVO_COUNT; i++) {
        start[i] = servo_[i].GetPosition();
    }
    const int neck_start = neck_.GetPosition();

    int steps = std::max(1, time / 10);
    for (int step = 1; step <= steps; step++) {
        float t = static_cast<float>(step) / static_cast<float>(steps);
        float eased_t = EaseOutCubic(t);
        for (int i = 0; i < SERVO_COUNT; i++) {
            if (servo_pins_[i] != -1) {
                float interpolated =
                    start[i] + (servo_target[i] - start[i]) * eased_t;
                servo_[i].SetPosition(static_cast<int>(std::round(interpolated)));
            }
        }
        if (neck) {
            neck_.SetPosition(static_cast<int>(
                std::round(neck_start + (neck_target - neck_start) * eased_t)));
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    for (int i = 0; i < SERVO_COUNT; i++) {
        if (servo_pins_[i] != -1) {
            servo_[i].SetPosition(servo_target[i]);
        }
    }
    if (neck) neck_.SetPosition(neck_target);
}

void Drzobot::MoveSingle(int position, int servo_number) {
    if (position > 180)
        position = 90;
    if (position < 0)
        position = 90;

    if (GetRestState() == true) {
        SetRestState(false);
    }

    if (servo_number >= 0 && servo_number < SERVO_COUNT && servo_pins_[servo_number] != -1) {
        servo_[servo_number].SetPosition(position);
    }
}

void Drzobot::OscillateServos(int amplitude[SERVO_COUNT], int offset[SERVO_COUNT], int period,
                           double phase_diff[SERVO_COUNT], float cycle = 1) {
    for (int i = 0; i < SERVO_COUNT; i++) {
        if (servo_pins_[i] != -1) {
            servo_[i].SetO(offset[i]);
            servo_[i].SetA(amplitude[i]);
            servo_[i].SetT(period);
            servo_[i].SetPh(phase_diff[i]);
        }
    }

    double ref = millis();
    double end_time = period * cycle + ref;

    while (millis() < end_time) {
        for (int i = 0; i < SERVO_COUNT; i++) {
            if (servo_pins_[i] != -1) {
                servo_[i].Refresh();
            }
        }
        vTaskDelay(5);
    }
    vTaskDelay(pdMS_TO_TICKS(10));
}

void Drzobot::Execute(int amplitude[SERVO_COUNT], int offset[SERVO_COUNT], int period,
                   double phase_diff[SERVO_COUNT], float steps = 1.0) {
    if (GetRestState() == true) {
        SetRestState(false);
    }

    int cycles = (int)steps;

    //-- Execute complete cycles
    if (cycles >= 1)
        for (int i = 0; i < cycles; i++)
            OscillateServos(amplitude, offset, period, phase_diff);

    //-- Execute the final not complete cycle
    OscillateServos(amplitude, offset, period, phase_diff, (float)steps - cycles);
    vTaskDelay(pdMS_TO_TICKS(10));
}

//---------------------------------------------------------
//-- Execute2: Use absolute angles as oscillation centers
//--  Parameters:
//--    amplitude: Amplitude array (oscillation magnitude for each servo)
//--    center_angle: Absolute angle array (0-180 degrees), used as the oscillation center
//--    period: Period (milliseconds)
//--    phase_diff: Phase difference array (radians)
//--    steps: Number of steps/cycles (can be fractional)
//---------------------------------------------------------
void Drzobot::Execute2(int amplitude[SERVO_COUNT], int center_angle[SERVO_COUNT], int period,
                    double phase_diff[SERVO_COUNT], float steps = 1.0) {
    if (GetRestState() == true) {
        SetRestState(false);
    }

    // Convert absolute angles to offsets (offset = center_angle - 90)
    int offset[SERVO_COUNT];
    for (int i = 0; i < SERVO_COUNT; i++) {
        offset[i] = center_angle[i] - 90;
    }

    int cycles = (int)steps;

    //-- Execute complete cycles
    if (cycles >= 1)
        for (int i = 0; i < cycles; i++)
            OscillateServos(amplitude, offset, period, phase_diff);

    //-- Execute the final not complete cycle
    OscillateServos(amplitude, offset, period, phase_diff, (float)steps - cycles);
    vTaskDelay(pdMS_TO_TICKS(10));
}

///////////////////////////////////////////////////////////////////
//-- HOME = Drzobot at rest position -------------------------------//
///////////////////////////////////////////////////////////////////
void Drzobot::Home(bool hands_down) {
    if (is_drzobot_resting_ == false) {  // Go to rest position only if necessary
        // Prepare initial position values for all servos
        int homes[SERVO_COUNT];
        int max_delta = 0;
        for (int i = 0; i < SERVO_COUNT; i++) {
            if (i == LEFT_HAND || i == RIGHT_HAND) {
                if (hands_down) {
                    // If hands need to be reset, set to default values
                    if (i == LEFT_HAND) {
                        homes[i] = HAND_HOME_POSITION;
                    } else {                                  // RIGHT_HAND
                        homes[i] = 180 - HAND_HOME_POSITION;  // Mirrored position for the right hand
                    }
                } else {
                    // If hands do not need to be reset, keep current position
                    homes[i] = servo_[i].GetPosition();
                }
            } else {
                // Leg and foot servos are always reset
                homes[i] = 90;
            }

            if (servo_pins_[i] != -1) {
                max_delta = std::max(max_delta, std::abs(homes[i] - servo_[i].GetPosition()));
            }
        }

        // The larger the displacement, the longer the homing time, to avoid a "sudden stop" feel at the end
        int home_time = std::clamp(500 + max_delta * 9, 500, 1700);
        MoveServos(home_time, homes);
        if (neck_pin_ != -1) {
            MoveNeck(90, home_time);   // MoveNeck cancels the resting state – it will be set after it
        }
        is_drzobot_resting_ = true;
    }

    vTaskDelay(pdMS_TO_TICKS(200));
}

void Drzobot::MoveNeck(int angle, int time) {
    if (neck_pin_ == -1) return;
    if (GetRestState() == true) {
        SetRestState(false);
    }
    angle = std::min(std::max(angle, 0), 180);
    if (time <= 10) {
        neck_.SetPosition(angle);
        vTaskDelay(pdMS_TO_TICKS(time));
        return;
    }
    int start = neck_.GetPosition();
    int steps = std::max(1, time / 10);
    for (int step = 1; step <= steps; step++) {
        float t = static_cast<float>(step) / static_cast<float>(steps);
        float eased_t = EaseOutCubic(t);
        float interpolated = start + (angle - start) * eased_t;
        neck_.SetPosition(static_cast<int>(std::round(interpolated)));
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    neck_.SetPosition(angle);
}

void Drzobot::HeadLook(int dir, int period) {
    if (neck_pin_ == -1) return;
    int target = 90;
    if (dir == LEFT) target = 150;
    else if (dir == RIGHT) target = 30;
    MoveNeck(target, period);
}

void Drzobot::HeadShake(int steps, int period) {
    if (neck_pin_ == -1) return;
    int step_time = std::max(150, period / 2);   // one head turn from one side to the other
    for (int i = 0; i < steps; i++) {
        MoveNeck(60, step_time);
        MoveNeck(120, step_time);
    }
    MoveNeck(90, step_time);
}

void Drzobot::LookAround(int period) {
    if (neck_pin_ == -1) return;
    MoveNeck(150, period);
    vTaskDelay(pdMS_TO_TICKS(400));
    MoveNeck(30, period);
    vTaskDelay(pdMS_TO_TICKS(400));
    MoveNeck(90, period);
}

void Drzobot::WiggleServoPin(int pin) {
    // Check if pin belongs to one of the six joints
    for (int i = 0; i < SERVO_COUNT; i++) {
        if (servo_pins_[i] == pin) {
            int start = servo_[i].GetPosition();
            servo_[i].SetPosition(std::min(180, start + 25));
            vTaskDelay(pdMS_TO_TICKS(300));
            servo_[i].SetPosition(std::max(0, start - 25));
            vTaskDelay(pdMS_TO_TICKS(300));
            servo_[i].SetPosition(start);
            vTaskDelay(pdMS_TO_TICKS(300));
            return;
        }
    }
    // Check neck
    if (pin == neck_pin_) {
        int start = neck_.GetPosition();
        neck_.SetPosition(std::min(180, start + 25));
        vTaskDelay(pdMS_TO_TICKS(300));
        neck_.SetPosition(std::max(0, start - 25));
        vTaskDelay(pdMS_TO_TICKS(300));
        neck_.SetPosition(start);
        vTaskDelay(pdMS_TO_TICKS(300));
        return;
    }
    // Pin not used by any joint – create a temporary Oscillator
    {
        Oscillator tmp;
        tmp.Attach(pin);
        tmp.SetPosition(90);
        vTaskDelay(pdMS_TO_TICKS(300));
        tmp.SetPosition(115);
        vTaskDelay(pdMS_TO_TICKS(300));
        tmp.SetPosition(65);
        vTaskDelay(pdMS_TO_TICKS(300));
        tmp.SetPosition(90);
        vTaskDelay(pdMS_TO_TICKS(300));
        tmp.Detach();
    }
}

void Drzobot::ShowTrim(int joint) {
    if (joint == SERVO_COUNT) {
        MoveNeck(90, 300);
        return;
    }
    if (joint < 0 || joint >= SERVO_COUNT) return;
    int poloha = 90;
    if (joint == LEFT_HAND) poloha = HAND_HOME_POSITION;
    if (joint == RIGHT_HAND) poloha = 180 - HAND_HOME_POSITION;
    MoveSingle(poloha, joint);
    vTaskDelay(pdMS_TO_TICKS(200));
}

bool Drzobot::GetRestState() {
    return is_drzobot_resting_;
}

void Drzobot::SetRestState(bool state) {
    is_drzobot_resting_ = state;
}

///////////////////////////////////////////////////////////////////
//-- PREDETERMINED MOTION SEQUENCES -----------------------------//
///////////////////////////////////////////////////////////////////
//-- Drzobot movement: Jump
//--  Parameters:
//--    steps: Number of steps
//--    T: Period
//---------------------------------------------------------
void Drzobot::Jump(float steps, int period) {
    int up[SERVO_COUNT] = {90, 90, 150, 30, HAND_HOME_POSITION, 180 - HAND_HOME_POSITION};
    MoveServos(period, up);
    int down[SERVO_COUNT] = {90, 90, 90, 90, HAND_HOME_POSITION, 180 - HAND_HOME_POSITION};
    MoveServos(period, down);
}

//---------------------------------------------------------
//-- Drzobot gait: Walking  (forward or backward)
//--  Parameters:
//--    * steps:  Number of steps
//--    * T : Period
//--    * Dir: Direction: FORWARD / BACKWARD
//--    * amount: Hand swing amplitude, 0 means no swing
//---------------------------------------------------------
void Drzobot::Walk(float steps, int period, int dir, int amount) {
    //-- Oscillator parameters for walking
    //-- Hip sevos are in phase
    //-- Feet servos are in phase
    //-- Hip and feet are 90 degrees out of phase
    //--      -90 : Walk forward
    //--       90 : Walk backward
    //-- Feet servos also have the same offset (for tiptoe a little bit)
    int A[SERVO_COUNT] = {30, 30, 30, 30, 0, 0};
    int O[SERVO_COUNT] = {0, 0, 5, -5, HAND_HOME_POSITION - 90, HAND_HOME_POSITION};
    double phase_diff[SERVO_COUNT] = {0, 0, DEG2RAD(dir * -90), DEG2RAD(dir * -90), 0, 0};

    // If amount > 0 and hand servos are present, set hand amplitude and phase
    if (amount > 0 && has_hands_) {
        // Arm amplitude uses the provided amount parameter
        A[LEFT_HAND] = amount;
        A[RIGHT_HAND] = amount;

        // Left hand in phase with right leg, right hand in phase with left leg, for natural arm swing while walking
        phase_diff[LEFT_HAND] = phase_diff[RIGHT_LEG];  // Left hand in phase with right leg
        phase_diff[RIGHT_HAND] = phase_diff[LEFT_LEG];  // Right hand in phase with left leg
    } else {
        A[LEFT_HAND] = 0;
        A[RIGHT_HAND] = 0;
    }

    //-- Let's oscillate the servos!
    Execute(A, O, period, phase_diff, steps);
}

//---------------------------------------------------------
//-- Drzobot gait: Turning (left or right)
//--  Parameters:
//--   * Steps: Number of steps
//--   * T: Period
//--   * Dir: Direction: LEFT / RIGHT
//--   * amount: Hand swing amplitude, 0 means no swing
//---------------------------------------------------------
void Drzobot::Turn(float steps, int period, int dir, int amount) {
    //-- Same coordination than for walking (see Drzobot::walk)
    //-- The Amplitudes of the hip's oscillators are not igual
    //-- When the right hip servo amplitude is higher, the steps taken by
    //--   the right leg are bigger than the left. So, the robot describes an
    //--   left arc
    int A[SERVO_COUNT] = {30, 30, 30, 30, 0, 0};
    int O[SERVO_COUNT] = {0, 0, 5, -5, HAND_HOME_POSITION - 90, HAND_HOME_POSITION};
    double phase_diff[SERVO_COUNT] = {0, 0, DEG2RAD(-90), DEG2RAD(-90), 0, 0};

    if (dir == LEFT) {
        A[0] = 30;  //-- Left hip servo
        A[1] = 0;   //-- Right hip servo
    } else {
        A[0] = 0;
        A[1] = 30;
    }

    // If amount > 0 and hand servos are present, set hand amplitude and phase
    if (amount > 0 && has_hands_) {
        // Arm amplitude uses the provided amount parameter
        A[LEFT_HAND] = amount;
        A[RIGHT_HAND] = amount;

        // Arm swing phase during turning: left hand in phase with left leg, right hand in phase with right leg, to enhance the turning effect
        phase_diff[LEFT_HAND] = phase_diff[LEFT_LEG];    // Left hand in phase with left leg
        phase_diff[RIGHT_HAND] = phase_diff[RIGHT_LEG];  // Right hand in phase with right leg
    } else {
        A[LEFT_HAND] = 0;
        A[RIGHT_HAND] = 0;
    }

    //-- Let's oscillate the servos!
    Execute(A, O, period, phase_diff, steps);
}

//---------------------------------------------------------
//-- Drzobot gait: Lateral bend
//--  Parameters:
//--    steps: Number of bends
//--    T: Period of one bend
//--    dir: RIGHT=Right bend LEFT=Left bend
//---------------------------------------------------------
void Drzobot::Bend(int steps, int period, int dir) {
    // Parameters of all the movements. Default: Left bend
    int bend1[SERVO_COUNT] = {90, 90, 62, 35, HAND_HOME_POSITION, 180 - HAND_HOME_POSITION};
    int bend2[SERVO_COUNT] = {90, 90, 62, 105, HAND_HOME_POSITION, 180 - HAND_HOME_POSITION};
    int homes[SERVO_COUNT] = {90, 90, 90, 90, HAND_HOME_POSITION, 180 - HAND_HOME_POSITION};

    // Time of one bend, constrained in order to avoid movements too fast.
    // T=max(T, 600);
    // Changes in the parameters if right direction is chosen
    if (dir == -1) {
        bend1[2] = 180 - 35;
        bend1[3] = 180 - 60;  // Not 65. Drzobot is unbalanced
        bend2[2] = 180 - 105;
        bend2[3] = 180 - 60;
    }

    // Time of the bend movement. Fixed parameter to avoid falls
    int T2 = 800;

    // Bend movement
    for (int i = 0; i < steps; i++) {
        MoveServos(T2 / 2, bend1);
        MoveServos(T2 / 2, bend2);
        vTaskDelay(pdMS_TO_TICKS(period * 0.8));
        MoveServos(500, homes);
    }
}

//---------------------------------------------------------
//-- Drzobot gait: Shake a leg
//--  Parameters:
//--    steps: Number of shakes
//--    T: Period of one shake
//--    dir: RIGHT=Right leg LEFT=Left leg
//---------------------------------------------------------
void Drzobot::ShakeLeg(int steps, int period, int dir) {
    // This variable change the amount of shakes
    int numberLegMoves = 2;

    // Parameters of all the movements. Default: Right leg
    int shake_leg1[SERVO_COUNT] = {90, 90, 58, 35, HAND_HOME_POSITION, 180 - HAND_HOME_POSITION};
    int shake_leg2[SERVO_COUNT] = {90, 90, 58, 120, HAND_HOME_POSITION, 180 - HAND_HOME_POSITION};
    int shake_leg3[SERVO_COUNT] = {90, 90, 58, 60, HAND_HOME_POSITION, 180 - HAND_HOME_POSITION};
    int homes[SERVO_COUNT] = {90, 90, 90, 90, HAND_HOME_POSITION, 180 - HAND_HOME_POSITION};

    // Changes in the parameters if left leg is chosen
    if (dir == LEFT) {
        shake_leg1[2] = 180 - 35;
        shake_leg1[3] = 180 - 58;
        shake_leg2[2] = 180 - 120;
        shake_leg2[3] = 180 - 58;
        shake_leg3[2] = 180 - 60;
        shake_leg3[3] = 180 - 58;
    }

    // Time of the bend movement. Fixed parameter to avoid falls
    int T2 = 1000;
    // Time of one shake, constrained in order to avoid movements too fast.
    period = period - T2;
    period = std::max(period, 200 * numberLegMoves);

    for (int j = 0; j < steps; j++) {
        // Bend movement
        MoveServos(T2 / 2, shake_leg1);
        MoveServos(T2 / 2, shake_leg2);

        // Shake movement
        for (int i = 0; i < numberLegMoves; i++) {
            MoveServos(period / (2 * numberLegMoves), shake_leg3);
            MoveServos(period / (2 * numberLegMoves), shake_leg2);
        }
        MoveServos(500, homes);  // Return to home position
    }

    vTaskDelay(pdMS_TO_TICKS(period));
}

//---------------------------------------------------------
//-- Drzobot movement: Sit
//---------------------------------------------------------
void Drzobot::Sit() {
    int target[SERVO_COUNT] = {120, 60, 0, 180, 45, 135};
    MoveServos(600, target);
}

//---------------------------------------------------------
//-- Drzobot movement: up & down
//--  Parameters:
//--    * steps: Number of jumps
//--    * T: Period
//--    * h: Jump height: SMALL / MEDIUM / BIG
//--              (or a number in degrees 0 - 90)
//---------------------------------------------------------
void Drzobot::UpDown(float steps, int period, int height) {
    //-- Both feet are 180 degrees out of phase
    //-- Feet amplitude and offset are the same
    //-- Initial phase for the right foot is -90, so that it starts
    //--   in one extreme position (not in the middle)
    int A[SERVO_COUNT] = {0, 0, height, height, 0, 0};
    int O[SERVO_COUNT] = {0, 0, height, -height, HAND_HOME_POSITION, 180 - HAND_HOME_POSITION};
    double phase_diff[SERVO_COUNT] = {0, 0, DEG2RAD(-90), DEG2RAD(90), 0, 0};

    //-- Let's oscillate the servos!
    Execute(A, O, period, phase_diff, steps);
}

//---------------------------------------------------------
//-- Drzobot movement: swinging side to side
//--  Parameters:
//--     steps: Number of steps
//--     T : Period
//--     h : Amount of swing (from 0 to 50 aprox)
//---------------------------------------------------------
void Drzobot::Swing(float steps, int period, int height) {
    //-- Both feets are in phase. The offset is half the amplitude
    //-- It causes the robot to swing from side to side
    int A[SERVO_COUNT] = {0, 0, height, height, 0, 0};
    int O[SERVO_COUNT] = {
        0, 0, height / 2, -height / 2, HAND_HOME_POSITION, 180 - HAND_HOME_POSITION};
    double phase_diff[SERVO_COUNT] = {0, 0, DEG2RAD(0), DEG2RAD(0), 0, 0};

    //-- Let's oscillate the servos!
    Execute(A, O, period, phase_diff, steps);
}

//---------------------------------------------------------
//-- Drzobot movement: swinging side to side without touching the floor with the heel
//--  Parameters:
//--     steps: Number of steps
//--     T : Period
//--     h : Amount of swing (from 0 to 50 aprox)
//---------------------------------------------------------
void Drzobot::TiptoeSwing(float steps, int period, int height) {
    //-- Both feets are in phase. The offset is not half the amplitude in order to tiptoe
    //-- It causes the robot to swing from side to side
    int A[SERVO_COUNT] = {0, 0, height, height, 0, 0};
    int O[SERVO_COUNT] = {0, 0, height, -height, HAND_HOME_POSITION, 180 - HAND_HOME_POSITION};
    double phase_diff[SERVO_COUNT] = {0, 0, 0, 0, 0, 0};

    //-- Let's oscillate the servos!
    Execute(A, O, period, phase_diff, steps);
}

//---------------------------------------------------------
//-- Drzobot gait: Jitter
//--  Parameters:
//--    steps: Number of jitters
//--    T: Period of one jitter
//--    h: height (Values between 5 - 25)
//---------------------------------------------------------
void Drzobot::Jitter(float steps, int period, int height) {
    //-- Both feet are 180 degrees out of phase
    //-- Feet amplitude and offset are the same
    //-- Initial phase for the right foot is -90, so that it starts
    //--   in one extreme position (not in the middle)
    //-- h is constrained to avoid hit the feets
    height = std::min(25, height);
    int A[SERVO_COUNT] = {height, height, 0, 0, 0, 0};
    int O[SERVO_COUNT] = {0, 0, 0, 0, HAND_HOME_POSITION, 180 - HAND_HOME_POSITION};
    double phase_diff[SERVO_COUNT] = {DEG2RAD(-90), DEG2RAD(90), 0, 0, 0, 0};

    //-- Let's oscillate the servos!
    Execute(A, O, period, phase_diff, steps);
}

//---------------------------------------------------------
//-- Drzobot gait: Ascending & turn (Jitter while up&down)
//--  Parameters:
//--    steps: Number of bends
//--    T: Period of one bend
//--    h: height (Values between 5 - 15)
//---------------------------------------------------------
void Drzobot::AscendingTurn(float steps, int period, int height) {
    //-- Both feet and legs are 180 degrees out of phase
    //-- Initial phase for the right foot is -90, so that it starts
    //--   in one extreme position (not in the middle)
    //-- h is constrained to avoid hit the feets
    height = std::min(13, height);
    int A[SERVO_COUNT] = {height, height, height, height, 0, 0};
    int O[SERVO_COUNT] = {
        0, 0, height + 4, -height + 4, HAND_HOME_POSITION, 180 - HAND_HOME_POSITION};
    double phase_diff[SERVO_COUNT] = {DEG2RAD(-90), DEG2RAD(90), DEG2RAD(-90), DEG2RAD(90), 0, 0};

    //-- Let's oscillate the servos!
    Execute(A, O, period, phase_diff, steps);
}

//---------------------------------------------------------
//-- Drzobot gait: Moonwalker. Drzobot moves like Michael Jackson
//--  Parameters:
//--    Steps: Number of steps
//--    T: Period
//--    h: Height. Typical valures between 15 and 40
//--    dir: Direction: LEFT / RIGHT
//---------------------------------------------------------
void Drzobot::Moonwalker(float steps, int period, int height, int dir) {
    //-- This motion is similar to that of the caterpillar robots: A travelling
    //-- wave moving from one side to another
    //-- The two Drzobot's feet are equivalent to a minimal configuration. It is known
    //-- that 2 servos can move like a worm if they are 120 degrees out of phase
    //-- In the example of Drzobot, the two feet are mirrored so that we have:
    //--    180 - 120 = 60 degrees. The actual phase difference given to the oscillators
    //--  is 60 degrees.
    //--  Both amplitudes are equal. The offset is half the amplitud plus a little bit of
    //-   offset so that the robot tiptoe lightly

    int A[SERVO_COUNT] = {0, 0, height, height, 0, 0};
    int O[SERVO_COUNT] = {
        0, 0, height / 2 + 2, -height / 2 - 2, HAND_HOME_POSITION, 180 - HAND_HOME_POSITION};
    int phi = -dir * 90;
    double phase_diff[SERVO_COUNT] = {0, 0, DEG2RAD(phi), DEG2RAD(-60 * dir + phi), 0, 0};

    //-- Let's oscillate the servos!
    Execute(A, O, period, phase_diff, steps);
}

//----------------------------------------------------------
//-- Drzobot gait: Crusaito. A mixture between moonwalker and walk
//--   Parameters:
//--     steps: Number of steps
//--     T: Period
//--     h: height (Values between 20 - 50)
//--     dir:  Direction: LEFT / RIGHT
//-----------------------------------------------------------
void Drzobot::Crusaito(float steps, int period, int height, int dir) {
    int A[SERVO_COUNT] = {25, 25, height, height, 0, 0};
    int O[SERVO_COUNT] = {
        0, 0, height / 2 + 4, -height / 2 - 4, HAND_HOME_POSITION, 180 - HAND_HOME_POSITION};
    double phase_diff[SERVO_COUNT] = {90, 90, DEG2RAD(0), DEG2RAD(-60 * dir), 0, 0};

    //-- Let's oscillate the servos!
    Execute(A, O, period, phase_diff, steps);
}

//---------------------------------------------------------
//-- Drzobot gait: Flapping
//--  Parameters:
//--    steps: Number of steps
//--    T: Period
//--    h: height (Values between 10 - 30)
//--    dir: direction: FOREWARD, BACKWARD
//---------------------------------------------------------
void Drzobot::Flapping(float steps, int period, int height, int dir) {
    int A[SERVO_COUNT] = {12, 12, height, height, 0, 0};
    int O[SERVO_COUNT] = {
        0, 0, height - 10, -height + 10, HAND_HOME_POSITION, 180 - HAND_HOME_POSITION};
    double phase_diff[SERVO_COUNT] = {
        DEG2RAD(0), DEG2RAD(180), DEG2RAD(-90 * dir), DEG2RAD(90 * dir), 0, 0};

    //-- Let's oscillate the servos!
    Execute(A, O, period, phase_diff, steps);
}

//---------------------------------------------------------
//-- Drzobot gait: WhirlwindLeg
//--   Parameters:
//--     steps: Number of steps
//--     period: Period (recommended 100-800 ms)
//--     amplitude: amplitude (Values between 20 - 40)
//---------------------------------------------------------
void Drzobot::WhirlwindLeg(float steps, int period, int amplitude) {


    int target[SERVO_COUNT] = {90, 90, 180, 90, 45, 20};
    MoveServos(100, target);
    target[RIGHT_FOOT] = 160;
    MoveServos(500, target);
    vTaskDelay(pdMS_TO_TICKS(1000));

    int C[SERVO_COUNT] = {90, 90, 180, 160, 45, 20};
    int A[SERVO_COUNT] = {amplitude, 0, 0, 0, amplitude, 0};
    double phase_diff[SERVO_COUNT] = {DEG2RAD(20), 0, 0, 0, DEG2RAD(20), 0};
    Execute2(A, C, period, phase_diff, steps);

}

//---------------------------------------------------------
//-- Hand action: Raise hand
//--  Parameters:
//--    period: Movement time
//--    dir: Direction 1=left hand, -1=right hand, 0=both hands
//---------------------------------------------------------
void Drzobot::HandsUp(int period, int dir) {
    if (!has_hands_) {
        return;
    }

    int target[SERVO_COUNT] = {90, 90, 90, 90, HAND_HOME_POSITION, 180 - HAND_HOME_POSITION};

    if (dir == 0) {
        target[LEFT_HAND] = 170;
        target[RIGHT_HAND] = 10;
    } else if (dir == LEFT) {
        target[LEFT_HAND] = 170;
        target[RIGHT_HAND] = servo_[RIGHT_HAND].GetPosition();
    } else if (dir == RIGHT) {
        target[RIGHT_HAND] = 10;
        target[LEFT_HAND] = servo_[LEFT_HAND].GetPosition();
    }

    MoveServos(period, target);
}

//---------------------------------------------------------
//-- Hand action: Lower hands
//--  Parameters:
//--    period: Movement time
//--    dir: Direction 1=left hand, -1=right hand, 0=both hands
//---------------------------------------------------------
void Drzobot::HandsDown(int period, int dir) {
    if (!has_hands_) {
        return;
    }

    int target[SERVO_COUNT] = {90, 90, 90, 90, HAND_HOME_POSITION, 180 - HAND_HOME_POSITION};

    if (dir == LEFT) {
        target[RIGHT_HAND] = servo_[RIGHT_HAND].GetPosition();
    } else if (dir == RIGHT) {
        target[LEFT_HAND] = servo_[LEFT_HAND].GetPosition();
    }

    MoveServos(period, target);
}

//---------------------------------------------------------
//--  Hand action: Wave hand
//--  Parameters:
//--  dir: Direction LEFT/RIGHT/BOTH
//---------------------------------------------------------
void Drzobot::HandWave(int dir) {
    if (!has_hands_) {
        return;
    }
    if (dir == LEFT) {
        int center_angle[SERVO_COUNT] = {90, 90, 90, 90, 160, 135};
        int A[SERVO_COUNT] = {0, 0, 0, 0, 20, 0};
        double phase_diff[SERVO_COUNT] = {0, 0, 0, 0, DEG2RAD(90), 0};
        Execute2(A, center_angle, 300, phase_diff, 5);
    }
    else if (dir == RIGHT) {
        int center_angle[SERVO_COUNT] = {90, 90, 90, 90, 45, 20};
        int A[SERVO_COUNT] = {0, 0, 0, 0, 0, 20};
        double phase_diff[SERVO_COUNT] = {0, 0, 0, 0, 0, DEG2RAD(90)};
        Execute2(A, center_angle, 300, phase_diff, 5);
    }
    else {
        int center_angle[SERVO_COUNT] = {90, 90, 90, 90, 160, 20};
        int A[SERVO_COUNT] = {0, 0, 0, 0, 20, 20};
        double phase_diff[SERVO_COUNT] = {0, 0, 0, 0, DEG2RAD(90), DEG2RAD(90)};
        Execute2(A, center_angle, 300, phase_diff, 5);
    }
}


//---------------------------------------------------------
//-- Hand action: Windmill
//--  Parameters:
//--    steps: Number of repetitions
//--    period: Movement period (ms)
//--    amplitude: Oscillation amplitude (degrees)
//---------------------------------------------------------
void Drzobot::Windmill(float steps, int period, int amplitude) {
    if (!has_hands_) {
        return;
    }

    int center_angle[SERVO_COUNT] = {90, 90, 90, 90, 90, 90};
    int A[SERVO_COUNT] = {0, 0, 0, 0, amplitude, amplitude};
    double phase_diff[SERVO_COUNT] = {0, 0, 0, 0, DEG2RAD(90), DEG2RAD(90)};
    Execute2(A, center_angle, period, phase_diff, steps);
}

//---------------------------------------------------------
//-- Hand action: Takeoff
//--  Parameters:
//--    steps: Number of repetitions
//--    period: Movement period (ms), smaller value means faster speed
//--    amplitude: Oscillation amplitude (degrees)
//---------------------------------------------------------
void Drzobot::Takeoff(float steps, int period, int amplitude) {
    if (!has_hands_) {
        return;
    }

    Home(true);

    int center_angle[SERVO_COUNT] = {90, 90, 90, 90, 90, 90};
    int A[SERVO_COUNT] = {0, 0, 0, 0, amplitude, amplitude};
    double phase_diff[SERVO_COUNT] = {0, 0, 0, 0, DEG2RAD(90), DEG2RAD(-90)};
    Execute2(A, center_angle, period, phase_diff, steps);
}

//---------------------------------------------------------
//-- Hand action: Fitness
//--  Parameters:
//--    steps: Number of repetitions
//--    period: Movement period (ms)
//--    amplitude: Oscillation amplitude (degrees)
//---------------------------------------------------------
void Drzobot::Fitness(float steps, int period, int amplitude) {
    if (!has_hands_) {
        return;
    }
    int target[SERVO_COUNT] = {90, 90, 90, 0, 160, 135};
    MoveServos(100, target);
    target[LEFT_FOOT] = 20;
    MoveServos(400, target);
    vTaskDelay(pdMS_TO_TICKS(2000));

    int C[SERVO_COUNT] = {90, 90, 20, 90, 160, 135};
    int A[SERVO_COUNT] = {0, 0, 0, 0, 0, amplitude};
    double phase_diff[SERVO_COUNT] = {0, 0, 0, 0, 0, 0};
    Execute2(A, C, period, phase_diff, steps);

}

//---------------------------------------------------------
//-- Hand action: Greeting
//--  Parameters:
//--    dir: Direction LEFT=left hand, RIGHT=right hand
//--    steps: Number of repetitions
//---------------------------------------------------------
void Drzobot::Greeting(int dir, float steps) {
    if (!has_hands_) {
        return;
    }
    if (dir == LEFT) {
        int target[SERVO_COUNT] = {90, 90, 150, 150, 45, 135};
        MoveServos(400, target);
        int C[SERVO_COUNT] = {90, 90, 150, 150, 160, 135};
        int A[SERVO_COUNT] = {0, 0, 0, 0, 20, 0};
        double phase_diff[SERVO_COUNT] = {0, 0, 0, 0, 0, 0};
        Execute2(A, C, 300, phase_diff, steps);
    }
    else if (dir == RIGHT) {
        int target[SERVO_COUNT] = {90, 90, 30, 30, 45, 135};
        MoveServos(400, target);
        int C[SERVO_COUNT] = {90, 90, 30, 30, 45, 20};
        int A[SERVO_COUNT] = {0, 0, 0, 0, 0, 20};
        double phase_diff[SERVO_COUNT] = {0, 0, 0, 0, 0, 0};
        Execute2(A, C, 300, phase_diff, steps);
    }

}

//---------------------------------------------------------
//-- Hand action: Shy
//--  Parameters:
//--    dir: Direction LEFT=left hand, RIGHT=right hand
//--    steps: Number of repetitions
//---------------------------------------------------------
void Drzobot::Shy(int dir, float steps) {
    if (!has_hands_) {
        return;
    }

    if (dir == LEFT) {
        int target[SERVO_COUNT] = {90, 90, 150, 150, 45, 135};
        MoveServos(400, target);
        int C[SERVO_COUNT] = {90, 90, 150, 150, 45, 135};
        int A[SERVO_COUNT] = {0, 0, 0, 0, 20, 20};
        double phase_diff[SERVO_COUNT] = {0, 0, 0, 0, DEG2RAD(90), DEG2RAD(-90)};
        Execute2(A, C, 300, phase_diff, steps);
    }
    else if (dir == RIGHT) {
        int target[SERVO_COUNT] = {90, 90, 30, 30, 45, 135};
        MoveServos(400, target);
        int C[SERVO_COUNT] = {90, 90, 30, 30, 45, 135};
        int A[SERVO_COUNT] = {0, 0, 0, 0, 0, 20};
        double phase_diff[SERVO_COUNT] = {0, 0, 0, 0, DEG2RAD(90), DEG2RAD(-90)};
        Execute2(A, C, 300, phase_diff, steps);
    }
}

//---------------------------------------------------------
//-- Hand action: Radio calisthenics
//---------------------------------------------------------
void Drzobot::RadioCalisthenics() {
    if (!has_hands_) {
        return;
    }

    const int period = 1000; 
    const float steps = 8.0; 

    int C1[SERVO_COUNT] = {90, 90, 90, 90, 145, 45};
    int A1[SERVO_COUNT] = {0, 0, 0, 0, 45, 45};
    double phase_diff1[SERVO_COUNT] = {0, 0, 0, 0, DEG2RAD(90), DEG2RAD(-90)};
    Execute2(A1, C1, period, phase_diff1, steps);

    int C2[SERVO_COUNT] = {90, 90, 115, 65, 90, 90};
    int A2[SERVO_COUNT] = {0, 0, 25, 25, 0, 0};
    double phase_diff2[SERVO_COUNT] = {0, 0, DEG2RAD(90), DEG2RAD(-90), 0, 0};
    Execute2(A2, C2, period, phase_diff2, steps);
    
    int C3[SERVO_COUNT] = {90, 90, 130, 130, 90, 90};
    int A3[SERVO_COUNT] = {0, 0, 0, 0, 20, 0};
    double phase_diff3[SERVO_COUNT] = {0, 0, 0, 0, 0, 0};
    Execute2(A3, C3, period, phase_diff3, steps);

    int C4[SERVO_COUNT] = {90, 90, 50, 50, 90, 90};
    int A4[SERVO_COUNT] = {0, 0, 0, 0, 0, 20};
    double phase_diff4[SERVO_COUNT] = {0, 0, 0, 0, 0, 0};
    Execute2(A4, C4, period, phase_diff4, steps);
}

//---------------------------------------------------------
//-- Hand action: Magic circle of love
//---------------------------------------------------------
void Drzobot::MagicCircle() {
    if (!has_hands_) {
        return;
    }

    int A[SERVO_COUNT] = {30, 30, 30, 30, 50, 50};
    int O[SERVO_COUNT] = {0, 0, 5, -5, 0, 0};
    double phase_diff[SERVO_COUNT] = {0, 0, DEG2RAD(-90), DEG2RAD(-90), DEG2RAD(-90) , DEG2RAD(90)};

    Execute(A, O, 700, phase_diff, 40);
}

//---------------------------------------------------------
//-- Showcase action: Chains multiple actions for demonstration
//---------------------------------------------------------
void Drzobot::Showcase() {
    if (GetRestState() == true) {
        SetRestState(false);
    }

    // 1. Walk forward 3 steps
    Walk(3, 1000, FORWARD, 50);
    vTaskDelay(pdMS_TO_TICKS(500));

    // 2. Wave hand
    if (has_hands_) {
        HandWave(LEFT);
        vTaskDelay(pdMS_TO_TICKS(500));
    }

    // 3. Dance (using radio calisthenics)
    if (has_hands_) {
        RadioCalisthenics();
        vTaskDelay(pdMS_TO_TICKS(500));
    }

    // 4. Moonwalk
    Moonwalker(3, 900, 25, LEFT);
    vTaskDelay(pdMS_TO_TICKS(500));

    // 5. Swing
    Swing(3, 1000, 30);
    vTaskDelay(pdMS_TO_TICKS(500));

    // 6. Takeoff
    if (has_hands_) {
        Takeoff(5, 300, 40);
        vTaskDelay(pdMS_TO_TICKS(500));
    }

    // 7. Fitness
    if (has_hands_) {
        Fitness(5, 1000, 25);
        vTaskDelay(pdMS_TO_TICKS(500));
    }

    // 8. Walk backward 3 steps
    Walk(3, 1000, BACKWARD, 50);
}

void Drzobot::EnableServoLimit(int diff_limit) {
    for (int i = 0; i < SERVO_COUNT; i++) {
        if (servo_pins_[i] != -1) {
            servo_[i].SetLimiter(diff_limit);
        }
    }
}

void Drzobot::DisableServoLimit() {
    for (int i = 0; i < SERVO_COUNT; i++) {
        if (servo_pins_[i] != -1) {
            servo_[i].DisableLimiter();
        }
    }
}
