# Tasks: Extend/retract only, with latching limit switches

**Spec:** ./spec.md

The plan is small enough to live here: the rule goes in the hardware-free
`command` component under host test, `limit_switch` becomes edge-interrupt
driven, and `controller` applies the rule at its single command gate.

- [x] **T1 — Remove position control** (FR-1, AC-1)
      Delete `positioner`; drop `h`/`t`/`+`/`-`/`p`, level JSON fields, the web
      Position buttons, banner lines and board_config mechanics.
- [x] **T2 — The rule, under host test** (FR-2, FR-4, FR-5, AC-2–AC-4)
      `command_motion()`, `motion_opposite()`, `actuator_motion_from_duties()`,
      `limit_guarded_actuator_motion()`, `limit_latch_*()`, `limit_allows()`;
      tests U20–U26.
- [x] **T3 — Pin-bound config** (FR-2)
      `BOARD_LIMIT_ACTUATOR_PIN 9`, `BOARD_LIMIT_ACTUATOR_GUARDS_PIN 4`; drop
      `BOARD_LIMIT_POLL_MS`.
- [x] **T4 — Edge-interrupt `limit_switch`** (FR-6, AC-6)
      POSEDGE ISR → task notify → limit task; `pair_button` shares the ISR service.
- [x] **T5 — Controller** (FR-3, FR-4, FR-5, FR-7, AC-5)
      `on_limit()` stops and latches; `refused_by_limit()` checks pressed or
      latched; `motion_started()` releases the opposite; `#error` on a bad
      guard pin; JSON `limitActuator` + `blocked*`.
- [x] **T6 — Banner, web Limits row, README**
- [ ] **T7 — Validate**
      Build, tests and fail-first checks done. Flash and run the README L-table
      on the dock (AC-8).
