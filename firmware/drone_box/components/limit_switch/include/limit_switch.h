// The limit switch driver layer: owns three GPIO inputs and nothing else.
//
// Ported from ../../LimitSwitchMotor/LimitSwitchMotor.ino, which latched an
// interrupt flag per switch and stopped the motor from loop(). The wiring is
// the same (normally-closed, C to GND, internal pull-up), but this version
// polls from an esp_timer instead of using GPIO interrupts:
//
//   * Stopping a motor takes the controller's lock, prints, and writes LEDC and
//     GPIO registers -- none of which belongs in an ISR, and an ISR would only
//     have set a flag for a task to act on anyway.
//   * A level-triggered poll cannot miss a switch that was already pressed when
//     a motor started, which an edge interrupt can.
//
// What a switch *means* -- which motor, which direction -- is not decided here.
// This component reports "pressed" and the owner of the motors acts on it. That
// is `controller`, the one place every command passes through, so a limit stop
// can never interleave with a command arriving on another task.
#pragma once

#include <stdbool.h>

#include "board_config.h"

typedef enum {
    LIMIT_RETRACT,       // the actuator's end of travel while retracting
    LIMIT_STEPPER_CCW,   // the stepper's end of travel while turning counter-clockwise
    LIMIT_STEPPER_CW,    // ... and clockwise
    LIMIT_COUNT,
} limit_id_t;

// Called from the esp_timer task on every poll in which `which` reads pressed,
// not only on the transition. Level-triggered so a motor started against a
// switch -- by a race, or by a code path that forgot to check -- is stopped on
// the next poll instead of running until someone presses stop. The callee is
// expected to be cheap when there is nothing to do: it runs every
// BOARD_LIMIT_POLL_MS for as long as the switch stays pressed.
typedef void (*limit_switch_cb_t)(limit_id_t which);

// Configure the pins and start polling. Safe to call before any motor can run.
void limit_switch_init(limit_switch_cb_t on_pressed);

// Read the pin now, not the last polled value, so a start-up check sees the
// switch as it is this instant.
bool limit_switch_pressed(limit_id_t which);

// "retract" / "stepper-ccw" / "stepper-cw", for logs and replies.
const char *limit_switch_name(limit_id_t which);
