# Spec: Open/close interlock: roof and stepper

**Status:** Implemented; app walked and console S22–S24 passed on the dock (2026-12-15); reboot bench pending (AC-4)
**Created:** 2026-12-15
**Builds on:** 002 (limit switches), 004 (roof-up from current sensing)
**App side:** `box-app/app/kmp/specs/004-open-close-interlock` (state diagram, button table)

## Problem statement

The only rule between the roof actuator and the stepper today is "one motor at
a time" (`handle_locked`). Two unsafe sequences pass it:

1. The stepper turns while the roof is not at the top (down, half open).
2. The roof closes (the GPIO9-guarded drive, `r` / raw `B`) while the stepper is
   not parked at its counter-clockwise end, GPIO10.

The app greys the buttons, but the firmware is authoritative (constitution 1):
the web page, the serial console and a stale app status all reach
`controller_handle` without the app's rules.

A second problem follows from the first. "Roof at the top" is known only from
current sensing (spec 004), as a latch in RAM. After a reboot with the roof up
and the stepper out, the stepper would be refused (roof not known to be up),
the roof would be refused (stepper not parked), and Extend at the top draws no
current, so current sensing can never see the top again: the box is stuck.

## User scenarios

### Scenario 1: stepper before the top
- **Given** the roof is down, moving, or stopped part way (no roof-up latch)
- **When** any client sends `c` or `w`
- **Then** the dock refuses: "Blocked: roof not up -- extend until current sensing sees the top"
- **And** with the stepper parked, `w` gets the CCW limit's refusal instead: the limit check runs first. Either way it does not move

### Scenario 2: closing with the stepper out
- **Given** GPIO10 is not pressed
- **When** any client sends `r` (or raw `B`)
- **Then** the dock refuses: "Blocked: stepper not parked -- turn CCW (w) until GPIO10 stops it"

### Scenario 3: the normal cycle
- **Given** the roof down and the stepper parked
- **When** `e`, current sensing sees the top, `c` … `w` until GPIO10 stops it, then `r`
- **Then** every step is accepted

### Scenario 4: reboot with the roof up and the stepper out
- **Given** current sensing latched roof-up, then the stepper turned off its switch, then the dock rebooted
- **When** the dock boots
- **Then** it restores roof-up from NVS and says so once; `w` is accepted, and `r` once GPIO10 is pressed

### Scenario 5: a stale flag
- **Given** NVS says roof-up but GPIO9 (the down switch) reads pressed at boot
- **Then** the flag is cleared and not restored

## Functional requirements

1. FR-1: `c` and `w` are refused unless the roof-up latch is set (current sensing only; the up-timer stop does not set it, as today).
2. FR-2: The closing drive (`GUARDED_ACTUATOR_MOTION`: `r`, raw `B`) is refused unless GPIO10 reads pressed.
3. FR-3: `s` and `f` are never refused. Extend, speed and decay are unaffected.
4. FR-4: The decision is a pure function in `command`, host tested: `open_close_interlock(motion, closing_motion, roof_up, stepper_parked)`.
5. FR-5: The roof-up latch is saved to NVS when it changes (set by current sensing; cleared when the closing drive starts), outside the controller lock, and only when the value differs from what is stored.
6. FR-6: At boot, after NVS is up, the latch is restored when stored and GPIO9 is not pressed (`roof_up_restore`, pure, host tested); a stale flag is cleared.
7. FR-7: README: the interlock, the two refusal lines, bench cases, unit-test rows.

## Acceptance criteria

- [x] AC-1 *(U40, U41: both failed against an allow-everything stub. 39/39 now.)* Host tests for `open_close_interlock` (every motion × roof up/not × parked/not) and `roof_up_restore`, each shown failing against a stub that allows everything.
- [x] AC-2 *(2026-12-15: `idf.py build` clean, IDF 6.0.2; host 39/39 + 16/16.)* `idf.py build` clean with `-Werror`; all host tests pass.
- [x] AC-3 *(2026-12-15, console, after the T6 fix: S24 passed twice: `e` to the current drop, `c` to GPIO11, `w` to GPIO10, `r` closed to GPIO9. S22 passed: roof down, `c` gave `Blocked: roof not up`, `w` (parked) the CCW limit's refusal. S23 passed on the earlier build, same interlock code: `r` with the stepper out gave `Blocked: stepper not parked`. The filter ignored a spike at almost every motor start, on GPIO9, GPIO10 and GPIO11 alike: the switch wiring picks up motor noise))* Bench: Scenarios 1–3 from the serial console.
- [ ] AC-4 *(README bench S26, S27: no reboot in the 2026-12-15 log. Not run yet.)* Bench: Scenario 4 (reboot with the stepper out) and Scenario 5 (press GPIO9 by hand at boot).

## Edge cases

- **GPIO10 is normally closed:** a cut wire reads pressed and allows closing. Accepted by the operator; bench check of the wire.
- **The latch and the timer:** the up-timer stop sets nothing (spec 003), so after it the stepper stays refused; retract a little and extend again.
- **Flash wear:** one write per open and one per close.
- **Raw holds:** `A`/`B` follow the same motions as `e`/`r`, so raw `B` is refused like `r`.

## Non-goals

- Greying buttons on the dock's own web page (it shows the refusal line).
- Parking the stepper automatically before closing.
- Detecting a cut GPIO10 wire.
