/* SPDX-License-Identifier: Apache-2.0 */
#include "hosino_ble_mouse.h"
#include "mouse_service.h"

#include <string.h>
#include "esp_log.h"
#include "nvs.h"
#include "nimble/hci_common.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/ble_hs_mbuf.h"
#include "host/ble_sm.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

static const char *TAG = "air_mouse_ble";

/* The IDF example declares this store initializer locally as well. */
void ble_store_config_init(void);
int hosino_mouse_battery_percent(void);

static portMUX_TYPE mouse_lock = portMUX_INITIALIZER_UNLOCKED;
static bool wanted, detach, advertising, encrypted, suspended, quiescing;
static bool report_subscribed, boot_subscribed;
static uint8_t protocol = 1, last_buttons;
static uint16_t conn = BLE_HS_CONN_HANDLE_NONE, input_attr, boot_attr;
static unsigned sends;
static esp_err_t status = ESP_ERR_INVALID_STATE;
static hosino_mouse_hosts_t hosts;
static bool forget_pending, verify_bond;
static ble_addr_t forgotten;
/* Legacy bonds use the original public address. Each newly paired host can
 * have its own stable local identity, so an idle PC cannot monopolize pairing. */
static ble_addr_t channel_hosts[HOSINO_MOUSE_MAX_HOSTS - 1];
static uint8_t channel;

_Static_assert(CONFIG_BT_NIMBLE_MAX_BONDS == HOSINO_MOUSE_MAX_HOSTS, "Match device list to bond capacity");

static int peer_index(const ble_addr_t *peers, int count, const ble_addr_t *peer)
{
    for (int i = 0; i < count; ++i) {
        if (!ble_addr_cmp(&peers[i], peer)) return i;
    }
    return -1;
}

static bool allowed_locked(const ble_addr_t *peer)
{
    if (!hosts.loaded) return false;
    if (hosts.pairing) return peer_index(hosts.peers, hosts.count, peer) < 0;
    return hosts.has_selected && !ble_addr_cmp(&hosts.selected, peer);
}

static uint8_t channel_for_locked(const ble_addr_t *peer)
{
    if (peer) return 1 + peer_index(channel_hosts, HOSINO_MOUSE_MAX_HOSTS-1, peer);
    bool used[HOSINO_MOUSE_MAX_HOSTS] = {0};
    for (int i=0; i<hosts.count; ++i) {
        int slot = 1 + peer_index(channel_hosts, HOSINO_MOUSE_MAX_HOSTS-1, &hosts.peers[i]);
        used[slot] = true;
    }
    for (int i=0; i<HOSINO_MOUSE_MAX_HOSTS; ++i) if (!used[i]) return i;
    return 0; /* The add-host button is unavailable at capacity. */
}

static int advertising_identity(uint8_t slot, uint8_t *type)
{
    if (slot == 0) {
        /* NimBLE's auto selector prefers the last random address we installed. */
        *type = BLE_OWN_ADDR_PUBLIC;
        return ble_hs_id_copy_addr(BLE_ADDR_PUBLIC,NULL,NULL);
    }
    uint8_t addr[6];
    int rc = ble_hs_id_copy_addr(BLE_ADDR_PUBLIC,addr,NULL);
    if (rc) return rc;
    addr[5] |= 0xc0; /* Static random, distinct for each board and slot. */
    addr[0] ^= slot;
    *type = BLE_OWN_ADDR_RANDOM;
    uint8_t current[6];
    if (!ble_hs_id_copy_addr(BLE_ADDR_RANDOM,current,NULL) && !memcmp(current,addr,sizeof(addr))) return 0;
    return ble_hs_id_set_rnd(addr);
}

