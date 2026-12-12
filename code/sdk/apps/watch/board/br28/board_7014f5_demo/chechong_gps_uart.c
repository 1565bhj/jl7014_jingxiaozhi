#include "app_config.h"
#include "system/includes.h"
#include "chechong_gps_uart.h"

#ifdef CONFIG_BOARD_CHECHONG
#include "../uart_v1.h"
#include "chechong_position_tone.h"

/* ATGM336H-5NR32-G: connect TXD0 to rx_pin, with a common ground.
 * Supply and enable the module before starting reception.
 *
 * Explicit entry point (call from one application task after UART allocation):
 *     int chechong_gps_uart_init(int uart_num, u16 rx_pin);
 *
 * TCFG_GPS_ENABLE starts UART2 reception automatically, with ASR
 * disabled by the board config. Otherwise call this entry point explicitly
 * after arranging a free UART AND RX pin. An occupied UART is never closed
 * or reconfigured here. Test mode only receives; supply/enable GPS externally.
 */
#define GPS_UART_BAUDRATE       9600
#define GPS_RX_BUFFER_SIZE     2048
#define GPS_LINE_BUFFER_SIZE   256
#define GPS_NO_DATA_MS         5000

static u8 gps_rx_dma[GPS_RX_BUFFER_SIZE] __attribute__((aligned(4)));
static char gps_line[GPS_LINE_BUFFER_SIZE];
static u16 gps_line_length;
static int gps_uart = -1;
static volatile u32 gps_overflows;

/* One writer (GPS task), any task readers. No I/O/logging inside this lock. */
static DEFINE_SPINLOCK(gps_snapshot_lock);
static struct cc_gps_snapshot gps_snapshot;
static struct {
    struct cc_gps_snapshot data;
    u32 received_ms;
} gps_gga;

static void gps_snapshot_invalidate(void)
{
    spin_lock(&gps_snapshot_lock);
    gps_snapshot.valid = 0;
    gps_gga.data.gga_valid = 0;
    spin_unlock(&gps_snapshot_lock);
}

static void gps_snapshot_reset(void)
{
    spin_lock(&gps_snapshot_lock);
    memset(&gps_snapshot, 0, sizeof(gps_snapshot));
    memset(&gps_gga, 0, sizeof(gps_gga));
    spin_unlock(&gps_snapshot_lock);
}

int cc_gps_get_snapshot(struct cc_gps_snapshot *out)
{
    struct cc_gps_snapshot gga;
    u32 gga_ms, now;
    if (!out) {
        return -1;
    }
    spin_lock(&gps_snapshot_lock);
    *out = gps_snapshot;
    gga = gps_gga.data;
    gga_ms = gps_gga.received_ms;
    /* Sample time while the position is stable; don't subtract a later fix
     * from an earlier clock sample when another task updates concurrently. */
    now = timer_get_ms();
    spin_unlock(&gps_snapshot_lock);

    out->age_ms = out->has_position ? (u32)(now - out->updated_ms) : CC_GPS_AGE_UNKNOWN;
    out->valid = out->has_position && out->valid && out->age_ms <= CC_GPS_MAX_AGE_MS;
    u32 gga_gap = out->updated_ms - gga_ms;
    int same_epoch = gga_gap <= 2000 || (u32)(gga_ms - out->updated_ms) <= 2000;
    if (out->valid && gga.gga_valid && same_epoch &&
        (u32)(now - gga_ms) <= 2000 && !strcmp(out->utc_time, gga.utc_time)) {
        out->gga_valid = 1;
        out->quality = gga.quality;
        out->satellites_valid = gga.satellites_valid;
        out->satellites = gga.satellites;
        out->hdop_valid = gga.hdop_valid;
        out->hdop_milli = gga.hdop_milli;
        out->altitude_valid = gga.altitude_valid;
        out->altitude_mm = gga.altitude_mm;
    }
    return out->valid ? 1 : 0;
}

static u8 fix_tone_triggered;

