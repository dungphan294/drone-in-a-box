# Tasks: Make the dock's BLE service usable by the app

**Plan:** ./plan.md  **Spec:** ./spec.md

- [x] **T1 — Read rules under host test** (FR-4, FR-5, AC-1): `ble_pairing_read`, `ble_status_render_fresh` in `command`; tests fail against today's rules.
- [x] **T2 — Advert split and size checks** (FR-1, AC-2): flags + UUID in the advert, name in the scan response, `_Static_assert`s, printed errors.
- [x] **T3 — Bonds** (FR-2, FR-3): NVS persist, repeat-pairing handler (NimBLE already initialises the store).
- [x] **T4 — Connection slots, reads, notify, re-advertise, quiet heartbeat** (FR-4–FR-7).
- [x] **T5 — Docs:** README BLE section and bench notes.
- [x] **T7 — Keep the bond on an encrypted repeat pairing** (FR-3 amended, G8, AC-9): pure rule + test, handler, flashed; bench B24 pending.
- [x] **T8 — Refusal code 0x80** (FR-8, G9, AC-10): firmware constant + compile-time check; box-app `AttError` + test; flashed; bench B25 passed on iPhone.
- [ ] **T6 — Validate:** build, host tests, fail-first, flash done (AC-1–AC-3); bench AC-4–AC-8 (README B01–B23) pending