/* Only the radio worker accesses the preference or enumerates the bond store. */
static void load_hosts(void)
{
    ble_addr_t peers[HOSINO_MOUSE_MAX_HOSTS], preferred = {0};
    int count = 0;
    if (ble_store_util_bonded_peers(peers, &count, HOSINO_MOUSE_MAX_HOSTS)) {
        mouse_service_fail(ESP_FAIL);
        return;
    }
    nvs_handle_t nvs;
    size_t len = sizeof(preferred);
    ble_addr_t channels[HOSINO_MOUSE_MAX_HOSTS-1] = {0};
    bool saved = false;
    if (nvs_open("airmouse", NVS_READONLY, &nvs) == ESP_OK) {
        saved = nvs_get_blob(nvs, "host", &preferred, &len) == ESP_OK && len == sizeof(preferred);
        len = sizeof(channels);
        if (nvs_get_blob(nvs,"channels",channels,&len) != ESP_OK || len != sizeof(channels))
            memset(channels,0,sizeof(channels));
        nvs_close(nvs);
    }
    const int index = saved ? peer_index(peers, count, &preferred) : -1;
    portENTER_CRITICAL(&mouse_lock);
    memcpy(hosts.peers, peers, count * sizeof(*peers));
    memcpy(channel_hosts, channels, sizeof(channels));
    hosts.count = count;
    hosts.has_selected = count != 0;
    if (count) hosts.selected = peers[index >= 0 ? index : 0];
    channel = channel_for_locked(count ? &hosts.selected : NULL);
    hosts.pairing = count == 0;
    hosts.loaded = true;
    ++hosts.revision;
    portEXIT_CRITICAL(&mouse_lock);
}

static void check_bond(uint16_t peer)
{
    struct ble_gap_conn_desc desc;
    ble_addr_t peers[HOSINO_MOUSE_MAX_HOSTS];
    int count = 0;
    if (ble_gap_conn_find(peer, &desc) || !desc.sec_state.encrypted ||
        !desc.sec_state.bonded || ble_store_util_bonded_peers(peers, &count, HOSINO_MOUSE_MAX_HOSTS) ||
        peer_index(peers,count,&desc.peer_id_addr) < 0) return;
    portENTER_CRITICAL(&mouse_lock);
    const bool current = conn == peer && !detach && wanted && verify_bond;
    const bool accept = current && allowed_locked(&desc.peer_id_addr);
    ble_addr_t channels[HOSINO_MOUSE_MAX_HOSTS-1];
    if (current) verify_bond = false;
    if (accept) {
        for (int i=0; i<HOSINO_MOUSE_MAX_HOSTS-1; ++i) {
            if (!ble_addr_cmp(&channel_hosts[i],&desc.peer_id_addr) && i+1 != channel)
                memset(&channel_hosts[i],0,sizeof(channel_hosts[i]));
        }
        if (channel) channel_hosts[channel-1] = desc.peer_id_addr;
        memcpy(channels,channel_hosts,sizeof(channels));
        memcpy(hosts.peers,peers,count * sizeof(*peers));
        hosts.count = count;
        hosts.selected = desc.peer_id_addr;
        hosts.has_selected = encrypted = true;
        hosts.pairing = false;
        ++hosts.revision;
    }
    portEXIT_CRITICAL(&mouse_lock);
    if (current && !accept) ble_gap_terminate(peer, BLE_ERR_REM_USER_CONN_TERM);
    if (accept) {
        nvs_handle_t nvs;
        esp_err_t rc = nvs_open("airmouse",NVS_READWRITE,&nvs);
        if (rc == ESP_OK) {
            rc = nvs_set_blob(nvs,"host",&desc.peer_id_addr,sizeof(desc.peer_id_addr));
            if (rc == ESP_OK) rc = nvs_set_blob(nvs,"channels",channels,sizeof(channels));
            if (rc == ESP_OK) rc = nvs_commit(nvs);
            nvs_close(nvs);
        }
        if (rc != ESP_OK) ESP_LOGW(TAG, "Save preferred host: %s", esp_err_to_name(rc));
    }
}

void hosino_ble_mouse_hosts(hosino_mouse_hosts_t *out)
{
    portENTER_CRITICAL(&mouse_lock);
    *out = hosts;
    portEXIT_CRITICAL(&mouse_lock);
}

