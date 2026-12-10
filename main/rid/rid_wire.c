#include "rid_wire.h"

#include <string.h>

/* 802.11: frame control's first byte (type and subtype), the transmitter
 * (addr2) and where a beacon's elements start (the header, then timestamp,
 * interval and capabilities). */
#define FC_BEACON 0x80
#define FC_PROBE_RESP 0x50
#define FC_ACTION 0xD0
#define HDR_LEN 24
#define ADDR1_AT 4
#define ADDR2_AT 10
#define BEACON_IES_AT (HDR_LEN + 12)
#define IE_VENDOR 221

static const uint8_t kAsdStanOui[3] = {0xFA, 0x0B, 0xBC};
#define ASD_STAN_TYPE 0x0D
static const uint8_t kNanDest[6] = {0x51, 0x6F, 0x9A, 0x01, 0x00, 0x00};
static const uint8_t kWfaOui[3] = {0x50, 0x6F, 0x9A};
#define NAN_OUI_TYPE 0x13
/* The first 6 bytes of SHA-256 of the service name "org.opendroneid.remoteid" */
static const uint8_t kNanServiceId[6] = {0x88, 0x69, 0x19, 0x9D, 0x92, 0x09};
#define NAN_ATTR_SDA 0x03
#define NAN_SDA_INFO 0x10 /* service control: service info present */
#define BLE_AD_SERVICE_DATA16 0x16
#define BLE_APP_CODE 0x0D

#define PACK_TYPE 0xF

int rid_from_pack(const uint8_t *pack, size_t len, rid_frame_t *out)
{
    if (len < 3 || (pack[0] >> 4) != PACK_TYPE || pack[1] != RID_MSG_LEN) return 0;
    const int n = pack[2];
    if (n < 1 || n > RID_MAX_MSGS || len < 3 + (size_t)n * RID_MSG_LEN) return 0;
    for (int i = 0; i < n; i++)
        if ((pack[3 + i * RID_MSG_LEN] >> 4) == PACK_TYPE) return 0; /* a pack in a pack: not the standard's */
    for (int i = 0; i < n; i++) memcpy(out->msg[i], pack + 3 + i * RID_MSG_LEN, RID_MSG_LEN);
    out->n = (uint8_t)n;
    return n;
}

/* The service info: counter, then the pack. */
static int from_service_info(const uint8_t *si, size_t len, rid_src_t src, const uint8_t *mac, rid_frame_t *out)
{
    if (len < 1) return 0;
    if (!rid_from_pack(si + 1, len - 1, out)) return 0;
    out->src = (uint8_t)src;
    out->counter = si[0];
    memcpy(out->mac, mac, 6);
    return out->n;
}

static int from_beacon(const uint8_t *f, size_t len, rid_frame_t *out)
{
    size_t at = BEACON_IES_AT;
    while (at + 2 <= len) {
        const uint8_t id = f[at], ie_len = f[at + 1];
        const uint8_t *d = f + at + 2;
        if (at + 2 + ie_len > len) return 0; /* an element cut short: the frame is */
        if (id == IE_VENDOR && ie_len >= 4 && memcmp(d, kAsdStanOui, 3) == 0 && d[3] == ASD_STAN_TYPE)
            return from_service_info(d + 4, ie_len - 4u, RID_SRC_BEACON, f + ADDR2_AT, out);
        at += 2u + ie_len;
    }
    return 0;
}

static int from_nan(const uint8_t *f, size_t len, rid_frame_t *out)
{
    if (memcmp(f + ADDR1_AT, kNanDest, 6) != 0) return 0;
    size_t at = HDR_LEN;
    /* public action, vendor specific, WFA OUI, NAN service discovery */
    if (at + 6 > len || f[at] != 0x04 || f[at + 1] != 0x09 || memcmp(f + at + 2, kWfaOui, 3) != 0 ||
        f[at + 5] != NAN_OUI_TYPE)
        return 0;
    at += 6;
    while (at + 3 <= len) { /* NAN attributes: id, length (little endian), body */
        const uint8_t id = f[at];
        const size_t a_len = (size_t)f[at + 1] | (size_t)f[at + 2] << 8;
        const uint8_t *b = f + at + 3;
        if (at + 3 + a_len > len) return 0;
        /* service id 6, instance, requestor instance, control, info length, info */
        if (id == NAN_ATTR_SDA && a_len >= 10 && memcmp(b, kNanServiceId, 6) == 0) {
            if (!(b[8] & NAN_SDA_INFO) || 10u + b[9] > a_len) return 0;
            return from_service_info(b + 10, b[9], RID_SRC_NAN, f + ADDR2_AT, out);
        }
        at += 3 + a_len;
    }
    return 0;
}

