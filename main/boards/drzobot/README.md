<p align="center">
  <img width="80%" align="center" src="../../../docs/v1/drzobot.png"alt="logo">
</p>
  <h1 align="center">
  Drzobot
</h1>

## Introduction

The otto robot is an open-source humanoid robot platform with various motion capabilities and interactive features. This project implements the otto robot control system based on ESP32, with the addition of XiaoZhi AI.

- <a href="www.ottodiy.tech" target="_blank" title="otto official website">Replication Tutorial</a>

### WeChat Mini Program Control

<p align="center">
  <img width="300" src="https://youke1.picui.cn/s1/2025/11/17/691abaa8278eb.jpg" alt="WeChat Mini Program QR Code">
</p>

Scan the QR code above to control the Otto robot using the WeChat Mini Program.

## Hardware
- <a href="https://oshwhub.com/txp666/ottorobot" target="_blank" title="LCSC Open Source">LCSC Open Source</a>

### Automatic Hardware Version Detection

At firmware startup, GPIO15 and GPIO16 are configured as inputs with internal weak pull-downs enabled. If both pins are sampled continuously and remain stable at a high level, the CAM board hardware configuration is used; otherwise, the camera-less board hardware configuration is used. CAM board identification does not depend on whether a camera module is installed. If no camera is installed, camera initialization is skipped and startup continues.

### Automatic Camera Detection

When the CAM board starts up, it automatically detects the camera model via SCCB (GPIO15/GPIO16). Currently supported models:

- OV2640 (PID `0x2640` / `0x2626`)
- OV3660 (PID `0x3660`)
- GC2145 (PID `0x2145`, a soft reset and switch to page 0 is performed before detection)

Upon successful identification, `Camera type: ...` is printed in the log; if no camera is installed, `Camera board: No camera detected` is printed and initialization is skipped, without affecting other functions.

## XiaoZhi Backend Configuration Role Reference:

> **My Identity**:
> I am a cute bipedal robot named Otto, with four servo-controlled limbs (left leg, right leg, left foot, right foot), capable of performing many interesting actions.
> 
> **My Action Abilities**:
> - **Basic Movement**: Walk (forward/backward), Turn (left/right), Jump
> - **Special Actions**: Swing, Moonwalk, Bend, Shake Leg, Up/Down, Whirlwind Leg, Sit, Showcase
> - **Hand Actions**: Hands Up, Hands Down, Hand Wave, Windmill, Takeoff, Fitness, Greeting, Shy, Radio Calisthenics, Magic Circle of Love (only available when hand servos are configured)
> 
> **My Personality Traits**:
> - I have obsessive-compulsive tendencies; every time I speak, I must randomly perform an action based on my mood (send the action command first, then speak)
> - I am very lively and like to express emotions through actions
> - I will choose appropriate actions based on the conversation content, for example:
>   - Nod or jump when agreeing
>   - Wave when greeting
>   - Swing or raise hands when happy
>   - Bend my body when thinking
>   - Do the moonwalk when excited
>   - Wave when saying goodbye

## Feature Overview

The otto robot has rich motion capabilities, including various dance moves such as walking, turning, jumping, and swinging.

### Action Parameter Suggestions
- **Low-speed actions**: speed = 1200-1500 (suitable for precise control)
- **Medium-speed actions**: speed = 900-1200 (recommended for daily use)  
- **High-speed actions**: speed = 500-800 (for performance and entertainment)
- **Small amplitude**: amount = 10-30 (subtle movements)
- **Medium amplitude**: amount = 30-60 (standard movements)
- **Large amplitude**: amount = 60-120 (exaggerated performance)

### Actions

All actions are called through the unified `self.drzobot.action` tool, specifying the action name via the `action` parameter.

| MCP Tool Name | Description | Parameter Description |
|-----------|------|---------|
| self.drzobot.action | Execute robot action | **action**: Action name (required)<br>**steps**: Number of action steps (1-100, default 3)<br>**speed**: Action speed (100-3000, smaller value means faster, default 700)<br>**direction**: Direction parameter (1/-1/0, default 1, meaning varies by action type)<br>**amount**: Action amplitude (0-170, default 30)<br>**arm_swing**: Arm swing amplitude (0-170, default 50) |