esp_err_t hosino_ble_mouse_select(const ble_addr_t *host)
{
    portENTER_CRITICAL(&mouse_lock);
    bool valid = wanted && hosts.loaded && !forget_pending &&
        (host ? peer_index(hosts.peers, hosts.count, host) >= 0 : hosts.count < HOSINO_MOUSE_MAX_HOSTS);
    if (valid && !(host && hosts.has_selected && !hosts.pairing && !ble_addr_cmp(host,&hosts.selected))) {
        hosts.has_selected = host != NULL;
        channel = channel_for_locked(host);
        if (host) hosts.selected = *host;
        hosts.pairing = host == NULL;
        ++hosts.revision;
        detach = true;
        verify_bond = false;
        status = ESP_ERR_NOT_FINISHED;
    }
    portEXIT_CRITICAL(&mouse_lock);
    ble_settings_wake_worker();
    return valid ? ESP_OK : ESP_ERR_INVALID_STATE;
}

esp_err_t hosino_ble_mouse_forget(const ble_addr_t *host)
{
    portENTER_CRITICAL(&mouse_lock);
    bool valid = host && wanted && hosts.loaded && !forget_pending && peer_index(hosts.peers,hosts.count,host) >= 0;
    if (valid) {
        forgotten = *host;
        forget_pending = detach = true;
        verify_bond = false;
        status = ESP_ERR_NOT_FINISHED;
    }
    portEXIT_CRITICAL(&mouse_lock);
    ble_settings_wake_worker();
    return valid ? ESP_OK : ESP_ERR_INVALID_STATE;
}

/* A HOGP Report Reference identifies the report. Its ID is not sent as an
 * extra byte in this characteristic's notifications. */
static const uint8_t report_map[] = {
    0x05,0x01, 0x09,0x02, 0xa1,0x01, 0x85,0x01, 0x09,0x01, 0xa1,0x00,
    0x05,0x09, 0x19,0x01, 0x29,0x02, 0x15,0x00, 0x25,0x01, 0x95,0x02,
    0x75,0x01, 0x81,0x02, 0x95,0x01, 0x75,0x06, 0x81,0x03, 0x05,0x01,
    0x09,0x30, 0x09,0x31, 0x09,0x38, 0x15,0x81, 0x25,0x7f, 0x75,0x08,
    0x95,0x03, 0x81,0x06, 0xc0,0xc0
};

static int append(struct os_mbuf *om, const void *data, uint16_t size)
{
    return os_mbuf_append(om, data, size) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

static int access_value(uint16_t connection, uint16_t attribute,
                        struct ble_gatt_access_ctxt *ctxt, void *unused)
{
    (void)connection;
    (void)attribute;
    (void)unused;
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_DSC) {
        const uint8_t reference[] = {1, 1}; /* report ID 1, input */
        return append(ctxt->om, reference, sizeof(reference));
    }
    const uint16_t uuid = ble_uuid_u16(ctxt->chr->uuid);
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        uint8_t value;
        if (OS_MBUF_PKTLEN(ctxt->om) != 1 || os_mbuf_copydata(ctxt->om, 0, 1, &value))
            return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        if (value > 1) return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
        portENTER_CRITICAL(&mouse_lock);
        if (uuid == 0x2a4e) protocol = value;
        else suspended = value == 0;
        portEXIT_CRITICAL(&mouse_lock);
        return 0;
    }
    switch (uuid) {
    case 0x2a4a: { /* bcdHID 1.11, no country code, normally connectable */
        const uint8_t info[] = {0x11,0x01,0x00,0x02};
        return append(ctxt->om, info, sizeof(info));
    }
    case 0x2a4b:
        return append(ctxt->om, report_map, sizeof(report_map));
    case 0x2a4e: {
        portENTER_CRITICAL(&mouse_lock);
        const uint8_t value = protocol;
        portEXIT_CRITICAL(&mouse_lock);
        return append(ctxt->om, &value, 1);
    }
    case 0x2a33:
    case 0x2a4d: {
        uint8_t data[4] = {0};
        portENTER_CRITICAL(&mouse_lock);
        data[0] = last_buttons;
        portEXIT_CRITICAL(&mouse_lock);
        return append(ctxt->om, data, uuid == 0x2a33 ? 3 : 4);
    }
    case 0x2a19: {
        const int percent = hosino_mouse_battery_percent();
        if (percent < 0 || percent > 100) return BLE_ATT_ERR_UNLIKELY;
        const uint8_t value = percent;
        return append(ctxt->om, &value, 1);
    }
    case 0x2a29:
        return append(ctxt->om, "Hosino", 6);
    case 0x2a50: {
        /* SIG vendor source, internal-use company identifier. */
        const uint8_t pnp[] = {1,0xff,0xff,1,0,1,0};
        return append(ctxt->om, pnp, sizeof(pnp));
    }
    default: return BLE_ATT_ERR_UNLIKELY;
    }
}

