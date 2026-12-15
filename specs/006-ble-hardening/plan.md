# Plan: BLE hardening

**Spec:** ./spec.md
**Status:** Implemented 2026-12-14

## Approach

Three decisions are pure and go in `command`, host tested (constitution):

```c
typedef enum { BLE_REPAIR_KEEP, BLE_REPAIR_REFUSE, BLE_REPAIR_REPLACE } ble_repair_t;
// encrypted -> KEEP; window shut -> REFUSE; else REPLACE. Both KEEP and REFUSE
// keep the bond and ignore the pairing; they differ only in what is logged.
ble_repair_t ble_repeat_pairing(bool link_encrypted, bool window_open);   // replaces
                                                                          // ble_repeat_pairing_replaces_bond
bool ble_idle_drop(uint32_t idle_ms, uint32_t limit_ms, bool window_open);
bool key_rotation_confirmed(int64_t now_ms, int64_t armed_ms, uint32_t window_ms);  // armed_ms < 0: not armed
```

`N` parses to a new `CMD_ROTATE_KEY`.

## Bonding gate (FR-1)

NimBLE reads `ble_hs_cfg.sm_bonding` when a pairing request arrives
(`ble_sm_pair_cfg`). Keeping it equal to "pairing window open" makes every
pairing outside the window a no-bond pairing, decided at the right moment.

- `secrets` gets an observer: `secrets_on_pairing_change(void (*cb)(bool open))`,
  called from `secrets_open_pairing` and `secrets_close_pairing` (console task,
  `esp_timer` task, or the NimBLE host task on handover). `secrets` stays free
  of any BLE dependency.
- `ble_link` registers a callback that sets `ble_hs_cfg.sm_bonding`; at start it
  is set to the current window state (closed at boot).

## Status gate (FR-2)

`on_status_read`: `ble_gap_conn_find` → `sec_state.bonded`; not bonded →
`BLE_ATT_ERR_READ_NOT_PERMITTED`. `notify_status` skips slots that are not
bonded (`bonded` cached in the slot on every `ENC_CHANGE`).

## Repeat pairing (FR-3)

The handler switches on `ble_repeat_pairing(desc.sec_state.encrypted,
secrets_pairing_open())`: KEEP and REFUSE return `BLE_GAP_REPEAT_PAIRING_IGNORE`
with their own log line; REPLACE deletes the peer and returns `RETRY`.

## Idle drop (FR-4)

A NimBLE callout per slot (`ble_npl_callout`, on NimBLE's default event queue),
so it fires on the **host task** like every other BLE callback: no lock, no
cross-task race on the slots. Armed on connect and on every authorised write
(`unwrap_signed` now takes the connection handle). On expiry:
`ble_idle_drop(now - last_ok, BOARD_BLE_IDLE_DROP_MS, window_open)` → terminate
with `BLE_ERR_REM_USER_CONN_TERM`; otherwise re-arm (window open). Stopped on
disconnect. No polling: one deadline per connection, moved by real events.

`BOARD_BLE_IDLE_DROP_MS 10000` in `board_config.h`. The app writes every
400 ms while foregrounded; ten seconds also covers connect, service discovery
and a nonce probe.

## Key rotation (FR-5)

`main.c`'s serial loop handles `CMD_ROTATE_KEY` like `P`: the first `N` stores
`armed_ms` and prints "press N again within 5 s to replace the device key";
a second within the window calls `secrets_rotate_key()` and prints the result.
Any other byte disarms it. `controller_handle` answers "key rotation is
serial-only" for HTTP and BLE.

## Stale key (FR-6)

`secrets_init`: `nvs_erase_key(h, "key")`; on `ESP_OK`, commit and log
"removed a stale key left by an earlier firmware".

## Constitution check

- *No polling:* callouts and existing callbacks only.
- *Hardware-free logic host tested:* the three decisions and the parse.
- *Secrets never enter git, never logged:* rotation prints no key.
- *Dead-man:* unchanged.

## Risks

- **nRF Connect on the bench** gets dropped after 10 s unless it writes signed
  frames. The BLE bench cases that need a long idle link (B16 subscribe) must
  write within the time, or open the window first.
- **`sm_bonding` is global.** Two links pairing at once see the same setting.
  The window is the boundary either way.

## Changes during implementation

- **The idle deadline is re-checked, not restarted.** An authorised write only
  stores `last_ok_ms`; the callout fires at the deadline, compares, and either
  drops the link or sleeps for the time still left. A heartbeat 2.5 times a
  second costs no timer call.
- **Window changes reach NimBLE as a queued event.** The `secrets` observer runs
  on the console, `esp_timer` or host task; it posts one `ble_npl_event` to
  NimBLE's default queue, and `sm_bonding` is set on the host task.
- **Callouts live outside the slots.** Each owns a timer, and `slot_take()`
  clears its slot with `memset`; they are created once at start.
- **Key rotation is all-or-nothing.** `generate_key` writes the new key to NVS
  first and copies it into RAM only once committed, so a failed save leaves the
  old key in use everywhere.
- **The stale `dock:key`** turned out to belong to the earlier Arduino sketch
  (`firmware/dock-ble`); this firmware keeps its key in `dock:devkey`.
