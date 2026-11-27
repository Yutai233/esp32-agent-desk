#include "bridge_ble.h"
#include "bridge_task_queue.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "host/ble_hs.h"
#include "host/ble_sm.h"
#include "host/ble_store.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "nvs_flash.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

static const char *TAG = "buddy_ble";
#define PAIRING_WINDOW_US INT64_C(60000000)
#define PAIRING_PIN_COUNT 900000u
#define SMP_PAIRING_DISABLED 1
#define SMP_AUTHENTICATED_SC 4
/* On the wire UUIDs are little-endian. Only this GATT service accepts data. */
static const ble_uuid128_t service_uuid = BLE_UUID128_INIT(
    0x1b, 0xdf, 0x33, 0x8c, 0xd2, 0x26, 0x56, 0x8c, 0x54, 0x4b, 0xb1, 0x54, 0x83, 0x64, 0xd1, 0x4a);
static const ble_uuid128_t write_uuid = BLE_UUID128_INIT(
    0x1b, 0xdf, 0x33, 0x8c, 0xd2, 0x26, 0x56, 0x8c, 0x54, 0x4b, 0xb1, 0x54, 0x84, 0x64, 0xd1, 0x4a);

typedef struct {
    uint32_t epoch;
    uint16_t len;
    uint8_t data[BRIDGE_BLE_CHUNK_MAX];
} ble_chunk_t;

static bridge_task_queue_t chunks_memory;
static QueueHandle_t chunks;
static _Atomic uint32_t rx_epoch;
static uint8_t own_addr_type;
static uint16_t conn_handle = BLE_HS_CONN_HANDLE_NONE;
static uint16_t secured_handle = BLE_HS_CONN_HANDLE_NONE;
static uint16_t pairing_handle = BLE_HS_CONN_HANDLE_NONE;
static bool disconnecting;
static unsigned pair_writes;
static char name[24];
static ble_store_write_fn *store_write;
static ble_store_delete_fn *store_delete;
/* A failed local-key persistence can leave NimBLE's RAM and NVS out of sync. */
static bool bond_store_uncertain;
static struct ble_npl_event control_event;
static portMUX_TYPE connection_lock = portMUX_INITIALIZER_UNLOCKED;
static buddy_connection_status_t connection;
static buddy_connection_action_t requested_action;
static int64_t pairing_until_us;

void ble_store_config_init(void);
static int gap_event(struct ble_gap_event *event, void *arg);

uint32_t bridge_ble_epoch(void)
{
    return atomic_load(&rx_epoch);
}

static void reset_stream(bool active)
{
    const uint32_t epoch = bridge_ble_epoch();
    xQueueReset(chunks);
    atomic_store(&rx_epoch, epoch + (((epoch & 1u) != (uint32_t)active) ? 1u : 2u));
}

static void clear_security(void)
{
    secured_handle = BLE_HS_CONN_HANDLE_NONE;
    if (bridge_ble_epoch() & 1u) reset_stream(false);
}

void bridge_ble_status(int64_t now_us, buddy_connection_status_t *out)
{
    portENTER_CRITICAL(&connection_lock);
    *out = connection;
    const int64_t left_us = pairing_until_us - now_us;
    portEXIT_CRITICAL(&connection_lock);
    if (left_us > 0) out->pairing_seconds = (unsigned)((left_us + 999999) / 1000000);
    else out->pairing_pin = 0;
}

bool bridge_ble_request(buddy_connection_action_t action)
{
    if (action != BUDDY_CONNECTION_PAIR && action != BUDDY_CONNECTION_CANCEL_PAIR &&
        action != BUDDY_CONNECTION_CLEAR_BONDS) return false;
    portENTER_CRITICAL(&connection_lock);
    const bool accepted = connection.ble_available && !connection.pending;
    if (accepted) {
        requested_action = action;
        connection.pending = true;
        connection.result = BUDDY_CONNECTION_RESULT_NONE;
    }
    portEXIT_CRITICAL(&connection_lock);
    return accepted;
}

