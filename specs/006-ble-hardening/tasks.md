# Tasks: BLE hardening

**Plan:** ./plan.md  **Spec:** ./spec.md

- [x] **T1 — Pure rules under host test** (FR-3, FR-4, FR-5, AC-1): `ble_repeat_pairing`, `ble_idle_drop`, `key_rotation_confirmed`, `N` → `CMD_ROTATE_KEY`.
- [x] **T2 — Key rotation on the console + stale key removal** (FR-5, FR-6).
- [x] **T3 — Bonding gate + status gate** (FR-1, FR-2): `secrets` observer, `sm_bonding`, bonded check.
- [x] **T4 — Repeat pairing + idle drop** (FR-3, FR-4): handler, callouts, `BOARD_BLE_IDLE_DROP_MS`.
- [x] **T5 — Docs:** README (BLE section, console keys, bench cases, unit rows).
- [x] **T6 — Validate:** build and host tests (37/37, fail-first shown); flashed; bench AC-2–AC-6 passed 2026-12-15.