static int gps_hex_digit(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

/* Validate before modifying the line. Keep empty CSV fields: strtok would
 * shift latitude/longitude and status fields in a not-yet-fixed sentence. */
static int gps_nmea_fields(char *line, char **fields, unsigned capacity)
{
    char *star = strchr(line, '*');
    if (!star || strlen(star + 1) != 2) {
        return -1;
    }
    int high = gps_hex_digit(star[1]);
    int low = gps_hex_digit(star[2]);
    u8 checksum = 0;
    for (char *p = line + 1; p < star; p++) {
        checksum ^= (u8)*p;
    }
    if (high < 0 || low < 0 || checksum != ((high << 4) | low)) {
        return -1;
    }

    unsigned count = 1;
    fields[0] = line + 1;
    *star = '\0';
    for (char *p = line + 1; p < star; p++) {
        if (*p == ',') {
            if (count >= capacity) {
                return -1;
            }
            *p = '\0';
            fields[count++] = p + 1;
        }
    }
    return count;
}

/* Bounded fixed-point conversion avoids depending on floating-point printf.
 * Extra fractional digits are truncated; integer fields reject a fraction. */
static int gps_number(const char *text, unsigned decimals, u32 limit,
                      int allow_negative, s32 *result)
{
    int negative = *text == '-';
    if (negative) {
        if (!allow_negative) {
            return 0;
        }
        text++;
    }
    if (*text < '0' || *text > '9') {
        return 0;
    }
    u32 scale = 1;
    for (unsigned i = 0; i < decimals; i++) {
        scale *= 10;
    }
    u32 whole = 0;
    u32 max_whole = limit / scale;
    while (*text >= '0' && *text <= '9') {
        unsigned digit = *text++ - '0';
        if (whole > max_whole / 10 ||
            (whole == max_whole / 10 && digit > max_whole % 10)) {
            return 0;
        }
        whole = whole * 10 + digit;
    }
    u32 fraction = 0;
    u32 place = scale;
    if (*text == '.') {
        text++;
        if (!decimals || *text < '0' || *text > '9') {
            return 0;
        }
        while (*text >= '0' && *text <= '9') {
            if (place > 1) {
                place /= 10;
                fraction += (*text - '0') * place;
            }
            text++;
        }
    }
    u32 value = whole * scale + fraction;
    if (*text || value > limit) {
        return 0;
    }
    *result = negative ? -(s32)value : (s32)value;
    return 1;
}

/* NMEA coordinates are ddmm.mmmm / dddmm.mmmm, not decimal degrees. */
static int gps_coordinate(const char *text, const char *hemisphere,
                          int longitude, s32 *result)
{
    unsigned digits = longitude ? 3 : 2;
    unsigned max_degrees = longitude ? 180 : 90;
    char positive = longitude ? 'E' : 'N';
    char negative = longitude ? 'W' : 'S';
    if (strlen(text) < digits + 2 || strlen(hemisphere) != 1 ||
        (*hemisphere != positive && *hemisphere != negative)) {
        return 0;
    }
    unsigned degrees = 0;
    for (unsigned i = 0; i < digits; i++) {
        if (text[i] < '0' || text[i] > '9') {
            return 0;
        }
        degrees = degrees * 10 + text[i] - '0';
    }
    /* The minutes portion must have exactly two integer digits. */
    const char *minutes_text = text + digits;
    if (minutes_text[0] < '0' || minutes_text[0] > '9' ||
        minutes_text[1] < '0' || minutes_text[1] > '9' ||
        (minutes_text[2] && minutes_text[2] != '.')) {
        return 0;
    }
    s32 minutes;
    if (!gps_number(minutes_text, 7, 599999999, 0, &minutes) ||
        degrees > max_degrees || (degrees == max_degrees && minutes)) {
        return 0;
    }
    s32 value = degrees * 10000000U + ((u32)minutes + 30) / 60;
    *result = *hemisphere == negative ? -value : value;
    return 1;
}

static void gps_format_number(s32 value, int coordinate, char *out, u32 size)
{
    u32 magnitude = value < 0 ? (u32)-value : (u32)value;
    u32 scale = coordinate ? 10000000 : 1000;
    snprintf(out, size, coordinate ? "%s%u.%07u" : "%s%u.%03u",
             value < 0 ? "-" : "", (unsigned)(magnitude / scale),
             (unsigned)(magnitude % scale));
}

static int gps_utc_time(const char *text, char *out, u32 size)
{
    if (strlen(text) < 6) {
        return 0;
    }
    for (unsigned i = 0; i < 6; i++) {
        if (text[i] < '0' || text[i] > '9') {
            return 0;
        }
    }
    if ((text[0] - '0') * 10 + text[1] - '0' > 23 ||
        (text[2] - '0') * 10 + text[3] - '0' > 59 ||
        (text[4] - '0') * 10 + text[5] - '0' > 60) {
        return 0;
    }
    if (text[6]) {
        if (text[6] != '.' || !text[7]) {
            return 0;
        }
        for (const char *p = text + 7; *p; p++) {
            if (*p < '0' || *p > '9') {
                return 0;
            }
        }
    }
    snprintf(out, size, "%c%c:%c%c:%c%c", text[0], text[1], text[2],
             text[3], text[4], text[5]);
    return 1;
}

static int gps_utc_date(const char *text, char *out, u32 size)
{
    static const u8 month_days[] = {31, 28, 31, 30, 31, 30,
                                    31, 31, 30, 31, 30, 31};
    if (strlen(text) != 6) {
        return 0;
    }
    for (unsigned i = 0; i < 6; i++) {
        if (text[i] < '0' || text[i] > '9') {
            return 0;
        }
    }
    unsigned day = (text[0] - '0') * 10 + text[1] - '0';
    unsigned month = (text[2] - '0') * 10 + text[3] - '0';
    unsigned year = (text[4] - '0') * 10 + text[5] - '0';
    /* NMEA only supplies two year digits; use the conventional 1980 pivot. */
    year += year >= 80 ? 1900 : 2000;
    if (!month || month > 12 || !day) {
        return 0;
    }
    unsigned days = month_days[month - 1];
    if (month == 2 && !(year % 4) && (year % 100 || !(year % 400))) {
        days++;
    }
    if (day > days) {
        return 0;
    }
    snprintf(out, size, "%04u-%02u-%02u", year, month, day);
    return 1;
}

static void gps_parse_rmc(char **fields, unsigned count)
{
    char time[9] = "unknown";
    char date[11] = "unknown";
    if (count < 10 || (strcmp(fields[2], "A") && strcmp(fields[2], "V"))) {
        puts("[GPS][RMC] invalid fields\n");
        return;
    }
    int time_valid = gps_utc_time(fields[1], time, sizeof(time));
    int date_valid = gps_utc_date(fields[9], date, sizeof(date));
    if (fields[2][0] == 'V' || (count > 12 && !strcmp(fields[12], "N"))) {
        gps_snapshot_invalidate();
        printf("[GPS][RMC] fix=invalid UTC=%s %s\n", date, time);
        return;
    }
    s32 latitude, longitude;
    if (!time_valid || !date_valid ||
        !gps_coordinate(fields[3], fields[4], 0, &latitude) ||
        !gps_coordinate(fields[5], fields[6], 1, &longitude)) {
        puts("[GPS][RMC] invalid time, date or coordinates\n");
        return;
    }
    struct cc_gps_snapshot position = {0};
    position.latitude_e7 = latitude;
    position.longitude_e7 = longitude;
    position.updated_ms = timer_get_ms();
    memcpy(position.utc_date, date, sizeof(position.utc_date));
    memcpy(position.utc_time, time, sizeof(position.utc_time));
    position.has_position = position.valid = 1;
    spin_lock(&gps_snapshot_lock);
    gps_snapshot = position;
    spin_unlock(&gps_snapshot_lock);

    char lat[16], lon[16], speed[16] = "unknown";
    s32 knots;
    gps_format_number(latitude, 1, lat, sizeof(lat));
    gps_format_number(longitude, 1, lon, sizeof(lon));
    if (gps_number(fields[7], 3, 100000000, 0, &knots)) {
        s32 kmh = ((u64)knots * 1852 + 500) / 1000;
        gps_format_number(kmh, 0, speed, sizeof(speed));
    }
    printf("[GPS][RMC] fix=valid UTC=%s %s lat=%s lon=%s speed=%s km/h\n",
           date, time, lat, lon, speed);
    if (!fix_tone_triggered) {
        fix_tone_triggered = 1;
        cc_position_tone_request(CC_POSITION_TONE_FIX);
        puts("[GPS] positioning tone queued; dialogue has priority\n");
    }
}

static void gps_parse_gga(char **fields, unsigned count)
{
    s32 quality, satellites;
    if (count < 11 || !gps_number(fields[6], 0, 8, 0, &quality)) {
        puts("[GPS][GGA] invalid fields\n");
        return;
    }
    char time[9] = "unknown";
    char sats[8] = "unknown";
    int time_valid = gps_utc_time(fields[1], time, sizeof(time));
    if (gps_number(fields[7], 0, 99, 0, &satellites)) {
        snprintf(sats, sizeof(sats), "%u", (unsigned)satellites);
    }
    if (!quality) {
        gps_snapshot_invalidate();
        printf("[GPS][GGA] fix=invalid UTC=%s satellites=%s\n", time, sats);
        return;
    }
    s32 latitude, longitude, value;
    if (!time_valid || !gps_coordinate(fields[2], fields[3], 0, &latitude) ||
        !gps_coordinate(fields[4], fields[5], 1, &longitude)) {
        puts("[GPS][GGA] invalid time or coordinates\n");
        return;
    }
    char lat[16], lon[16], altitude[16] = "unknown", hdop[16] = "unknown";
    gps_format_number(latitude, 1, lat, sizeof(lat));
    gps_format_number(longitude, 1, lon, sizeof(lon));
    struct cc_gps_snapshot detail = {0};
    detail.gga_valid = 1;
    detail.quality = quality;
    memcpy(detail.utc_time, time, sizeof(detail.utc_time));
    if (gps_number(fields[7], 0, 99, 0, &satellites)) {
        detail.satellites_valid = 1;
        detail.satellites = satellites;
    }
    if (!strcmp(fields[10], "M") &&
        gps_number(fields[9], 3, 1000000000, 1, &value)) {
        detail.altitude_valid = 1;
        detail.altitude_mm = value;
        gps_format_number(value, 0, altitude, sizeof(altitude));
    }
    if (gps_number(fields[8], 3, 1000000, 0, &value)) {
        detail.hdop_valid = 1;
        detail.hdop_milli = value;
        gps_format_number(value, 0, hdop, sizeof(hdop));
    }
    spin_lock(&gps_snapshot_lock);
    gps_gga.data = detail;
    gps_gga.received_ms = timer_get_ms();
    spin_unlock(&gps_snapshot_lock);
    printf("[GPS][GGA] quality=%u UTC=%s lat=%s lon=%s satellites=%s "
           "HDOP=%s altitude=%s m (MSL)\n", (unsigned)quality, time,
           lat, lon, sats, hdop, altitude);
}

static void gps_parse_nmea(char *line)
{
    /* Match the sentence type independently of GP/GN/BD/GB talker IDs. */
    if (strlen(line) < 7 ||
        (strncmp(line + 3, "RMC,", 4) && strncmp(line + 3, "GGA,", 4))) {
        return;
    }
    int rmc = line[3] == 'R';
    char *fields[20];
    int count = gps_nmea_fields(line, fields, sizeof(fields) / sizeof(fields[0]));
    if (count < 0) {
        puts("[GPS] invalid NMEA checksum or field count, not parsed\n");
        return;
    }
    if (rmc) {
        gps_parse_rmc(fields, count);
    } else {
        gps_parse_gga(fields, count);
    }
}

static void gps_uart_irq(uart_dev port, enum uart_event_v1 event)
{
    if (event & UART_EVENT_RX_FIFO_OVF) {
        gps_overflows++;
    }
}

/* UART reads may split or combine sentences. A new '$' resynchronizes after
 * noise, a lost newline, a long sentence, or a receive-buffer overflow.
 * Print raw sentences first, then validate and parse RMC/GGA in place.
 * Invalid-fix reports and other raw sentences remain visible for debugging.
 */
static void gps_receive_lines(const u8 *bytes, u32 count)
{
    for (u32 i = 0; i < count; i++) {
        u8 c = bytes[i];

        if (c == '$') {
            gps_line_length = 0;
            gps_line[gps_line_length++] = c;
            continue;
        }
        if (!gps_line_length) {
            continue;
        }
        if (c == '\n') {
            gps_line[gps_line_length] = '\0';
            printf("[GPS] %s\n", gps_line);
            gps_parse_nmea(gps_line);
            gps_line_length = 0;
            continue;
        }
        if (c == '\r') {
            continue;
        }
        if (c < 0x20 || c > 0x7e) {
            gps_line_length = 0;
            continue;
        }
        if (gps_line_length >= sizeof(gps_line) - 1) {
            gps_line_length = 0;
            puts("[GPS] sentence too long, discarded\n");
            continue;
        }
        gps_line[gps_line_length++] = c;
    }
}

static void gps_uart_worker(void *priv)
{
    u8 bytes[128];
    u32 reported_overflows = 0;
    u32 last_rx_ms = timer_get_ms();

    while (1) {
        u32 before_read = gps_overflows;
        int count = uart_recv_bytes(gps_uart, bytes, sizeof(bytes));
        u32 overflows = gps_overflows;

        if (overflows != reported_overflows) {
            reported_overflows = overflows;
            gps_line_length = 0;
            gps_snapshot_invalidate();
            printf("[GPS] RX overflow: %u total, data lost\n",
                   (unsigned)overflows);
        }
        if (count < 0) {
            gps_snapshot_invalidate();
            printf("[GPS] RX stopped: %d\n", count);
            uart_deinit(gps_uart);
            gps_uart = -1;
            os_task_del(OS_TASK_SELF);
            return;
        }
        if (count > 0) {
            last_rx_ms = timer_get_ms();
            /* An overflow resets the DMA FIFO. Discard a read spanning that
             * reset rather than joining bytes from different sentences. */
            if (before_read == overflows) {
                gps_receive_lines(bytes, count);
            }
        } else if ((u32)(timer_get_ms() - last_rx_ms) >= GPS_NO_DATA_MS) {
            puts("[GPS] no UART data for 5s; check power, enable and TXD0\n");
            last_rx_ms = timer_get_ms();
        }
        /* Yield even while draining a backlog; logs run outside IRQ/timers. */
        os_time_dly(1);
    }
}

/* Returns 0 after RX and its worker start, or a negative error. Serialize
 * startup calls. Once started, reception continues until a driver error.
 */
int chechong_gps_uart_init(int uart_num, u16 rx_pin)
{
    if (uart_num < 0 || uart_num >= HW_UART_NUM || rx_pin >= IO_MAX_NUM) {
        puts("[GPS] invalid UART number or RX pin\n");
        return UART_ERROR_CONTEXT;
    }
    if (gps_uart >= 0) {
        puts("[GPS] receiver already started\n");
        return UART_ERROR_BUSY;
    }

    const struct uart_config config = {
        .baud_rate = GPS_UART_BAUDRATE,
        .tx_pin = NO_CONFIG_PORT,
        .rx_pin = rx_pin,
        .parity = UART_PARITY_DISABLE,
    };
    const struct uart_dma_config dma = {
        .rx_timeout_thresh = 4000,
        .frame_size = 64,
        .event_mask = UART_EVENT_RX_FIFO_OVF,
        .irq_callback = gps_uart_irq,
        .irq_priority = 1,
        .rx_cbuffer = gps_rx_dma,
        .rx_cbuffer_size = sizeof(gps_rx_dma),
    };
    int port = uart_init_new(uart_num, &config);
    if (port < 0) {
        printf("[GPS] UART%d open failed: %d (check existing owner)\n",
               uart_num, port);
        return port;
    }

    gps_line_length = 0;
    gps_overflows = 0;
    int err = uart_dma_init(port, &dma);
    if (err < 0) {
        printf("[GPS] RX DMA failed: %d\n", err);
        uart_deinit(port);
        return err;
    }
    gps_snapshot_reset();
    gps_uart = port;
    err = os_task_create(gps_uart_worker, NULL, 1, 512, 0, "cc_gps_rx");
    if (err) {
        printf("[GPS] RX worker creation failed: %d\n", err);
        uart_deinit(port);
        gps_uart = -1;
        return UART_ERROR_OS_CREATE;
    }
    printf("[GPS] UART%d RX pin=%u ready: %u 8N1\n",
           port, (unsigned)rx_pin, (unsigned)GPS_UART_BAUDRATE);
    return 0;
}

#if defined(TCFG_GPS_ENABLE) && TCFG_GPS_ENABLE
#if defined(TCFG_ASR_UART_ENABLE) && TCFG_ASR_UART_ENABLE
#error "GPS UART2 test requires ASR UART disabled"
#endif
#if TCFG_CC_LCD_ENABLE && TCFG_GPS_UART_RX_PORT == TCFG_CC_LCD_RESET
#error "GPS RX conflicts with LCD reset; disable LCD or select another RX pin"
#endif

static int gps_uart_test_init(void)
{
    printf("[GPS] TEST starting: UART2 RX pin=%u, 9600 8N1; ASR disabled\n",
           (unsigned)TCFG_GPS_UART_RX_PORT);
    return chechong_gps_uart_init(UART_NUM_2, TCFG_GPS_UART_RX_PORT);
}

late_initcall(gps_uart_test_init);
#endif
#else
int cc_gps_get_snapshot(struct cc_gps_snapshot *out)
{
    if (!out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    out->age_ms = CC_GPS_AGE_UNKNOWN;
    return 0;
}
#endif