#define UUID16(x) BLE_UUID16_DECLARE(x)
#define READ_SEC (BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC)
#define WRITE_CMD_SEC (BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE_ENC)
#define INPUT_FLAGS (READ_SEC | BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_NOTIFY_INDICATE_ENC)
static struct ble_gatt_dsc_def report_desc[] = {
    {.uuid=UUID16(0x2908), .att_flags=BLE_ATT_F_READ | BLE_ATT_F_READ_ENC, .access_cb=access_value}, {}
};
static const struct ble_gatt_chr_def hid_chars[] = {
    {.uuid=UUID16(0x2a4a), .access_cb=access_value, .flags=READ_SEC},
    {.uuid=UUID16(0x2a4b), .access_cb=access_value, .flags=READ_SEC},
    {.uuid=UUID16(0x2a4c), .access_cb=access_value, .flags=WRITE_CMD_SEC},
    {.uuid=UUID16(0x2a4e), .access_cb=access_value, .flags=READ_SEC | WRITE_CMD_SEC},
    {.uuid=UUID16(0x2a4d), .access_cb=access_value, .flags=INPUT_FLAGS,
        .descriptors=report_desc, .val_handle=&input_attr},
    {.uuid=UUID16(0x2a33), .access_cb=access_value, .flags=INPUT_FLAGS, .val_handle=&boot_attr},
    {}
};
static const struct ble_gatt_chr_def device_chars[] = {
    {.uuid=UUID16(0x2a29), .access_cb=access_value, .flags=BLE_GATT_CHR_F_READ},
    {.uuid=UUID16(0x2a50), .access_cb=access_value, .flags=BLE_GATT_CHR_F_READ}, {}
};
static const struct ble_gatt_chr_def battery_chars[] = {
    {.uuid=UUID16(0x2a19), .access_cb=access_value, .flags=BLE_GATT_CHR_F_READ}, {}
};
static const struct ble_gatt_svc_def services[] = {
    {.type=BLE_GATT_SVC_TYPE_PRIMARY, .uuid=UUID16(0x1812), .characteristics=hid_chars},
    {.type=BLE_GATT_SVC_TYPE_PRIMARY, .uuid=UUID16(0x180a), .characteristics=device_chars},
    {.type=BLE_GATT_SVC_TYPE_PRIMARY, .uuid=UUID16(0x180f), .characteristics=battery_chars}, {}
};

/* The user explicitly chooses which device to remove when the list is full. */
static int store_status(struct ble_store_status_event *event, void *arg)
{
    (void)arg;
    return event->event_code == BLE_STORE_EVENT_FULL ? 0 : BLE_HS_ESTORE_CAP;
}

int mouse_service_register(void)
{
    portENTER_CRITICAL(&mouse_lock);
    quiescing = false;
    detach = false;
    hosts.loaded = false;
    portEXIT_CRITICAL(&mouse_lock);
    ble_hs_cfg.store_status_cb = store_status;
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_store_config_init();
    ble_svc_gap_init();
    ble_svc_gatt_init();
    int rc = ble_svc_gap_device_name_set(HOSINO_BLE_MOUSE_NAME);
    if (!rc) rc = ble_svc_gap_device_appearance_set(0x03c2);
    if (!rc) rc = ble_gatts_count_cfg(services);
    if (!rc) rc = ble_gatts_add_svcs(services);
    return rc;
}

