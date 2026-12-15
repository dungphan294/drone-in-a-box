#include "ble_link.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "sdkconfig.h"
#include "esp_timer.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "nvs_flash.h"
#include "controller.h"
#include "secrets.h"
#include "board_config.h"
#include "command.h"
#include "session.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "wifi_link.h"

// Custom 128-bit UUIDs. NimBLE takes the bytes least-significant first, so
// these read backwards against the canonical string form:
//   service   5f6d8c20-9a1e-4b7c-8d3f-1a2b3c4d5e01
//   pairing   ...5e02      read,   only while the window is open
//   provision ...5e03      write,  signed
//   command   ...5e04      write,  signed
//   status    ...5e05      read + notify
// The 15 shared bytes are BOARD_BLE_UUID_BASE in board_config.h; only the
// leading byte, which selects the characteristic, is chosen here.
#define UUID128(last)  BLE_UUID128_INIT(last, BOARD_BLE_UUID_BASE)

static const ble_uuid128_t UUID_SERVICE   = UUID128(0x01);
static const ble_uuid128_t UUID_PAIRING   = UUID128(0x02);
static const ble_uuid128_t UUID_PROVISION = UUID128(0x03);
static const ble_uuid128_t UUID_COMMAND   = UUID128(0x04);
static const ble_uuid128_t UUID_STATUS    = UUID128(0x05);

// Signed write framing: 8-byte little-endian nonce, 32-byte signature, then
// the payload. Link encryption alone is not enough -- the dock pairs "just
// works", so any device in range can encrypt a link. Only a client that was
// handed the device key through the pairing window can produce the signature.
#define BLE_WRITE_HEADER  (8 + AUTH_SIG_LEN)

// What a refused signature or nonce answers (spec 005, FR-8). Not 0x05
// "insufficient authentication": iOS takes that as a link-security problem and
// starts a pairing on every refusal, which stalled the app after each dock
// reboot. An application error (0x80-0x9F) means only what the app says it
// means. The app accepts this code, and 0x05 from older firmware.
#define BLE_REFUSED_SIGNED_WRITE  0x80
_Static_assert(BLE_REFUSED_SIGNED_WRITE >= 0x80 && BLE_REFUSED_SIGNED_WRITE <= 0x9F,
               "a refused write must be an ATT application error, not a security code");

// The advert and its scan response are 31 bytes each (spec 005, FR-1). All
// three fields in one packet came to 32, so NimBLE refused them and the dock
// advertised with no name and no service: a scan filtered by service, as the
// app's is, found nothing. The UUID goes in the advert -- what scan filters
// match -- and the name in the scan response.
#define NAME_LEN  (sizeof(BOARD_BLE_NAME_PREFIX) - 1 + 5)    // "-xxxx"
#define ADV_LEN   (3 + 2 + 16)                              // flags + 128-bit UUID list
#define RSP_LEN   (2 + NAME_LEN)                            // complete local name
_Static_assert(ADV_LEN <= BLE_HS_ADV_MAX_SZ, "advert over 31 bytes");
_Static_assert(RSP_LEN <= BLE_HS_ADV_MAX_SZ,
               "scan response over 31 bytes: shorten BOARD_BLE_NAME_PREFIX");

#define MAX_CONNS  CONFIG_BT_NIMBLE_MAX_CONNECTIONS

// One per connection. Everything here is touched only from the NimBLE host
// task (GAP events and GATT callbacks both run there), so there is no lock.
typedef struct {
    bool     in_use;
    uint16_t conn;
    bool     notify;        // subscribed to status
    bool     bonded;        // encrypted with a stored bond: may see status
    int64_t  last_ok_ms;    // connect, or the last authorised write
    bool     got_key;       // made the offset-0 pairing read: may read the rest
    uint16_t snap_len;      // 0: no snapshot yet
    char     snap[CONTROLLER_STATUS_JSON_MAX];
} conn_slot_t;

static uint8_t     s_addr_type;
static uint16_t    s_status_handle;
static char        s_name[NAME_LEN + 1];
static conn_slot_t s_slots[MAX_CONNS];
static char        s_scratch[CONTROLLER_STATUS_JSON_MAX];   // off the host-task stack

