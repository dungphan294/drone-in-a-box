# Plan: Make the dock's BLE service usable by the app

**Spec:** ./spec.md
**Status:** Implemented (see "Changes during implementation")

## Approach

All changes are in `components/ble_link/` and the NimBLE config, except two
small read rules. Those are decisions, so they go in `command` (no ESP-IDF
headers) and are host tested, as the constitution asks. The wire contract the
app was written against does not change.

NimBLE calls a characteristic's access callback once per ATT Read or Read Blob,
with `ctxt->offset` set, then strips `offset` bytes from what the callback
appended. The callback must therefore append the **whole** value each time,
and the read rules decide **which** whole value.

## Read rules (`command`, host tested)

```c
typedef enum { BLE_PAIR_REFUSE, BLE_PAIR_HANDOVER, BLE_PAIR_CONTINUE } ble_pair_read_t;

// offset 0:  window open -> HANDOVER (serve, close the window, remember the conn)
//            window shut -> REFUSE
// offset >0: this conn did the HANDOVER -> CONTINUE (serve again, window stays shut)
//            otherwise                  -> REFUSE
ble_pair_read_t ble_pairing_read(uint16_t offset, bool window_open, bool conn_got_key);

// true: render the status JSON now (offset 0, or no snapshot on this conn)
// false: serve this connection's snapshot
bool ble_status_render_fresh(uint16_t offset, bool have_snapshot);
```

Today's behaviour, for the fail-first checks: pairing is "window open →
HANDOVER, else REFUSE" whatever the offset; status always renders fresh.

## `ble_link.c`

- **Per-connection slots** (`CONFIG_BT_NIMBLE_MAX_CONNECTIONS` of them), replacing
  `s_conn`: `{in_use, conn, notify, got_key, snap_len, snap[CONTROLLER_STATUS_JSON_MAX]}`.
  Static, so the JSON no longer sits on the 4 KB host-task stack. All GAP
  events and GATT callbacks run on the NimBLE host task, so no lock is needed.
  - CONNECT (ok): take a slot, then `advertise()`. DISCONNECT: free the slot, then `advertise()`.
  - SUBSCRIBE on the status handle: set `notify` from `cur_notify`.
- **Advert (FR-1):** `adv` = flags + 128-bit UUID (21 B); `rsp` = complete name
  (11 B for `dock-xxxx`) via `ble_gap_adv_rsp_set_fields`. `_Static_assert` on
  both lengths against `BLE_HS_ADV_MAX_SZ`, and on the name fitting `s_name`.
  Every `rc` is checked and printed. `advertise()` returns early if advertising
  is already active or every connection slot is in use.
- **Bonds (FR-2, FR-3):** `CONFIG_BT_NIMBLE_NVS_PERSIST=y` in `sdkconfig.defaults` (and the local
  `sdkconfig`). `BLE_GAP_EVENT_REPEAT_PAIRING`: `ble_gap_conn_find`, then
  `ble_store_util_delete_peer(&desc.peer_id_addr)`, return
  `BLE_GAP_REPEAT_PAIRING_RETRY`.
- **Pairing read (FR-4):** switch on `ble_pairing_read(...)`; HANDOVER calls
  `secrets_note_key_handover` and sets `got_key` on the slot; CONTINUE appends
  the key without touching the window. `got_key` clears on disconnect.
- **Status read (FR-5):** look up the slot; if `ble_status_render_fresh`, render
  into the slot's snapshot (or a static scratch buffer when there is no slot);
  append the snapshot.
- **Notify (FR-6):** for every slot with `notify`, render once and
  `ble_gatts_notify_custom` to that connection. Unsubscribed connections get nothing.
- **Heartbeat (FR-7):** `0x00` that the controller ignores is not printed.

## Constitution check

- *No polling / no busy-wait:* everything is NimBLE callbacks.
- *Hardware-free logic host tested:* both read rules.
- *Secrets never enter git:* bonds go to NVS on the device only.
- *Dead-man:* unchanged; `session_touch(LINK_BLE)` still only on a verified write.
- *`-Werror`:* stays on.

## Risks

- **Existing phones** that bonded with an earlier build hold a bond the dock
  never kept. They fail to encrypt once, and must forget the dock and pair
  again. One time only.
- **Advertising while connected** needs the controller to support a
  connectable advert alongside a peripheral link; the ESP32-S3 does. If
  `ble_gap_adv_start` fails, it is now printed.
- Bench checks need a BLE central; the Mac has no BLE tooling installed.

## Changes during implementation

- **No `ble_store_config_init()` call.** NimBLE already makes it, from its
  privacy init under `CONFIG_BT_NIMBLE_STATIC_TO_DYNAMIC`. The store existed;
  only persistence was missing. The spec's G2 is corrected.
- **`Failed to persist local IRK (rc=17)`** at every boot once NVS persist is on.
  It comes from NimBLE's own startup and appears with or without an extra
  store init. The dock uses its public address, not a resolvable private one,
  so its IRK is not what phones use to find it. Recorded, not fixed.
- **Refusal code `0x80` (FR-8, from bench finding G9).** `BLE_REFUSED_SIGNED_WRITE`
  in `ble_link.c`, `_Static_assert`ed into `0x80`–`0x9F`. Shipped together with
  box-app spec 002's FR-8 amendment, which accepts `0x80` and keeps `0x05`.
- **Bench diagnostics kept:** the bond count on boot, pairing complete,
  encryption change and disconnect; nonce and mark on a refused write.
