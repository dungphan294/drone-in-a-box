# Spec: Detecting "roof fully up" from the BTS7960 current sense

**Status:** Implemented and flashed 2026-12-14 — bench checks and threshold tuning pending
**Created:** 2026-12-14
**Builds on:** ../003-roof-up-end-signal/spec.md (the timer stays as a fallback)

## Problem statement

Spec 003 frees the stepper at the roof-up end with a timer, which guesses. The
actuator's driver is a **BTS7960** (IBT-2 board), whose IS pins report the
high-side current. When the built-in switch opens at the top, the motor
current falls to near zero while the firmware is still driving: a real "roof
is up" signal.

## Known hardware (2026-12-14)

| ESP32-S3 | BTS7960 / IBT-2 | Role |
| --- | --- | --- |
| GPIO5 | RPWM | Roof up (`e`, input A) → the **R** half-bridge's high side carries the current |
| GPIO4 | LPWM | Roof down (`r`, input B), guarded by the GPIO9 switch |
| ? | R_EN, L_EN | Q1 |
| GPIO1 (confirmed 2026-12-14) | R_IS via resistor + RC | This spec |

Only **R_IS** is needed: the roof-up drive is on RPWM. In the firmware's
default slow-decay mode RPWM is held at full scale and LPWM is pulsed, so the
R high side carries the motor current in both PWM phases and R_IS is close to
continuous. L_IS is left unconnected. Tying both IS pins together was
considered and rejected: in slow decay the L high side conducts in reverse,
where the IS reading is not specified.

### Proposed sense network

```
 R_IS ──┬── R1 680 Ω ── GND
        └── R2 10 kΩ ──┬── GPIO1 (ADC1_CH0)
                       C1 1 µF
                       GND
```

- R1 sets V = I_motor / k_ILIS × R1 (k_ILIS ≈ 8500 typ). The IS fault current
  (a few mA) × 680 Ω stays below 3.3 V. **Final value depends on Q2 and Q3.**
- R2/C1 (τ = 10 ms) average PWM ripple and limit current into the pin.
- **Pin choice:** the sense input must be an ADC1 pin (GPIO1, 2, 6, 7, 8).
  GPIO12 was asked about and rejected: it is on ADC2, which Wi-Fi uses on the
  S3, so readings would fail while the access point is up. GPIO12 stays free
  for digital use.

## User scenarios

### Scenario 1: Roof reaches the top
- **Given** the roof is going up (`e`)
- **When** the motor current stays below the "stopped" threshold for the settle time, after the start-up blanking
- **Then** the firmware stops driving RPWM, prints `Limit: roof up (current dropped) -- actuator stopped`, latches `e`/`A` as in spec 002, and the stepper can start at once

### Scenario 2: Start-up is not mistaken for the top
- **Given** the roof is down and `e` is pressed
- **Then** readings during the blanking time are ignored, and "up" also requires that running current was seen first (a loose IS wire reads zero)

### Scenario 3: Seeing the current
- **Then** the status JSON and the web Status table show the measured current, so the threshold is set from what the dock draws

### Scenario 4: Fallback
- **Given** the current never drops (sensing broken, or threshold wrong)
- **Then** the spec-003 timer still stops the drive

## Functional requirements

1. **FR-1** R_IS is read on GPIO1 (ADC1_CH0, confirmed) through the network above, using ADC continuous (DMA) mode: the frame-done interrupt wakes a task, so nothing polls (constitution 3). It runs all the time, not only while driving, so the page shows the idle offset too — the CPU is idle between frames.
2. **FR-2** Conversion and decision are pure functions in `command`, under host test (constitution 4): IS volts → motor mA; "up" = running current seen, then below `BOARD_ROOF_UP_STOP_MA` for `BOARD_ROOF_UP_SETTLE_MS`, ignoring `BOARD_ROOF_UP_BLANK_MS` after any start or speed change.
3. **FR-3** "Up" stops the drive and latches `e`/`A` like a limit switch.
4. **FR-4** An IS reading at the fault level stops the actuator and reports `Driver fault (IS high)`.
5. **FR-5** `currentMa` and `isMv` in the status JSON and a Current row in the web Status table, at all times.
6. **FR-6** The spec-003 timer stays, as a fallback.
7. **FR-7** Docs: the README and comments say ZK-5AD; correct them to BTS7960, including that a stop with both inputs low **brakes** (both low sides on) rather than coasting.

## Acceptance criteria

- [x] AC-1 *U29–U34; U31 fails without the "running first" rule, U32 without blanking.* Host tests: conversion; blanking; settle; "running current first"; fault.
- [x] AC-2 *`idf.py build` clean; 32/32 `command` + `auth` pass; flashed, boot log shows `isense: R_IS on GPIO1 (ADC1 ch0)`.* Build with `-Werror`; all host tests pass.
- [ ] AC-3 Bench: GPIO1 stays below 3.3 V in all cases (measure; by design at fault).
- [ ] AC-4 Bench: the page shows the running current going up and near zero at the top, at 100 % and 50 %.
- [ ] AC-5 Bench: `e` from fully down → stops at the top by current, before the timer; `c` starts without STOP.
- [ ] AC-6 Bench: load or hold the roof mid-travel → no false "up".
- [ ] AC-7 Bench: unplug the R_IS wire → no "up" by current; the timer still stops it.

## Open questions

The user wired the network and asked for the code without answering Q1–Q3,
so these are **assumptions**, each a `board_config.h` value or a bench check:

- Q1 R_EN/L_EN: assumed tied high (enabled). The firmware does not drive them.
- Q2 Existing resistor on R_IS: assumed none, so `BOARD_CURRENT_SENSE_OHMS 680`.
  If the reading looks wrong (AC-4), measure R_IS → GND unpowered.
- Q3 Running current: unknown. `BOARD_ROOF_UP_RUN_MA 600` and
  `BOARD_ROOF_UP_STOP_MA 250` are placeholders, set from the web reading (AC-4).
- Q4 Resolved: wired, R_IS on GPIO1.

## Non-goals

- Stall/overload protection beyond the fault level; position from current;
  changes to the limit switches, keys or speeds.