static void reset_link_locked(void)
{
    conn = BLE_HS_CONN_HANDLE_NONE;
    advertising = encrypted = suspended = false;
    verify_bond = false;
    report_subscribed = boot_subscribed = false;
    last_buttons = 0;
    protocol = 1;
}

void mouse_service_reset(void)
{
    portENTER_CRITICAL(&mouse_lock);
    reset_link_locked();
    if (wanted) status = ESP_ERR_NOT_FINISHED;
    portEXIT_CRITICAL(&mouse_lock);
}

void mouse_service_request(bool enable)
{
    portENTER_CRITICAL(&mouse_lock);
    if (wanted && !enable) detach = true;
    if (enable && !wanted) hosts.loaded = false;
    if (enable != wanted) status = enable ? ESP_ERR_NOT_FINISHED : ESP_ERR_INVALID_STATE;
    wanted = enable;
    portEXIT_CRITICAL(&mouse_lock);
}

bool mouse_service_requested(void)
{
    portENTER_CRITICAL(&mouse_lock);
    bool result = wanted;
    portEXIT_CRITICAL(&mouse_lock);
    return result;
}

void mouse_service_fail(esp_err_t error)
{
    portENTER_CRITICAL(&mouse_lock);
    if (wanted) {
        status = error;
        wanted = false;
        detach = true;
    }
    portEXIT_CRITICAL(&mouse_lock);
}

esp_err_t hosino_ble_mouse_status(void)
{
    portENTER_CRITICAL(&mouse_lock);
    const esp_err_t result = status;
    portEXIT_CRITICAL(&mouse_lock);
    return result;
}

static bool writable_locked(void)
{
    return wanted && !detach && !quiescing && encrypted && !suspended && conn != BLE_HS_CONN_HANDLE_NONE &&
           (protocol ? report_subscribed : boot_subscribed);
}

bool hosino_ble_mouse_connected(void)
{
    portENTER_CRITICAL(&mouse_lock);
    const bool result = writable_locked();
    portEXIT_CRITICAL(&mouse_lock);
    return result;
}

esp_err_t hosino_ble_mouse_report(uint8_t buttons, int8_t dx, int8_t dy, int8_t wheel)
{
    portENTER_CRITICAL(&mouse_lock);
    if (!writable_locked()) {
        portEXIT_CRITICAL(&mouse_lock);
        return ESP_ERR_INVALID_STATE;
    }
    const uint16_t peer = conn;
    const uint16_t value = protocol ? input_attr : boot_attr;
    const unsigned size = protocol ? 4 : 3;
    ++sends;
    portEXIT_CRITICAL(&mouse_lock);
    const uint8_t data[] = {buttons & 3, dx == -128 ? -127 : dx,
                            dy == -128 ? -127 : dy, wheel == -128 ? -127 : wheel};
    struct os_mbuf *om = ble_hs_mbuf_from_flat(data, size);
    int rc = om ? ble_gatts_notify_custom(peer, value, om) : BLE_HS_ENOMEM;
    portENTER_CRITICAL(&mouse_lock);
    if (rc == 0 && peer == conn) last_buttons = data[0];
    --sends;
    portEXIT_CRITICAL(&mouse_lock);
    if (rc == 0) return ESP_OK;
    if (rc == BLE_HS_ENOMEM) return ESP_ERR_NO_MEM;
    if (rc == BLE_HS_EBUSY || rc == BLE_HS_EAGAIN) return ESP_ERR_TIMEOUT;
    return ESP_ERR_INVALID_STATE;
}

