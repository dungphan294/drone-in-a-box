# Spec: Extend/retract only, with latching limit switches

**Status:** Implemented 2026-12-11 — built and host-tested; bench run (AC-8) pending
**Created:** 2026-12-11

## Problem statement

The actuator carries dead-reckoned position code (levels, homing, timed moves)
that the dock no longer needs: three limit switches now mark the ends of travel,
so the operator only needs extend, retract and stop. The switch logic must also
be beyond doubt. Today a switch blocks its direction only while it reads
pressed; if the mechanism rolls back a hair and the switch releases, the same
key drives it further into the end stop. The switches must behave as in
`firmware/LimitSwitchMotor/LimitSwitchMotor.ino`, the sketch tested on the dock,
and once a switch has stopped a motion, that direction must stay blocked no
matter how the operator insists.

## Reference: the sketch, by pin

| # | `LimitSwitchMotor.ino` | Required in drone_box |
| --- | --- | --- |
| R1 | GPIO9 stops the actuator while it is driven on **GPIO4** (`PWM_DOWN`) | Same pin. GPIO4 is input B, driven by `r` and the `B` raw hold |
| R2 | GPIO4 drive refused while GPIO9 is pressed | Same, and also while latched (FR-4) |
| R3 | GPIO5 drive (`e`) never blocked by a switch | Same |
| R4 | GPIO10 stops the stepper walking the phase table backwards (`F`, −1) | `w` (counter-clockwise) |
| R5 | GPIO11 stops the stepper walking forwards (`B`, +1) | `c` (clockwise) |
| R6 | NC switch, C → GND, internal pull-up, HIGH = pressed or broken wire | Same |
| R7 | Rising-edge interrupt latches the press; stop follows within microseconds | Rising-edge interrupt, no polling |
| R8 | The motors may run together | **Not** — one at a time (the interlock). Deliberate difference |

## User scenarios

### Scenario 1: Retract into the switch
- **Given** the actuator is retracting (`r`)
- **When** it reaches the GPIO9 switch
- **Then** it stops at once and the console prints `Limit: actuator switch pressed -- actuator stopped`

### Scenario 2: The operator insists
- **Given** Scenario 1 has happened
- **When** the operator presses `r` again, taps Retract on the web page, sends it over BLE, or uses the `B` raw hold — once or many times, with the switch still pressed or after it has released
- **Then** nothing moves, and every attempt gets `Blocked: actuator limit reached -- extend (e) to move off it`

### Scenario 3: Moving off the switch
- **Given** the retract direction is blocked
- **When** the operator presses `e`
- **Then** the actuator extends, and from then on `r` is allowed again

### Scenario 4: Stepper ends
- **Given** the stepper is turning counter-clockwise (`w`)
- **When** the GPIO10 switch opens
- **Then** the stepper stops; `w` stays blocked, including as a reversal of a clockwise run, until the stepper has turned clockwise. GPIO11 does the same for `c`.

### Scenario 5: Only extend and retract
- **Given** the dock is running
- **When** the operator looks at the console banner or the web page
- **Then** there are no level, home, top or step controls; `h`, `t`, `+`, `-` and `p` do nothing

## Functional requirements

1. **FR-1** The actuator position code is removed: no levels, homing, timed moves or level readout, and the `h`, `t`, `+`, `-`, `p` commands are ignored.
2. **FR-2** The GPIO9 switch guards the actuator drive on GPIO4, decided from pin numbers in `board_config.h`, not from key names.
3. **FR-3** A switch's rising edge stops the motion it guards if that motion is running, and only that motion.
4. **FR-4** A switch **latches** its direction blocked when it stops a motion. A latched or pressed direction is refused for every command that would drive it, from every client (serial, web, BLE), any number of times.
5. **FR-5** The latch releases only when the motor has actually started moving the other way: the actuator driven on GPIO5, or the stepper turning the opposite way.
6. **FR-6** Switches are detected by GPIO interrupt; there is no polling of the switch pins.
7. **FR-7** The interlock stays: the actuator and the stepper are never energised together.

## Acceptance criteria

- [x] AC-1 (FR-1) *`components/positioner` deleted; no references remain; U04 asserts the five keys are ignored.* `positioner` is gone; the build has no `LEVELS`, `TRAVEL_MS`, `HOME_MS`; host tests show `h`, `t`, `+`, `-`, `p` parse as ignored.
- [x] AC-2 (FR-2) *U23; preprocessor check: A=5/B=4 guards B, A=4/B=5 guards A, guard GPIO9 → `#error`. U23 fails with the guard on GPIO5.* Host test: with this board's pins, the GPIO9 switch guards `r` and `B`, not `e` or `A`; a guard pin on neither actuator pin fails to build.
- [x] AC-3 (FR-4) *U25, 50 retries with the switch released. Fails against the old pressed-only rule.* Host test: after a trip, the direction stays blocked with the switch released; other switches are unaffected.
- [x] AC-4 (FR-5) *U25 and U26.* Host test: the latch clears only on movement the other way, not on stop, not on the same direction, not on the other motor.
- [x] AC-5 (FR-3, FR-4) *`refused_by_limit()` runs at the top of `handle_locked()` for every command; `motion_started()` only after a start succeeds.* Code: every actuator and stepper start passes the same refusal in `controller_handle()`.
- [x] AC-6 (FR-6) *`GPIO_INTR_POSEDGE` + task notify; `limit_switch` no longer uses `esp_timer`.* `limit_switch` uses rising-edge interrupts; no timer reads the switch pins.
- [x] AC-7 *`idf.py build` clean; 24/24 `command` tests and the `auth` suite pass.* Firmware builds with `-Werror`; all host tests pass; the latch regression test fails against the old level-only rule.
- [ ] AC-8 Bench: the L-table in the README is run on the dock. (Needs hardware.)

## Edge cases & error handling

- **Switch pressed at boot:** not latched, but the pressed level refuses its direction.
- **Switch pressed by hand while nothing moves:** refused while pressed; no latch, since nothing was stopped.
- **Bounce:** several edges, one stop; latching is idempotent.
- **Broken NC wire:** reads pressed, so that direction is refused — fail-safe.
- **Reboot:** latches are cleared; the pressed level still protects a switch that is still held.
- **Unswitched GPIO5 end of the actuator:** the actuator's built-in switch ends travel; the interlock wants `s` before the stepper there.

## Non-goals

- Key names, motor speeds and the stepper's 200 RPM are unchanged.
- No new switches, no position feedback, no auto-stop timer.
- Reply text need not be byte-identical to the sketch's.
