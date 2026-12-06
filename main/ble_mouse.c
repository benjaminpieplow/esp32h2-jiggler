/*
 * BLE HID-over-GATT mouse (NimBLE).
 *
 * - Normal mode: only bonded hosts may use the device. It advertises as
 *   connectable but NOT discoverable, so it doesn't show up in "add device"
 *   lists. A host that pairs anyway outside pairing mode gets its new bond
 *   deleted and is disconnected.
 * - Pairing mode (hold BOOT, or automatically when nothing is bonded):
 *   advertises as discoverable and accepts one new bond.
 * - Up to CONFIG_BT_NIMBLE_MAX_CONNECTIONS hosts can be connected at once;
 *   movement is sent to all of them.
 */
#include "ble_mouse.h"
#include "config.h"
#include "status_led.h"

#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_store.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

void ble_store_config_init(void);

static const char *TAG = "ble_mouse";

#define MAX_CONN   CONFIG_BT_NIMBLE_MAX_CONNECTIONS
#define MAX_BONDS  CONFIG_BT_NIMBLE_MAX_BONDS

#define APPEARANCE_MOUSE 0x03C2

/* ------------------------------------------------------------------------- */
/* HID report descriptor: 3 buttons, X, Y, wheel (report ID 1)               */
/* ------------------------------------------------------------------------- */
#define MOUSE_REPORT_ID 1

static const uint8_t s_report_map[] = {
    0x05, 0x01,       /* Usage Page (Generic Desktop) */
    0x09, 0x02,       /* Usage (Mouse) */
    0xA1, 0x01,       /* Collection (Application) */
    0x85, MOUSE_REPORT_ID, /* Report ID */
    0x09, 0x01,       /*   Usage (Pointer) */
    0xA1, 0x00,       /*   Collection (Physical) */
    0x05, 0x09,       /*     Usage Page (Buttons) */
    0x19, 0x01,       /*     Usage Minimum (1) */
    0x29, 0x03,       /*     Usage Maximum (3) */
    0x15, 0x00,       /*     Logical Minimum (0) */
    0x25, 0x01,       /*     Logical Maximum (1) */
    0x95, 0x03,       /*     Report Count (3) */
    0x75, 0x01,       /*     Report Size (1) */
    0x81, 0x02,       /*     Input (Data, Var, Abs) */
    0x95, 0x01,       /*     Report Count (1) */
    0x75, 0x05,       /*     Report Size (5) */
    0x81, 0x01,       /*     Input (Const) padding */
    0x05, 0x01,       /*     Usage Page (Generic Desktop) */
    0x09, 0x30,       /*     Usage (X) */
    0x09, 0x31,       /*     Usage (Y) */
    0x09, 0x38,       /*     Usage (Wheel) */
    0x15, 0x81,       /*     Logical Minimum (-127) */
    0x25, 0x7F,       /*     Logical Maximum (127) */
    0x75, 0x08,       /*     Report Size (8) */
    0x95, 0x03,       /*     Report Count (3) */
    0x81, 0x06,       /*     Input (Data, Var, Rel) */
    0xC0,             /*   End Collection */
    0xC0,             /* End Collection */
};

/* bcdHID 1.11, country 0, flags: NormallyConnectable */
static const uint8_t s_hid_info[4] = { 0x11, 0x01, 0x00, 0x02 };
/* Report Reference: report ID, type = Input */
static const uint8_t s_report_ref[2] = { MOUSE_REPORT_ID, 0x01 };
/* PnP ID: vendor ID source USB-IF, VID 0x303A (Espressif), PID 0x8001, ver 1.00 */
static const uint8_t s_pnp_id[7] = { 0x02, 0x3A, 0x30, 0x01, 0x80, 0x00, 0x01 };

static uint8_t s_input_report[4];     /* buttons, x, y, wheel */
static uint16_t s_input_report_handle;

/* ------------------------------------------------------------------------- */
/* State                                                                     */
/* ------------------------------------------------------------------------- */
typedef struct {
    bool used;
    bool encrypted;
    bool subscribed;
    uint16_t handle;
    esp_timer_handle_t param_timer;
} conn_slot_t;

typedef enum { ADV_NONE, ADV_RECONNECT_FAST, ADV_RECONNECT_SLOW, ADV_PAIRING } adv_mode_t;