void bridge_ble_service(void)
{
    const int64_t now_us = esp_timer_get_time();
    portENTER_CRITICAL(&connection_lock);
    const bool work = connection.pending || (pairing_until_us && now_us >= pairing_until_us);
    portEXIT_CRITICAL(&connection_lock);
    if (work) ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &control_event);
}

static int drop_link(void)
{
    if (conn_handle == BLE_HS_CONN_HANDLE_NONE || disconnecting) return 0;
    clear_security();
    const int rc = ble_gap_terminate(conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    disconnecting = rc == 0 || rc == BLE_HS_EALREADY || rc == BLE_HS_ENOTCONN;
    return disconnecting ? 0 : rc;
}

static bool pairing_open(void)
{
    return esp_timer_get_time() < pairing_until_us;
}

static int close_pairing(void)
{
    const bool abort = pairing_handle != BLE_HS_CONN_HANDLE_NONE &&
                       pairing_handle != secured_handle;
    ble_hs_cfg.sm_sec_lvl = SMP_PAIRING_DISABLED;
    pairing_handle = BLE_HS_CONN_HANDLE_NONE;
    pair_writes = 0;
    portENTER_CRITICAL(&connection_lock);
    pairing_until_us = 0;
    connection.pairing_pin = 0;
    portEXIT_CRITICAL(&connection_lock);
    return abort ? drop_link() : 0;
}

static int open_pairing(void)
{
    if (bridge_ble_epoch() & 1u) return BLE_HS_EBUSY;
    int rc = close_pairing();
    if (rc == 0) rc = drop_link();
    if (rc != 0) return rc;

    uint32_t random;
    do {
        random = esp_random();
    } while (random >= UINT32_MAX - UINT32_MAX % PAIRING_PIN_COUNT);
    const int64_t until_us = esp_timer_get_time() + PAIRING_WINDOW_US;
    ble_hs_cfg.sm_sec_lvl = SMP_AUTHENTICATED_SC;
    portENTER_CRITICAL(&connection_lock);
    connection.pairing_pin = 100000u + random % PAIRING_PIN_COUNT;
    pairing_until_us = until_us;
    portEXIT_CRITICAL(&connection_lock);
    return 0;
}

/* Called on the NimBLE host thread; only the finished snapshot is shared. */
static void refresh_bonds(bool store_available)
{
    char addresses[BUDDY_CONNECTION_MAX_BONDS][18] = {0};
    bool ready = false;
    int count = 0;
    if (store_available && !bond_store_uncertain) {
        ble_addr_t peers[BUDDY_CONNECTION_MAX_BONDS];
        const int rc = ble_store_util_bonded_peers(peers, &count, BUDDY_CONNECTION_MAX_BONDS);
        ready = rc == 0;
        if (!ready) ESP_LOGW(TAG, "bond list unavailable: %d", rc);
        for (int i = 0; ready && i < count; ++i) {
            const uint8_t *addr = peers[i].val;
            snprintf(addresses[i], sizeof(addresses[i]), "%02X:%02X:%02X:%02X:%02X:%02X",
                     addr[5], addr[4], addr[3], addr[2], addr[1], addr[0]);
        }
    }
    portENTER_CRITICAL(&connection_lock);
    connection.bonds_ready = ready;
    connection.bond_count = ready ? (unsigned)count : 0;
    memcpy(connection.bond_addresses, addresses, sizeof(addresses));
    portEXIT_CRITICAL(&connection_lock);
}

static int clear_bonds(void)
{
    int rc = close_pairing();
    if (rc == 0) rc = drop_link();
    if (rc != 0) return rc;

    const int types[] = {BLE_STORE_OBJ_TYPE_OUR_SEC, BLE_STORE_OBJ_TYPE_PEER_SEC};
    const union ble_store_key key = {.sec.peer_addr = *BLE_ADDR_ANY};
    for (size_t index = 0; index < sizeof(types) / sizeof(types[0]); ++index) {
        union ble_store_value value;
        while ((rc = ble_store_read(types[index], &key, &value)) == 0) {
            rc = ble_gap_unpair(&value.sec.peer_addr);
            if (rc != 0) return rc;
        }
        if (rc != BLE_HS_ENOENT) return rc;
    }
    return 0;
}

static void finish_command(buddy_connection_result_t result)
{
    portENTER_CRITICAL(&connection_lock);
    connection.pending = false;
    connection.result = result;
    portEXIT_CRITICAL(&connection_lock);
}

static void run_control(struct ble_npl_event *event)
{
    (void)event;
    if (pairing_until_us && !pairing_open()) (void)close_pairing();
    portENTER_CRITICAL(&connection_lock);
    const bool pending = connection.pending;
    const buddy_connection_action_t action = requested_action;
    portEXIT_CRITICAL(&connection_lock);
    if (!pending) return;

    int rc;
    switch (action) {
    case BUDDY_CONNECTION_PAIR: rc = open_pairing(); break;
    case BUDDY_CONNECTION_CANCEL_PAIR: rc = close_pairing(); break;
    case BUDDY_CONNECTION_CLEAR_BONDS:
        rc = clear_bonds();
        refresh_bonds(ble_hs_synced());
        break;
    default: rc = BLE_HS_EINVAL; break;
    }
    finish_command(rc == 0 ? BUDDY_CONNECTION_RESULT_OK : BUDDY_CONNECTION_RESULT_ERROR);
}

static int write_bond(int type, const union ble_store_value *value)
{
    if (type == BLE_STORE_OBJ_TYPE_OUR_SEC || type == BLE_STORE_OBJ_TYPE_PEER_SEC) {
        if (pairing_handle == BLE_HS_CONN_HANDLE_NONE || disconnecting ||
            (!pair_writes && !pairing_open()) || !value->sec.authenticated ||
            !value->sec.sc || !value->sec.ltk_present || value->sec.key_size != 16) {
            return BLE_HS_EAUTHEN;
        }
        const int rc = store_write(type, value);
        if (rc == 0) ++pair_writes;
        else if (type == BLE_STORE_OBJ_TYPE_OUR_SEC && rc != BLE_HS_ESTORE_CAP) bond_store_uncertain = true;
        return rc;
    }
    if (type == BLE_STORE_OBJ_TYPE_PEER_ADDR && pair_writes != 2) return BLE_HS_EAUTHEN;
    return store_write(type, value);
}

static int delete_bond(int type, const union ble_store_key *key)
{
    const int rc = store_delete(type, key);
    if (type == BLE_STORE_OBJ_TYPE_OUR_SEC && rc != 0 && rc != BLE_HS_ENOENT) bond_store_uncertain = true;
    return rc;
}

static int keep_existing_bonds(struct ble_store_status_event *event, void *arg)
{
    (void)event;
    (void)arg;
    return BLE_HS_ESTORE_CAP;
}

size_t bridge_ble_read(uint32_t *epoch, uint8_t *out, TickType_t wait)
{
    ble_chunk_t chunk;
    if (xQueueReceive(chunks, &chunk, wait) != pdPASS) return 0;
    *epoch = chunk.epoch;
    memcpy(out, chunk.data, chunk.len);
    return chunk.len;
}

static int write_chunk(uint16_t conn_handle, uint16_t attr_handle,
                       struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)attr_handle;
    (void)arg;
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
    if (conn_handle == BLE_HS_CONN_HANDLE_NONE || conn_handle != secured_handle) {
        return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
    }
    const uint16_t size = OS_MBUF_PKTLEN(ctxt->om);
    if (size == 0 || size > BRIDGE_BLE_CHUNK_MAX) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    ble_chunk_t chunk = {.epoch = bridge_ble_epoch(), .len = size};
    if (os_mbuf_copydata(ctxt->om, 0, size, chunk.data) != 0) return BLE_ATT_ERR_UNLIKELY;
    /* Pairing alone must not take USB away. Authenticated single-byte control
     * writes claim/reset (NUL) or release (SOH) the logical input stream. WinRT
     * can retain the physical link when an application closes its session. */
    if (size == 1 && chunk.data[0] <= 1u) {
        if (chunk.data[0] == 0) reset_stream(true);
        else if (chunk.epoch & 1u) reset_stream(false);
        return 0;
    }
    if (!(chunk.epoch & 1u)) return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
    /* Respond with an ATT error instead of silently losing bytes mid-frame. */
    return xQueueSend(chunks, &chunk, 0) == pdPASS ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

static const struct ble_gatt_chr_def characteristics[] = {
    {.uuid = &write_uuid.u, .access_cb = write_chunk,
     .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_WRITE_AUTHEN,
     .min_key_size = 16},
    {0},
};

static const struct ble_gatt_svc_def services[] = {
    {.type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &service_uuid.u, .characteristics = characteristics},
    {0},
};

static void set_available(bool available)
{
    portENTER_CRITICAL(&connection_lock);
    connection.ble_available = available;
    if (available) memcpy(connection.device_name, name, sizeof(name));
    else if (connection.pending) {
        connection.pending = false;
        connection.result = BUDDY_CONNECTION_RESULT_ERROR;
    }
    portEXIT_CRITICAL(&connection_lock);
}

static void advertise(void)
{
    const struct ble_hs_adv_fields adv = {
        .flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
        .uuids128 = &service_uuid, .num_uuids128 = 1, .uuids128_is_complete = 1,
    };
    const struct ble_hs_adv_fields scan = {
        .name = (const uint8_t *)name, .name_len = strlen(name), .name_is_complete = 1,
    };
    const struct ble_gap_adv_params params = {
        .conn_mode = BLE_GAP_CONN_MODE_UND, .disc_mode = BLE_GAP_DISC_MODE_GEN,
    };
    int rc = ble_gap_adv_set_fields(&adv);
    if (rc == 0) rc = ble_gap_adv_rsp_set_fields(&scan);
    if (rc == 0) rc = ble_gap_adv_start(own_addr_type, NULL, BLE_HS_FOREVER, &params, gap_event, NULL);
    set_available(rc == 0 || rc == BLE_HS_EALREADY);
    if (rc != 0) ESP_LOGW(TAG, "advertise failed: %d", rc);
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status) {
            advertise();
        } else {
            conn_handle = event->connect.conn_handle;
            disconnecting = false;
            /* Trigger Windows' PIN prompt at initial pairing, and resume
             * bonded encryption on later connections. */
            const int rc = ble_gap_security_initiate(conn_handle);
            if (rc != 0 && rc != BLE_HS_EALREADY && rc != BLE_HS_EBUSY) {
                ESP_LOGW(TAG, "security request failed: %d", rc);
                (void)drop_link();
            }
        }
        break;
    case BLE_GAP_EVENT_ENC_CHANGE: {
        refresh_bonds(ble_hs_synced());
        struct ble_gap_conn_desc desc;
        const uint16_t handle = event->enc_change.conn_handle;
        if (handle != conn_handle || disconnecting) break;
        const bool paired_now = pairing_handle == handle;
        if (event->enc_change.status == 0 && ble_gap_conn_find(handle, &desc) == 0 &&
                desc.sec_state.encrypted && desc.sec_state.authenticated && desc.sec_state.bonded &&
                desc.sec_state.key_size == 16 && (!paired_now || pair_writes == 2)) {
            secured_handle = handle;
            if (paired_now) (void)close_pairing();
            ESP_LOGI(TAG, "authenticated BLE link");
        } else {
            pairing_handle = BLE_HS_CONN_HANDLE_NONE;
            pair_writes = 0;
            (void)drop_link();
        }
        break;
    }
    case BLE_GAP_EVENT_PASSKEY_ACTION: {
        const uint16_t handle = event->passkey.conn_handle;
        if (handle != conn_handle || disconnecting) break;
        if (event->passkey.params.action == BLE_SM_IOACT_DISP && pairing_open() &&
                pairing_handle == BLE_HS_CONN_HANDLE_NONE && secured_handle == BLE_HS_CONN_HANDLE_NONE) {
            struct ble_sm_io pin = {.action = BLE_SM_IOACT_DISP, .passkey = connection.pairing_pin};
            pairing_handle = handle;
            if (ble_sm_inject_io(handle, &pin) == 0) break;
        }
        pairing_handle = BLE_HS_CONN_HANDLE_NONE;
        pair_writes = 0;
        (void)drop_link();
        break;
    }
    case BLE_GAP_EVENT_REPEAT_PAIRING:
        return BLE_GAP_REPEAT_PAIRING_IGNORE;  /* Don't erase a saved bond on an unauthenticated request. */
    case BLE_GAP_EVENT_DISCONNECT:
        clear_security();
        conn_handle = BLE_HS_CONN_HANDLE_NONE;
        pairing_handle = BLE_HS_CONN_HANDLE_NONE;
        pair_writes = 0;
        disconnecting = false;
        refresh_bonds(ble_hs_synced());
        advertise();
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        break;
    default:
        break;
    }
    return 0;
}

