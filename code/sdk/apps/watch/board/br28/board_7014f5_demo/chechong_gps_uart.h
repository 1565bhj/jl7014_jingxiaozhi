#ifndef CHECHONG_GPS_UART_H
#define CHECHONG_GPS_UART_H

#include "typedef.h"

#define CC_GPS_MAX_AGE_MS 10000U
#define CC_GPS_AGE_UNKNOWN ((u32)-1)

/* Task-context, non-blocking copy. Coordinates are WGS84 degrees * 10^7.
 * valid is authoritative: retained coordinates after loss/expiry are history.
 * Optional GGA values are attached only to a matching UTC second received
 * within 2 seconds of the RMC. HDOP is dimensionless, NOT gps_acc in metres.
 */
struct cc_gps_snapshot {
    s32 latitude_e7;
    s32 longitude_e7;
    u32 updated_ms;             /* Last accepted RMC position, uptime clock. */
    u32 age_ms;                 /* CC_GPS_AGE_UNKNOWN before the first fix. */
    char utc_date[11];          /* YYYY-MM-DD, UTC. */
    char utc_time[9];           /* HH:MM:SS, UTC. */
    u8 has_position;
    u8 valid;
    u8 gga_valid;
    u8 quality;
    u8 satellites_valid;
    u8 satellites;
    u8 hdop_valid;
    u8 altitude_valid;
    u32 hdop_milli;             /* HDOP * 1000, meaningful if hdop_valid. */
    s32 altitude_mm;            /* MSL millimetres, if altitude_valid. */
};

/* 1: fresh valid position; 0: disabled/no fix/lost/stale; -1: NULL output.
 * Always fills non-NULL output. GPS-disabled builds provide an empty snapshot.
 * Does not start a UART, wait for a fix, or play a tone.
 */
int cc_gps_get_snapshot(struct cc_gps_snapshot *out);

#endif
