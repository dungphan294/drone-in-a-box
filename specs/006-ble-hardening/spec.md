# Spec: BLE hardening — who may bond, how long an idle link may stay, a fresh key

**Status:** Done 2026-12-15
**Created:** 2026-12-14
**Builds on:** ../005-ble-app-readiness (bonds persisted, refusal code 0x80)

## Problem statement

Control over BLE is safe: every command and Wi-Fi write must carry an HMAC
signature from the 32-byte device key, nonces stop replays, and the key is only
handed out during a 60 s window opened by a physical act (BOOT or `P`). But
everything short of control is open to any phone in range:

| # | Today | Consequence |
| --- | --- | --- |
| H1 | Any phone can pair "just works" at any time and is given a **bond** | It can read the full status (roof direction, stepper, limits, current, last event), subscribe to notifies, and with three bonds push the operator's phone out of the store (max 3, oldest dropped), which forces a pairing prompt on the operator |
| H2 | A connection stays as long as the phone wants | Two idle connections (`MAX_CONNECTIONS` = 2) lock the operator's app out |
| H3 | The device key can only be replaced by erasing the flash, which also loses Wi-Fi, the nonce and every bond. `secrets_rotate_key()` exists but nothing calls it | A suspected key leak has no cheap remedy |
| H4 | NVS still holds `dock:key`, a key written by the earlier Arduino sketch (`firmware/dock-ble/esp32_dock`). This firmware never reads it | It was printed during the spec 005 bench. It is not this firmware's key (checked: its bytes appear nowhere else in NVS), but it would come back into use if that sketch were flashed again |

## User scenarios

### Scenario 1: a stranger's phone in range
- **Given** the pairing window is closed
- **When** a phone that has never paired connects and tries to pair, then reads status
- **Then** no bond is stored, the status read is refused, and the dock drops the link within 10 s

### Scenario 2: the operator pairs
- **Given** the operator pressed BOOT
- **When** the app pairs and reads the key within the window
- **Then** the phone is bonded, exactly as today

### Scenario 3: the operator's bonded phone, any day
- **Given** a phone bonded during an earlier window
- **When** the app connects with the window closed
- **Then** it encrypts from the bond and works, exactly as today

### Scenario 4: a phone that forgot the dock
- **Given** the dock still has a bond for a phone that deleted it
- **When** that phone pairs again with the window closed
- **Then** the pairing is refused and the old bond is kept. With BOOT pressed it is replaced (spec 005, Scenario 4)

### Scenario 5: a silent connection
- **Given** a connection that makes no authorised write (a stranger, or the app sent to the background)
- **When** 10 s pass with the pairing window closed
- **Then** the dock drops it, and advertising resumes for whoever is next

### Scenario 6: replace the key
- **Given** the operator suspects the key leaked
- **When** they type `N` on the serial console, then `N` again within 5 s
- **Then** the dock generates a new key; every app must pair again (BOOT + Pair); bonds, Wi-Fi and the nonce are kept

## Functional requirements

1. FR-1: **Bonding only inside the pairing window.** A new pairing stores a bond only while the window is open (BOOT or `P`). Outside it the pairing completes without a bond, which gives that one link encryption and nothing else.
2. FR-2: **Status only to bonded links.** A status read on a link that is not bonded answers ATT `0x02` (read not permitted). Notifies go only to bonded, subscribed links. The pairing characteristic keeps its own rule (window + one-shot).
3. FR-3: **Repeat pairing** (the dock holds a bond for the peer): on an encrypted link, keep the bond and refuse (spec 005 G8); on an unencrypted link with the window closed, keep the bond and refuse; with the window open, replace it.
4. FR-4: **Idle links dropped.** A connection with no authorised signed write for `BOARD_BLE_IDLE_DROP_MS` (10 000) is disconnected, unless the pairing window is open. Every authorised write restarts the count. Refused writes do not.
5. FR-5: **Key rotation, serial only.** `N` arms it for 5 s and says so; a second `N` inside that time calls `secrets_rotate_key()` and prints that every app must pair again. Over HTTP or BLE, `N` answers "key rotation is serial-only".
6. FR-6: **Stale key removed.** At boot, `secrets_init` deletes `dock:key` if present and says so once.