// One idle deadline per slot (spec 006 FR-4). Kept apart from the slots: a
// callout owns a timer, and slot_take() clears its slot with memset.
static struct ble_npl_callout s_idle[MAX_CONNS];
static struct ble_npl_event   s_window_ev;

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

static conn_slot_t *slot_of(uint16_t conn)
{
    for (int i = 0; i < MAX_CONNS; i++) {
        if (s_slots[i].in_use && s_slots[i].conn == conn) {
            return &s_slots[i];
        }
    }
    return NULL;
}

static conn_slot_t *slot_take(uint16_t conn)
{
    for (int i = 0; i < MAX_CONNS; i++) {
        if (!s_slots[i].in_use) {
            memset(&s_slots[i], 0, sizeof(s_slots[i]));
            s_slots[i].in_use     = true;
            s_slots[i].conn       = conn;
            s_slots[i].last_ok_ms = now_ms();
            ble_npl_callout_reset(&s_idle[i],
                                  ble_npl_time_ms_to_ticks32(BOARD_BLE_IDLE_DROP_MS));
            return &s_slots[i];
        }
    }
    return NULL;
}

static int connections(void)
{
    int n = 0;
    for (int i = 0; i < MAX_CONNS; i++) {
        n += s_slots[i].in_use ? 1 : 0;
    }
    return n;
}

static void say(const char *what)
{
    printf("BLE:   %s\n", what);
    fflush(stdout);
}

static void advertise(void);

static int bonds_stored(void)
{
    int n = 0;
    ble_store_util_count(BLE_STORE_OBJ_TYPE_OUR_SEC, &n);
    return n;
}

// Fires on the host task. Drops the link if it has gone quiet; otherwise
// sleeps until it could next be due. Writes only move last_ok_ms, so a
// heartbeat 2.5 times a second costs no timer call.
static void on_idle_due(struct ble_npl_event *ev)
{
    const int i = (int)(intptr_t)ble_npl_event_get_arg(ev);
    conn_slot_t *slot = &s_slots[i];
    if (!slot->in_use) {
        return;
    }
    const int64_t idle = now_ms() - slot->last_ok_ms;
    const uint32_t idle_ms = idle > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)idle;
    if (ble_idle_drop(idle_ms, BOARD_BLE_IDLE_DROP_MS, secrets_pairing_open())) {
        printf("BLE:   dropping a connection -- no authorised write in %lu ms\n",
               (unsigned long)idle_ms);
        fflush(stdout);
        ble_gap_terminate(slot->conn, BLE_ERR_REM_USER_CONN_TERM);
        return;
    }
    const uint32_t wait = idle_ms < BOARD_BLE_IDLE_DROP_MS
                              ? BOARD_BLE_IDLE_DROP_MS - idle_ms
                              : BOARD_BLE_IDLE_DROP_MS;     // window open: look again later
    ble_npl_callout_reset(&s_idle[i], ble_npl_time_ms_to_ticks32(wait));
}

// Bond only inside the pairing window (spec 006 FR-1). NimBLE reads
// sm_bonding when a pairing request arrives, so a phone pairing with the window
// shut gets an encrypted link and no bond. The window changes on other tasks;
// this runs on the host task, where NimBLE reads the flag.
static void on_window_change(struct ble_npl_event *ev)
{
    (void)ev;
    ble_hs_cfg.sm_bonding = secrets_pairing_open() ? 1 : 0;
}

static void window_changed(bool open)
{
    (void)open;                             // read again on the host task
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_window_ev);
}

// The pairing window lives in `secrets` now: both BLE and the web UI hand the
// key over, so neither transport can own it.
void ble_link_open_pairing(uint32_t seconds) { secrets_open_pairing(seconds); }
void ble_link_close_pairing(const char *why) { secrets_close_pairing(why); }
bool ble_link_pairing_open(void)             { return secrets_pairing_open(); }

