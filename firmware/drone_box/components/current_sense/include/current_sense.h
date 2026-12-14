// The current-sense driver layer: owns one ADC1 input and nothing else.
//
// Reads the BTS7960's R_IS pin (through 680R to GND and a 10k/1uF filter) on
// BOARD_CURRENT_SENSE_PIN. What the reading *means* -- motor current, roof up,
// driver fault -- is decided in `command` (host tested) and acted on by
// `controller`. See specs/004-roof-up-current-sense.
//
// ADC continuous (DMA) mode: the frame-done interrupt only wakes a task, which
// averages the frame and reports it. Nothing polls and nothing sleeps.
#pragma once

#include <stdint.h>

#include "board_config.h"

// Called from the current-sense task once per frame (about every
// CURRENT_SENSE_FRAME_MS) with the averaged IS voltage in millivolts.
typedef void (*current_sense_cb_t)(uint32_t is_mv);

#define CURRENT_SENSE_FRAME_MS  32

// Configure the ADC and start sampling. Safe to call before any motor runs.
void current_sense_init(current_sense_cb_t on_reading);
