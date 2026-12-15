# Plan: Stop the actuator when something is caught (pinch stop)

**Spec:** ./spec.md

## Approach

Add a second IS input next to spec 004's, and a second detector that looks for
current held **above** a level, not dropping below one. It runs on whichever
side is driving. The detector is a pure function in `command`, so it can be host
tested. `controller` only picks the side, feeds the detector and stops. Ruled
out: tying R_IS and L_IS to one pin, because the reverse-conducting side's IS is
unspecified (see spec 004). Also ruled out: a relative "rise above the running
baseline" rule. It is harder to tune and to test, and it can miss a slow squeeze
that the baseline follows.

## Config (`board_config.h`)

| Name | Value | Meaning |
| --- | --- | --- |
| `BOARD_CURRENT_SENSE_L_PIN` | 2 | L_IS input, ADC1_CH1 |
| `BOARD_PINCH_BLANK_MS` | 300 | Inrush allowed after a start, reversal or speed change |
| `BOARD_PINCH_INRUSH_MA` | 4000 | The only level that trips inside blanking |
| `BOARD_PINCH_EXTEND_MA` | 1500 | Trip, input A / RPWM / roof up (R_IS) |
| `BOARD_PINCH_RETRACT_MA` | 1200 | Trip, input B / LPWM / roof down (L_IS) |
| `BOARD_PINCH_HOLD_MS` | 100 | Continuous time at or above the level before a stop |

The `*_MA` values are placeholders, deliberately low. They are tuned on the dock (spec AC-3).
At 680 Ω, 1.2 A is about 96 mV on the pin, and ADC resolution is about 12 mA per mV.

## Rule (`command`, host tested)

- `pinch_params_t { blank_ms, inrush_ma, trip_ma, hold_ms }`
- `pinch_detector_t { driving_ms, high_ms }`, both saturating
- `pinch_detector_reset(d)`
- `bool pinch_detector_feed(d, dt_ms, motor_ma, params)`:
  1. `driving_ms += dt`.
  2. limit = `inrush_ma` while `driving_ms ≤ blank_ms`, otherwise `trip_ma`.
  3. `motor_ma < limit` → `high_ms = 0`, false.
  4. Otherwise `high_ms += dt`, and the result is `high_ms ≥ hold_ms`.

The fault level is not in this detector: `controller` checks it first, on the same reading.

## Driver (`current_sense`)

- The ADC continuous pattern has two entries, R_IS (GPIO1) and L_IS (GPIO2), at 4 kHz in total: 2 kHz and 64 samples per channel per 32 ms frame. The frame size is unchanged.
- One curve-fitting calibration handle per channel.
- The callback changes to `cb(r_is_mv, l_is_mv)`, once per frame. A channel with no samples in a frame reports 0.
- The boot log shows both pins and channels.

## Controller

- `on_current(r_mv, l_mv)`, under the lock:
  - Store both readings and mA values (`s_is_mv`/`s_motor_ma`, `s_is_l_mv`/`s_motor_l_ma`).
  - If the motion differs from `s_pinch_motion`, reset the detector. This covers starts made by paths that skip `pinch_sync`.
  - Not driving: reset the roof-up detector and return.
  - Driving side: `MOTION_ACTUATOR_A` → R, `MOTION_ACTUATOR_B` → L. Only that side's reading is used.
  - Driving side's IS ≥ `BOARD_IS_FAULT_MV` → stop with `Driver fault (R_IS high|L_IS high)`.
  - Pinch → stop with `Pinch: <mA> mA while driving A (up)|B (down) -- actuator stopped`.
  - Otherwise, the unswitched motion feeds spec 004's roof-up detector with the driving side's reading. This is the same as before while the unswitched motion is A.
- `controller_handle()` snapshots the duties before the command. Afterwards, `pinch_sync()` resets the detector only if the duties changed, so a repeated key cannot hold the detector in blanking.
- `stop_actuator_and_say()` also resets the pinch detector.
- Status JSON gains `currentLMa` and `isLMv`. `CONTROLLER_STATUS_JSON_MAX` grows from 448 + reply to 480 + reply.

## Web, docs

- The Current row shows `R n mA (m mV) · L n mA (m mV)`.
- The boot banner gets a `Pinch:` line.
- README: GPIO2 in the wiring table, a Pinch stop section, U43–U46 in the test table, bench rows P01–P06.

## Constitution check

- 1: the stop is decided in firmware, whatever the client. ✓
- 2: a dead-man stop covers a lost client, and this covers an obstruction. It adds to the dead-man stop and does not replace it. ✓
- 3: still one DMA frame interrupt and one task notify. No polling, no delay. ✓
- 4: the detector is in `command`, with no ESP-IDF headers. ✓
- 6: `-Werror` is unchanged. Both host files pass `-Wall -Wextra -Werror -fsyntax-only`. ✓
- **Testing expectations, "fail first": not yet shown.** The host suite could not run on the dev laptop (no host C toolchain, WSL unavailable). The rules were checked with a Python port instead. Run U43–U46 on a machine with gcc, and show U46 failing with blanking removed (T5).

## Risks & tradeoffs

- **Speed dependence.** In slow decay, IS ≈ motor current, and stall current scales with duty. A trip set at 100 % may never fire at 50 %, so tune at the slowest speed used.
- **Reaction time** is about 10 ms (RC) + ≤ 32 ms (frame) + 100 ms (hold). That is fast enough to stop the roof, but it is not a certified safety function.
- **Fast decay (`d`)**: IS ≈ duty × motor current, so readings drop and the trip levels are effectively higher. Tune in the decay mode that ships.
- **Bottom seat**: if the roof seats before GPIO9 trips, a pinch stop replaces the limit stop, and the latch stays unset.
- **Fault check change**: R_IS used to be checked at the fault level in both directions. Now each side is checked only while it drives, to avoid false faults from reverse conduction.