static conn_slot_t s_conn[MAX_CONN];
static uint8_t s_own_addr_type;
static volatile bool s_synced;
static volatile bool s_pairing;
static int s_known_bonds;
static adv_mode_t s_adv_mode = ADV_NONE;
static esp_timer_handle_t s_pairing_timer;
static SemaphoreHandle_t s_lock; /* guards the state above (host task, button task, timers) */
#define LOCK()   xSemaphoreTakeRecursive(s_lock, portMAX_DELAY)
#define UNLOCK() xSemaphoreGiveRecursive(s_lock)

static int gap_event(struct ble_gap_event *event, void *arg);
static void advertise_update(void);

/* ------------------------------------------------------------------------- */
/* GATT                                                                      */
/* ------------------------------------------------------------------------- */
static int chr_access(uint16_t conn_handle, uint16_t attr_handle,
                      struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    uint16_t uuid;
    int rc = 0;

    switch (ctxt->op) {
    case BLE_GATT_ACCESS_OP_READ_CHR:
        uuid = ble_uuid_u16(ctxt->chr->uuid);
        switch (uuid) {
        case 0x2A4A: rc = os_mbuf_append(ctxt->om, s_hid_info, sizeof(s_hid_info)); break;
        case 0x2A4B: rc = os_mbuf_append(ctxt->om, s_report_map, sizeof(s_report_map)); break;
        case 0x2A4D: rc = os_mbuf_append(ctxt->om, s_input_report, sizeof(s_input_report)); break;
        case 0x2A29: rc = os_mbuf_append(ctxt->om, DEVICE_MANUFACTURER, strlen(DEVICE_MANUFACTURER)); break;
        case 0x2A50: rc = os_mbuf_append(ctxt->om, s_pnp_id, sizeof(s_pnp_id)); break;
        default: return BLE_ATT_ERR_UNLIKELY;
        }
        return rc == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;

    case BLE_GATT_ACCESS_OP_WRITE_CHR:
        /* HID Control Point (suspend / exit suspend): nothing to do */
        return 0;

    case BLE_GATT_ACCESS_OP_READ_DSC:
        if (ble_uuid_u16(ctxt->dsc->uuid) == 0x2908) {
            rc = os_mbuf_append(ctxt->om, s_report_ref, sizeof(s_report_ref));
            return rc == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        return BLE_ATT_ERR_UNLIKELY;

    default:
        return BLE_ATT_ERR_UNLIKELY;
    }
}

#define F_READ_ENC (BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC)

static const struct ble_gatt_svc_def s_gatt_svcs[] = {
    {
        /* HID Service */
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(0x1812),
        .characteristics = (struct ble_gatt_chr_def[]) {
            {   /* HID Information */
                .uuid = BLE_UUID16_DECLARE(0x2A4A),
                .access_cb = chr_access,
                .flags = F_READ_ENC,
            },
            {   /* Report Map */
                .uuid = BLE_UUID16_DECLARE(0x2A4B),
                .access_cb = chr_access,
                .flags = F_READ_ENC,
            },
            {   /* HID Control Point */
                .uuid = BLE_UUID16_DECLARE(0x2A4C),
                .access_cb = chr_access,
                .flags = BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE_ENC,
            },
            {   /* Input Report (mouse) */
                .uuid = BLE_UUID16_DECLARE(0x2A4D),
                .access_cb = chr_access,
                .val_handle = &s_input_report_handle,
                .flags = F_READ_ENC | BLE_GATT_CHR_F_NOTIFY,
                .descriptors = (struct ble_gatt_dsc_def[]) {
                    {   /* Report Reference */
                        .uuid = BLE_UUID16_DECLARE(0x2908),
                        .att_flags = BLE_ATT_F_READ | BLE_ATT_F_READ_ENC,
                        .access_cb = chr_access,
                    },
                    { 0 },
                },
            },
            { 0 },
        },
    },
    {
        /* Device Information Service */
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(0x180A),
        .characteristics = (struct ble_gatt_chr_def[]) {
            {   /* Manufacturer Name */
                .uuid = BLE_UUID16_DECLARE(0x2A29),
                .access_cb = chr_access,
                .flags = BLE_GATT_CHR_F_READ,
            },
            {   /* PnP ID */
                .uuid = BLE_UUID16_DECLARE(0x2A50),
                .access_cb = chr_access,
                .flags = BLE_GATT_CHR_F_READ,
            },
            { 0 },
        },
    },
    { 0 },
};

/* ------------------------------------------------------------------------- */
/* Helpers                                                                   */
/* ------------------------------------------------------------------------- */
static int bond_count(void)
{
    ble_addr_t peers[MAX_BONDS];
    int n = 0;
    if (ble_store_util_bonded_peers(peers, &n, MAX_BONDS) != 0) {
        return 0;
    }
    return n;
}

static conn_slot_t *slot_find(uint16_t handle)
{
    for (int i = 0; i < MAX_CONN; i++) {
        if (s_conn[i].used && s_conn[i].handle == handle) {
            return &s_conn[i];
        }
    }
    return NULL;
}

static int conn_count(void)
{
    int n = 0;
    for (int i = 0; i < MAX_CONN; i++) {
        n += s_conn[i].used;
    }
    return n;
}

static void param_timer_cb(void *arg)
{
    conn_slot_t *slot = arg;
    if (!slot->used) {
        return;
    }
    struct ble_gap_upd_params p = {
        .itvl_min = CONN_ITVL_MIN,
        .itvl_max = CONN_ITVL_MAX,
        .latency = CONN_LATENCY,
        .supervision_timeout = CONN_SUPERVISION_TMO,
        .min_ce_len = 0,
        .max_ce_len = 0,
    };
    int rc = ble_gap_update_params(slot->handle, &p);
    if (rc != 0) {
        ESP_LOGW(TAG, "conn %d: param update request failed (%d)", slot->handle, rc);
    }
}

static void pairing_stop(bool success)
{
    if (!s_pairing) {
        return;
    }
    s_pairing = false;
    esp_timer_stop(s_pairing_timer);
    status_led_set_mode(LED_MODE_OFF);
    if (success) {
        status_led_flash(0, 255, 0, 600);
    }
    ESP_LOGI(TAG, "pairing mode %s", success ? "done: new host paired" : "timed out");
    advertise_update();
}

static void pairing_timer_cb(void *arg)
{
    LOCK();
    pairing_stop(false);
    UNLOCK();
}

/* ------------------------------------------------------------------------- */
/* Advertising                                                               */
/* ------------------------------------------------------------------------- */
/* Some builds of NimBLE (e.g. Arduino core 4.x) have extended advertising
 * enabled, which disables the legacy ble_gap_adv_* calls. These helpers pick
 * the right API; with extended advertising we still send legacy PDUs so every
 * host can see us. */
#if MYNEWT_VAL(BLE_EXT_ADV)
#define ADV_INSTANCE 0
static bool adv_active(void) { return ble_gap_ext_adv_active(ADV_INSTANCE); }
static void adv_stop(void)   { ble_gap_ext_adv_stop(ADV_INSTANCE); }
#else
static bool adv_active(void) { return ble_gap_adv_active(); }
static void adv_stop(void)   { ble_gap_adv_stop(); }
#endif

static void advertise_start(adv_mode_t mode)
{
    struct ble_hs_adv_fields f = { 0 };
    const char *name = ble_svc_gap_device_name();
    ble_uuid16_t hid_uuid = BLE_UUID16_INIT(0x1812);

    f.flags = BLE_HS_ADV_F_BREDR_UNSUP | (mode == ADV_PAIRING ? BLE_HS_ADV_F_DISC_GEN : 0);
    f.appearance = APPEARANCE_MOUSE;
    f.appearance_is_present = 1;
    f.uuids16 = &hid_uuid;
    f.num_uuids16 = 1;
    f.uuids16_is_complete = 1;
    f.name = (uint8_t *)name;
    f.name_len = strlen(name);
    f.name_is_complete = 1;

    uint32_t itvl_min, itvl_max;
    int32_t duration_ms = 0; /* 0 = forever */
    switch (mode) {
    case ADV_PAIRING:
        itvl_min = BLE_GAP_ADV_ITVL_MS(30);
        itvl_max = BLE_GAP_ADV_ITVL_MS(50);
        break;
    case ADV_RECONNECT_FAST:
        /* fast for 30 s after losing a host, then fall back to slow */
        itvl_min = BLE_GAP_ADV_ITVL_MS(30);
        itvl_max = BLE_GAP_ADV_ITVL_MS(50);
        duration_ms = 30000;
        break;
    case ADV_RECONNECT_SLOW:
    default:
        itvl_min = BLE_GAP_ADV_ITVL_MS(1000);
        itvl_max = BLE_GAP_ADV_ITVL_MS(1200);
        break;
    }

    int rc;
#if MYNEWT_VAL(BLE_EXT_ADV)
    struct ble_gap_ext_adv_params p = { 0 };
    p.connectable = 1;
    p.scannable = 1;
    p.legacy_pdu = 1;
    p.itvl_min = itvl_min;
    p.itvl_max = itvl_max;
    p.own_addr_type = s_own_addr_type;
    p.primary_phy = BLE_HCI_LE_PHY_1M;
    p.secondary_phy = BLE_HCI_LE_PHY_1M;
    p.tx_power = 127; /* no preference */
    p.sid = 0;

    rc = ble_gap_ext_adv_configure(ADV_INSTANCE, &p, NULL, gap_event, NULL);
    if (rc != 0) {
        ESP_LOGE(TAG, "ext_adv_configure failed (%d)", rc);
        return;
    }
    struct os_mbuf *data = os_msys_get_pkthdr(BLE_HS_ADV_MAX_SZ, 0);
    if (!data) {
        ESP_LOGE(TAG, "no mbuf for adv data");
        return;
    }
    rc = ble_hs_adv_set_fields_mbuf(&f, data);
    if (rc == 0) {
        rc = ble_gap_ext_adv_set_data(ADV_INSTANCE, data); /* takes ownership */
    } else {
        os_mbuf_free_chain(data);
    }
    if (rc != 0) {
        ESP_LOGE(TAG, "adv data failed (%d)", rc);
        return;
    }
    rc = ble_gap_ext_adv_start(ADV_INSTANCE, duration_ms / 10, 0);
#else
    rc = ble_gap_adv_set_fields(&f);
    if (rc != 0) {
        ESP_LOGE(TAG, "adv_set_fields failed (%d)", rc);
        return;
    }
    struct ble_gap_adv_params p = { 0 };
    p.conn_mode = BLE_GAP_CONN_MODE_UND;
    p.disc_mode = (mode == ADV_PAIRING) ? BLE_GAP_DISC_MODE_GEN : BLE_GAP_DISC_MODE_NON;
    p.itvl_min = itvl_min;
    p.itvl_max = itvl_max;
    rc = ble_gap_adv_start(s_own_addr_type, NULL,
                           duration_ms ? duration_ms : BLE_HS_FOREVER,
                           &p, gap_event, NULL);
#endif
    if (rc != 0) {
        ESP_LOGE(TAG, "adv_start failed (%d)", rc);
        s_adv_mode = ADV_NONE;
        return;
    }
    s_adv_mode = mode;
    ESP_LOGI(TAG, "advertising: %s",
             mode == ADV_PAIRING ? "pairing" :
             mode == ADV_RECONNECT_FAST ? "reconnect (fast)" : "reconnect (slow)");
}

/* Decide whether/how to advertise based on current state. */
static void advertise_update(void)
{
    if (!s_synced) {
        return;
    }
    int nconn = conn_count();
    adv_mode_t want;

    if (nconn >= MAX_CONN) {
        want = ADV_NONE;
    } else if (s_pairing) {
        want = ADV_PAIRING;
    } else if (s_known_bonds > nconn) {
        /* keep a slow reconnect advert if we're already slow, otherwise start fast */
        want = (s_adv_mode == ADV_RECONNECT_SLOW) ? ADV_RECONNECT_SLOW : ADV_RECONNECT_FAST;
    } else {
        want = ADV_NONE; /* every bonded host is connected: radio quiet */
    }

    if (want == s_adv_mode && adv_active()) {
        return;
    }
    if (adv_active()) {
        adv_stop();
    }
    s_adv_mode = ADV_NONE;
    if (want != ADV_NONE) {
        advertise_start(want);
    }
}

/* ------------------------------------------------------------------------- */
/* GAP events                                                                */
/* ------------------------------------------------------------------------- */
static int gap_event_locked(struct ble_gap_event *event);

static int gap_event(struct ble_gap_event *event, void *arg)
{
    LOCK();
    int rc = gap_event_locked(event);
    UNLOCK();
    return rc;
}

static int gap_event_locked(struct ble_gap_event *event)
{
    struct ble_gap_conn_desc desc;
    conn_slot_t *slot;

    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        /* a connection stops the advertiser */
        s_adv_mode = ADV_NONE;
        if (event->connect.status == 0) {
            ESP_LOGI(TAG, "connected (handle %d)", event->connect.conn_handle);
            for (int i = 0; i < MAX_CONN; i++) {
                if (!s_conn[i].used) {
                    s_conn[i].used = true;
                    s_conn[i].encrypted = false;
                    s_conn[i].subscribed = false;
                    s_conn[i].handle = event->connect.conn_handle;
                    break;
                }
            }
            /* Ask the host to (re-)encrypt; bonded hosts restore keys silently. */
            ble_gap_security_initiate(event->connect.conn_handle);
        }
        advertise_update();
        return 0;

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "disconnected (handle %d, reason 0x%x)",
                 event->disconnect.conn.conn_handle, event->disconnect.reason);
        slot = slot_find(event->disconnect.conn.conn_handle);
        if (slot) {
            esp_timer_stop(slot->param_timer);
            slot->used = false;
        }
        s_adv_mode = (s_adv_mode == ADV_RECONNECT_SLOW) ? ADV_NONE : s_adv_mode;
        advertise_update();
        return 0;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        /* Fast reconnect window over -> advertise_update() continues slowly.
         * (Marking the mode as SLOW while inactive makes it pick SLOW.) */
        if (s_adv_mode == ADV_RECONNECT_FAST &&
            event->adv_complete.reason == BLE_HS_ETIMEOUT) {
            s_adv_mode = ADV_RECONNECT_SLOW;
        } else if (s_adv_mode != ADV_RECONNECT_SLOW) {
            s_adv_mode = ADV_NONE;
        }
        advertise_update();
        return 0;

    case BLE_GAP_EVENT_ENC_CHANGE:
        slot = slot_find(event->enc_change.conn_handle);
        if (event->enc_change.status != 0 || !slot) {
            ESP_LOGW(TAG, "encryption failed (handle %d, status %d)",
                     event->enc_change.conn_handle, event->enc_change.status);
            return 0;
        }
        if (ble_gap_conn_find(event->enc_change.conn_handle, &desc) != 0) {
            return 0;
        }
        {
            int n = bond_count();
            if (n > s_known_bonds) {
                if (s_pairing) {
                    s_known_bonds = n;
                    pairing_stop(true);
                } else {
                    /* Someone paired while we weren't in pairing mode: refuse. */
                    ESP_LOGW(TAG, "unsolicited pairing rejected");
                    ble_store_util_delete_peer(&desc.peer_id_addr);
                    ble_gap_terminate(event->enc_change.conn_handle,
                                      BLE_ERR_REM_USER_CONN_TERM);
                    return 0;
                }
            }
        }
        slot->encrypted = true;
        ESP_LOGI(TAG, "link encrypted (handle %d, bonded %d)",
                 slot->handle, desc.sec_state.bonded);
        esp_timer_stop(slot->param_timer);
        esp_timer_start_once(slot->param_timer, CONN_PARAM_DELAY_MS * 1000ULL);
        return 0;

    case BLE_GAP_EVENT_REPEAT_PAIRING:
        /* A bonded host lost its keys and wants to pair again. */
        if (!s_pairing) {
            return BLE_GAP_REPEAT_PAIRING_IGNORE;
        }
        if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) == 0) {
            ble_store_util_delete_peer(&desc.peer_id_addr);
        }
        s_known_bonds = bond_count();
        return BLE_GAP_REPEAT_PAIRING_RETRY;

    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.attr_handle == s_input_report_handle) {
            slot = slot_find(event->subscribe.conn_handle);
            if (slot) {
                slot->subscribed = event->subscribe.cur_notify;
                ESP_LOGI(TAG, "handle %d %s mouse reports", slot->handle,
                         slot->subscribed ? "subscribed to" : "unsubscribed from");
            }
        }
        return 0;

    case BLE_GAP_EVENT_CONN_UPDATE:
        if (ble_gap_conn_find(event->conn_update.conn_handle, &desc) == 0) {
            ESP_LOGI(TAG, "conn %d params: itvl %.2f ms, latency %d, timeout %d ms",
                     event->conn_update.conn_handle, desc.conn_itvl * 1.25,
                     desc.conn_latency, desc.supervision_timeout * 10);
        }
        return 0;

    case BLE_GAP_EVENT_PASSKEY_ACTION:
        /* Just Works only; nothing to show or enter. */
        return 0;

    default:
        return 0;
    }
}