// ---------------------------------------------------------------------------
// GATT
// ---------------------------------------------------------------------------
static int on_pairing_read(uint16_t conn, struct ble_gatt_access_ctxt *ctxt)
{
    conn_slot_t *slot = slot_of(conn);
    const ble_pair_read_t r = ble_pairing_read(ctxt->offset, secrets_pairing_open(),
                                               slot != NULL && slot->got_key);
    if (r == BLE_PAIR_REFUSE) {
        say("key read refused -- pairing window is closed");
        return BLE_ATT_ERR_READ_NOT_PERMITTED;
    }
    // The whole key every time: NimBLE strips the offset itself.
    if (os_mbuf_append(ctxt->om, secrets_device_key(), AUTH_KEY_LEN) != 0) {
        return BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    if (r == BLE_PAIR_HANDOVER) {
        // One-shot: the app only ever needs it once, and leaving the window
        // open after a handover widens the hole for no benefit. Only this
        // connection may read the rest of it (a Read Blob at a small MTU).
        if (slot != NULL) {
            slot->got_key = true;
        }
        secrets_note_key_handover("BLE");
    }
    return 0;
}

// Unwrap and verify a signed write. On success *payload/*payload_len point
// into `buf` at the bytes that were signed.
static int unwrap_signed(uint16_t conn, struct ble_gatt_access_ctxt *ctxt, const char *path,
                         uint8_t *buf, size_t buf_len,
                         const uint8_t **payload, size_t *payload_len)
{
    uint16_t len = 0;
    if (ble_hs_mbuf_to_flat(ctxt->om, buf, buf_len, &len) != 0 ||
        len <= BLE_WRITE_HEADER) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }

    uint64_t nonce = 0;
    for (int i = 7; i >= 0; i--) {
        nonce = (nonce << 8) | buf[i];      // little-endian on the wire
    }
    const uint8_t *sig = buf + 8;
    *payload     = buf + BLE_WRITE_HEADER;
    *payload_len = len - BLE_WRITE_HEADER;

    if (!auth_verify_blob(secrets_device_key(), "BLE", path,
                          *payload, *payload_len, nonce, sig,
                          secrets_nonce_high_water())) {
        // Nonce and mark are public (/api/nonce serves the mark): printing
        // them says whether a refusal was the nonce window or the signature.
        const uint64_t mark = secrets_nonce_high_water();
        printf("BLE:   refused %s -- %s (nonce %llu, mark %llu)\n", path,
               auth_nonce_acceptable(nonce, mark) ? "bad signature"
                                                  : "nonce outside the window",
               (unsigned long long)nonce, (unsigned long long)mark);
        fflush(stdout);
        return BLE_REFUSED_SIGNED_WRITE;
    }

    secrets_note_nonce(nonce);
    session_touch(LINK_BLE);                // only an authorised write counts
    conn_slot_t *slot = slot_of(conn);
    if (slot != NULL) {
        slot->last_ok_ms = now_ms();        // and only it keeps the link (FR-4)
    }
    return 0;
}

// To every bonded connection subscribed to status, and only those (FR-2).
static void notify_status(void)
{
    if (s_status_handle == 0) {
        return;
    }
    bool rendered = false;
    for (int i = 0; i < MAX_CONNS; i++) {
        if (!s_slots[i].in_use || !s_slots[i].notify || !s_slots[i].bonded) {
            continue;
        }
        if (!rendered) {
            controller_status_json(s_scratch, sizeof(s_scratch));
            rendered = true;
        }
        struct os_mbuf *om = ble_hs_mbuf_from_flat(s_scratch, strlen(s_scratch));
        if (om != NULL) {
            ble_gatts_notify_custom(s_slots[i].conn, s_status_handle, om);
        }
    }
}

static int on_command_write(uint16_t conn, struct ble_gatt_access_ctxt *ctxt)
{
    uint8_t buf[BLE_WRITE_HEADER + 8];
    const uint8_t *payload = NULL;
    size_t payload_len = 0;

    const int err = unwrap_signed(conn, ctxt, "/ble/cmd", buf, sizeof(buf),
                                  &payload, &payload_len);
    if (err != 0) {
        return err;
    }
    if (payload_len != 1) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }

    char reply[CONTROLLER_REPLY_MAX];
    if (controller_handle(payload[0], reply, sizeof(reply))) {
        printf("BLE:   %c -> %s\n", payload[0], reply);
    } else if (payload[0] != 0x00) {
        // 0x00 is the app's heartbeat, 2.5 times a second: it pets the
        // dead-man (above) and says nothing, or it would drown the console.
        printf("BLE:   ignored byte 0x%02x\n", payload[0]);
    }
    fflush(stdout);
    notify_status();                        // the client sees the result at once
    return 0;
}

