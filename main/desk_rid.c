/* Claude Desk: the Remote ID scanner of the C6 (firmware/main/rid/rid_wire.h).
 *
 * The P4 asks (esp_hosted custom data): RID_MSG_HELLO -> RID_MSG_HELLO_ACK with
 * this scanner's revision; RID_MSG_SCAN 1 -> listen, 0 -> stop. While it
 * listens, WiFi promiscuous mode takes management frames on the channel the
 * station is on (a beacon with the Remote ID element, a NAN service discovery
 * frame) and NimBLE scans passively on 1M and coded PHY (BLE 4 legacy and BLE 5
 * long range advertisements, service data 0xFFFA); each hit goes to the P4 as
 * RID_MSG_FRAME. The callbacks only parse and queue; one task sends, so a slow
 * RPC never holds the WiFi or the BLE host task.
 *
 * The station keeps its channel: a drone on another one is heard over BLE only.
 * Nothing is sent over the air. */
#include <string.h>

#include "esp_hosted_peer_data.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "host/ble_gap.h"
#include "host/ble_hs.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "rid_wire.h"

static const char *TAG = "desk_rid";

#define QUEUE_LEN 16
#define TASK_STACK 3072
#define TASK_PRIO 5
/* BLE scan: window = interval, 100 ms on each PHY (units of 0.625 ms) */
#define SCAN_ITVL 160
#define SCAN_WINDOW 160

static QueueHandle_t s_queue;
static volatile bool s_on;      /* the P4 asked to listen */
static volatile bool s_ble_ok;  /* the BLE host synced: scanning can start */
static volatile bool s_ble_scan;
static volatile bool s_wifi_on; /* promiscuous mode is on */

/* ---- the frames, to the P4 ---- */

static void queue_frame(const rid_frame_t *f)
{
    if (s_on && s_queue) xQueueSend(s_queue, f, 0); /* full: dropped, the next one comes within a second */
}

static void send_task(void *arg)
{
    (void)arg;
    static rid_frame_t f;
    static uint8_t buf[RID_FRAME_WIRE_MAX];
    for (;;) {
        if (xQueueReceive(s_queue, &f, portMAX_DELAY) != pdTRUE) continue;
        const size_t n = rid_frame_pack(&f, buf, sizeof buf);
        if (n) esp_hosted_send_custom_data(RID_MSG_FRAME, buf, n);
    }
}

/* ---- WiFi ---- */

static void IRAM_ATTR wifi_rx(void *buf, wifi_promiscuous_pkt_type_t type)
{
    if (type != WIFI_PKT_MGMT) return;
    const wifi_promiscuous_pkt_t *p = buf;
    rid_frame_t f;
    if (rid_from_80211(p->payload, p->rx_ctrl.sig_len, &f)) {
        f.rssi = (int8_t)p->rx_ctrl.rssi;
        f.chan = (uint8_t)p->rx_ctrl.channel;
        queue_frame(&f);
    }
}

static void wifi_listen(bool on)
{
    if (on == s_wifi_on) return;
    if (on) {
        const wifi_promiscuous_filter_t filt = {.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT};
        esp_err_t e = esp_wifi_set_promiscuous_filter(&filt);
        if (e == ESP_OK) e = esp_wifi_set_promiscuous_rx_cb(wifi_rx);
        if (e == ESP_OK) e = esp_wifi_set_promiscuous(true);
        if (e != ESP_OK) {
            ESP_LOGW(TAG, "no WiFi listening: %s (WiFi not started by the host?)", esp_err_to_name(e));
            return;
        }
    } else {
        esp_wifi_set_promiscuous(false);
    }
    s_wifi_on = on;
}

/* ---- BLE ---- */

