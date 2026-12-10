#include "app_config.h"
#include "system/includes.h"
#include "chechong_ble_scan.h"

#if defined(TCFG_CC_BLE_SCAN_ENABLE) && TCFG_CC_BLE_SCAN_ENABLE
#include "bt_profile_cfg.h"
#include "btstack/bluetooth.h"
#include "btstack/le/ble_api.h"
#include "btstack/le/le_user.h"

#if !defined(CONFIG_BOARD_CHECHONG) || !TCFG_APP_BT_EN || !TCFG_USER_BLE_ENABLE
#error "Scenic BLE scan requires the Chechong board and enabled BT/BLE"
#endif
#if TCFG_BLE_DEMO_SELECT != DEF_BLE_DEMO_CC_SCAN
#error "Scenic BLE scan must own its BLE profile and HCI callback"
#endif

/* Active legacy scan: 30 ms window / 100 ms interval (0.625 ms units).
 * Active scanning obtains names placed only in SCAN_RSP. Duplicate filtering
 * is disabled to keep RSSI and expiry timestamps current. No connection APIs.
 */
#define CC_SCAN_INTERVAL 160
#define CC_SCAN_WINDOW 48
#define CC_SCAN_LOG_MS 5000

static DEFINE_SPINLOCK(scan_lock);
static struct cc_ble_snapshot scan;
static u16 scan_timer;
static u8 scan_wanted; /* Lifecycle calls and timer run in app_core. */

static int device_fresh(const struct cc_ble_device *d, u32 now)
{
    return d->name[0] && (u32)(now - d->seen_ms) <= CC_BLE_EXPIRE_MS &&
           (u32)(now - d->name_ms) <= CC_BLE_EXPIRE_MS;
}