/* ------------------------------------------------------------------------- */
/* Host callbacks                                                            */
/* ------------------------------------------------------------------------- */
static void on_reset(int reason)
{
    ESP_LOGW(TAG, "host reset, reason %d", reason);
    s_synced = false;
}

static void on_sync(void)
{
    ESP_ERROR_CHECK(ble_hs_util_ensure_addr(0));
    ESP_ERROR_CHECK(ble_hs_id_infer_auto(0, &s_own_addr_type));

    uint8_t addr[6] = { 0 };
    ble_hs_id_copy_addr(s_own_addr_type, addr, NULL);
    ESP_LOGI(TAG, "address %02x:%02x:%02x:%02x:%02x:%02x",
             addr[5], addr[4], addr[3], addr[2], addr[1], addr[0]);

    LOCK();
    s_known_bonds = bond_count();
    ESP_LOGI(TAG, "%d bonded host(s)", s_known_bonds);
    s_synced = true;

    if (s_known_bonds == 0) {
        /* Nothing paired yet: stay pairable until the first host pairs. */
        s_pairing = true;
        status_led_set_mode(LED_MODE_PAIRING);
        ESP_LOGI(TAG, "no bonds: pairing mode until first host pairs");
    }
    advertise_update();
    UNLOCK();
}

/* Store full: drop the oldest bond, and keep our bond count in sync so a
 * new pairing is still detected as "new" by the ENC_CHANGE check. */
