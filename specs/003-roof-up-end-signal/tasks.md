# Tasks: Roof-up auto-stop timer

**Plan:** ./plan.md  **Spec:** ./spec.md

- [x] **T1 — Config and rule under host test** (FR-1, FR-2, FR-6, AC-1, AC-2)
      `BOARD_ROOF_UP_MS`, `BOARD_ROOF_UP_MARGIN_PCT`; `roof_up_timeout_ms()`;
      tests for length and for the timed motion on this board's pins.
- [x] **T2 — Controller timer** (FR-3, FR-4, FR-5, FR-7, FR-8)
      One-shot, deadline check, `up_timer_sync()`, callback, emergency
      stop cancels, `upStopInMs` in the JSON.
- [x] **T3 — Web Direction row, banner, README**
- [ ] **T4 — Validate** *(build, tests, fail-first and flash done; bench AC-4–AC-6 and measuring BOARD_ROOF_UP_MS pending)*
      Build, host tests, fail-first check of the new test, tick AC-1–AC-3;
      AC-4–AC-6 on the dock.