int cc_ble_get_snapshot(struct cc_ble_snapshot *out)
{
    if (!out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    spin_lock(&scan_lock);
    out->state = scan.state;
    out->last_error = scan.last_error;
    out->reports = scan.reports;
    out->malformed = scan.malformed;
    out->nameless = scan.nameless;
    out->unavailable_rssi = scan.unavailable_rssi;
    u32 now = timer_get_ms();
    if (scan.state == CC_BLE_SCAN_REQUESTED || scan.state == CC_BLE_SCAN_RECEIVING) {
        for (unsigned i = 0; i < CC_BLE_MAX_DEVICES; i++) {
            if (device_fresh(&scan.devices[i], now)) {
                out->devices[out->count] = scan.devices[i];
                out->devices[out->count++].age_ms = now - scan.devices[i].seen_ms;
            }
        }
    }
    spin_unlock(&scan_lock);
    /* Sort outside the lock: cache order and callback latency stay unchanged. */
    for (unsigned i = 1; i < out->count; i++) {
        struct cc_ble_device item = out->devices[i];
        unsigned j = i;
        while (j && out->devices[j - 1].rssi < item.rssi) {
            out->devices[j] = out->devices[j - 1];
            j--;
        }
        out->devices[j] = item;
    }
    return out->count;
}

/* Local Name is UTF-8. Reject invalid sequences rather than passing bytes
 * which cannot be represented as a valid JSON string in the next stage. */
static int name_utf8_valid(const u8 *text, unsigned length)
{
    for (unsigned i = 0; i < length;) {
        u8 c = text[i++];
        if (c < 0x20 || c == 0x7f) {
            return 0;
        }
        if (c < 0x80) {
            continue;
        }
        unsigned extra;
        u32 value, minimum;
        if (c >= 0xc2 && c <= 0xdf) {
            extra = 1; value = c & 0x1f; minimum = 0x80;
        } else if (c >= 0xe0 && c <= 0xef) {
            extra = 2; value = c & 0x0f; minimum = 0x800;
        } else if (c >= 0xf0 && c <= 0xf4) {
            extra = 3; value = c & 0x07; minimum = 0x10000;
        } else {
            return 0;
        }
        if (extra > length - i) {
            return 0;
        }
        while (extra--) {
            u8 next = text[i++];
            if ((next & 0xc0) != 0x80) {
                return 0;
            }
            value = (value << 6) | (next & 0x3f);
        }
        if (value < minimum || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) {
            return 0;
        }
    }
    return 1;
}

/* Validate every AD field before accepting a name. A malformed trailing AD
 * field invalidates the whole report. Never truncate an identifier or accept
 * embedded NUL/control bytes. Prefer a complete name over a shortened name.
 */
static int report_name(const u8 *data, unsigned length, char *name, u8 *complete)
{
    unsigned offset = 0;
    int found = 0;
    while (offset < length) {
        unsigned n = data[offset++];
        if (!n) {
            break; /* AD padding. */
        }
        if (n > length - offset) {
            return -1;
        }
        u8 type = data[offset];
        if ((type == 0x08 || type == 0x09) && n > 1) {
            unsigned bytes = n - 1;
            if (bytes > CC_BLE_NAME_MAX) {
                return -1;
            }
            if (!name_utf8_valid(data + offset + 1, bytes)) {
                return -1;
            }
            if (!found || (type == 0x09 && !*complete)) {
                memcpy(name, data + offset + 1, bytes);
                name[bytes] = 0;
                *complete = type == 0x09;
                found = 1;
            }
        }
        offset += n;
    }
    return found;
}

/* SDK GAP_EVENT_ADVERTISING_REPORT layout:
 * event,len,event_type,address_type,address[6],rssi,data_len,data[].
 * This is the stack's single-report GAP event, not raw HCI LE subevent 0x02.
 * Callback only validates and updates a bounded cache; logs use app_core timer.
 */
static void scan_report(const u8 *packet, u16 size)
{
    char name[CC_BLE_NAME_MAX + 1] = {0};
    u8 complete = 0;
    int result = -1;
    if (size >= 12 && packet[1] + 2U == size && packet[2] <= 4 &&
        packet[3] <= 1 && packet[11] <= 31 && 12U + packet[11] == size) {
        result = report_name(packet + 12, packet[11], name, &complete);
    }
    spin_lock(&scan_lock);
    if (scan.state != CC_BLE_SCAN_REQUESTED && scan.state != CC_BLE_SCAN_RECEIVING) {
        spin_unlock(&scan_lock);
        return;
    }
    if (result < 0) {
        scan.malformed++;
        spin_unlock(&scan_lock);
        return;
    }
    scan.reports++;
    scan.state = CC_BLE_SCAN_RECEIVING;
    s8 rssi = (s8)packet[10];
    if (rssi < -127 || rssi > 20) { /* 127 = RSSI unavailable. */
        scan.unavailable_rssi++;
        spin_unlock(&scan_lock);
        return;
    }
    u32 now = timer_get_ms();
    int slot = -1, empty = -1, weakest = -1;
    for (unsigned i = 0; i < CC_BLE_MAX_DEVICES; i++) {
        struct cc_ble_device *d = &scan.devices[i];
        if (!device_fresh(d, now)) {
            memset(d, 0, sizeof(*d));
            empty = i;
        } else {
            if (d->address_type == packet[3] && !memcmp(d->address, packet + 4, 6)) {
                slot = i;
            }
            if (weakest < 0 || d->rssi < scan.devices[weakest].rssi) {
                weakest = i;
            }
        }
    }
    if (!result) {
        scan.nameless++;
        /* A nameless advertisement may refresh RSSI, but cannot keep an old
         * name alive indefinitely when no fresh name-bearing packet arrives. */
        if (slot >= 0) {
            scan.devices[slot].rssi = rssi;
            scan.devices[slot].seen_ms = now;
        }
        spin_unlock(&scan_lock);
        return;
    }
    if (slot < 0) {
        slot = empty;
        if (slot < 0 && weakest >= 0 && rssi > scan.devices[weakest].rssi) {
            slot = weakest;
        }
        if (slot < 0) {
            spin_unlock(&scan_lock);
            return;
        }
        memset(&scan.devices[slot], 0, sizeof(scan.devices[slot]));
    }
    struct cc_ble_device *d = &scan.devices[slot];
    memcpy(d->address, packet + 4, sizeof(d->address));
    d->address_type = packet[3];
    d->rssi = rssi;
    d->seen_ms = now;
    if (!d->name[0] || complete || !d->name_complete) {
        memcpy(d->name, name, sizeof(d->name));
        d->name_complete = complete;
        d->name_ms = now;
    }
    spin_unlock(&scan_lock);
}

static void scan_packet_handler(u8 packet_type, u16 channel, u8 *packet, u16 size)
{
    if (packet_type != HCI_EVENT_PACKET || !packet || size < 2) {
        return;
    }
    if (packet[0] == GAP_EVENT_ADVERTISING_REPORT) {
        scan_report(packet, size);
    } else if (packet[0] == HCI_EVENT_COMMAND_COMPLETE && size >= 6 &&
               packet[1] + 2U == size && packet[4] == 0x20 &&
               (packet[3] == 0x0b || packet[3] == 0x0c) && packet[5]) {
        /* An accepted command queue is not proof of controller success. */
        spin_lock(&scan_lock);
        if (scan.state != CC_BLE_SCAN_OFF) {
            scan.last_error = packet[5];
            scan.state = CC_BLE_SCAN_ERROR;
        }
        spin_unlock(&scan_lock);
    }
}

static void scan_start(void)
{
    spin_lock(&scan_lock);
    scan.state = CC_BLE_SCAN_REQUESTED;
    scan.last_error = 0;
    spin_unlock(&scan_lock);
    int rc = ble_op_set_scan_param(1, CC_SCAN_INTERVAL, CC_SCAN_WINDOW);
    if (!rc) {
        rc = ble_op_scan_enable2(1, 0);
    }
    if (rc) {
        spin_lock(&scan_lock);
        scan.state = CC_BLE_SCAN_ERROR;
        scan.last_error = rc;
        spin_unlock(&scan_lock);
    }
    printf("[BLE-SCAN] requested active interval=100ms window=30ms rc=%d\n", rc);
}

static void scan_log(void *priv)
{
    /* Static workspace: app_core timer callbacks are serialized. */
    static struct cc_ble_snapshot report;
    cc_ble_get_snapshot(&report);
    printf("[BLE-SCAN] state=%u count=%u reports=%u malformed=%u nameless=%u rssi_unknown=%u error=%d\n",
           (unsigned)report.state, (unsigned)report.count, (unsigned)report.reports,
           (unsigned)report.malformed, (unsigned)report.nameless,
           (unsigned)report.unavailable_rssi, report.last_error);
    for (unsigned i = 0; i < report.count; i++) {
        const struct cc_ble_device *d = &report.devices[i];
        printf("[BLE-SCAN] name=%s rssi=%d complete=%u age=%ums addr=%02X:%02X:%02X:%02X:%02X:%02X type=%u\n",
               d->name, (int)d->rssi, (unsigned)d->name_complete, (unsigned)d->age_ms,
               d->address[5], d->address[4], d->address[3], d->address[2],
               d->address[1], d->address[0], (unsigned)d->address_type);
    }
    if (scan_wanted && report.state == CC_BLE_SCAN_ERROR) {
        /* Disable a possibly partially started scan before retrying parameters. */
        int rc = ble_op_scan_enable2(0, 0);
        if (!rc) {
            scan_start();
        }
    }
}

/* Standard SDK BLE lifecycle. Runs only after BT_STATUS_INIT_OK, not from a
 * late_initcall before the Bluetooth stack is ready. No GATT/auto-pair demo.
 */
void ble_profile_init(void)
{
    ble_stack_gatt_role(1);
    hci_event_callback_set(scan_packet_handler);
}

void ble_module_enable(u8 enable)
{
    if (enable) {
        if (scan_wanted) {
            return;
        }
        scan_timer = sys_timer_add(NULL, scan_log, CC_SCAN_LOG_MS);
        if (!scan_timer) {
            puts("[BLE-SCAN] timer unavailable; scan not started\n");
            return;
        }
        scan_wanted = 1;
        spin_lock(&scan_lock);
        memset(&scan, 0, sizeof(scan));
        spin_unlock(&scan_lock);
        scan_start();
    } else {
        scan_wanted = 0;
        if (scan_timer) {
            sys_timer_del(scan_timer);
            scan_timer = 0;
        }
        spin_lock(&scan_lock);
        memset(&scan, 0, sizeof(scan));
        spin_unlock(&scan_lock);
        int rc = ble_op_scan_enable2(0, 0);
        printf("[BLE-SCAN] stopped rc=%d\n", rc);
    }
}

/* The common third-party BLE adapter asks for a server table even in
 * builds with no phone protocol. Supply a safe disconnected table so the
 * linker cannot pull another protocol's BLE implementation from an archive.
 * These operations never advertise, connect or claim a writable GATT link.
 */
static int observer_unsupported(void *priv)
{
    return -1;
}

static int observer_no_buffer(void *priv)
{
    return 0;
}

static int observer_unsupported_enable(void *priv, u32 enable)
{
    return -1;
}

static int observer_unsupported_send(void *priv, void *buf, u16 len)
{
    return -1;
}

static int observer_ignore_callback(void *priv, void *callback)
{
    return 0;
}

static const struct ble_server_operation_t observer_operations = {
    .adv_enable = observer_unsupported_enable,
    .disconnect = observer_unsupported,
    .get_buffer_vaild = observer_no_buffer,
    .send_data = observer_unsupported_send,
    .regist_wakeup_send = observer_ignore_callback,
    .regist_recieve_cbk = observer_ignore_callback,
    .regist_state_cbk = observer_ignore_callback,
    .latency_enable = observer_unsupported_enable,
};

void ble_get_server_operation_table(struct ble_server_operation_t **operations)
{
    if (operations) {
        *operations = (struct ble_server_operation_t *)&observer_operations;
    }
}

/* Firmware/config export still queries these SDK hooks for every BLE
 * profile. An observer has no advertising, scan-response or GATT payload. */
static u8 *observer_empty_data(u16 *length)
{
    static u8 empty;
    if (length) {
        *length = 0;
    }
    return &empty;
}

u8 *ble_get_scan_rsp_ptr(u16 *length)
{
    return observer_empty_data(length);
}

u8 *ble_get_adv_data_ptr(u16 *length)
{
    return observer_empty_data(length);
}

u8 *ble_get_gatt_profile_data(u16 *length)
{
    return observer_empty_data(length);
}

void bt_ble_init(void)
{
    ble_module_enable(1);
}

void bt_ble_exit(void)
{
    ble_module_enable(0);
}

void bt_ble_adv_enable(u8 enable)
{
    /* Generic SDK test/power controls must be able to stop this observer. */
    ble_module_enable(enable);
}

u8 bt_ble_get_adv_enable(void)
{
    return 0; /* This profile never advertises. */
}

#else
int cc_ble_get_snapshot(struct cc_ble_snapshot *out)
{
    if (!out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    return 0;
}
#endif
