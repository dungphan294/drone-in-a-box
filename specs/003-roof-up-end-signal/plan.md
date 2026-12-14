# Plan: Roof-up auto-stop timer

**Spec:** ./spec.md

## Approach

**Config (`board_config.h`).** `BOARD_ROOF_UP_MS 10000` (placeholder, MEASURE)
and `BOARD_ROOF_UP_MARGIN_PCT 20`, in the actuator section next to the
limit switches.

**Rule (`command`, host tested).**
- `uint32_t roof_up_timeout_ms(uint32_t full_ms, int speed_pct, int margin_pct)`:
  64-bit arithmetic, speed through `speed_clamp()`.
- The timed motion is `motion_opposite(limit_guarded_actuator_motion(...))`,
  reusing spec 002's functions; no new mapping code.

**Controller.**
- `UNSWITCHED_ACTUATOR_MOTION` = the opposite of `GUARDED_ACTUATOR_MOTION`,
  checked at init against the host-tested mapping like the guard.
- One `esp_timer` one-shot, created in `controller_init()`, with state under
  the lock: `s_up_armed` and `s_up_deadline_us`. (A deadline rather than a
  generation counter: a re-arm moves it, a cancel clears `s_up_armed`, so a
  callback that was already queued sees it is stale.)
- `sync_up_timer(cmd)` runs after every handled command, under the lock:
  - actuator not driving the unswitched motion → cancel;
  - else if the command is `e`, raw `A` or a speed key → arm afresh
    (length from the current speed, or 100 % for a raw hold);
  - else (decay toggle, refused stepper, ...) → leave it as it is.
- `controller_emergency_stop()` cancels.
- Callback (esp_timer task): takes the lock, returns unless it is still armed,
  its deadline has passed and the actuator is still driving the unswitched
  motion, then
  `actuator_set('s', ...)`, `note()`, `printf()`.
- Status JSON: `upStopInMs` = remaining time while armed, else 0.

**Web page.** The Direction row adds `· auto-stop in Ns` while `upStopInMs > 0`.

**Docs.** Banner line, README section and bench rows, `main.c` comment.

## Constitution check

- 3 (no polling): one-shot `esp_timer`, armed only while going up. ✓
- 4 (host-testable logic): length and mapping in `command`. ✓
- 1 (firmware authoritative): the stop is in firmware; the page only displays. ✓
- 2 (dead-man): unchanged and also cancels the timer. ✓

## Risks

- **Placeholder stroke time.** Until measured, 12 s at 100 % may be too long
  (a slow handover) or, on a slower roof, too short. AC-6.
- **Lock order.** The callback takes the same recursive mutex as everything
  else and calls nothing that takes another lock, so there is no new deadlock.
