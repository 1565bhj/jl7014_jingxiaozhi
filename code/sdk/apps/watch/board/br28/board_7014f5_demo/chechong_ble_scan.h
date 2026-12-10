#ifndef CHECHONG_BLE_SCAN_H
#define CHECHONG_BLE_SCAN_H

#include "typedef.h"

#define CC_BLE_MAX_DEVICES 16
#define CC_BLE_NAME_MAX 31
#define CC_BLE_EXPIRE_MS 15000U

enum cc_ble_scan_state {
    CC_BLE_SCAN_OFF,
    CC_BLE_SCAN_REQUESTED, /* Controller commands queued, no report yet. */
    CC_BLE_SCAN_RECEIVING, /* At least one valid report received this session. */
    CC_BLE_SCAN_ERROR,
};

struct cc_ble_device {
    u8 address[6];             /* SDK event byte order; log prints in reverse. */
    u8 address_type;
    s8 rssi;                  /* dBm, most recently received known RSSI. */
    char name[CC_BLE_NAME_MAX + 1]; /* Original case; no invented name/prefix. */
    u8 name_complete;          /* 1: AD type 0x09; 0: shortened name (0x08). */
    u32 seen_ms;
    u32 name_ms;
    u32 age_ms;
};

struct cc_ble_snapshot {
    enum cc_ble_scan_state state;
    int last_error;
    u32 reports;
    u32 malformed;
    u32 nameless;
    u32 unavailable_rssi;
    u8 count;
    struct cc_ble_device devices[CC_BLE_MAX_DEVICES];
};

/* Task-context copy, strongest RSSI first. Return current named device count,
 * or -1 for NULL. Disabled/off/error returns an empty list. Names AND radio
 * sightings expire after 15 seconds. Does not start BLE or wait for a report.
 * Shortened names are flagged: backend matching must not assume completeness.
 */
int cc_ble_get_snapshot(struct cc_ble_snapshot *out);

#endif