static int store_status(struct ble_store_status_event *event, void *arg)
{
    int rc = ble_store_util_status_rr(event, arg);
    LOCK();
    s_known_bonds = bond_count();
    UNLOCK();
    return rc;
}

static void host_task(void *param)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                */
/* ------------------------------------------------------------------------- */
void ble_mouse_init(void)
{
    s_lock = xSemaphoreCreateRecursiveMutex();
    for (int i = 0; i < MAX_CONN; i++) {
        esp_timer_create_args_t a = { .callback = param_timer_cb, .arg = &s_conn[i], .name = "connparam" };
        ESP_ERROR_CHECK(esp_timer_create(&a, &s_conn[i].param_timer));
    }
    esp_timer_create_args_t pa = { .callback = pairing_timer_cb, .name = "pairing" };
    ESP_ERROR_CHECK(esp_timer_create(&pa, &s_pairing_timer));

    ESP_ERROR_CHECK(nimble_port_init());

    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.store_status_cb = store_status;

    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;   /* Just Works */
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    ESP_ERROR_CHECK(ble_gatts_count_cfg(s_gatt_svcs));
    ESP_ERROR_CHECK(ble_gatts_add_svcs(s_gatt_svcs));
    ble_svc_gap_device_name_set(DEVICE_NAME);
    ble_svc_gap_device_appearance_set(APPEARANCE_MOUSE);

    ble_store_config_init();
    nimble_port_freertos_init(host_task);
}