static int gap_event(struct ble_gap_event *ev, void *arg)
{
    (void)arg;
    if (ev->type != BLE_GAP_EVENT_EXT_DISC) return 0;
    const struct ble_gap_ext_disc_desc *d = &ev->ext_disc;
    if (d->data_status != BLE_GAP_EXT_ADV_DATA_STATUS_COMPLETE) return 0;
    rid_frame_t f;
    /* the address as the air has it (NimBLE keeps it little endian) */
    uint8_t mac[6];
    for (int i = 0; i < 6; i++) mac[i] = d->addr.val[5 - i];
    const bool legacy = (d->props & BLE_HCI_ADV_LEGACY_MASK) != 0;
    if (rid_from_ble_ad(d->data, d->length_data, mac, !legacy, &f)) {
        f.rssi = d->rssi;
        queue_frame(&f);
    }
    return 0;
}

static void ble_scan(bool on)
{
    if (!s_ble_ok || on == s_ble_scan) return;
    if (!on) {
        ble_gap_disc_cancel();
        s_ble_scan = false;
        return;
    }
    uint8_t own;
    if (ble_hs_id_infer_auto(0, &own) != 0) return;
    const struct ble_gap_ext_disc_params p = {.itvl = SCAN_ITVL, .window = SCAN_WINDOW, .passive = 1};
    const int rc = ble_gap_ext_disc(own, 0, 0, 0, 0, 0, &p, &p, gap_event, NULL);
    if (rc != 0) {
        ESP_LOGW(TAG, "no BLE scan: rc %d", rc);
        return;
    }
    s_ble_scan = true;
}

static void ble_on_sync(void)
{
    s_ble_ok = true;
    if (s_on) ble_scan(true);
}

static void ble_on_reset(int reason)
{
    ESP_LOGW(TAG, "BLE host reset: %d", reason);
    s_ble_ok = false;
    s_ble_scan = false;
}

static void ble_host_task(void *arg)
{
    (void)arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

/* ---- the P4's requests (esp_hosted's RPC task: short) ---- */

static void on_hello(uint32_t id, const uint8_t *data, size_t len, void *ctx)
{
    (void)id;
    (void)data;
    (void)len;
    (void)ctx;
    const rid_hello_t h = {.wire = RID_WIRE_VERSION, .rev = RID_DESK_REV, .wifi = 1, .ble = s_ble_ok};
    uint8_t buf[RID_HELLO_WIRE];
    if (rid_hello_pack(&h, buf, sizeof buf)) esp_hosted_send_custom_data(RID_MSG_HELLO_ACK, buf, sizeof buf);
}

static void on_scan(uint32_t id, const uint8_t *data, size_t len, void *ctx)
{
    (void)id;
    (void)ctx;
    const bool on = len >= 1 && data[0] == 1;
    ESP_LOGI(TAG, "scan %s", on ? "on" : "off");
    s_on = on;
    wifi_listen(on);
    ble_scan(on);
    if (!on && s_queue) xQueueReset(s_queue);
}

void desk_rid_init(void)
{
    s_queue = xQueueCreate(QUEUE_LEN, sizeof(rid_frame_t));
    if (!s_queue || xTaskCreate(send_task, "desk_rid", TASK_STACK, NULL, TASK_PRIO, NULL) != pdPASS) {
        ESP_LOGE(TAG, "no Remote ID scanner: no memory");
        return;
    }
    if (esp_hosted_register_custom_callback(RID_MSG_HELLO, on_hello, NULL) != ESP_OK ||
        esp_hosted_register_custom_callback(RID_MSG_SCAN, on_scan, NULL) != ESP_OK) {
        ESP_LOGE(TAG, "custom data callbacks not registered");
        return;
    }
    if (nimble_port_init() != ESP_OK) {
        ESP_LOGE(TAG, "no BLE host: WiFi listening only");
        return;
    }
    ble_hs_cfg.sync_cb = ble_on_sync;
    ble_hs_cfg.reset_cb = ble_on_reset;
    nimble_port_freertos_init(ble_host_task);
    ESP_LOGI(TAG, "Remote ID scanner rev %d ready", RID_DESK_REV);
}
