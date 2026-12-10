#pragma once
/* Remote ID between the C6 and the P4: the C6 finds ASTM F3411 / ASD-STAN
 * prEN 4709-002 broadcasts in what it hears (a WiFi beacon or NAN action
 * frame in promiscuous mode, a BLE advertisement) and hands the P4 the bare
 * 25-byte messages they carry, with where they came from; the P4 decodes them
 * (opendroneid, rid_table.h). Pure C with no ESP header: the C6's slave build
 * (firmware/slave) compiles this file too, and the host tests cover it
 * (test_host/test_rid_wire.c).
 *
 * Custom data of esp_hosted (esp_hosted_send_custom_data) carries it, one
 * message id per direction and meaning (RID_MSG_*). A C6 without the scanner
 * (stock esp_hosted, or ours before it) answers none of them. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RID_WIRE_VERSION 1
/* The C6 scanner's revision: it goes into the slave's PROJECT_VER as
 * "<esp_hosted x.y.z>-desk<N>" (firmware/slave/CMakeLists.txt), and the P4
 * updates a C6 that reports a lower one (slave_ver.h). */
#define RID_DESK_REV 1

/* esp_hosted custom-data message ids: 'R' 'I' 'D' and the meaning. */
#define RID_MSG_HELLO 0x52494401u     /* P4 -> C6, no payload: "which scanner are you?" */
#define RID_MSG_HELLO_ACK 0x52494402u /* C6 -> P4: rid_hello_t packed (rid_hello_pack) */
#define RID_MSG_SCAN 0x52494403u      /* P4 -> C6: one byte, 1 = listen, 0 = stop */
#define RID_MSG_FRAME 0x52494404u     /* C6 -> P4: one rid_frame_t packed (rid_frame_pack) */

#define RID_MSG_LEN 25 /* ODID_MESSAGE_SIZE */
#define RID_MAX_MSGS 9 /* ODID_PACK_MAX_MESSAGES */

typedef enum {
    RID_SRC_NONE = 0,
    RID_SRC_BLE4 = 1,   /* a legacy BLE advertisement: one message */
    RID_SRC_BLE5 = 2,   /* an extended BLE advertisement (1M or long range): a message pack */
    RID_SRC_BEACON = 3, /* a WiFi beacon's vendor element (OUI FA:0B:BC, type 0x0D) */
    RID_SRC_NAN = 4,    /* a WiFi NAN service discovery frame */
} rid_src_t;

typedef struct {
    uint8_t src; /* rid_src_t */
    uint8_t mac[6];
    int8_t rssi;
    uint8_t chan; /* the WiFi channel, 0 for BLE */
    uint8_t counter; /* the transmitter's message counter */
    uint8_t n;       /* messages in msg */
    uint8_t msg[RID_MAX_MSGS][RID_MSG_LEN];
} rid_frame_t;

typedef struct {
    uint8_t wire;  /* RID_WIRE_VERSION of the C6 */
    uint8_t rev;   /* RID_DESK_REV of the C6 */
    uint8_t wifi;  /* 1 when it listens on WiFi */
    uint8_t ble;   /* 1 when it listens on BLE */
} rid_hello_t;

/* An 802.11 frame as promiscuous mode hands it (header first, no FCS
 * needed): a beacon (or probe response) with the Remote ID vendor element, or
 * a NAN service discovery action frame to 51:6F:9A:01:00:00 with the Remote
 * ID service. Fills out (src, mac = the transmitter, counter, n, msg; rssi and
 * chan are the caller's) and returns n, or 0 when it is no Remote ID frame or
 * malformed (never reads past len). */
int rid_from_80211(const uint8_t *frame, size_t len, rid_frame_t *out);

/* A BLE advertisement's data (the AD structures, as a scan reports them):
 * service data of UUID 0xFFFA with application code 0x0D, carrying one
 * message (BLE 4) or a message pack (BLE 5). mac is the advertiser's address
 * (6 bytes, as the stack gives it). Same return as rid_from_80211. */
int rid_from_ble_ad(const uint8_t *ad, size_t len, const uint8_t mac[6], bool extended, rid_frame_t *out);

/* A message pack (type 0xF: header, size 25, count, messages) into out's
 * msg; n, or 0 when it is not one. */
int rid_from_pack(const uint8_t *pack, size_t len, rid_frame_t *out);

/* The frame on the wire: version, src, mac, rssi, chan, counter, n, then n
 * messages. RID_FRAME_WIRE_MAX bytes at most. */
#define RID_FRAME_WIRE_HDR 12
#define RID_FRAME_WIRE_MAX (RID_FRAME_WIRE_HDR + RID_MAX_MSGS * RID_MSG_LEN)
size_t rid_frame_pack(const rid_frame_t *f, uint8_t *buf, size_t n);
/* false for another version, a short or long buffer, n over RID_MAX_MSGS. */
bool rid_frame_unpack(const uint8_t *buf, size_t len, rid_frame_t *out);

#define RID_HELLO_WIRE 4
size_t rid_hello_pack(const rid_hello_t *h, uint8_t *buf, size_t n);
bool rid_hello_unpack(const uint8_t *buf, size_t len, rid_hello_t *out);
