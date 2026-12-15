# Tasks: Open/close interlock

- [x] **T1 — Pure rules + host tests** (FR-4, FR-6, AC-1): `open_close_interlock`, `roof_up_restore`; fail-first shown.
- [x] **T2 — Enforce in `handle_locked`** (FR-1..FR-3).
- [x] **T3 — Persist and restore roof-up** (FR-5, FR-6): NVS, `controller_restore` from `app_main`.
- [x] **T4 — README** (FR-7).
- [x] **T6 — Bench fix: confirm switch edges** (U42, L16): re-read the pin 5 × 200 µs after an edge; ignore and report a spike. Not a 007 rule, but it blocked S24.
- [ ] **T5 — Validate:** host tests, `idf.py build` done; app walked on the dock; console S22–S24 pass after T6 (AC-3); S26, S27 pending (AC-4).