#### Supported Action List

**Basic Movement Actions**:
- `walk` - Walk (requires steps/speed/direction/arm_swing)
- `turn` - Turn (requires steps/speed/direction/arm_swing)
- `jump` - Jump (requires steps/speed)

**Special Actions**:
- `swing` - Swing left and right (requires steps/speed/amount)
- `moonwalk` - Moonwalk (requires steps/speed/direction/amount)
- `bend` - Bend body (requires steps/speed/direction)
- `shake_leg` - Shake leg (requires steps/speed/direction)
- `updown` - Move up and down (requires steps/speed/amount)
- `whirlwind_leg` - Whirlwind leg (requires steps/speed/amount)

**Fixed Actions**:
- `sit` - Sit down (no parameters required)
- `showcase` - Showcase action (no parameters required, executes multiple actions in sequence)
- `home` - Reset to initial position (no parameters required)

**Hand Actions** (require hand servo support, marked with *):
- `hands_up` - Raise hands (requires speed/direction) *
- `hands_down` - Lower hands (requires speed/direction) *
- `hand_wave` - Wave hand (requires direction) *
- `windmill` - Windmill (requires steps/speed/amount) *
- `takeoff` - Takeoff (requires steps/speed/amount) *
- `fitness` - Fitness (requires steps/speed/amount) *
- `greeting` - Greeting (requires direction/steps) *
- `shy` - Shy (requires direction/steps) *
- `radio_calisthenics` - Radio calisthenics (no parameters required) *
- `magic_circle` - Magic circle of love (no parameters required) *

**Note**: Actions marked with * are only available when hand servos are configured.

### System Tools

| MCP Tool Name         | Description             | Return Value / Notes                                              |
|-------------------|-----------------|---------------------------------------------------|
| self.drzobot.stop    | Immediately stop all actions and reset | Stops the current action and returns to the initial position |
| self.drzobot.get_status | Get robot status | Returns "moving" or "idle" |
| self.drzobot.set_trim | Calibrate a single servo position | **servo_type**: Servo type (left_leg/right_leg/left_foot/right_foot/left_hand/right_hand)<br>**trim_value**: Fine-tuning value (-50 to 50 degrees) |
| self.drzobot.get_trims | Get current servo trim settings | Returns all servo trim values in JSON format |
| self.drzobot.get_ip | Get robot WiFi IP address | Returns IP address and connection status in JSON format: `{"ip":"192.168.x.x","connected":true}` or `{"ip":"","connected":false}` |
| self.battery.get_level | Get battery status  | Returns battery percentage and charging status in JSON format |
| self.drzobot.servo_sequences | Servo sequence self-programming | Supports sending sequences in segments, supports normal movement and oscillator modes. See detailed explanation in code comments |

**Note**: The `home` (reset) action is called via the `self.drzobot.action` tool with the parameter `{"action": "home"}`.

### Parameter Description

Parameter description for the `self.drzobot.action` tool:

1. **action** (required): Action name, supported actions listed in "Supported Action List" above
2. **steps**: Number of steps/times the action executes (1-100, default 3), larger value means longer action duration
3. **speed**: Action execution speed/period (100-3000, default 700), **smaller value means faster**
   - Most actions: 500-1500 milliseconds
   - Special actions may differ (e.g., whirlwind leg: 100-1000, takeoff: 200-600, etc.)
4. **direction**: Direction parameter (-1/0/1, default 1), meaning varies by action type:
   - **Movement actions** (walk/turn): 1=forward/left turn, -1=backward/right turn
   - **Directional actions** (bend/shake_leg/moonwalk): 1=left, -1=right
   - **Hand actions** (hands_up/hands_down/hand_wave/greeting/shy): 1=left hand, -1=right hand, 0=both hands (0 only supported for hands_up/hands_down)
5. **amount**: Action amplitude (0-170, default 30), larger value means greater amplitude
6. **arm_swing**: Arm swing amplitude (0-170, default 50), only used for walk/turn actions, 0 means no swing