// The JSON is longer than one packet, so a read is a Read and Read Blobs.
// Rendering on each would splice two moments into one read; instead the
// offset-0 read renders into this connection's snapshot and the blobs serve it.
static int on_status_read(uint16_t conn, struct ble_gatt_access_ctxt *ctxt)
{
    // Status is for the operator's phone, bonded through the pairing window.
    // A link that only encrypted -- any phone, any time -- sees nothing (FR-2).
    struct ble_gap_conn_desc desc;
    if (ble_gap_conn_find(conn, &desc) != 0 || !desc.sec_state.bonded) {
        return BLE_ATT_ERR_READ_NOT_PERMITTED;
    }
    conn_slot_t *slot = slot_of(conn);
    char *json = (slot != NULL) ? slot->snap : s_scratch;
    size_t len = (slot != NULL) ? slot->snap_len : 0;

    if (ble_status_render_fresh(ctxt->offset, len > 0)) {
        controller_status_json(json, CONTROLLER_STATUS_JSON_MAX);
        len = strlen(json);
        if (slot != NULL) {
            slot->snap_len = (uint16_t)len;
        }
    }
    return os_mbuf_append(ctxt->om, json, len) == 0
               ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

static int on_provision_write(uint16_t conn, struct ble_gatt_access_ctxt *ctxt)
{
    uint8_t raw[BLE_WRITE_HEADER + SECRETS_SSID_MAX + SECRETS_PASS_MAX];
    char buf[SECRETS_SSID_MAX + SECRETS_PASS_MAX + 1] = {0};
    const uint8_t *payload = NULL;
    size_t payload_len = 0;

    const int err = unwrap_signed(conn, ctxt, "/ble/provision", raw, sizeof(raw),
                                  &payload, &payload_len);
    if (err != 0) {
        return err;
    }
    if (payload_len >= sizeof(buf)) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    memcpy(buf, payload, payload_len);
    const uint16_t len = (uint16_t)payload_len;

    // Payload is "ssid\0password". The NUL keeps SSIDs containing any
    // character unambiguous, which a delimiter like ':' would not.
    const char *ssid = buf;
    const size_t ssid_len = strnlen(ssid, len);
    if (ssid_len == 0 || ssid_len >= SECRETS_SSID_MAX || ssid_len == (size_t)len) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    const char *pass = buf + ssid_len + 1;

    if (secrets_set_wifi(ssid, pass) != ESP_OK) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    printf("BLE:   provisioned \"%s\" -- joining\n", ssid);   // never the password
    fflush(stdout);
    wifi_link_reprovision();
    return 0;
}

static int gatt_access(uint16_t conn, uint16_t attr,
                       struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)attr; (void)arg;

    if (ble_uuid_cmp(ctxt->chr->uuid, &UUID_PAIRING.u) == 0) {
        return on_pairing_read(conn, ctxt);
    }
    if (ble_uuid_cmp(ctxt->chr->uuid, &UUID_PROVISION.u) == 0) {
        return on_provision_write(conn, ctxt);
    }
    if (ble_uuid_cmp(ctxt->chr->uuid, &UUID_COMMAND.u) == 0) {
        return on_command_write(conn, ctxt);
    }
    if (ble_uuid_cmp(ctxt->chr->uuid, &UUID_STATUS.u) == 0) {
        return on_status_read(conn, ctxt);
    }
    return BLE_ATT_ERR_UNLIKELY;
}

static const struct ble_gatt_svc_def GATT_SERVICES[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &UUID_SERVICE.u,
        .characteristics = (struct ble_gatt_chr_def[]){
            {
                .uuid      = &UUID_PAIRING.u,
                .access_cb = gatt_access,
                // Encryption required: the key must not cross the air in clear.
                .flags     = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC,
            },
            {
                .uuid      = &UUID_PROVISION.u,
                .access_cb = gatt_access,
                // Encrypted AND signed: encryption hides the password, the
                // signature proves it came from the paired app.
                .flags     = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC,
            },
            {
                .uuid      = &UUID_COMMAND.u,
                .access_cb = gatt_access,
                .flags     = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC,
            },
            {
                .uuid      = &UUID_STATUS.u,
                .access_cb = gatt_access,
                .val_handle = &s_status_handle,
                .flags     = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC |
                             BLE_GATT_CHR_F_NOTIFY,
            },
            { 0 },
        },
    },
    { 0 },
};

