// The current-sense driver layer: owns one ADC1 input and nothing else.
//
// Reads the BTS7960's R_IS and L_IS pins (each through 680R to GND and a
// 10k/1uF filter) on BOARD_CURRENT_SENSE_PIN and BOARD_CURRENT_SENSE_L_PIN.
// What the readings *mean* -- motor current, roof up, pinch, driver fault --
// is decided in `command` (host tested) and acted on by `controller`. See
// specs/004-roof-up-current-sense and specs/008-pinch-stop.
//
// ADC continuous (DMA) mode: the frame-done interrupt only wakes a task, which
// averages the frame and reports it. Nothing polls and nothing sleeps.
#pragma once

#include <stdint.h>

#include "board_config.h"

// Called from the current-sense task once per frame (about every
// CURRENT_SENSE_FRAME_MS) with the averaged IS voltages in millivolts: R_IS
// (roof-up side, RPWM) and L_IS (roof-down side, LPWM).
typedef void (*current_sense_cb_t)(uint32_t r_is_mv, uint32_t l_is_mv);

#define CURRENT_SENSE_FRAME_MS  32

// Configure the ADC and start sampling. Safe to call before any motor runs.
void current_sense_init(current_sense_cb_t on_reading);
