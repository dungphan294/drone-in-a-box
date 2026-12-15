# Plan: Open/close interlock

**Spec:** ./spec.md
**Status:** Implemented

## Pure rules (`command`, host tested)

```c
typedef enum { INTERLOCK_ALLOW, INTERLOCK_ROOF_NOT_UP, INTERLOCK_STEPPER_NOT_PARKED } interlock_t;
interlock_t open_close_interlock(motion_t m, motion_t closing, bool roof_up, bool stepper_parked);
bool roof_up_restore(bool stored, bool down_switch_pressed);
```

## Controller

- `handle_locked`: after the one-motor interlock and the limit check, refuse per
  `open_close_interlock(command_motion(cmd), GUARDED_ACTUATOR_MOTION,
  roof-up latch, limit_switch_pressed(LIMIT_STEPPER_CCW))`. GPIO10 is the park
  switch: `#define PARK_LIMIT LIMIT_STEPPER_CCW`.
- Persistence: `controller_handle` and `on_current` compare the roof-up latch
  before and after their work under the lock, then call `roof_up_save()` after
  `UNLOCK()`. NVS namespace `controller`, key `roof_up` (u8). Writes are skipped
  when the stored value already matches.
- `controller_restore(void)`: called from `app_main` after `secrets_init()`
  (which brings NVS up). Reads the flag, applies `roof_up_restore` with
  `limit_switch_pressed(LIMIT_ACTUATOR)`, sets the latch under the lock, clears a
  stale flag, prints one line.
- `controller` REQUIRES `nvs_flash`.

## Constitution check

- Firmware authoritative: the rule is in `handle_locked`, which every client reaches.
- No polling: event-driven writes only.
- Hardware-free logic host tested: both decisions.
- `-Werror`: built with it.
