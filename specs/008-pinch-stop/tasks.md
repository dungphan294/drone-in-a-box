# Tasks: Stop the actuator when something is caught (pinch stop)

**Plan:** ./plan.md  **Spec:** ./spec.md

- [x] **T1: Config and detector under host test** (FR-2, AC-1)
      `BOARD_PINCH_*` and `BOARD_CURRENT_SENSE_L_PIN` in `board_config.h`; `pinch_detector_*` in `command`; U43–U46 in `test_command.c`. See plan "Rule".
- [x] **T2: `current_sense` reads both IS pins** (FR-1)
      Two-entry ADC pattern, one calibration handle per channel, `cb(r_mv, l_mv)`. See plan "Driver".
- [x] **T3: Controller picks the driving side, stops on pinch or fault, reports L current** (FR-3, FR-4, FR-5)
      `on_current`, `pinch_sync` after every command, reset in `stop_actuator_and_say`, status JSON and buffer size. See plan "Controller".
- [x] **T4: Web Current row, banner, README** (FR-5)
      `R … · L …` row, `Pinch:` boot line, README Pinch stop section, U43–U46, P01–P06.
- [ ] **T5: Validate**
      - `idf.py build` clean with `-Werror` (AC-2).
      - Run the host suite on a machine with gcc. Show U46 failing with the blanking-to-trip handover removed (constitution: fail first).
      - Wire L_IS → GPIO2. Flash. Check the boot log line.
      - Bench P01–P06. Tune `BOARD_PINCH_EXTEND_MA` and `BOARD_PINCH_RETRACT_MA` at the slowest speed used (AC-3). Then update the spec's status and acceptance boxes.

## Notes

T1–T4 were done together in one change on 2026-12-15. Only T5 needs the dock.