Unchanged: the signed-write contract (frames, nonce window, `0x80` refusals), the pairing characteristic, the status JSON, the dead-man.

## Acceptance criteria

- [x] AC-1 *(37/37; U37–U39 fail against today's rules.)* Host tests: repeat-pairing decision (FR-3), idle-drop decision (FR-4), rotation confirm window (FR-5), `N` parses to the rotate command. Each shown failing against today's behaviour.
- [x] AC-2 *(2026-12-15: flashed; first boot logged a `secrets` warning, the second none; `1 bond(s) loaded`.)* `idf.py build` clean with `-Werror`; all host tests pass; flashed; boot log shows the stale-key removal once, then never again.
- [x] AC-3 *(2026-12-15, passed per the operator.)* Bench: with the window closed, pair a second device (nRF Connect, or a second phone) → `0 bond(s)` added, status read refused, dropped after ~10 s (Scenarios 1, 5).
- [x] AC-4 *(2026-12-15: reconnect → `bonded 1`, no new bond, one nonce refusal, then `c`, `w`, `r` accepted. Dock rebooted with the app open, after the key change → `1 bond(s) loaded`, re-encrypted ~1.4 s after boot, one `nonce outside the window (22728, mark 22934)`, no `bad signature`, the app back to Live by itself.)* Bench: the operator's iPhone reconnects and runs as before, including across a dock reboot (Scenario 3, spec 005 B25).
- [x] AC-5 *(2026-12-15: the console logged `dropping a connection -- no authorised write in 10000 ms` each time the app went quiet (three times); reconnect after foregrounding passed per the operator.)* Bench: background the app → the dock logs the idle drop ~10 s later; foreground → it reconnects (Scenario 5).
- [x] AC-6 *(2026-12-15: `device key rotated`; the app's writes refused `bad signature`, its probe then ran past the window and it gave up; BOOT + Pair again → `old bond replaced` (window open, FR-3), `key handed over via BLE`, four nonce refusals from 1, then Live.)* Bench: `N`, `N` → new key; the app is refused ("Pair again"); BOOT + Pair in the app → works again (Scenario 6).

## Edge cases

- **The app's Pair tap before BOOT:** that connection pairs without a bond and its key read is refused; the app closes it. The next tap after BOOT is a fresh connection, pairs inside the window and bonds.
- **A phone forgot the dock and the operator presses BOOT:** FR-3 replaces the bond; the app may still hold the key, so no key read is needed.
- **The window closes mid-pairing:** decided when the pairing request arrives (NimBLE reads `sm_bonding` then).
- **Two connections, one pairing in the window, one stranger:** the stranger's link still has no authorised write and is dropped after 10 s; if it pairs during the window it could bond. The window is 60 s and one-shot by design; FR-1 narrows the hole to it, as for the key.
- **Rotation while the app is connected:** its next write is refused; after 64 refusals it shows "Pair again". Bonds are kept: rotation is about the key, and a bonded phone without the key can only read status.

## Non-goals

- Authenticated (passkey / numeric comparison) pairing: the dock has no display or keypad.
- Flash encryption or secure boot: physical access remains out of the threat model; `K` still prints the key on the console.
- Clearing bonds on rotation. A command to clear bonds can follow if needed.

## Bench notes (2026-12-15)

- **After a key change the refusals change name.** The first seven say
  `bad signature`; then the app's probe has climbed more than a million past
  the mark and they say `nonce outside the window`. The cause is still the key.
  The console checks the nonce first; harmless, but read the first refusal.
- **Pair again replaced the bond** (`known phone is pairing again -- old bond
  replaced`): iOS re-paired with the window open, which FR-3 allows.
- **The app restarts its nonce at 1 with a new key** and finds the mark in four
  refusals (1, 257, 1281, 5377, then accepted).