// ---------------------------------------------------------------------------
// GAP
// ---------------------------------------------------------------------------
static int on_gap_event(struct ble_gap_event *event, void *arg)
{
    (void)arg;

    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            slot_take(event->connect.conn_handle);
            printf("BLE:   connected (%d of %d)\n", connections(), MAX_CONNS);
            fflush(stdout);
        } else {
            say("connection failed");
        }
        // Advertising stopped when this connection formed. Restart it while a
        // slot is free, or one stale connection hides the dock from the app.
        advertise();
        break;
    case BLE_GAP_EVENT_DISCONNECT: {
        conn_slot_t *slot = slot_of(event->disconnect.conn.conn_handle);
        if (slot != NULL) {
            slot->in_use = false;
            ble_npl_callout_stop(&s_idle[slot - s_slots]);
        }
        printf("BLE:   disconnected (reason %d), %d bond(s) stored\n",
               event->disconnect.reason, bonds_stored());
        fflush(stdout);
        // The dead-man is not disarmed here on purpose: session/ notices the
        // silence and stops the actuator, exactly as it does for Wi-Fi.
        advertise();                        // always be findable again
        break;
    }
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.attr_handle == s_status_handle) {
            conn_slot_t *slot = slot_of(event->subscribe.conn_handle);
            if (slot != NULL) {
                slot->notify = event->subscribe.cur_notify;
            }
        }
        break;
    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        struct ble_gap_conn_desc desc;
        if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) != 0) {
            return BLE_GAP_REPEAT_PAIRING_IGNORE;
        }
        switch (ble_repeat_pairing(desc.sec_state.encrypted, secrets_pairing_open())) {
        case BLE_REPAIR_KEEP:
            // Encrypted with its bond already: iOS reacting to a refused write
            // (ATT 0x05 from older firmware). Replacing the bond here and
            // failing the new pairing left the phone bonded and the dock not
            // (spec 005 G8).
            say("bonded phone asked to pair again on an encrypted link -- bond kept");
            return BLE_GAP_REPEAT_PAIRING_IGNORE;
        case BLE_REPAIR_REFUSE:
            // The phone forgot the dock -- or something claims its address.
            // A new bond is made only through the window (spec 006 FR-3).
            say("known phone is pairing again -- refused, press BOOT to let it");
            return BLE_GAP_REPEAT_PAIRING_IGNORE;
        case BLE_REPAIR_REPLACE:
        default:
            ble_store_util_delete_peer(&desc.peer_id_addr);
            say("known phone is pairing again -- old bond replaced");
            return BLE_GAP_REPEAT_PAIRING_RETRY;
        }
    }
    case BLE_GAP_EVENT_ENC_CHANGE: {
        // Status and address types say why a bonded phone failed to
        // re-encrypt: no stored key for it, or an address that did not
        // resolve to the identity the key is stored under.
        struct ble_gap_conn_desc d;
        const int found = ble_gap_conn_find(event->enc_change.conn_handle, &d);
        conn_slot_t *slot = slot_of(event->enc_change.conn_handle);
        if (slot != NULL) {
            slot->bonded = found == 0 && event->enc_change.status == 0 && d.sec_state.bonded;
        }
        printf("BLE:   %s (status %d), peer ota type %d id type %d, bonded %d, %d bond(s) stored\n",
               event->enc_change.status == 0 ? "link encrypted" : "encryption failed",
               event->enc_change.status,
               found == 0 ? d.peer_ota_addr.type : -1,
               found == 0 ? d.peer_id_addr.type : -1,
               found == 0 ? d.sec_state.bonded : -1,
               bonds_stored());
        fflush(stdout);
        break;
    }
    case BLE_GAP_EVENT_IDENTITY_RESOLVED:
        say("peer identity resolved");
        break;
    case BLE_GAP_EVENT_PARING_COMPLETE:            // NimBLE's spelling
        printf("BLE:   pairing complete (status %d), %d bond(s) stored\n",
               event->pairing_complete.status, bonds_stored());
        fflush(stdout);
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        break;
    default:
        break;
    }
    return 0;
}