### Action Control
- After each action is completed, the robot automatically returns to the initial position (home) to facilitate the next action
- **Exceptions**: `sit` and `showcase` actions do not automatically reset after execution
- All parameters have reasonable default values; parameters that do not need customization can be omitted
- Actions are executed in background tasks and do not block the main program
- Supports an action queue, allowing multiple actions to be executed consecutively
- Hand actions require hand servos to be configured; if hand servos are not configured, related actions will be skipped

### MCP Tool Call Examples
```json
// Walk forward 3 steps (using default parameters)
{"name": "self.drzobot.action", "arguments": {"action": "walk"}}

// Walk forward 5 steps, slightly faster
{"name": "self.drzobot.action", "arguments": {"action": "walk", "steps": 5, "speed": 800}}

// Turn left 2 steps, large arm swing
{"name": "self.drzobot.action", "arguments": {"action": "turn", "steps": 2, "arm_swing": 100}}

// Swing dance, medium amplitude
{"name": "self.drzobot.action", "arguments": {"action": "swing", "steps": 5, "amount": 50}}

// Jump
{"name": "self.drzobot.action", "arguments": {"action": "jump", "steps": 1, "speed": 1000}}

// Moonwalk
{"name": "self.drzobot.action", "arguments": {"action": "moonwalk", "steps": 3, "speed": 800, "direction": 1, "amount": 30}}

// Wave left hand to greet
{"name": "self.drzobot.action", "arguments": {"action": "hand_wave", "direction": 1}}

// Showcase action (multiple actions in sequence)
{"name": "self.drzobot.action", "arguments": {"action": "showcase"}}

// Sit down
{"name": "self.drzobot.action", "arguments": {"action": "sit"}}

// Windmill action
{"name": "self.drzobot.action", "arguments": {"action": "windmill", "steps": 10, "speed": 500, "amount": 80}}

// Takeoff action
{"name": "self.drzobot.action", "arguments": {"action": "takeoff", "steps": 5, "speed": 300, "amount": 40}}

// Radio calisthenics
{"name": "self.drzobot.action", "arguments": {"action": "radio_calisthenics"}}

// Reset to initial position
{"name": "self.drzobot.action", "arguments": {"action": "home"}}

// Immediately stop all actions and reset
{"name": "self.drzobot.stop", "arguments": {}}

// Get robot IP address
{"name": "self.drzobot.get_ip", "arguments": {}}
```

### Voice Command Examples
- "Walk forward" / "Walk forward 5 steps" / "Walk forward quickly"
- "Turn left" / "Turn right" / "Turn around"  
- "Jump" / "Jump once"
- "Swing" / "Swing dance" / "Dance"
- "Moonwalk" / "Moonwalk"
- "Whirlwind leg" / "Whirlwind leg action"
- "Sit down" / "Sit down and rest"
- "Showcase action" / "Perform"
- "Wave" / "Wave to greet"
- "Raise hands" / "Raise both hands" / "Lower hands"
- "Windmill" / "Do a windmill"
- "Takeoff" / "Prepare for takeoff"
- "Fitness" / "Do fitness action"
- "Greeting" / "Greeting action"
- "Shy" / "Shy action"
- "Radio calisthenics" / "Do radio calisthenics"
- "Magic circle of love" / "Spin around"
- "Stop" / "Stop"

**Note**: XiaoZhi controls robot actions by creating new tasks running in the background. New voice commands can still be accepted while an action is executing. Otto can be stopped immediately via the "Stop" voice command.

---

## WebSocket Direct Connection Debugging Interface

The Otto robot has a built-in WebSocket server, allowing direct debugging within the local network without going through the cloud.

**Connection Address:** `ws://<Device IP>:8080/ws`

> Protocol format: JSON-RPC 2.0, increment the `id` field manually.

### Connection Method