void mouse_service_quiesce(void)
{
    /* Prevent another send from acquiring an mbuf and drain any send already
     * outside the lock before the worker destroys NimBLE's memory pools. */
    portENTER_CRITICAL(&mouse_lock);
    quiescing = true;
    reset_link_locked();
    if (wanted) status = ESP_ERR_NOT_FINISHED;
    portEXIT_CRITICAL(&mouse_lock);
    for (;;) {
        portENTER_CRITICAL(&mouse_lock);
        const unsigned active = sends;
        portEXIT_CRITICAL(&mouse_lock);
        if (!active) return;
        vTaskDelay(1);
    }
}

static int mouse_gap_event(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT: {
        struct ble_gap_conn_desc desc;
        const bool linked = !event->connect.status && !ble_gap_conn_find(event->connect.conn_handle,&desc);
        portENTER_CRITICAL(&mouse_lock);
        advertising = false;
        const bool accept = linked && wanted && !detach && !quiescing && allowed_locked(&desc.peer_id_addr);
        if (!event->connect.status) conn = event->connect.conn_handle;
        portEXIT_CRITICAL(&mouse_lock);
        ESP_LOGI(TAG, "connection status=%d accepted=%d", event->connect.status, accept);
        if (!event->connect.status) {
            const uint16_t peer = event->connect.conn_handle;
            const int rc = accept ? ble_gap_security_initiate(peer) : BLE_HS_ENOTCONN;
            if (rc && rc != BLE_HS_EALREADY) ble_gap_terminate(peer, BLE_ERR_REM_USER_CONN_TERM);
        }
        break;
    }
    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "disconnected reason=%d", event->disconnect.reason);
        mouse_service_reset();
        break;
    case BLE_GAP_EVENT_ENC_CHANGE: {
        const uint16_t peer = event->enc_change.conn_handle;
        struct ble_gap_conn_desc desc;
        const bool secure = !event->enc_change.status && !ble_gap_conn_find(peer, &desc) &&
                            desc.sec_state.encrypted;
        portENTER_CRITICAL(&mouse_lock);
        if (peer == conn) {
            encrypted = false;
            verify_bond = secure;
        }
        portEXIT_CRITICAL(&mouse_lock);
        ESP_LOGI(TAG, "link encryption=%d", secure);
        if (!secure) ble_gap_terminate(peer, BLE_ERR_REM_USER_CONN_TERM);
        break;
    }
    case BLE_GAP_EVENT_SUBSCRIBE:
        portENTER_CRITICAL(&mouse_lock);
        if (conn == event->subscribe.conn_handle) {
            if (event->subscribe.attr_handle == input_attr) report_subscribed = event->subscribe.cur_notify;
            if (event->subscribe.attr_handle == boot_attr) boot_subscribed = event->subscribe.cur_notify;
        }
        portEXIT_CRITICAL(&mouse_lock);
        if (event->subscribe.attr_handle == input_attr || event->subscribe.attr_handle == boot_attr) {
            ESP_LOGI(TAG, "%s input notifications=%d",
                     event->subscribe.attr_handle == input_attr ? "report" : "boot",
                     event->subscribe.cur_notify);
        }
        break;
    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        /* Repair a bond that the PC forgot, only during an explicit mouse
         * session and only for this connecting peer. */
        struct ble_gap_conn_desc desc;
        if (!ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc)) {
            portENTER_CRITICAL(&mouse_lock);
            bool allow = wanted && !detach && !quiescing && conn == desc.conn_handle &&
                         allowed_locked(&desc.peer_id_addr);
            portEXIT_CRITICAL(&mouse_lock);
            if (allow && !ble_store_util_delete_peer(&desc.peer_id_addr)) return BLE_GAP_REPEAT_PAIRING_RETRY;
        }
        return BLE_GAP_REPEAT_PAIRING_IGNORE;
    }
    case BLE_GAP_EVENT_ADV_COMPLETE:
        portENTER_CRITICAL(&mouse_lock);
        advertising = false;
        portEXIT_CRITICAL(&mouse_lock);
        break;
    default: return 0;
    }
    ble_settings_wake_worker();
    return 0;
}

