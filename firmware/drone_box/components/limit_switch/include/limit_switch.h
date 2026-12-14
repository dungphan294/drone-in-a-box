// The limit switch driver layer: owns three GPIO inputs and nothing else.
//
// Ported from ../../LimitSwitchMotor/LimitSwitchMotor.ino, the reference this
// must match (specs/002-limit-switch-parity). Same wiring -- normally closed,
// C to GND, NC to the pin, internal pull-up, HIGH means pressed -- and the same
// detection: a rising-edge interrupt per switch, like the sketch's
// attachInterrupt(..., RISING).
//
// The sketch's ISR only sets a flag and loop() does the stopping. Here the ISR
// only sets a task-notify bit and a dedicated task does the calling, for the
// same reason: stopping a motor takes a lock, writes LEDC and prints, none of
// which belongs in an ISR.
//
// What a switch *means* -- which motor, which direction, whether it stays
// blocked -- is not decided here. `controller`, the one place every command
// passes through, decides and acts.
#pragma once

#include <stdbool.h>

#include "board_config.h"

typedef enum {
    LIMIT_ACTUATOR,      // GPIO9: the actuator, driven on BOARD_LIMIT_ACTUATOR_GUARDS_PIN
    LIMIT_STEPPER_CCW,   // GPIO10: the stepper, turning counter-clockwise (sketch "forward")
    LIMIT_STEPPER_CW,    // GPIO11: the stepper, turning clockwise (sketch "backward")
    LIMIT_COUNT,
} limit_id_t;

// Called from the limit task once per rising edge -- switch released to
// pressed, or one bounce of a contact. The callee must be idempotent: a
// bouncing contact calls it several times for one press.
typedef void (*limit_switch_cb_t)(limit_id_t which);

// Configure the pins, start the limit task and enable the interrupts. Safe to
// call before any motor can run.
void limit_switch_init(limit_switch_cb_t on_pressed);

// Read the pin now: the sketch's `digitalRead(...) == HIGH` check that refuses
// a start toward a switch already pressed.
bool limit_switch_pressed(limit_id_t which);

// "actuator" / "stepper-ccw" / "stepper-cw", for logs and replies.
const char *limit_switch_name(limit_id_t which);
