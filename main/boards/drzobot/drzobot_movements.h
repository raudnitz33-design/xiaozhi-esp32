#ifndef __DRZOBOT_MOVEMENTS_H__
#define __DRZOBOT_MOVEMENTS_H__

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "oscillator.h"

//-- Constants
#define FORWARD 1
#define BACKWARD -1
#define LEFT 1
#define RIGHT -1
#define BOTH 0
#define SMALL 5
#define MEDIUM 15
#define BIG 30

// -- Servo delta limit default. degree / sec
#define SERVO_LIMIT_DEFAULT 240

// -- Servo indexes for easy access
#define LEFT_LEG 0
#define RIGHT_LEG 1
#define LEFT_FOOT 2
#define RIGHT_FOOT 3
#define LEFT_HAND 4
#define RIGHT_HAND 5
#define SERVO_COUNT 6

class Drzobot {
public:
    Drzobot();
    ~Drzobot();

    //-- Drzobot initialization
    void Init(int left_leg, int right_leg, int left_foot, int right_foot, int left_hand = -1,
              int right_hand = -1);
    void InitNeck(int pin);
    bool HasNeck() const { return neck_pin_ != -1; }
    bool HasLegs() const;
    void SetNeckTrim(int trim);
    // joint 0..5 = servos, SERVO_COUNT = neck; angles are final servo angles (after trim)
    void SetJointLimits(int joint, int min_angle, int max_angle);
    // Slowly moves one joint home -> min -> max -> home, to check where it rubs.
    void SweepJoint(int joint, int min_angle, int max_angle);

    //-- Attach & detach functions
    void AttachServos();
    void DetachServos();
    // Turns one joint's servo off (no PWM = no force, no buzzing); SERVO_COUNT = neck, -1 = all.
    void RelaxJoint(int joint);
    // True if any joint servo (or the neck) is attached to the given GPIO pin number.
    bool HasPin(int pin) const;
    // Turns relaxed servos back on before the next movement.
    void WakeServos();

    //-- Oscillator Trims
    void SetTrims(int left_leg, int right_leg, int left_foot, int right_foot, int left_hand = 0,
                  int right_hand = 0);

    //-- Predetermined Motion Functions
    // neck_target -1 = neck stays where it is; otherwise it moves together with the other servos
    void MoveServos(int time, int servo_target[], int neck_target = -1);
    // Where the servos are now (same angles MoveServos takes); for sequences that keep
    // unspecified joints in place instead of snapping them home.
    void GetPositions(int positions[SERVO_COUNT]);
    int GetNeckPosition() { return neck_.GetPosition(); }
    void MoveSingle(int position, int servo_number);
    void OscillateServos(int amplitude[SERVO_COUNT], int offset[SERVO_COUNT], int period,
                         double phase_diff[SERVO_COUNT], float cycle);
    void Execute2(int amplitude[SERVO_COUNT], int center_angle[SERVO_COUNT], int period,
                  double phase_diff[SERVO_COUNT], float steps);

    //-- Neck movements
    void MoveNeck(int angle, int time);
    void HeadLook(int dir, int period = 600);
    void HeadShake(int steps = 3, int period = 500);
    void LookAround(int period = 900);
    void WiggleServoPin(int pin);
    // After calibration change: sets only the given joint (0-5, 6 = neck) to straight position
    void ShowTrim(int joint);

    //-- HOME = Drzobot at rest position
    void Home(bool hands_down = true);
    bool GetRestState();
    void SetRestState(bool state);

    //-- Predetermined Motion Functions
    void Jump(float steps = 1, int period = 2000);

    void Walk(float steps = 4, int period = 1000, int dir = FORWARD, int amount = 0);
    void Turn(float steps = 4, int period = 2000, int dir = LEFT, int amount = 0);
    void Bend(int steps = 1, int period = 1400, int dir = LEFT);
    void ShakeLeg(int steps = 1, int period = 2000, int dir = RIGHT);
    void Sit();  // Sit down

    void UpDown(float steps = 1, int period = 1000, int height = 20);
    void Swing(float steps = 1, int period = 1000, int height = 20);
    void TiptoeSwing(float steps = 1, int period = 900, int height = 20);
    void Jitter(float steps = 1, int period = 500, int height = 20);
    void AscendingTurn(float steps = 1, int period = 900, int height = 20);

    void Moonwalker(float steps = 1, int period = 900, int height = 20, int dir = LEFT);
    void Crusaito(float steps = 1, int period = 900, int height = 20, int dir = FORWARD);
    void Flapping(float steps = 1, int period = 1000, int height = 20, int dir = FORWARD);
    void WhirlwindLeg(float steps = 1, int period = 300, int amplitude = 30);

    // -- Hand movements
    void HandsUp(int period = 1000, int dir = 0);      // Raise both hands
    void HandsDown(int period = 1000, int dir = 0);    // Lower both hands
    void HandWave(int dir = LEFT);  // Wave hand
    void Windmill(float steps = 10, int period = 500, int amplitude = 90);  // Windmill
    void Takeoff(float steps = 5, int period = 300, int amplitude = 40);   // Takeoff
    void Fitness(float steps = 5, int period = 1000, int amplitude = 25);  // Fitness
    void Greeting(int dir = LEFT, float steps = 5);  // Greeting
    void Shy(int dir = LEFT, float steps = 5);  // Shy
    void RadioCalisthenics();  // Radio calisthenics
    void MagicCircle();  // Magic circle of love
    void Showcase();  // Showcase (chain multiple actions)

    // -- Servo limiter
    void EnableServoLimit(int speed_limit_degree_per_sec = SERVO_LIMIT_DEFAULT);
    void DisableServoLimit();

private:
    Oscillator servo_[SERVO_COUNT];
    Oscillator neck_;

    int servo_pins_[SERVO_COUNT];
    int servo_trim_[SERVO_COUNT];
    int neck_pin_ = -1;
    int neck_trim_ = 0;

    unsigned long final_time_;
    unsigned long partial_time_;
    float increment_[SERVO_COUNT];

    bool is_drzobot_resting_;
    bool has_hands_;  // Whether hand servos are present

    void Execute(int amplitude[SERVO_COUNT], int offset[SERVO_COUNT], int period,
                 double phase_diff[SERVO_COUNT], float steps);

};

#endif  // __DRZOBOT_MOVEMENTS_H__=== END