static void advertise(void)
{
    if (ble_gap_adv_active() || connections() >= MAX_CONNS) {
        return;
    }

    struct ble_hs_adv_fields adv = {0};
    adv.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    adv.uuids128 = (ble_uuid128_t *)&UUID_SERVICE;
    adv.num_uuids128 = 1;
    adv.uuids128_is_complete = 1;

    struct ble_hs_adv_fields rsp = {0};
    rsp.name = (uint8_t *)s_name;
    rsp.name_len = strlen(s_name);
    rsp.name_is_complete = 1;

    struct ble_gap_adv_params params = {
        .conn_mode = BLE_GAP_CONN_MODE_UND,
        .disc_mode = BLE_GAP_DISC_MODE_GEN,
    };

    const char *step = "advert";
    int rc = ble_gap_adv_set_fields(&adv);
    if (rc == 0) {
        step = "scan response";
        rc = ble_gap_adv_rsp_set_fields(&rsp);
    }
    if (rc == 0) {
        step = "start";
        rc = ble_gap_adv_start(s_addr_type, NULL, BLE_HS_FOREVER, &params,
                               on_gap_event, NULL);
    }
    if (rc != 0) {
        printf("BLE:   advertising failed at %s, rc %d\n", step, rc);
        fflush(stdout);
    }
}

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_addr_type);

    uint8_t addr[6] = {0};
    ble_hs_id_copy_addr(s_addr_type, addr, NULL);
    snprintf(s_name, sizeof(s_name), BOARD_BLE_NAME_PREFIX "-%02x%02x",
             addr[1], addr[0]);
    ble_svc_gap_device_name_set(s_name);

    printf("BLE:   %d bond(s) loaded\n", bonds_stored());
    printf("BLE:   advertising as \"%s\" -- press P to open pairing\n", s_name);
    fflush(stdout);
    advertise();
}

static void on_reset(int reason)
{
    printf("BLE:   stack reset, reason %d\n", reason);
    fflush(stdout);
}

static void host_task(void *param)
{
    (void)param;
    nimble_port_run();                      // returns only on nimble_port_stop()
    nimble_port_freertos_deinit();
}

void ble_link_start(void)
{
    ESP_ERROR_CHECK(nimble_port_init());

    ble_hs_cfg.sync_cb  = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;

    // Just-works pairing: the dock has no display or keypad, so there is no
    // way to confirm a passkey. The link is encrypted, but not authenticated
    // -- a determined attacker in range during the window could
    // man-in-the-middle it. That is why the window is short, operator-opened
    // and one-shot. Noted in the spec's non-goals. Bonding follows the window
    // (on_window_change): shut at boot, so no bond is made until BOOT or 'P'.
    ble_hs_cfg.sm_io_cap     = BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_bonding    = secrets_pairing_open() ? 1 : 0;
    ble_hs_cfg.sm_sc         = 1;           // LE Secure Connections
    ble_hs_cfg.sm_our_key_dist  = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    ble_npl_event_init(&s_window_ev, on_window_change, NULL);
    for (int i = 0; i < MAX_CONNS; i++) {
        ble_npl_callout_init(&s_idle[i], nimble_port_get_dflt_eventq(),
                             on_idle_due, (void *)(intptr_t)i);
    }
    secrets_on_pairing_change(window_changed);

    ble_svc_gap_init();
    ble_svc_gatt_init();
    ESP_ERROR_CHECK(ble_gatts_count_cfg(GATT_SERVICES));
    ESP_ERROR_CHECK(ble_gatts_add_svcs(GATT_SERVICES));

    // Bonds: NimBLE sets up its own store (ble_store_config_init, called from
    // its privacy init under CONFIG_BT_NIMBLE_STATIC_TO_DYNAMIC). It keeps
    // them in RAM unless CONFIG_BT_NIMBLE_NVS_PERSIST is on -- which spec 005
    // turns on in sdkconfig.defaults, so a phone paired yesterday reconnects
    // today, after a reboot, without BOOT and without a pairing prompt.

    nimble_port_freertos_init(host_task);
}