static void on_sync(void)
{
    uint8_t addr[6];
    int rc = ble_hs_id_infer_auto(0, &own_addr_type);
    if (rc == 0) rc = ble_hs_id_copy_addr(own_addr_type, addr, NULL);
    if (rc != 0) {
        ESP_LOGW(TAG, "device address unavailable: %d", rc);
        return;
    }
    refresh_bonds(true);
    snprintf(name, sizeof(name), "Agent Desk %02X%02X", addr[1], addr[0]);
    if (ble_svc_gap_device_name_set(name) != 0) return;
    ESP_LOGI(TAG, "%s [%02X:%02X:%02X:%02X:%02X:%02X]", name,
             addr[5], addr[4], addr[3], addr[2], addr[1], addr[0]);
    advertise();
}

static void on_reset(int reason)
{
    clear_security();
    conn_handle = BLE_HS_CONN_HANDLE_NONE;
    disconnecting = false;
    set_available(false);
    refresh_bonds(false);
    (void)close_pairing();
    ESP_LOGW(TAG, "host reset: %d", reason);
}

static void host_task(void *arg)
{
    (void)arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

esp_err_t bridge_ble_start(void)
{
    esp_err_t err = nvs_flash_init();  /* Never erase the display settings partition. */
    if (err != ESP_OK) return err;
    /* The GATT callback and bridge consumer both run in task context. */
    chunks = bridge_task_queue_create(&chunks_memory, 8, sizeof(ble_chunk_t));
    if (!chunks) return ESP_ERR_NO_MEM;
    err = nimble_port_init();
    if (err == ESP_OK) {
        ble_hs_cfg.sync_cb = on_sync;
        ble_hs_cfg.reset_cb = on_reset;
        ble_hs_cfg.sm_io_cap = BLE_HS_IO_DISPLAY_ONLY;
        ble_hs_cfg.sm_bonding = 1;
        ble_hs_cfg.sm_mitm = 1;
        ble_hs_cfg.sm_sc = 1;
        ble_hs_cfg.sm_sec_lvl = SMP_PAIRING_DISABLED;
        ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
        ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
        ble_svc_gap_init();
        ble_svc_gatt_init();
        if (ble_gatts_count_cfg(services) != 0 || ble_gatts_add_svcs(services) != 0) {
            err = ESP_FAIL;
        } else {
            ble_store_config_init();
            store_write = ble_hs_cfg.store_write_cb;
            store_delete = ble_hs_cfg.store_delete_cb;
            ble_hs_cfg.store_write_cb = write_bond;
            ble_hs_cfg.store_delete_cb = delete_bond;
            ble_hs_cfg.store_status_cb = keep_existing_bonds;
            ble_npl_event_init(&control_event, run_control, NULL);
            err = esp_nimble_enable(host_task);
            if (err != ESP_OK) ble_npl_event_deinit(&control_event);
        }
        if (err != ESP_OK) nimble_port_deinit();
    }
    if (err != ESP_OK) {
        bridge_task_queue_delete(&chunks_memory, chunks);
        chunks = NULL;
    }
    return err;
}