int rid_from_80211(const uint8_t *frame, size_t len, rid_frame_t *out)
{
    if (!frame || !out || len < HDR_LEN) return 0;
    out->n = 0;
    int n = 0;
    if ((frame[0] == FC_BEACON || frame[0] == FC_PROBE_RESP) && len >= BEACON_IES_AT)
        n = from_beacon(frame, len, out);
    else if (frame[0] == FC_ACTION)
        n = from_nan(frame, len, out);
    if (!n) out->n = 0;
    return n;
}

int rid_from_ble_ad(const uint8_t *ad, size_t len, const uint8_t mac[6], bool extended, rid_frame_t *out)
{
    if (!ad || !out || !mac) return 0;
    out->n = 0;
    size_t at = 0;
    while (at + 1 <= len) {
        const uint8_t l = ad[at];
        if (l == 0) break; /* padding to the end */
        if (at + 1 + l > len) return 0;
        const uint8_t *d = ad + at + 1; /* type, then l - 1 bytes */
        /* service data: type, UUID 0xFFFA little endian, app code, counter, message or pack */
        if (l >= 5 && d[0] == BLE_AD_SERVICE_DATA16 && d[1] == 0xFA && d[2] == 0xFF && d[3] == BLE_APP_CODE) {
            const uint8_t *m = d + 5;
            const size_t m_len = l - 5u;
            int n = 0;
            if ((m_len >= 1 && (m[0] >> 4) == PACK_TYPE)) {
                n = rid_from_pack(m, m_len, out);
            } else if (m_len >= RID_MSG_LEN) {
                memcpy(out->msg[0], m, RID_MSG_LEN);
                out->n = 1;
                n = 1;
            }
            if (!n) return 0;
            out->src = (uint8_t)(extended ? RID_SRC_BLE5 : RID_SRC_BLE4);
            out->counter = d[4];
            out->chan = 0;
            memcpy(out->mac, mac, 6);
            return n;
        }
        at += 1u + l;
    }
    return 0;
}

size_t rid_frame_pack(const rid_frame_t *f, uint8_t *buf, size_t n)
{
    if (!f || f->n > RID_MAX_MSGS) return 0;
    const size_t need = RID_FRAME_WIRE_HDR + (size_t)f->n * RID_MSG_LEN;
    if (!buf || n < need) return 0;
    buf[0] = RID_WIRE_VERSION;
    buf[1] = f->src;
    memcpy(buf + 2, f->mac, 6);
    buf[8] = (uint8_t)f->rssi;
    buf[9] = f->chan;
    buf[10] = f->counter;
    buf[11] = f->n;
    memcpy(buf + RID_FRAME_WIRE_HDR, f->msg, (size_t)f->n * RID_MSG_LEN);
    return need;
}

bool rid_frame_unpack(const uint8_t *buf, size_t len, rid_frame_t *out)
{
    if (!buf || !out || len < RID_FRAME_WIRE_HDR || buf[0] != RID_WIRE_VERSION) return false;
    const uint8_t n = buf[11];
    if (n > RID_MAX_MSGS || len != RID_FRAME_WIRE_HDR + (size_t)n * RID_MSG_LEN) return false;
    out->src = buf[1];
    memcpy(out->mac, buf + 2, 6);
    out->rssi = (int8_t)buf[8];
    out->chan = buf[9];
    out->counter = buf[10];
    out->n = n;
    memcpy(out->msg, buf + RID_FRAME_WIRE_HDR, (size_t)n * RID_MSG_LEN);
    return true;
}

size_t rid_hello_pack(const rid_hello_t *h, uint8_t *buf, size_t n)
{
    if (!h || !buf || n < RID_HELLO_WIRE) return 0;
    buf[0] = h->wire;
    buf[1] = h->rev;
    buf[2] = h->wifi;
    buf[3] = h->ble;
    return RID_HELLO_WIRE;
}

bool rid_hello_unpack(const uint8_t *buf, size_t len, rid_hello_t *out)
{
    if (!buf || !out || len < RID_HELLO_WIRE) return false; /* a later version may add bytes */
    out->wire = buf[0];
    out->rev = buf[1];
    out->wifi = buf[2];
    out->ble = buf[3];
    return true;
}