void mouse_service_poll(void)
{
    portENTER_CRITICAL(&mouse_lock);
    const bool closing = detach || !wanted;
    const uint16_t peer = conn;
    const bool was_advertising = advertising;
    const bool check = verify_bond;
    const bool load = !hosts.loaded;
    portEXIT_CRITICAL(&mouse_lock);
    if (closing) {
        if (was_advertising) {
            int rc = ble_gap_adv_stop();
            if (rc && rc != BLE_HS_EALREADY) return;
            portENTER_CRITICAL(&mouse_lock);
            advertising = false;
            portEXIT_CRITICAL(&mouse_lock);
        }
        if (peer != BLE_HS_CONN_HANDLE_NONE) {
            ble_gap_terminate(peer, BLE_ERR_REM_USER_CONN_TERM);
            return; /* Disconnect completion clears the handle. */
        }
        portENTER_CRITICAL(&mouse_lock);
        const bool remove = forget_pending;
        const ble_addr_t old = forgotten;
        detach = false;
        portEXIT_CRITICAL(&mouse_lock);
        if (remove) {
            int rc = ble_gap_unpair(&old);
            if (rc == BLE_HS_EBUSY) {
                portENTER_CRITICAL(&mouse_lock);
                detach = true;
                portEXIT_CRITICAL(&mouse_lock);
                return;
            }
            portENTER_CRITICAL(&mouse_lock);
            hosts.loaded = false;
            forget_pending = false;
            portEXIT_CRITICAL(&mouse_lock);
            if (rc) mouse_service_fail(ESP_FAIL);
        }
        return;
    }
    if (load) {
        load_hosts();
        return;
    }
    if (check && peer != BLE_HS_CONN_HANDLE_NONE) check_bond(peer);
    if (peer != BLE_HS_CONN_HANDLE_NONE || was_advertising) return;
    static const ble_uuid16_t uuid = BLE_UUID16_INIT(0x1812);
    static const struct ble_hs_adv_fields fields = {
        .flags=BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
        .uuids16=&uuid, .num_uuids16=1, .uuids16_is_complete=1,
        .appearance=0x03c2, .appearance_is_present=1,
        .name=(const uint8_t *)HOSINO_BLE_MOUSE_NAME, .name_len=sizeof(HOSINO_BLE_MOUSE_NAME)-1,
        .name_is_complete=1
    };
    struct ble_gap_adv_params params = {
        .conn_mode=BLE_GAP_CONN_MODE_UND, .disc_mode=BLE_GAP_DISC_MODE_GEN,
        .itvl_min=48, .itvl_max=80
    };
    uint8_t type;
    portENTER_CRITICAL(&mouse_lock);
    const bool target_only = hosts.has_selected && !hosts.pairing;
    const ble_addr_t target = hosts.selected;
    const uint8_t slot = channel;
    portEXIT_CRITICAL(&mouse_lock);
    int rc = advertising_identity(slot, &type);
    if (!rc && target_only) {
        rc = ble_gap_wl_set(&target, 1);
        params.filter_policy = BLE_HCI_ADV_FILT_CONN;
    }
    if (!rc) rc = ble_gap_adv_set_fields(&fields);
    if (!rc) {
        /* Mark first: an immediate connection callback can already clear it. */
        portENTER_CRITICAL(&mouse_lock);
        advertising = true;
        portEXIT_CRITICAL(&mouse_lock);
        rc = ble_gap_adv_start(type, NULL, BLE_HS_FOREVER, &params, mouse_gap_event, NULL);
    }
    portENTER_CRITICAL(&mouse_lock);
    if (rc) advertising = false;
    if (!rc && wanted) status = ESP_OK;
    portEXIT_CRITICAL(&mouse_lock);
    if (!rc) ESP_LOGI(TAG, "mouse advertising");
    if (rc && rc != BLE_HS_EBUSY && rc != BLE_HS_EAGAIN && rc != BLE_HS_HCI_ERR(BLE_ERR_CMD_DISALLOWED)) {
        ESP_LOGW(TAG, "advertise failed rc=%d", rc);
        mouse_service_fail(rc == BLE_HS_ENOMEM ? ESP_ERR_NO_MEM : ESP_FAIL);
    }
}
