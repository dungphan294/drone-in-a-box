# Spec: Stop the actuator when something is caught (pinch stop)

**Status:** Implemented 2026-12-15. Bench checks and threshold tuning pending
**Created:** 2026-12-15
**Builds on:** ../004-roof-up-current-sense/spec.md (same sense network and ADC driver)
**Plan:** ./plan.md  **Tasks:** ./tasks.md

## Problem statement

Nothing stops the actuator if a hand, or anything else, is in the way. The
roof keeps pushing until the actuator stalls. The BTS7960 already reports
high-side current on its IS pins, and R_IS is read on GPIO1 (spec 004). A
blocked actuator draws current towards stall, which can be detected.

## Hardware

```
 L_IS ──┬── 680 Ω ── GND
        └── 10 kΩ ──┬── GPIO2 (ADC1_CH1)
                    1 µF
                    GND
```

The same network as R_IS on GPIO1. GPIO2 is on ADC1, so it works with Wi-Fi up.

| Motion | Driving input | Current read on |
| --- | --- | --- |
| `e` / `A`, roof up | RPWM (GPIO5) | R_IS → GPIO1 |
| `r` / `B`, roof down | LPWM (GPIO4) | L_IS → GPIO2 |

In slow decay the driving side's high switch stays on for the whole PWM period,
so its IS reading is the motor current. The other side's high switch conducts
in reverse during the off-phase, and the BTS7960 does not specify IS for that.
So only the driving side's reading is used.

## User scenarios

### Scenario 1: Hand caught while closing
- **Given** the roof is going down (`r`)
- **When** the L-side current stays at or above `BOARD_PINCH_RETRACT_MA` for `BOARD_PINCH_HOLD_MS`
- **Then** the actuator stops and the dock reports `Pinch: <mA> mA while driving B (down) -- actuator stopped`

### Scenario 2: Blocked while opening
- The same, on R_IS, with `BOARD_PINCH_EXTEND_MA`

### Scenario 3: Inrush is not a pinch, but a start onto a trapped hand is
- For `BOARD_PINCH_BLANK_MS` after a start, reversal or speed change, only `BOARD_PINCH_INRUSH_MA` trips. After that, the normal trip level applies.

### Scenario 4: Freeing the obstruction
- After a pinch stop, either direction may be commanded. It is a stop, not a latch.

## Functional requirements

1. **FR-1** `current_sense` samples R_IS (GPIO1) and L_IS (GPIO2) in one ADC continuous stream, 2 kHz each, and reports both every 32 ms. Nothing polls.
2. **FR-2** The detector is a pure function in `command` and is host tested: current ≥ limit for ≥ hold → pinch. The limit is `inrush_ma` inside blanking and `trip_ma` after it. A reading below the limit resets the hold.
3. **FR-3** `controller` feeds the driving side's current to the detector and stops the actuator on a pinch. Blanking restarts only when the PWM duties change, so a repeated key cannot keep the detector lenient.
4. **FR-4** The driving side's IS at `BOARD_IS_FAULT_MV` stops the actuator as a driver fault (`R_IS high` / `L_IS high`).
5. **FR-5** The status JSON carries `currentLMa` and `isLMv`. The web Current row shows `R … · L …`.

## Acceptance criteria

- [ ] AC-1 Host tests U43–U46 pass, and U46 is shown to fail without the blanking handover. *Written; logic checked by a Python port on 2026-12-15. The Unity suite has not run yet: the dev laptop has no host C toolchain.*
- [ ] AC-2 `idf.py build` clean with `-Werror`; boot log shows `isense: R_IS on GPIO1 …, L_IS on GPIO2 …`.
- [ ] AC-3 Bench P01–P06 in the README, thresholds tuned at the slowest speed used.

## Known limits

- Stall current falls with speed. Thresholds set at 100 % may never trip at 50 %, so tune at the slowest speed used.
- Detection takes about 10 ms (RC) + up to 32 ms (frame) + 100 ms (hold). The force on a hand in that time depends on the actuator. This is a current-based stop, not a certified safety function.
- If the roof seats hard at the bottom before GPIO9 trips, the pinch stop fires there instead.
