# Spec: Make the dock's BLE service usable by the app

**Status:** Implemented and flashed 2026-12-14 — app works over BLE on iPhone; bonds survive reboots and the app recovers from a dock reboot by itself (2026-12-14); AC-6–AC-8 pending
**Created:** 2026-12-14
**Driven by:** `box-app/app/kmp/specs/002-ble-transport` (the app's BLE transport, implemented, bench-pending)
**Builds on:** ../001-secure-control-interface (BLE service, tasks T15/T16; bench cases B01–B18 never run)

## Problem statement

The app now has a BLE transport written against the facts in its spec's
"What the firmware offers" table. Checking `components/ble_link/ble_link.c`
against that table shows the wire format matches (UUIDs, frame layout,
canonical `BLE` + path, nonce window, error codes, status JSON keys), but the
dock would not work with the app at all:

| # | Finding in `ble_link.c` / `sdkconfig` | Effect on the app |
| --- | --- | --- |
| G1 | The advert is flags (3 B) + name `dock-xxxx` (11 B) + 128-bit service UUID (18 B) = **32 B; the limit is 31**. `ble_gap_adv_set_fields` fails with `EMSGSIZE`, the return code is ignored, and the dock advertises with **no name and no service UUID** | The app scans filtered by the `…5e01` service, so it **finds no dock**. Scenarios 1–6 all fail at step one |
| G2 | `CONFIG_BT_NIMBLE_NVS_PERSIST` is off, so bonds live in RAM only. *(First written as "no store at all": wrong. NimBLE calls `ble_store_config_init()` itself, from its privacy init, under `CONFIG_BT_NIMBLE_STATIC_TO_DYNAMIC`.)* | Every dock reboot forgets every phone. Scenario 3 ("reconnect next time without pairing") fails after a power cycle, and the phone reports a missing key |
| G3 | No `BLE_GAP_EVENT_REPEAT_PAIRING` handler; the default refuses | A phone that forgot the dock (the app's own advice: "Forget this dock in the phone's Bluetooth settings, then pair again") can never pair again until the dock is erased |
| G4 | The pairing read is one-shot on the **first ATT request**. A 32-byte value at the default MTU (23) takes a Read plus a Read Blob; the blob is refused because the window already closed | Pairing fails whenever the read happens before an MTU exchange |
| G5 | The status read re-renders the JSON on every Read Blob | A long read (~420 B, 2 packets at MTU 256) can splice two moments. The app re-reads once when the text does not parse; a splice that still parses shows one wrong reading |
| G6 | Advertising stops at the first connection and only restarts on disconnect. `s_conn` holds one handle | "Two connections at most" is false in practice; a stale connection blocks the app from finding the dock. Notify goes to one connection only, and unsubscribed |
| G8 *(found on the bench, caused by FR-3 as first written)* | A refused command write answers ATT `0x05`. iOS reacts by starting a new pairing on the already-encrypted link. The repeat-pairing handler deleted the bond and retried; the retry failed (SM `0x08`, status 1288). The phone keeps its bond, the dock does not | The first write after a dock reboot is always refused (the app's nonce probe), so **every reboot destroyed the bond**, and the next reboot after that showed the iOS pairing pop-up |
| G9 *(found on the bench)* | Every refused signed write answers ATT `0x05` "insufficient authentication". iOS treats that as a link-security problem and starts a pairing; the dock declines it (FR-3), the pairing fails, and the app's write never gets a plain "refused". After a dock reboot (the first write is always refused by the nonce jump) the app stalls on **Connecting** until it is restarted. Logged: `refused /ble/cmd -- nonce outside the window (nonce 7930, mark 8156)`, `bond kept`, then silence | Every dock reboot leaves the app stuck. G8's bond loss had the same trigger |
| G7 | Every heartbeat (`0x00`) prints `BLE: ignored byte 0x00` | 2.5 lines a second on the console while the app is connected, drowning the bench log |

## User scenarios

### Scenario 1: the app finds the dock
- **Given** the dock is powered and nobody is connected
- **When** the app scans for the `…5e01` service
- **Then** the dock is listed as `dock-xxxx`

### Scenario 2: pair at the default MTU
- **Given** the pairing window is open (BOOT or `P`) and the link has not exchanged MTU
- **When** the app reads the 32-byte pairing characteristic (Read, then Read Blob)
- **Then** it gets all 32 bytes, and the window is closed for everyone else

### Scenario 3: reconnect without pairing, across a dock reboot
- **Given** a phone bonded yesterday, and the dock was power-cycled since
- **When** the app connects and reads status
- **Then** the link encrypts with the stored bond: no pairing prompt, no BOOT press

### Scenario 4: the phone forgot the dock
- **Given** the dock still holds a bond for a phone that deleted it
- **When** that phone pairs again
- **Then** the dock replaces the old bond and pairing succeeds (just works, as before)

### Scenario 5: a status read is one moment
- **Given** the actuator is moving and the status JSON is longer than one packet
- **When** the app reads status
- **Then** every packet of that read comes from the same rendering

### Scenario 6: a second phone, or a stale connection
- **Given** one central is connected
- **When** a second one scans
- **Then** the dock is still advertised, until two are connected

## Functional requirements

1. FR-1: The advert carries the flags and the 128-bit service UUID; the complete name goes in the scan response. Both must fit in 31 bytes, checked at compile time. A failure to set either, or to start advertising, is printed.
2. FR-2: Bonds are persisted in NVS (`CONFIG_BT_NIMBLE_NVS_PERSIST=y`), so they survive a reboot. The store keeps at most `CONFIG_BT_NIMBLE_MAX_BONDS` (3) and drops the oldest when full (existing `ble_store_util_status_rr`).
3. FR-3: A repeat pairing from a peer the dock already has a bond for deletes the old bond and retries **only on an unencrypted link** (the phone has lost its keys). On a link already encrypted with that bond (a phone reacting to an ATT error) the bond is kept and the new pairing is ignored. Bonding still grants only encryption: commands still need the device key's signature.
4. FR-4: The pairing read is one-shot **per long read**: a read at offset 0 needs the window open and closes it; a read at offset > 0 is served only on the same connection that made the offset-0 read, and refused otherwise.
5. FR-5: A status read at offset 0 renders the JSON into that connection's snapshot; a read at offset > 0 serves the snapshot. With no snapshot for the connection it renders fresh.
6. FR-6: Advertising restarts after a connection while fewer than `CONFIG_BT_NIMBLE_MAX_CONNECTIONS` are connected, and after every disconnect. Status notify goes to every subscribed connection.
7. FR-7: A signed `0x00` command write is accepted, pets the dead-man and prints nothing. Other ignored bytes still print.

8. FR-8: A signed write refused for its signature or nonce answers ATT **`0x80`**, an application error, instead of `0x05`. Application errors (`0x80`–`0x9F`) carry no security meaning, so no phone starts a pairing over one. Checked at compile time. The refusal log line says which it was (signature, or nonce outside the window) and prints the nonce and the mark, both public.

The rest of the wire contract does not change: UUIDs, frames, the nonce window, `0x02` for a closed pairing window, and the status JSON. FR-8 changes one code, so it ships with a matching app change (box-app spec 002, FR-8 amended): the app accepts `0x80` and still accepts `0x05` from older firmware.

## Acceptance criteria

- [x] AC-1 *U35, U36; both fail against today's rules (2 failures); 34/34 pass.* Host tests for the two read rules (FR-4, FR-5), each shown failing against today's behaviour.
- [x] AC-2 *`_Static_assert(ADV_LEN + RSP_LEN <= 31)` fails the build: "static assertion failed"; the split layout builds clean.* The advert and scan-response size checks are compile-time; the old one-packet layout is shown failing them. `idf.py build` is clean with `-Werror`; all host tests pass.
- [x] AC-3 *Boot log: `BLE: advertising as "dock-8d32"`, no `advertising failed`; `CONFIG_BT_NIMBLE_NVS_PERSIST=y`. NimBLE also logs `Failed to persist local IRK (rc=17)` at every boot with NVS persist on, with or without an extra store init: harmless here, since the dock advertises from its public address and phones find a bonded dock by that address, not by its IRK.* Flashed; the boot log shows the advertised name with no advert error, and `sdkconfig` has `CONFIG_BT_NIMBLE_NVS_PERSIST=y`.
- [x] AC-4 *2026-12-14: the operator reports the app finds the dock and works over Bluetooth.* Bench (a BLE central: the app, nRF Connect, or a script on the Mac): the dock shows up in a scan filtered by `…5e01`, named `dock-xxxx` (Scenario 1).
- [x] AC-5 *2026-12-14, iPhone: forget, BOOT, pair → `link encrypted (status 0), peer ota type 1 id type 0, bonded 1`, key handed over; reboot → `1 bond(s) loaded`; the app reconnected with no pairing prompt (operator). The phone uses a resolvable private address (ota type 1) and the dock resolved it from the stored bond.* Bench: pair and read the key; power-cycle the dock; reconnect and read status with no pairing prompt (Scenarios 2, 3).
- [ ] AC-6 Bench: forget the dock on the phone, then pair again during a new window (Scenario 4).
- [x] AC-9 *U37 fails against the delete-always handler, 35/35 pass, flashed. Bench 2026-12-14, iPhone: paired once more, rebooted the dock, reconnected with no pop-up (operator).* Host test for the FR-3 rule, failing against the delete-always handler. Bench: reboot the dock, reconnect (the first command is refused) → `bond kept`, and after a second reboot `1 bond(s) loaded` and no pop-up.
- [ ] AC-7 Bench: a signed heartbeat every 400 ms prints nothing and keeps a running actuator going; stopping it stops the actuator ~1.5 s later (B17).
- [ ] AC-8 Bench: the app's own AC-7 (its Scenarios 1–6) and firmware cases B01–B18.

- [x] AC-10 *The `_Static_assert` fails the build with `0x05`; the app test `attApplicationError0x80IsARefusedWrite` fails against the old `isAuth`; client 42/42 on JVM and the iOS simulator, shared 16/16, firmware 35/35. Bench 2026-12-14, iPhone with the rebuilt app: dock rebooted with the app open → `1 bond(s) loaded`, `link encrypted … bonded 1`, one `refused … nonce outside the window (nonce 9535, mark 9777)`, no `asked to pair again`; the app returned to Live by itself (operator).* FR-8: the refusal code is checked at compile time to be an application error, shown failing with `0x05`; the app's test classifies ATT `0x80` (Android status and iOS `CBATTErrorDomain Code=128`) as a refused write. Bench: with the app open, reboot the dock → one `refused … nonce outside the window`, no `asked to pair again`, the next write accepted, the app stays Live.

## Edge cases

- **Bond store full** (a fourth phone): the oldest bond is dropped; that phone pairs again.
- **Dock erased** (`nvs_flash_erase`): bonds and key go together; every phone must forget the dock and pair again. Unchanged.
- **Read Blob on a connection that never read offset 0**: pairing refused (`0x02`); status rendered fresh.
- **Two connections reading at once**: each has its own snapshot.
- **Bonds are in NVS in the clear**, like the device key already is. A bond grants link encryption only; it does not widen what flash access already exposes.

## Non-goals

- A nonce characteristic, notify on asynchronous events, a status that fits one notify. Still firmware follow-ups listed by the app spec.
- Opening the pairing window over BLE. Forbidden by design.

## Bench notes (2026-12-14)

- **A bond made at 19:02 was gone by 19:08**: after a dock reboot the iPhone failed
  to encrypt (`encryption failed`, repeated), iOS asked to pair again, and the
  NVS partition held `nimble_bond:local_irk_1` and no peer bond at all. A fresh
  pair at 19:15 was saved and survived two reboots. The earlier loss is not
  explained. If it recurs, the boot line `BLE: N bond(s) loaded` and the
  encryption status line show it at once.
- **The pairing pop-up came from the bond, not from the `0x05` refusals.** Three
  refused command writes during the app's nonce probe raised no prompt on iOS.
  Android is still unchecked (the app spec's plan risk).
- **Diagnostics added during the bench** and kept: `BLE: N bond(s) loaded` at
  boot; `link encrypted|encryption failed (status S), peer ota type T id type U,
  bonded B` on every encryption change; `peer identity resolved`.
- **Opening the serial port can reset the board into download mode**
  (`boot:0x0 (DOWNLOAD…)`), where it does not advertise. A board that "cannot
  be connected" right after a serial tool attached should be reset first.