int ble_mouse_move(int8_t dx, int8_t dy)
{
    int sent = 0;
    uint8_t report[4] = { 0, (uint8_t)dx, (uint8_t)dy, 0 };
    LOCK();
    memcpy(s_input_report, report, sizeof(report));

    for (int i = 0; i < MAX_CONN; i++) {
        conn_slot_t *c = &s_conn[i];
        if (!c->used || !c->encrypted || !c->subscribed) {
            continue;
        }
        struct os_mbuf *om = ble_hs_mbuf_from_flat(report, sizeof(report));
        if (!om) {
            continue;
        }
        if (ble_gatts_notify_custom(c->handle, s_input_report_handle, om) == 0) {
            sent++;
        }
    }
    UNLOCK();
    return sent;
}

void ble_mouse_start_pairing(void)
{
    if (!s_synced) {
        return;
    }
    LOCK();
    s_known_bonds = bond_count();
    s_pairing = true;
    esp_timer_stop(s_pairing_timer);
    esp_timer_start_once(s_pairing_timer, PAIRING_WINDOW_S * 1000000ULL);
    status_led_set_mode(LED_MODE_PAIRING);
    ESP_LOGI(TAG, "pairing mode for %d s", PAIRING_WINDOW_S);
    advertise_update();
    UNLOCK();
}

void ble_mouse_clear_bonds(void)
{
    LOCK();
    ESP_LOGW(TAG, "forgetting all bonded hosts");
    for (int i = 0; i < MAX_CONN; i++) {
        if (s_conn[i].used) {
            ble_gap_terminate(s_conn[i].handle, BLE_ERR_REM_USER_CONN_TERM);
        }
    }
    ble_store_clear();
    s_known_bonds = 0;
    advertise_update();
    UNLOCK();
}

bool ble_mouse_is_pairing(void)
{
    return s_pairing;
}
