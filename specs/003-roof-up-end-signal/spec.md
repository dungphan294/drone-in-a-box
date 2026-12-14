# Spec: Freeing the stepper when the roof is fully up

**Status:** Implemented and flashed 2026-12-14 — bench checks (AC-4–AC-6) and the stroke-time measurement pending
**Created:** 2026-12-14
**Builds on:** ../002-limit-switch-parity/spec.md

## Problem statement

When the roof goes fully up (`e`, the drive on GPIO5), the actuator's
**built-in** limit switch cuts the motor. The firmware never learns this: it is
still driving GPIO5 (`dir e`, duty A = 256), so `actuator_is_driving()` stays
true and the interlock refuses the stepper with
`Actuator is energised ... -- press s first`, and the web page greys out the
stepper buttons. The operator has to know to press STOP first, even though the
roof has visibly stopped.

The other end (roof down, `r`, GPIO4) is fine: the GPIO9 switch stops the
drive, which releases the interlock at once.

## Options considered

| | Approach | Signal | Hardware |
| --- | --- | --- | --- |
| A | Fourth NC limit switch at the top | Real | Switch + wire |
| B | Motor current from the driver's IS pins | Real, indirect | Resistor/filter + ADC; driver must be a BTS7960 |
| **C** | **Auto-stop after the full-stroke time** | **Guess** | **None** |
| D | Stepper buttons stop the actuator first | None | None |

**Chosen: C** (2026-12-14). B was considered and set aside. **Accepted
risk:** the timer is not a position signal. If the roof is slower than the
configured time plus margin, the drive stops short of the top and the stepper
is allowed. The stroke time must be measured on the dock (AC-6).

## User scenarios

### Scenario 1: Roof goes up, the stepper is freed by itself
- **Given** the roof is going up (`e`) at 100 %
- **When** the up-time has passed (the built-in switch has already cut the motor)
- **Then** the firmware stops driving GPIO5, prints `Up: auto-stop after N ms -- roof assumed up, actuator stopped`, and `c`/`w` start the stepper with no `press s first`

### Scenario 2: Slower speed, longer wait
- **Given** the roof is going up at 50 %
- **Then** the auto-stop waits twice as long as at 100 %

### Scenario 3: Anything else cancels the timer
- **Given** the roof is going up and the timer is running
- **When** the operator presses `s`, `r` or raw `B`, or the dead-man fires
- **Then** the timer is cancelled and that command takes effect as before

### Scenario 4: Up again after an auto-stop
- **Given** the auto-stop has fired
- **When** the operator presses `e` again
- **Then** it drives up again with a fresh timer (harmless: the built-in switch holds it at the top)

### Scenario 5: The page shows it
- **Given** the roof is going up
- **Then** the web Direction row shows the seconds left until the auto-stop

## Functional requirements

1. **FR-1** The timer applies to the drive toward the end that has **no** GPIO switch: the motion opposite the GPIO9 guard, decided by pin as in spec 002 (`e` and raw `A` on this board).
2. **FR-2** Timer length = `BOARD_ROOF_UP_MS` × 100 / speed % × (100 + `BOARD_ROOF_UP_MARGIN_PCT`) / 100, with the speed after the stall-floor clamp. Raw `A` counts as 100 %.
3. **FR-3** Every command that starts or changes that drive (`e`, raw `A`, a speed key) arms the timer afresh with the full length for the current speed. It is never shortened by a speed change.
4. **FR-4** When the drive is no longer that motion after any command (`s`, `r`, raw `B`), or after the dead-man, the timer is cancelled.
5. **FR-5** On expiry, under the controller lock, if the timer is still current and the actuator is still driving that way: stop it (both inputs low), record and print the event. Nothing is latched; `e` stays allowed.
6. **FR-6** The timer is an `esp_timer` one-shot (constitution 3); the length and end mapping are in the host-tested `command` component (constitution 4).
7. **FR-7** The interlock is unchanged; it is released because the drive has stopped.
8. **FR-8** The status JSON carries `upStopInMs` (0 when not armed), and the web Direction row shows it.

## Acceptance criteria

- [x] AC-1 *U27; fails if the length ignores speed.* Host test: length at 100 % and 50 %; a speed below the floor uses the floor; margin applied; no overflow at large values.
- [x] AC-2 *U28; fails with the guard moved to GPIO5.* Host test: on this board's pins the timed motion is `e`/`A`, never `r`/`B`, and it is the opposite of the GPIO9 guard.
- [x] AC-3 *`idf.py build` clean; 26/26 `command` tests and `auth` pass; flashed.* Firmware builds with `-Werror`; all host tests pass.
- [ ] AC-4 Bench: `e` at 100 %, wait; the auto-stop message appears and `c` starts without STOP.
- [ ] AC-5 Bench: `e`, then `s` before the timer: no auto-stop message later.
- [ ] AC-6 Bench: from fully down, `e` at 50 %: the roof is fully up before the auto-stop fires (confirms `BOARD_ROOF_UP_MS` and the margin).

## Edge cases

- **Started part-way up:** the timer is a full stroke, so it fires after the roof is up. Safe, just a longer wait.
- **Roof slower than the time plus margin** (load, low supply): stops short of the top and frees the stepper. Accepted risk; AC-6 checks it.
- **Timer fires while a command holds the lock:** the callback waits for the lock, then checks that the timer is still current, so a cancelled timer never stops anything.
- **Reboot while going up:** the actuator is off at boot; nothing to cancel.

## Open questions

- Resolved: stroke time not yet measured. `BOARD_ROOF_UP_MS` ships as a
  **10 000 ms placeholder** with a 20 % margin, marked MEASURE; AC-6 sets it.

## Non-goals

- No new hardware, no position feedback, no change to the limit switches or
  key names.