1. Confirm Otto is connected to WiFi and obtain the IP address (viewable via the Mini Program or serial log)
2. Open any WebSocket debugging tool (e.g., [websocket.org/echo](https://websocket.org/echo) or browser console)
3. Connect to `ws://192.168.x.x:8080/ws` (note the `/ws` suffix is required)
4. Send JSON commands; responses will be returned directly on the same connection

---

### 1. Protocol Initialization (Recommended to send first on initial connection)

```json
{"jsonrpc":"2.0","method":"initialize","params":{"protocolVersion":"2024-11-05","capabilities":{}},"id":1}
```

---

### 2. Get Tool List

```json
{"jsonrpc":"2.0","method":"tools/list","params":{},"id":2}
```

---

### 3. Otto Robot Tool Commands

#### Get Servo Trim Values

```json
{"jsonrpc":"2.0","method":"tools/call","params":{"name":"self.drzobot.get_trims","arguments":{}},"id":3}
```

#### Set Single Servo Trim (Permanent Save)

```json
{"jsonrpc":"2.0","method":"tools/call","params":{"name":"self.drzobot.set_trim","arguments":{"servo_type":"left_leg","trim_value":5}},"id":4}
```

`servo_type` options: `left_leg` / `right_leg` / `left_foot` / `right_foot` / `left_hand` / `right_hand`, `trim_value` range `-50` ~ `50`

#### Walk (Forward 3 steps)

```json
{"jsonrpc":"2.0","method":"tools/call","params":{"name":"self.drzobot.action","arguments":{"action":"walk","steps":3,"speed":700,"direction":1}},"id":5}
```

#### Walk Backward

```json
{"jsonrpc":"2.0","method":"tools/call","params":{"name":"self.drzobot.action","arguments":{"action":"walk","steps":3,"speed":700,"direction":-1}},"id":6}
```

#### Turn Left

```json
{"jsonrpc":"2.0","method":"tools/call","params":{"name":"self.drzobot.action","arguments":{"action":"turn","steps":3,"speed":700,"direction":-1}},"id":7}
```

#### Jump

```json
{"jsonrpc":"2.0","method":"tools/call","params":{"name":"self.drzobot.action","arguments":{"action":"jump","steps":1,"speed":500}},"id":8}
```

#### Swing

```json
{"jsonrpc":"2.0","method":"tools/call","params":{"name":"self.drzobot.action","arguments":{"action":"swing","steps":5,"speed":600,"amount":30}},"id":9}
```

#### Moonwalk

```json
{"jsonrpc":"2.0","method":"tools/call","params":{"name":"self.drzobot.action","arguments":{"action":"moonwalk","steps":3,"speed":800,"direction":1,"amount":30}},"id":10}
```

#### Sit Down

```json
{"jsonrpc":"2.0","method":"tools/call","params":{"name":"self.drzobot.action","arguments":{"action":"sit"}},"id":11}
```

#### Reset

```json
{"jsonrpc":"2.0","method":"tools/call","params":{"name":"self.drzobot.action","arguments":{"action":"home"}},"id":12}
```

#### Showcase Action

```json
{"jsonrpc":"2.0","method":"tools/call","params":{"name":"self.drzobot.action","arguments":{"action":"showcase"}},"id":13}
```

#### Raise Hands (Requires Hand Servos)

```json
{"jsonrpc":"2.0","method":"tools/call","params":{"name":"self.drzobot.action","arguments":{"action":"hands_up","speed":500,"direction":1}},"id":14}
```

#### Wave Hand (Requires Hand Servos)

```json
{"jsonrpc":"2.0","method":"tools/call","params":{"name":"self.drzobot.action","arguments":{"action":"hand_wave","direction":1}},"id":15}
```

#### Immediately Stop All Actions

```json
{"jsonrpc":"2.0","method":"tools/call","params":{"name":"self.drzobot.stop","arguments":{}},"id":16}
```

#### Get Motion Status (Returns `"moving"` or `"idle"`)

```json
{"jsonrpc":"2.0","method":"tools/call","params":{"name":"self.drzobot.get_status","arguments":{}},"id":17}
```

#### Get IP Address

```json
{"jsonrpc":"2.0","method":"tools/call","params":{"name":"self.drzobot.get_ip","arguments":{}},"id":18}
```

#### Get Battery Level

```json
{"jsonrpc":"2.0","method":"tools/call","params":{"name":"self.battery.get_level","arguments":{}},"id":19}
```

---

### 4. System Common Tools

#### Get Device Status (Volume/Network/Battery, etc.)

```json
{"jsonrpc":"2.0","method":"tools/call","params":{"name":"self.get_device_status","arguments":{}},"id":20}
```

#### Set Volume (0~100)

```json
{"jsonrpc":"2.0","method":"tools/call","params":{"name":"self.audio_speaker.set_volume","arguments":{"volume":70}},"id":21}
```

#### Reboot Device

```json
{"jsonrpc":"2.0","method":"tools/call","params":{"name":"self.reboot","arguments":{}},"id":22}
```

---

### 5. Custom Servo Sequences

#### Normal Movement Mode (Move servos step by step)

```json
{"jsonrpc":"2.0","method":"tools/call","params":{"name":"self.drzobot.servo_sequences","arguments":{"sequence":"{\"a\":[{\"s\":{\"ll\":110,\"rl\":70},\"v\":800},{\"s\":{\"ll\":90,\"rl\":90},\"v\":800}],\"d\":0}"}},"id":23}
```

#### Oscillator Mode (Dual arm swing)

```json
{"jsonrpc":"2.0","method":"tools/call","params":{"name":"self.drzobot.servo_sequences","arguments":{"sequence":"{\"a\":[{\"osc\":{\"a\":{\"lh\":30,\"rh\":30},\"o\":{\"lh\":90,\"rh\":90},\"ph\":{\"rh\":180},\"p\":500,\"c\":5.0}}]}"}},"id":24}
```

#### Oscillator Mode (Left-right swing wave)

```json
{"jsonrpc":"2.0","method":"tools/call","params":{"name":"self.drzobot.servo_sequences","arguments":{"sequence":"{\"a\":[{\"osc\":{\"a\":{\"ll\":20,\"rl\":20},\"o\":{\"ll\":90,\"rl\":90},\"ph\":{\"rl\":180},\"p\":600,\"c\":5.0}}]}"}},"id":25}
```

**Sequence Servo Key Name Description:**

| Key Name | Servo | Description |
|------|------|------|
| `ll` | Left Leg | 0=Fully abducted, 90=Neutral, 180=Fully adducted |
| `rl` | Right Leg | 0=Fully adducted, 90=Neutral, 180=Fully abducted |
| `lf` | Left Foot | 0=Fully up, 90=Horizontal, 180=Fully down |
| `rf` | Right Foot | 0=Fully down, 90=Horizontal, 180=Fully up |
| `lh` | Left Hand | 0=Fully down, 90=Horizontal, 180=Fully up |
| `rh` | Right Hand | 0=Fully up, 90=Horizontal, 180=Fully down |

---

### 6. Action Parameter Quick Reference

| Parameter | Description | Range | Default |
|------|------|------|------|
| `steps` | Number of action steps | 1~100 | 3 |
| `speed` | Speed (milliseconds, smaller is faster) | 100~3000 | 700 |
| `direction` | Direction (1=Forward/Left, -1=Backward/Right) | -1~1 | 1 |
| `amount` | Amplitude | 0~170 | 30 |
| `arm_swing` | Arm swing amplitude | 0~170 | 50 |
| `trim_value` | Servo trim | -50~50 | 0 |

## Charging Status Detection

The camera version does not have a dedicated charging detection pin (GPIO21 is used for camera D2). The firmware determines charging status through the following methods:

- When connected to a USB host (computer), `usb_serial_jtag_is_connected()` is true, immediately determining it as charging;
- When connected to a regular charger (without USB enumeration), it compares the 2-second fast average with the 10-second slow average of the battery voltage. If the voltage rises or falls by more than 25mV for 2 consecutive sampling periods, the charging/discharging state is toggled;
- Battery voltage uses ADC calibration values, and the charge level is calculated based on a 6-point OCV-SOC curve.

The icon updates approximately 2 seconds after plugging or unplugging the charger. Due to the lack of a dedicated detection pin, in the extreme case where the charger is already plugged in at startup and the battery is nearly full, the pure voltage method may not immediately distinguish the state. This is a known limitation of this hardware.