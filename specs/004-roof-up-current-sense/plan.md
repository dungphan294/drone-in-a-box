# Plan: Roof-up detection from the BTS7960 current sense

**Spec:** ./spec.md

## Config (`board_config.h`)

| Name | Value | Meaning |
| --- | --- | --- |
| `BOARD_CURRENT_SENSE_PIN` | 1 | R_IS input, ADC1_CH0 |
| `BOARD_CURRENT_SENSE_OHMS` | 680 | R1, IS → GND |
| `BOARD_BTS7960_K_ILIS` | 8500 | Load current / IS current, datasheet typical |
| `BOARD_ROOF_UP_BLANK_MS` | 500 | Ignore the first part of a start or speed change |
| `BOARD_ROOF_UP_RUN_MA` | 600 | "Running" — must be seen before "up" is believed |
| `BOARD_ROOF_UP_STOP_MA` | 250 | Below this counts as "stopped" |
| `BOARD_ROOF_UP_SETTLE_MS` | 300 | Stopped this long = roof is up |
| `BOARD_IS_FAULT_MV` | 2000 | IS above this is the BTS7960 fault signal, not load |

Normal load stays far below the fault level: 10 A gives 0.8 V; the fault
current (a few mA) gives about 3 V.

## Rule (`command`, host tested)

- `uint32_t is_mv_to_motor_ma(uint32_t mv, uint32_t ohms, uint32_t k_ilis)` —
  `mv × k / ohms`, 64-bit inside.
- `roof_up_detector_t { uint32_t driving_ms, low_ms; bool seen_running; }`
  and `roof_up_params_t` (the five thresholds above).
- `roof_up_detector_reset()`; `roof_up_detector_feed(d, dt_ms, motor_ma, is_mv, params)`
  returns `ROOF_UP_NONE`, `ROOF_UP_REACHED` or `ROOF_UP_FAULT`:
  1. `is_mv ≥ fault_mv` → FAULT, at any time.
  2. `motor_ma ≥ run_ma` → `seen_running`, `low_ms = 0` (counts during blanking too: any real current proves the wire).
  3. Inside the blanking time → NONE.
  4. `motor_ma < stop_ma` and `seen_running` → `low_ms += dt`; REACHED once `≥ settle_ms`.
  5. Otherwise `low_ms = 0`.

## Driver (`current_sense`, new component)

- `current_sense_init(cb)`: ADC continuous on `BOARD_CURRENT_SENSE_PIN`
  (channel from `adc_continuous_io_to_channel`), ADC_ATTEN_DB_12, 12-bit,
  2 kHz, 256-byte frames (64 samples, 32 ms). Curve-fitting calibration.
- `on_conv_done` ISR only notifies the task. The task reads all available
  frames, averages its channel, converts to mV, and calls `cb(mv)` per frame.
- REQUIRES `board_config esp_adc`.

## Controller

- `on_current(mv)` (current-sense task), under the lock:
  - store `s_is_mv`, `s_motor_ma`; `dt` from `esp_timer_get_time()`.
  - Actuator driving and `is_mv ≥ fault_mv` → stop, cancel up-timer,
    `Driver fault (IS high) -- actuator stopped`.
  - Driving the unswitched motion (roof up) → feed the detector; on REACHED:
    stop, cancel the spec-003 timer, `limit_latch_trip(UNSWITCHED)`,
    `Limit: roof up (current dropped) -- actuator stopped`.
  - Not driving up → reset the detector.
- `up_timer_sync()` also resets the detector wherever it arms the timer
  (a start or speed change restarts the blanking).
- `refused_by_limit()`: a motion with no switch is still refused if latched —
  the roof-up end now latches through current sensing. Reply
  `Blocked: roof-up reached -- retract (r) to move off it`. Released by `r`
  through the existing `motion_started()`.
- Status JSON: `currentMa`, `isMv`, `blockedUp`.

## Web, docs

- Status table: `Current` row, `N mA (M mV)`; Limits row gains `up blocked`.
- README: current sensing section, bench rows C01–C07, config table; ZK-5AD →
  BTS7960 corrections, including "stop brakes" (FR-7). Banner line.

## Constitution check

- 3: DMA frame interrupt → task notify; no polling loop, no delay. ✓
- 4: conversion and detector in `command`. ✓
- 1: the stop is decided in firmware. ✓
- 6: `-Werror` unchanged. ✓

## Risks

- **Thresholds are placeholders** until the running current is seen (AC-4).
- **IS offset at zero load** may read a few mV; `STOP_MA` must sit above it.
- **R1 assumption (Q2).** A resistor already on the board halves the reading.
