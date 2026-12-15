// One command path for every client.
//
// The serial console and the web UI both send the same single-character
// commands and both land here, so there is exactly one place where a command
// changes the machine's state. Adding a client does not add a second
// interpretation of what 'e' means.
//
// Nothing here prints: handlers return their reply as text, and the caller
// decides whether it goes to a serial port or into an HTTP response.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CONTROLLER_REPLY_MAX  96

// Buffer every caller of controller_status_json() must provide.
//
// The JSON carries one CONTROLLER_REPLY_MAX string (event) on top of about
// 420 bytes of keys and numbers, so a buffer sized by eye goes
// from "comfortable" to "silently truncated" the moment a field is added --
// and a truncated body fails JSON.parse() in the browser, which reads as the
// dock having gone away. One constant, derived, so adding a field is safe.
// Keep the worst case under 512 bytes too: that is BLE's attribute limit, and
// the status characteristic carries the same JSON (417 bytes at spec 004,
// about 450 with spec 008's L-side current).
#define CONTROLLER_STATUS_JSON_MAX  (480 + CONTROLLER_REPLY_MAX)

void controller_init(void);

// After NVS is up (secrets_init): restore the roof-up latch saved before a
// reboot, unless the down switch is pressed, and start saving its changes
// (spec 007).
void controller_restore(void);

// Apply one command byte. Writes a human-readable reply into `reply`, which
// is always NUL-terminated. Returns false for bytes that mean nothing (CR, LF,
// unrecognised), in which case `reply` is empty.
bool controller_handle(uint8_t c, char *reply, size_t reply_len);

// Current state as JSON, for the web UI's status poll.
void controller_status_json(char *out, size_t out_len);

// Stop both motors now. Used by the web client's
// heartbeat watchdog when a browser stops polling mid-move.
void controller_emergency_stop(const char *why);

// Print the device key over the serial console so a bench client can sign
// requests before BLE pairing exists (spec T14 replaces this).
//
// This needs physical USB access, which the spec explicitly places out of
// scope -- an attacker at the board can reflash it anyway. It is still a
// deliberate hole: it is triggered only by an explicit command and it says so
// loudly in the log.
void controller_reveal_key(void);
