#include "app_config.h"

#ifdef CONFIG_BOARD_CHECHONG
#include "system/includes.h"
#include "asm/power/p11.h"
#include "../uart_v1.h"
#include "chechong_joy_config.h"
#if CC_JOY_MODEM_ENABLE
#include "chechong_https.h"
#include "chechong_scenic.h"
#if CC_HTTPS_TEST_ENABLE
#include "app_main.h"
#include "chechong_joy_clock.h"
#endif
#if CC_JOY_DEVICE_AUTH
#include "app_main.h"
#include "chechong_joy_clock.h"
#include "chechong_joy_auth.h"
#include "chechong_joy_ws.h"
#include "chechong_opus_play.h"
#endif
#if CC_JOY_LIVE_MIC
#include "chechong_dialog.h"
#include "chechong_voice_input.h"
#endif
#include "tone_player.h" 
#include "chechong_position_tone.h"
#include "chechong_dialog.h"

// U3 main UART0 is on the 1.8 V side of Q1/Q8. JL UART0 and UART2
// are already used by the log and the wake-word chip respectively.
enum {
    SYNC,
#if CC_JOY_DUPLEX
    ECHO_OFF, IPR_CURRENT, IPR_RANGE,
#endif
    MODEL, REVISION, SIM_QUERY, REG_QUERY, SIGNAL_QUERY,
    ATTACH_QUERY, CONTEXT_QUERY, ACTIVE_QUERY, ADDRESS_QUERY, DNS_QUERY,
    DNS_WS_QUERY, TCP_OPEN, TCP_CLOSE, CLOCK_QUERY, TIMEZONE_QUERY, SSL_CAPABILITIES,
    SSL_AUTH, SSL_CERT, SSL_VERSION, SSL_IGNORESTAMP, SSL_IGNOREVERIFY, SSL_SNI,
    SSL_SOCKET, SSL_CERT_LIST, CA_WRITE, CA_READ, TLS_SET, TLS_VERIFY, TLS_OPEN, HTTPS_HEAD,
    TLS_CLOSE, TLS_559_STATE, NATIVE_CREATE, NATIVE_SSL, NATIVE_VERIFY, NATIVE_CACHE,
    NATIVE_TIMEOUT, NATIVE_REQUEST, NATIVE_TERM, NATIVE_DELETE, DONE,
#if CC_JOY_DUPLEX
    MODEM_REBOOT
#endif
};
#if CC_JOY_DUPLEX
/* MIPOPEN's timeout covers TCP. ML307Y counts the TLS negotiation separately. */
#define OPEN_TCP_SECONDS 10
#define OPEN_TLS_SECONDS 10
#define AT_NUMBER_(n) #n
#define AT_NUMBER(n) AT_NUMBER_(n)
#define OPEN_TCP_ARG AT_NUMBER(OPEN_TCP_SECONDS)
enum { DUPLEX_OPEN_MS = (OPEN_TCP_SECONDS + OPEN_TLS_SECONDS) * 1000 + 5000,
       DUPLEX_CLOSE_MS = 5000, OPEN_REPORT_MS = 5000, MODEM_REBOOT_MS = 15000 };
#else
#define OPEN_TCP_ARG "60"
#endif
// Windows ROOT GlobalSign Root CA - R3. DER SHA-256:
// cbb522d7b7f127ad6a0113865bdf1cd4102e7d0759af635a7cf4720dc963c53b
// The UART DMA reads the entire PEM from aligned, writable memory.
static char root_ca_pem[] __attribute__((aligned(4))) =
    "-----BEGIN CERTIFICATE-----\r\n"
    "MIIDXzCCAkegAwIBAgILBAAAAAABIVhTCKIwDQYJKoZIhvcNAQELBQAwTDEgMB4G\r\n"
    "A1UECxMXR2xvYmFsU2lnbiBSb290IENBIC0gUjMxEzARBgNVBAoTCkdsb2JhbFNp\r\n"
    "Z24xEzARBgNVBAMTCkdsb2JhbFNpZ24wHhcNMDkwMzE4MTAwMDAwWhcNMjkwMzE4\r\n"
    "MTAwMDAwWjBMMSAwHgYDVQQLExdHbG9iYWxTaWduIFJvb3QgQ0EgLSBSMzETMBEG\r\n"
    "A1UEChMKR2xvYmFsU2lnbjETMBEGA1UEAxMKR2xvYmFsU2lnbjCCASIwDQYJKoZI\r\n"
    "hvcNAQEBBQADggEPADCCAQoCggEBAMwldpB5BngiFvXAg7aEyiie/QV2EcWtiHL8\r\n"
    "RgJDx7KKnQRfJMsuS+FggkbhUqsMgUdwbN1k0ev1LKMPgj0MK66X17YUhhB5uzsT\r\n"
    "gHeMCOFJ0mpiLx9e+pZo34knlTifBtc+ycsmWQ1z3rDI6SYOgxXG71uL0gRgykmm\r\n"
    "KPZpO/bLyCiR5Z2KYVc3rHQU3HTgOu5yLy6c+9C7v/U9AOEGM+iCK65TpjoWc4zd\r\n"
    "QQ4gOsC0p6Hpsk+QLjJg6VfLuQSSaGjlOCZgdbKfd/+RFO+uIEn8rUAVSNECMWEZ\r\n"
    "XriX7613t2Saer9fwRPvm2L7DWzgVGkWqQPabumDk3F2xmmFghcCAwEAAaNCMEAw\r\n"
    "DgYDVR0PAQH/BAQDAgEGMA8GA1UdEwEB/wQFMAMBAf8wHQYDVR0OBBYEFI/wS3+o\r\n"
    "LkUkrk1Q+mOai97i3Ru8MA0GCSqGSIb3DQEBCwUAA4IBAQBLQNvAUKr+yAzv95ZU\r\n"
    "RUm7lgAJQayzE4aGKAczymvmdLm6AC2upArT9fHxD4q/c2dKg8dEe3jgr25sbwMp\r\n"
    "jjM5RcOO5LlXbKr8EpbsU8Yt5CRsuZRj+9xTaGdWPoO4zzUhw8lo/s7awlOqzJCK\r\n"
    "6fBdRoyV3XpYKBovHd7NADdBj+1EbddTKJd+82cEHhXXipa0095MJ6RMG3NzdvQX\r\n"
    "mcIfeg7jLQitChws/zyrVQ4PkX4268NXSb7hLi18YIvDQVETI53O9zJrlAGomecs\r\n"
    "Mx86OyXShkDOOyyGeMlhLxS67ttVb9+E7gUJTb0o2HLO02JQZR7rkpeDMdmztcpH\r\n"
    "WD9f\r\n"
    "-----END CERTIFICATE-----\r\n";
#define ROOT_CA_NAME "cc_gsr3.cer"
/* Socket 0 checks plain TCP. Auth and WSS use separate socket IDs so delayed
 * receive/close URCs from the token endpoint cannot affect the voice endpoint.
 * Both sockets bind the same verified SSL context 1. */
static const struct {
    const char *key;
    const char *value;
} tls_settings[] = {
    { "auth", "1" },
    { "version", "3" },       // TLS 1.2
#if CC_JOY_DUPLEX
    { "negotime", AT_NUMBER(OPEN_TLS_SECONDS) },
#endif
    { "ignorestamp", "0" },
    { "ignoreverify", "0" },
    { "session", "0" },       // Full handshake on each test
    { "cert", "\"" ROOT_CA_NAME "\"" },
    { "ssl", "1,1" },         // MIPCFG socket enable, SSL context
    { "encoding", "1,1" },    // Inline HEX send and HEX receive URCs
    { "autofree", "0" },      // A peer disconnect releases this socket
};
static char tls_config_command[96];
#if CC_JOY_DEVICE_AUTH
static u8 voice_phase;
#endif
#if CC_JOY_DEVICE_AUTH || CC_HTTPS_TEST_ENABLE
static char modem_clock_line[48];
static u32 modem_clock_tick;
static unsigned long long modem_utc_ms;
#endif

static int tls_socket(void)
{
#if CC_JOY_DEVICE_AUTH
    return voice_phase ? 1 : 2;
#else
    return 1;
#endif
}
static unsigned tls_setting;
static char ca_write_command[64];
static char tcp_open_command[96];
static char native_command[64];
static const char *const native_formats[] = {
    "AT+MHTTPCFG=\"ssl\",%d,1,1", "AT+MHTTPCFG=\"ssl\",%d",
    "AT+MHTTPCFG=\"cached\",%d,1", "AT+MHTTPCFG=\"timeout\",%d,60,30",
    "AT+MHTTPREQUEST=%d,5,1,\"/\"", "AT+MHTTPTERM=%d", "AT+MHTTPDEL=%d"
};
static const char http_request[] = "HEAD / HTTP/1.1\r\nHost: ws.joyinside.com\r\nConnection: close\r\n\r\n";
/* Six independent 80-byte Opus messages with masks occupy 516 bytes. */
enum {
    CONTROL_WRITE_MAX = 96,
    SOCKET_WRITE_MAX = CC_JOY_DUPLEX ? 544 : (CC_JOY_DEVICE_AUTH ? 256 : CONTROL_WRITE_MAX),
};
static char http_send_command[32 + 2 * SOCKET_WRITE_MAX];
static const char *const commands[] = {
    "AT",
#if CC_JOY_DUPLEX
    "ATE0", /* Echoed TX hex would consume the RX bandwidth needed by TTS. */
    "AT+IPR?", "AT+IPR=?",
#endif
    "AT+CGMM", "AT+CGMR", "AT+CPIN?", "AT+CEREG?", "AT+CSQ",
    "AT+CGATT?", "AT+CGDCONT?", "AT+CGACT?", "AT+CGPADDR",
    "AT+MDNSGIP=\"joyinside.com\",1",
    "AT+MDNSGIP=\"ws.joyinside.com\",1",
    tcp_open_command,
    "AT+MIPCLOSE=0",
    "AT+CCLK?",
    "AT+CTZU?",
    "AT+MSSLCFG=?",
    "AT+MSSLCFG=\"auth\",0",
    "AT+MSSLCFG=\"cert\",0",
    "AT+MSSLCFG=\"version\",0",
    "AT+MSSLCFG=\"ignorestamp\",0",
    "AT+MSSLCFG=\"ignoreverify\",0",
    "AT+MSSLCFG=\"sni\",0",
    "AT+MIPCFG=\"ssl\",0",
    "AT+MSSLLIST=1",
    ca_write_command,
    "AT+MSSLCERTRD=\"" ROOT_CA_NAME "\"",
    tls_config_command, tls_config_command,
    "AT+MIPOPEN=1,\"TCP\",\"ws.joyinside.com\",443," OPEN_TCP_ARG ",0",
    "socket_data",
    "AT+MIPCLOSE=1",
    "AT+MIPSTATE=1",
    "AT+MHTTPCREATE=\"https://ws.joyinside.com:443\"",
    native_command, native_command, native_command, native_command,
    native_command, native_command, native_command
};
enum { SIM_TRIES = 10, SIM_INTERVAL_MS = 2000, REG_INTERVAL_MS = 5000, REG_WAIT_MS = 120000 };
enum { REG_FAST_INTERVAL_MS = 500, REG_FAST_WINDOW_MS = 10000 };
enum { MODEM_POLL_MS = 20, VOICE_SOCKET_POLL_MS = 5 };
enum { DNS_TIMEOUT_MS = 130000, TCP_TIMEOUT_MS = 65000, TLS_OPEN_TIMEOUT_MS = 365000 };
enum { SIM_UNAVAILABLE, SIM_READY, SIM_INITIALIZING };
enum { ASYNC_PENDING, ASYNC_SUCCESS, ASYNC_FAILURE, DNS_NO_IPV4, ASYNC_CONFLICT };
enum { NATIVE_REQUEST_TIMEOUT_MS = 100000 };
enum { HTTP_TIMEOUT_MS = 30000, HTTP_HEADER_LIMIT = 8192, HTTP_CLOSE_GRACE_MS = 3000 };
/* Keep the RX stall budget when the cellular UART runs at twice the rate. */
static u8 modem_rx_dma[CC_JOY_DUPLEX ? 4096 : 2048] __attribute__((aligned(4)));
#if CC_JOY_DUPLEX
enum { UART_FAST_BAUD = 230400, UART_BASE_BAUD = 115200, SYNC_PROBE_MS = 250,
       SYNC_TRIES_PER_BAUD = 6, SYNC_TRIES_TOTAL = 120 };
static u32 modem_baud = UART_FAST_BAUD;
static u8 baud_info_done;
static u8 reboot_before_retry, open_wait_reported;
static u32 rx_at_open_ack;
#endif
static u8 modem_rx_chunk[CC_JOY_DEVICE_AUTH ? 512 : 256];
static u8 modem_tx[sizeof(http_send_command)] __attribute__((aligned(4)));
static volatile u8 rx_overflow;
static u32 rx_bytes;
static u8 rx_prefix[48];
static u16 probe_timer;
static u32 last_send;
static u32 registration_started;
static u8 step, attempts, waiting, got_payload;
static u8 sim_state, reg_status;
static u8 attach_state = 0xff;
static u8 active_contexts[32];
static u8 active_lines, active_context_count, address_lines, config_lines;
static u8 active_context_has_address, cid1_has_address;
static u8 async_command_ok, async_result, tcp_disconnected;
static int tls_open_code;
static int native_id = -1, native_status, native_err;
static u8 native_started, native_owned, native_request_ok, native_cleanup_uncertain;
static const char *native_result = "inconclusive", *native_cleanup = "not_created";
static u8 diagnostic_errors;
static u8 ca_exists, ca_prompt, ca_sent, ca_read_header;
static unsigned ca_read_bytes;
static u32 ca_read_activity;
static char pdp_ip1[48], pdp_ip2[48];
static char dns_domain[256], dns_ip[48], dns_ws_ipv4[16];
static const char *open_failure;
static u8 failed_open_step;
static const char *http_error, *http_close = "unconfirmed";
static const char *http_close_error;
static u32 http_close_error_at;
static u8 http_started, http_send_count, http_send_ok, http_complete, http_peer_closed;
static unsigned http_status, http_header_bytes, http_total, http_line_bytes;
static char http_status_prefix[13];
static u8 http_cr, http_colon;
static unsigned socket_write_length;
static u8 server_tone_done = 0;
#if CC_JOY_DEVICE_AUTH
enum { WS_QUEUE_BYTES = 4096, WS_EXCHANGE_TIMEOUT_MS = 45000, MIC_UPLOAD_TIMEOUT_MS = 120000 };
struct ws_transport {
    unsigned queued;
    u32 started;
    u8 sent_any;
#if CC_JOY_DUPLEX
    u8 standby_ready, mic_started;
#elif CC_JOY_LIVE_MIC
    u8 waiting_for_reply;
#endif
    u8 data[WS_QUEUE_BYTES];
};
static struct ws_transport *ws_tx;
#endif
static u8 rtcp_active, rtcp_ours, rtcp_https;
static u8 https_service_ready, https_test_sent;
#if defined(CC_SCENIC_TEST_ENABLE) && CC_SCENIC_TEST_ENABLE && CC_HTTPS_TEST_ENABLE == 4
static u8 scenic_resync, scenic_drain;
static u32 scenic_resync_at, scenic_rx_at;
/* Recover only before submission. A POST may already have taken effect once
 * queued, so never clear https_test_sent or automatically replay it. */
static int scenic_modem_ready(const char *reply)
{
    if (strcmp(reply,"+MATREADY") || (!https_service_ready && !scenic_resync) ||
        https_test_sent || cc_https_busy()) return 0;
    cc_https_unbind("modem_restarted_before_submit");
    https_service_ready=0;
    scenic_resync=scenic_drain=1;
    scenic_resync_at=scenic_rx_at=timer_get_ms();
    step=SYNC;waiting=attempts=got_payload=0;
    sim_state=reg_status=0;attach_state=0xff;
    memset(active_contexts,0,sizeof(active_contexts));
    active_lines=active_context_count=address_lines=config_lines=0;
    active_context_has_address=cid1_has_address=0;
    async_command_ok=async_result=tcp_disconnected=0;
    modem_clock_line[0]=0;modem_clock_tick=0;modem_utc_ms=0;
    registration_started=last_send=0;
    puts("[SCENIC] modem ready before position submission; retain UART1, drain then recheck SIM/PDP/time\n");
    return 1;
}
#endif
/* The shared owner copies even CA data into a stable aligned DMA buffer. */
static u8 https_dma[2048] __attribute__((aligned(4)));
static int https_owner_send(const unsigned char *data, unsigned size)
{
    if (!size || size > sizeof(https_dma)) return -1;
    if (uart_is_send_complete(UART_NUM_1) != 1) return 1;
    memcpy(https_dma, data, size);
    return uart_send_bytes(UART_NUM_1, https_dma, size) == size ? 0 : -1;
}

static unsigned rtcp_hex_left;
static u8 rtcp_high;
/* Allow a complete echoed inline hex command, including its AT prefix. */
static char line[32 + 2 * SOCKET_WRITE_MAX > 256 ? 32 + 2 * SOCKET_WRITE_MAX : 256];
static unsigned used;
static u8 drop_line;
static u8 pb4_intervals;

#if CC_JOY_LIVE_MIC
enum { DIALOG_OFF, DIALOG_IDLE, DIALOG_CAPTURE, DIALOG_NETWORK, DIALOG_PLAYBACK };
static u8 dialog_state;

static void begin_mic_network(void);

#if CC_JOY_DUPLEX
enum { RETRY_MIN_MS = 5000, RETRY_MAX_MS = 60000, WAKE_WAIT_MS = 30000 };
enum { BUFFERED_WAKE_MS = 10000 }; /* Leave headroom in the 512 x 20 ms Opus queue. */
static u32 retry_at, retry_delay, wake_at;
static u8 wake_pending, retry_on_wake_only, buffered_wake;

static void discard_buffered_wake(const char *reason)
{
    if (buffered_wake) {
        buffered_wake = wake_pending = 0;
        cc_duplex_mic_stop();
        printf("[JD-DUPLEX] COLD_MIC discarded reason=%s; say wake word again\n", reason);
    }
}
#else
static void dialog_ready(void)
{
    dialog_state = DIALOG_IDLE;
    puts("[JD-MIC] READY say wake word\n");
}
#endif

void chechong_dialog_wake(void)
{
#if CC_JOY_DUPLEX
    if (dialog_state == DIALOG_OFF || app_var.goto_poweroff_flag || wake_pending ||
        (ws_tx && ws_tx->mic_started)) {
        puts("[JD-MIC] wake ignored: busy\n");
        return;
    }
    wake_pending = 1;
    wake_at = timer_get_ms();
    int standby = ws_tx && ws_tx->standby_ready && !http_error && !http_peer_closed;
    printf("[JD-DUPLEX] WAKE path=%s\n", dialog_state == DIALOG_IDLE ? "retry" :
           standby ? "standby" : "connecting");
    if (dialog_state == DIALOG_IDLE) {
        /* An explicit wake can shorten background backoff. Keep the initial
         * drain interval for late modem replies from the old socket. */
        retry_on_wake_only = 0;
        retry_delay = RETRY_MIN_MS;
    }
    if (!standby) {
        if (cc_duplex_mic_start_buffered() == 0) {
            buffered_wake = 1;
            printf("[JD-DUPLEX] COLD_MIC listening wake_ms=%u limit_ms=%u\n",
                   timer_get_ms() - wake_at, BUFFERED_WAKE_MS);
        } else {
            puts("[JD-DUPLEX] COLD_MIC unavailable; wait for LISTENING before speaking\n");
        }
    }
#else
    if (dialog_state != DIALOG_IDLE || app_var.goto_poweroff_flag || cc_https_busy()) {
        puts("[JD-MIC] wake ignored: busy\n");
        return;
    }
    if (cc_voice_record() < 0) {
        puts("[JD-MIC] capture start failed\n");
        dialog_ready();
        return;
    }
    dialog_state = DIALOG_CAPTURE;
#endif
}

/* Check registration, time and trust before signing for the new connection. */
static void begin_mic_network(void)
{
    step = SYNC;
#if CC_JOY_DUPLEX
    if (reboot_before_retry) {
        step = MODEM_REBOOT;
    }
#endif
    waiting = attempts = got_payload = 0;
    sim_state = reg_status = 0;
    attach_state = 0xff;
    memset(active_contexts, 0, sizeof(active_contexts));
    active_lines = active_context_count = address_lines = config_lines = 0;
    active_context_has_address = cid1_has_address = 0;
    async_command_ok = async_result = tcp_disconnected = 0;
    dns_ws_ipv4[0] = 0;
    ca_exists = ca_prompt = ca_sent = ca_read_header = 0;
    ca_read_bytes = diagnostic_errors = tls_setting = 0;
    voice_phase = 0;
    modem_clock_line[0] = 0;
    modem_utc_ms = 0;
    open_failure = http_error = http_close_error = NULL;
    http_close = "unconfirmed";
    http_started = http_send_count = http_send_ok = http_complete = http_peer_closed = 0;
    rtcp_active = used = drop_line = rx_bytes = 0;
    native_id = -1;
    native_status = native_err = native_started = native_owned = native_request_ok = native_cleanup_uncertain = 0;
    native_result = "inconclusive";
    native_cleanup = "not_created";
    dialog_state = DIALOG_NETWORK;
#if CC_JOY_DUPLEX
    puts(buffered_wake ? "[JD-DUPLEX] PRECONNECT mic=buffering\n" : "[JD-DUPLEX] PRECONNECT mic=off\n");
#else
    printf("[JD-MIC] NETWORK source=live_mic packets=%u\n", cc_voice_packets());
#endif
}
#endif

int cc_dialog_audio_busy(void)
{
#if CC_JOY_LIVE_MIC
    if (dialog_state==DIALOG_CAPTURE || dialog_state==DIALOG_PLAYBACK) return 1;
#if CC_JOY_DUPLEX
    if (wake_pending || buffered_wake || (ws_tx && ws_tx->mic_started)) return 1;
    if (dialog_state==DIALOG_NETWORK)
        return !voice_phase || !ws_tx || !ws_tx->standby_ready;
#else
    if (dialog_state==DIALOG_NETWORK) return 1;
#endif
#elif CC_JOY_DEVICE_AUTH
    return ws_tx!=NULL; /* Includes the fixed-question wait before first PCM. */
#endif
    return 0;
}

void cc_dialog_key_toggle(void)
{
#if CC_SCENIC_DIALOG_ACTIVE
    if (app_var.goto_poweroff_flag) return;
    if (wake_pending || buffered_wake || (ws_tx && ws_tx->mic_started) || cc_duplex_mic_active()) {
        wake_pending = 0;
        buffered_wake = 0;
        cc_duplex_mic_stop();
        cc_ws_duplex_pause();
        cc_reply_interrupt();
        if (ws_tx) ws_tx->mic_started = 0;
        puts("[JD-DUPLEX] S4 stopped listening; keep WSS connected, GPS upload may run in standby\n");
    } else {
        cc_position_tone_yield();
        chechong_dialog_wake();
    }
#endif
}

#if CC_SCENIC_DIALOG_ACTIVE
enum { SCENIC_UPLOAD_COOLDOWN_MS = 1000U };
static u8 scenic_upload_attempted, scenic_upload_inflight;
static u32 scenic_upload_at;
static int scenic_dialog_idle(void)
{
    return !app_var.goto_poweroff_flag && dialog_state == DIALOG_NETWORK &&
           step == HTTPS_HEAD && voice_phase &&
           ws_tx && ws_tx->standby_ready && !ws_tx->mic_started && !wake_pending &&
           !buffered_wake && !http_error && !http_peer_closed &&
           !cc_dialog_audio_busy() && !chechong_opus_play_busy();
}
static void scenic_dialog_result(void)
{
    /* No long JSON/log handling on the live microphone/playback path. Also
     * consume an aborted result in reconnect standby before binding again. */
    if (cc_dialog_audio_busy() || chechong_opus_play_busy()) return;
    struct cc_https_result result;
    /* File downloads belong to the scenic audio queue. */
    if (cc_https_is_file_download() || cc_https_get_result(&result) != 1) return;
    if (cc_scenic_parse_result(&result) == 1)
        cc_position_tone_request(CC_POSITION_TONE_UPLOAD);
    cc_https_release();
    scenic_upload_inflight = 0;
    scenic_upload_attempted = 1;
    scenic_upload_at = timer_get_ms();
    printf("[HTTP][SCENIC] HTTP exchange finished; next upload cooldown_ms=%u\n",
           (unsigned)SCENIC_UPLOAD_COOLDOWN_MS);
}
static void scenic_dialog_upload(u32 now)
{
    /* Keep at most one exchange, including its not-yet-consumed result.
     * Busy time is not a backlog: sample fresh GPS/BLE only in standby. */
    if (scenic_upload_inflight || cc_https_busy() ||
        (scenic_upload_attempted && now - scenic_upload_at < SCENIC_UPLOAD_COOLDOWN_MS) ||
        !scenic_dialog_idle() || tone_get_status() || waiting || attempts ||
        rtcp_active || used || ws_tx->queued || uart_is_send_complete(UART_NUM_1) != 1) return;
    int queued = cc_scenic_test_queue(now);
    if (queued == 1) return; /* No fresh GPS/BLE yet; keep waiting. */
    /* Queue failures are paced too. A later attempt samples a NEW position;
     * the HTTP transport never replays an uncertain POST. Successful requests
     * start the cooldown only after their complete result is consumed. */
    scenic_upload_attempted = 1;
    scenic_upload_inflight = queued == 0;
    if (queued != 0) scenic_upload_at = timer_get_ms();
    printf("[HTTP][SCENIC] upload queued rc=%d cooldown_ms=%u\n",
           queued, (unsigned)SCENIC_UPLOAD_COOLDOWN_MS);
}
#endif

/* Use literal endpoint commands, which are also safe to put in logs. */
static const char *step_command(unsigned index)
{
#if CC_JOY_DUPLEX
    if (index == MODEM_REBOOT) {
        return "AT+MREBOOT=0";
    }
#endif
#if CC_JOY_DEVICE_AUTH
    if (!voice_phase) {
        if (index == TLS_OPEN) {
            return "AT+MIPOPEN=2,\"TCP\",\"api.joyinside.com\",443," OPEN_TCP_ARG ",0";
        }
        if (index == TLS_CLOSE) {
            return "AT+MIPCLOSE=2";
        }
    }
#endif
    return commands[index];
}

static void modem_irq(uart_dev port, enum uart_event_v1 event)
{
    if (event == UART_EVENT_RX_FIFO_OVF) {
        rx_overflow = 1;
    }
}

static void set_native_step(u8 next)
{
    step = next;
    waiting = attempts = got_payload = 0;
    if (next >= NATIVE_SSL && next <= NATIVE_DELETE) {
        snprintf(native_command, sizeof(native_command), native_formats[next - NATIVE_SSL], native_id);
    }
}

static void finish_probe(const char *reason)
{
#if CC_JOY_DUPLEX
    /* If the voice owner exits while socket 3 is live, a modem reboot must
     * release that socket before any later transaction can reuse its ID. */
    if (cc_https_busy()) reboot_before_retry = 1;
#endif
    cc_https_unbind(reason ? reason : "modem_session_finished");
    if (reason && native_owned && step < NATIVE_DELETE &&
        strcmp(reason, "modem_restarted") && strcmp(reason, "poweroff")) {
        printf("[HTTP][4G] Native HTTPS failure cmd=%s reason=%s\n", step_command(step), reason);
        if (waiting && strcmp(reason, "native_modem_error")) {
            // A late OK for this command might later look like the cleanup reply.
            native_cleanup_uncertain = 1;
        }
        used = drop_line = 0;
        set_native_step(step == NATIVE_REQUEST && attempts ? NATIVE_TERM : NATIVE_DELETE);
        return;
    }
#if CC_JOY_LIVE_MIC
    int stop_uart = app_var.goto_poweroff_flag;
#else
    int stop_uart = 1;
#endif
    if (stop_uart) {
        sys_timer_del(probe_timer);
        uart_deinit(UART_NUM_1);
#if CC_JOY_LIVE_MIC
    } else if (voice_phase && http_started) {
        sys_timer_modify(probe_timer, MODEM_POLL_MS);
#endif
    }
    unsigned saved = MIN(rx_bytes, sizeof(rx_prefix));
    printf("[4G] RX bytes=%u first=%u\n", (unsigned)rx_bytes, saved);
    for (unsigned offset = 0; offset < saved; offset += 16) {
        static const char hex[] = "0123456789ABCDEF";
        char row[3 * 16];
        unsigned count = MIN(16u, saved - offset);
        for (unsigned i = 0; i < count; i++) {
            u8 value = rx_prefix[offset + i];
            row[3 * i] = hex[value >> 4];
            row[3 * i + 1] = hex[value & 0x0f];
            row[3 * i + 2] = ' ';
        }
        row[3 * count - 1] = '\0';
        printf("[4G] RX hex %s\n", row);
    }
    if (reason && step != DONE) {
        if (open_failure && step != failed_open_step) {
            printf("[4G] FAIL cmd=%s reason=%s\n", step_command(failed_open_step), open_failure);
        }
        printf("[4G] FAIL cmd=%s reason=%s\n", step_command(step), reason);
    }
    if (http_started) {
#if CC_JOY_DEVICE_AUTH
        int passed = voice_phase && !reason && !http_error && http_complete && ws_tx && !ws_tx->queued;
        printf("[WSS] END outcome=%s close=%s reason=%s\n", passed ? "pass" : "fail",
               http_close, reason ? reason : http_error ? http_error : "none");
#if !CC_JOY_DUPLEX
        if (passed && cc_reply_play() < 0) {
            puts("[JD-ROUND] playback_start_failed\n");
        }
#endif
#else
        int passed = !reason && !http_error && http_complete && http_send_ok && http_send_count;
        if (http_error) {
            printf("[HTTP][4G] HTTPS HEAD failure=%s\n", http_error);
        }
        printf("[HTTP][4G] HTTPS HEAD END outcome=%s status=%u header_bytes=%u close=%s\n",
               passed ? "pass" : "fail", http_status, http_header_bytes, http_close);
#endif
    }
    if (native_started) {
        printf("[HTTP][4G] Native HTTPS END socket=559 result=%s status=%d err=%d cleanup=%s\n",
               native_result, native_status, native_err, native_cleanup);
    }
#if CC_JOY_DEVICE_AUTH
#if CC_JOY_DUPLEX
    discard_buffered_wake(app_var.goto_poweroff_flag ? "poweroff" : "connection_failed");
    cc_duplex_mic_stop();
    cc_reply_interrupt();
#else
    cc_reply_abort(); /* Drops unplayed packets. Playback owns a successful round. */
#endif
    /* The queue also lives between the two TLS connections. */
    cc_ws_free();
    cc_auth_free();
    if (ws_tx) {
        memset(ws_tx, 0, sizeof(*ws_tx));
        free(ws_tx);
        ws_tx = NULL;
    }
    memset(http_send_command, 0, sizeof(http_send_command));
    memset(modem_tx, 0, sizeof(modem_tx));
    if (!http_started) {
        printf("[WSS] END outcome=fail reason=%s\n", reason ? reason : "tls_socket_unavailable");
    }
#endif
#if CC_JOY_LIVE_MIC
#if !CC_JOY_DUPLEX
    cc_voice_release();
#endif
    if (app_var.goto_poweroff_flag) {
        dialog_state = DIALOG_OFF;
#if CC_JOY_DUPLEX
    } else {
        dialog_state = DIALOG_IDLE;
        retry_at = timer_get_ms();
        retry_delay = retry_delay ? MIN(retry_delay * 2, RETRY_MAX_MS) : RETRY_MIN_MS;
        if (http_error && !strcmp(http_error, "repeat_session")) {
            /* Another device owns this botId. Only a new local wake may reclaim it. */
            wake_pending = 0;
            retry_on_wake_only = 1;
            puts("[JD-DUPLEX] peer replaced session; waiting for wake\n");
        } else {
            printf("[JD-DUPLEX] PRECONNECT retry_ms=%u mic=off\n", retry_delay);
        }
#else
    } else if (chechong_opus_play_busy()) {
        dialog_state = DIALOG_PLAYBACK;
    } else {
        dialog_ready();
#endif
    }
#endif
}

// The UART has released PB4. Sample the pad at the end of each one-second hold.
static void pb4_scope_tick(void *priv)
{
    unsigned drive = pb4_intervals & 1;
    unsigned pad = !!(JL_PORTB->IN & BIT(4));
    unsigned out = !!(JL_PORTB->OUT & BIT(4));
    unsigned dir = !!(JL_PORTB->DIR & BIT(4));
    unsigned die = !!(JL_PORTB->DIE & BIT(4));
    unsigned omap = JL_OMAP->PB4_OUT & 3;
    unsigned p11 = !!(P11_PORT->PB_SEL & BIT(4));
    printf("[4G] PB4 drive=%u pad=%u out=%u dir=%u die=%u omap=%u p11=%u\n",
           drive, pad, out, dir, die, omap, p11);
    if (++pb4_intervals == 10) {
        gpio_set_direction(IO_PORTB_04, 1);
        gpio_set_die(IO_PORTB_04, 0);
        sys_timer_del(probe_timer);
        puts("[4G] PB4 END released\n");
        return;
    }
    gpio_set_output_value(IO_PORTB_04, !drive);
}

static void start_pb4_scope(void)
{
    probe_timer = sys_timer_add(NULL, pb4_scope_tick, 1000);
    if (!probe_timer) {
        puts("[4G] PB4 skipped: no timer\n");
        return;
    }
    pb4_intervals = 0;
    gpio_direction_output(IO_PORTB_04, 0);
    gpio_set_die(IO_PORTB_04, 1);
    puts("[4G] PB4 BEGIN low/high 1000ms x5\n");
}

static const char *skip_spaces(const char *p)
{
    while (*p == ' ') {
        p++;
    }
    return p;
}

static int read_bounded_field(const char **cursor, unsigned limit)
{
    const char *p = skip_spaces(*cursor);
    if (*p < '0' || *p > '9') {
        return -1;
    }
    unsigned value = 0;
    do {
        value = value * 10 + (*p++ - '0');
        if (value > limit) {
            return -1;
        }
    } while (*p >= '0' && *p <= '9');
    *cursor = skip_spaces(p);
    return value;
}

static int read_field(const char **cursor)
{
    return read_bounded_field(cursor, 255);
}

static void accept_numeric_reply(const char *p)
{
    int first = read_field(&p);
    if (first < 0) {
        return;
    }
    if (step == ATTACH_QUERY) {
        if (*p || first > 1) {
            return;
        }
        attach_state = (u8)first;
        printf("[4G] packet attached=%d\n", first);
        got_payload = 1;
        return;
    }
    if (*p != ',') {
        return;
    }
    p++;
    int second = read_field(&p);
    if (second < 0) {
        return;
    }
    if (step == SIGNAL_QUERY) {
        if (*p || (first > 31 && first != 99) || (second > 7 && second != 99)) {
            return;
        }
        printf("[4G] csq rssi=%d ber=%d\n", first, second);
    } else if (step == REG_QUERY) {
        if ((*p && *p != ',') || first > 5 || second > 10) {
            return;
        }
        reg_status = second;
        printf("[4G] cereg stat=%d\n", second);
    } else if (step == ACTIVE_QUERY && *p == '\0' && second <= 1) {
        if (++active_lines == 1) {
            memset(active_contexts, 0, sizeof(active_contexts));
            active_context_has_address = cid1_has_address = 0;
            active_context_count = 0;
        }
        active_contexts[first >> 3] |= (u8)(1u << (first & 7));
        printf("[4G] pdp active cid=%d state=%d\n", first, second);
        if (!second) {
            active_contexts[first >> 3] &= (u8)~(1u << (first & 7));
        } else {
            active_context_count++;
        }
    } else {
        return;
    }
    got_payload = 1;
}

static int read_address_field(const char **cursor, char *value, unsigned capacity)
{
    const char *p = skip_spaces(*cursor);
    unsigned used = 0;
    if (*p == '"') {
        p++;
        while (*p && *p != '"') {
            if (used + 1 < capacity) {
                value[used++] = *p;
            }
            p++;
        }
        if (*p != '"') {
            return 0;
        }
        p++;
    } else {
        while (*p && *p != ',') {
            if (used + 1 < capacity) {
                value[used++] = *p;
            }
            p++;
        }
        while (used && value[used - 1] == ' ') {
            used--;
        }
    }
    value[used] = '\0';
    *cursor = skip_spaces(p);
    return 1;
}

static int ipv4_address_is_assigned(const char *address)
{
    unsigned nonzero = 0;
    for (unsigned octet = 0; octet < 4; octet++) {
        unsigned value = 0, digits = 0;
        while (*address >= '0' && *address <= '9') {
            value = value * 10 + (*address++ - '0');
            if (++digits > 3 || value > 255) {
                return 0;
            }
        }
        if (!digits) {
            return 0;
        }
        nonzero |= value;
        if (octet != 3) {
            if (*address++ != '.') {
                return 0;
            }
        }
    }
    return !*address && nonzero;
}

static int ipv6_address_is_assigned(const char *address)
{
    unsigned groups = 0, compressed = 0, nonzero = 0;
    const char *p = address;
    if (!*p) {
        return 0;
    }
    if (*p == ':') {
        if (p[1] != ':') {
            return 0;
        }
        compressed = 1;
        p += 2;
    }
    while (*p) {
        unsigned digits = 0, value = 0;
        while ((*p >= '0' && *p <= '9') ||
               (*p >= 'a' && *p <= 'f') ||
               (*p >= 'A' && *p <= 'F')) {
            unsigned digit = *p <= '9' ? (unsigned)(*p - '0') :
                             (*p <= 'F' ? (unsigned)(*p - 'A' + 10) :
                                          (unsigned)(*p - 'a' + 10));
            value = (value << 4) | digit;
            p++;
            if (++digits > 4) {
                return 0;
            }
        }
        if (!digits || ++groups > 8) {
            return 0;
        }
        nonzero |= value;
        if (!*p) {
            break;
        }
        if (*p++ != ':') {
            return 0;
        }
        if (*p == ':') {
            if (compressed) {
                return 0;
            }
            compressed = 1;
            p++;
            if (!*p) {
                break;
            }
        } else if (!*p) {
            return 0;
        }
    }
    return (compressed ? groups < 8 : groups == 8) && nonzero;
}

static int address_is_assigned(const char *address)
{
    return ipv4_address_is_assigned(address) || ipv6_address_is_assigned(address);
}

static void accept_pdp_address(const char *p)
{
    int cid = read_field(&p);
    if (cid < 0 || cid > 255) {
        return;
    }
    pdp_ip1[0] = pdp_ip2[0] = '\0';
    if (*p == ',') {
        p++;
        if (!read_address_field(&p, pdp_ip1, sizeof(pdp_ip1))) {
            return;
        }
        if (*p == ',') {
            p++;
            if (!read_address_field(&p, pdp_ip2, sizeof(pdp_ip2))) {
                return;
            }
        }
    }
    if (*p) {
        return;
    }
    address_lines++;
    printf("[4G] pdp addr cid=%d ip1=%s ip2=%s\n", cid, pdp_ip1, pdp_ip2);
    if ((active_contexts[cid >> 3] & (1u << (cid & 7))) &&
        (address_is_assigned(pdp_ip1) || address_is_assigned(pdp_ip2))) {
        active_context_has_address = 1;
        if (cid == 1) {
            cid1_has_address = 1;
        }
    }
}

static int read_quoted_field(const char **cursor, char *value, unsigned capacity)
{
    const char *p = skip_spaces(*cursor);
    if (*p++ != '"') {
        return 0;
    }
    unsigned length = 0;
    while (*p && *p != '"') {
        if (length + 1 >= capacity) {
            return 0;
        }
        value[length++] = *p++;
    }
    if (*p != '"') {
        return 0;
    }
    value[length] = '\0';
    *cursor = skip_spaces(p + 1);
    return 1;
}

// Data and certificate lengths can exceed the 0..255 range used by numeric AT fields.
static int data_length(const char *p, int limit)
{
    int value = read_bounded_field(&p, limit);
    return *p ? -1 : value;
}

static const char *accept_certificate_entry(void)
{
    const char *p = line;
    char name[65];
    if (strncmp(p, "+MSSLLIST:", 10)) {
        return "ca_list_unexpected";
    }
    p += 10;
    if (!read_quoted_field(&p, name, sizeof(name)) || !*name || *p++ != ',') {
        return "ca_list_invalid";
    }
    int length = data_length(p, 8192);
    if (length < 0) {
        return "ca_list_invalid";
    }
    // Do not create an entry if a filename could alias ours on a case-insensitive FS.
    unsigned i;
    for (i = 0; name[i]; i++) {
        if (name[i] == '/' || name[i] == '\\' || name[i] == ':') {
            return "ca_list_invalid";
        }
        if (name[i] >= 'A' && name[i] <= 'Z') {
            name[i] += 'a' - 'A';
        }
    }
    if (name[i - 1] == ' ' || name[i - 1] == '.') {
        return "ca_list_invalid";
    }
    if (!strcmp(name, ROOT_CA_NAME)) {
        if (ca_exists || length != sizeof(root_ca_pem) - 1) {
            return "ca_list_conflict";
        }
        ca_exists = 1;
    }
    return NULL;
}

static int is_socket_open(void)
{
    return step == TCP_OPEN || step == TLS_OPEN;
}

static int is_socket_close(void)
{
    return step == TCP_CLOSE || step == TLS_CLOSE;
}

static int is_async_query(void)
{
    return step == DNS_QUERY || step == DNS_WS_QUERY || is_socket_open() || is_socket_close();
}

static int current_socket_id(void)
{
    return step >= TLS_OPEN ? tls_socket() : 0;
}

static int is_socket_setting(const char *key)
{
    return !strcmp(key, "ssl") || !strcmp(key, "encoding") || !strcmp(key, "autofree");
}

static void prepare_tls_config_command(void)
{
    const char *key = tls_settings[tls_setting].key;
    int per_socket = is_socket_setting(key);
    const char *name = per_socket ? "MIPCFG" : "MSSLCFG";
    snprintf(tls_config_command, sizeof(tls_config_command), "AT+%s=\"%s\",%d%s%s",
             name, key, per_socket ? tls_socket() : 1, step == TLS_SET ? "," : "",
             step == TLS_SET ? tls_settings[tls_setting].value : "");
}

#if CC_JOY_DEVICE_AUTH
/* Switch endpoints only after the entire POST was acknowledged, the token
 * validated and the first socket released. Socket 1 has its own MIPCFG. */
static int start_voice_phase(void)
{
    if (voice_phase || !http_complete || http_error || !ws_tx || ws_tx->queued ||
        !cc_auth_token()) {
        return 0;
    }
    voice_phase = 1;
    step = TLS_SET;
    tls_setting = 0;
    prepare_tls_config_command();
    ws_tx->sent_any = 0;
    http_started = http_complete = http_send_ok = http_send_count = http_peer_closed = 0;
    http_close_error = NULL;
    http_close = "unconfirmed";
    waiting = attempts = async_command_ok = async_result = tcp_disconnected = got_payload = 0;
    used = drop_line = rtcp_active = 0;
    return 1;
}
#endif

static int tls_config_matches(const char *p)
{
    const char *key = tls_settings[tls_setting].key;
    char field[65];
    if (!read_quoted_field(&p, field, sizeof(field)) || strcmp(field, key) || *p++ != ',' ||
        read_field(&p) != (is_socket_setting(key) ? tls_socket() : 1) || *p++ != ',') {
        return 0;
    }
    if (!strcmp(key, "cert")) {
        if (!read_quoted_field(&p, field, sizeof(field)) || strcmp(field, ROOT_CA_NAME)) {
            return 0;
        }
        // A server-only context has no client certificate or private key.
        for (unsigned i = 0; i < 2; i++) {
            if (*p++ != ',' || !read_quoted_field(&p, field, sizeof(field)) ||
                (*field && strcmp(field, "NULL"))) {
                return 0;
            }
        }
    } else if (!strcmp(key, "ssl") || !strcmp(key, "encoding")) {
        if (read_field(&p) != 1 || *p++ != ',' || read_field(&p) != 1) {
            return 0;
        }
    } else if (read_field(&p) != data_length(tls_settings[tls_setting].value, 255)) {
        return 0;
    }
    return !*p;
}

static void close_after_open_failure(const char *reason);

static void prepare_socket_send(const u8 *data, unsigned bytes)
{
    static const char hex[] = "0123456789ABCDEF";
    unsigned n = snprintf(http_send_command, sizeof(http_send_command), "AT+MIPSEND=%d,%u,\"", tls_socket(), bytes);
    for (unsigned i = 0; i < bytes; i++) {
        u8 c = data[i];
        http_send_command[n++] = hex[c >> 4];
        http_send_command[n++] = hex[c & 15];
    }
    strcpy(http_send_command + n, "\"");
    socket_write_length = bytes;
}

#if CC_JOY_DEVICE_AUTH
/* The protocol can queue the next frame while the last MIPSEND is awaiting OK. */
static int queue_ws_write(const unsigned char *data, unsigned len)
{
    if (!ws_tx || !len || len > sizeof(ws_tx->data) - ws_tx->queued) {
        return -1;
    }
    memcpy(ws_tx->data + ws_tx->queued, data, len);
    ws_tx->queued += len;
    return 0;
}
#endif

static const char *complete_async_result(void)
{
    if (!async_command_ok || !async_result) {
        return NULL;
    }
    if (async_result == DNS_NO_IPV4) {
        puts("[4G] PASS DNS ws.joyinside.com\n");
        return "dns_no_ipv4";
    }
    if (async_result == ASYNC_CONFLICT) {
        close_after_open_failure("tls_open_conflicting_results");
        return NULL;
    }
    if (async_result == ASYNC_FAILURE) {
#if CC_JOY_DUPLEX
        if (step == TLS_OPEN && tls_open_code == 552) { /* Instance already in use. */
            close_after_open_failure("tls_socket_in_use");
            return NULL;
        }
#endif
        if (!CC_JOY_DUPLEX && step == TLS_OPEN && tls_socket() == 1 && tls_open_code == 559) {
            puts("[HTTP][4G] Native HTTPS BEGIN socket=559 host=ws.joyinside.com context=1\n");
            native_started = 1;
            set_native_step(TLS_559_STATE);
            async_command_ok = async_result = tcp_disconnected = 0;
            return NULL;
        }
        if (step == DNS_QUERY || step == DNS_WS_QUERY) {
            return "dns_no_address";
        }
        if (current_socket_id()) {
            return is_socket_open() ? "tls_open_failed" : "tls_close_failed";
        }
        return step == TCP_OPEN ? "tcp_open_failed" : "tcp_close_failed";
    }
    if (is_socket_open() && tcp_disconnected) {
        close_after_open_failure(current_socket_id() ? "tls_disconnected" : "tcp_disconnected");
        return NULL;
    }
    if (step == DNS_QUERY) {
        puts("[4G] PASS DNS joyinside.com\n");
    } else if (step == DNS_WS_QUERY) {
        puts("[4G] PASS DNS ws.joyinside.com\n");
        snprintf(tcp_open_command, sizeof(tcp_open_command),
                 "AT+MIPOPEN=0,\"TCP\",\"%s\",443,60,0", dns_ws_ipv4);
    } else if (step == TCP_OPEN) {
        puts("[4G] PASS TCP ws.joyinside.com:443 id=0\n");
    } else if (step == TLS_OPEN) {
        printf("[4G] PASS TLS handshake %s:443 id=%d\n",
               tls_socket() == 2 ? "api.joyinside.com" : "ws.joyinside.com", tls_socket());
        http_started = 1;
#if CC_JOY_DEVICE_AUTH
        if (!ws_tx) {
            ws_tx = zalloc(sizeof(*ws_tx));
        }
        if (!ws_tx) {
            http_error = "out_of_memory";
        } else {
            ws_tx->started = timer_get_ms();
            if (voice_phase) {
                puts("[WSS] BEGIN host=ws.joyinside.com socket=1\n");
#if CC_JOY_LIVE_MIC
                /* A hex MIPSEND command for one 20 ms packet occupies most
                 * of that interval at 115200. Read its acknowledgements
                 * promptly while keeping the WS audio pacer in control. */
                sys_timer_modify(probe_timer, VOICE_SOCKET_POLL_MS);
#if CC_JOY_DUPLEX
                int result = cc_ws_start_duplex(CC_JOY_BOT_ID, cc_auth_token(), queue_ws_write);
#else
                int result = cc_ws_start_mic(CC_JOY_BOT_ID, cc_auth_token(), queue_ws_write);
#endif
#else
                int result = cc_ws_start(CC_JOY_BOT_ID, cc_auth_token(), queue_ws_write);
#endif
                if (result < 0) {
                    http_error = cc_ws_error();
                }
                cc_auth_free();
            } else {
                char stamp[14];
                unsigned long long ms = modem_utc_ms + (u32)(timer_get_ms() - modem_clock_tick);
                stamp[13] = 0;
                for (int i = 12; i >= 0; --i) {
                    stamp[i] = '0' + ms % 10;
                    ms /= 10;
                }
                puts("[JD-AUTH] BEGIN host=api.joyinside.com socket=2\n");
                if (cc_auth_start(CC_JOY_ACCESS_KEY_ID, CC_JOY_ACCESS_KEY_SECRET, CC_JOY_BOT_ID,
                                  stamp, queue_ws_write) < 0) {
                    http_error = cc_auth_error();
                }
            }
        }
#else
        puts("[HTTP][4G] HTTPS HEAD BEGIN ws.joyinside.com:443 path=/ id=1\n");
        prepare_socket_send((const u8 *)http_request, sizeof(http_request) - 1);
#endif
    }
    if (is_socket_close() && open_failure) {
        printf("[4G] %s cleanup closed id=%d\n",
               current_socket_id() ? "TLS" : "TCP", current_socket_id());
        step = failed_open_step;
        return open_failure;
    }
    if (step == TCP_CLOSE) {
        puts("[4G] PASS TCP close id=0\n");
        puts("[4G] TLS diagnostic BEGIN read-only\n");
    } else if (step == TLS_CLOSE) {
        printf("[4G] PASS TLS close id=%d\n", tls_socket());
        http_close = "closed";
        step = DONE;
        return NULL;
    }
    step++;
    attempts = async_command_ok = async_result = tcp_disconnected = 0;
    return NULL;
}

static const char *accept_dns_result(const char *p)
{
    const char *domain = step == DNS_QUERY ? "joyinside.com" : "ws.joyinside.com";
    if (*p == '"') {
        if (!read_quoted_field(&p, dns_domain, sizeof(dns_domain))) {
            return "dns_invalid_result";
        }
        if (strcmp(dns_domain, domain)) {
            return NULL;
        }
    } else {
        // The manual also shows an unquoted domain when DNS fails.
        if (strcmp(p, domain)) {
            return NULL;
        }
        strcpy(dns_domain, domain);
        p += strlen(p);
    }
    unsigned addresses = 0;
    int assigned = 0;
    if (step == DNS_WS_QUERY) {
        dns_ws_ipv4[0] = '\0';
    }
    while (*p == ',') {
        p++;
        if (++addresses > 4 || !read_quoted_field(&p, dns_ip, sizeof(dns_ip))) {
            return "dns_invalid_result";
        }
        printf("[4G] dns address%u=%s\n", addresses, dns_ip);
        assigned |= address_is_assigned(dns_ip);
        if (step == DNS_WS_QUERY && !dns_ws_ipv4[0] && ipv4_address_is_assigned(dns_ip)) {
            strcpy(dns_ws_ipv4, dns_ip);
        }
    }
    if (*p) {
        return "dns_invalid_result";
    }
    printf("[4G] dns domain=%s addresses=%u\n", dns_domain, addresses);
    async_result = assigned ? ASYNC_SUCCESS : ASYNC_FAILURE;
    if (step == DNS_WS_QUERY && assigned && !dns_ws_ipv4[0]) {
        async_result = DNS_NO_IPV4;
    }
    return complete_async_result();
}

static const char *accept_tcp_result(const char *p)
{
    int id = read_field(&p);
    if (id < 0) {
        return "tcp_invalid_result";
    }
    if (id != current_socket_id()) {
        return NULL;
    }
    u8 status = ASYNC_SUCCESS;
    const char *result = "0";
    if (*p == ',') {
        p = skip_spaces(p + 1);
        result = p;
        if (*p < '0' || *p > '9') {
            return "tcp_invalid_result";
        }
        // Preserve the full modem code for logging; read_field only accepts 0..255.
        while (*p == '0') {
            p++;
        }
        const char *digits = p;
        while (*p >= '0' && *p <= '9') {
            p++;
        }
        if (p != digits) {
            status = ASYNC_FAILURE;
        }
        p = skip_spaces(p);
    } else if (is_socket_open()) {
        return "tcp_invalid_result";
    }
    if (*p) {
        return "tcp_invalid_result";
    }
    printf("[4G] %s %s id=%d result=%s\n", id ? "tls" : "tcp",
           is_socket_open() ? "open" : "close", id, result);
    if (step == TLS_OPEN) {
        int code = data_length(result, 65535);
        if (code < 0) {
            return "tcp_invalid_result";
        }
        if (async_result && (async_result == ASYNC_CONFLICT || tls_open_code != code)) {
            status = ASYNC_CONFLICT;
        }
        tls_open_code = code;
    }
    async_result = status;
    return complete_async_result();
}

// Keep the first handshake milestone and wait for a terminal OK for each
// query. Reissue the same read-only query while SIM or LTE is starting up.
static const char *complete_command(void)
{
#if CC_JOY_DUPLEX
    if (step == ECHO_OFF && baud_info_done) {
        step = MODEL;
        attempts = waiting = got_payload = 0;
        return NULL;
    }
    if (step == IPR_CURRENT || step == IPR_RANGE) {
        if (step == IPR_RANGE) {
            baud_info_done = 1;
        }
        step++;
        attempts = waiting = got_payload = 0;
        return NULL;
    }
#endif
    if (step == CA_WRITE || step == CA_READ) {
        if (step == CA_WRITE && !ca_sent) {
            return "ca_missing_prompt";
        }
        if (step == CA_READ && (!ca_read_header || ca_read_bytes != sizeof(root_ca_pem) - 1)) {
            return "ca_read_incomplete";
        }
        if (step == CA_READ) {
            puts("[4G] PASS CA readback " ROOT_CA_NAME "\n");
        }
        waiting = attempts = 0;
        step++;
        if (step == TLS_SET) {
            prepare_tls_config_command();
        }
        return NULL;
    }
    if (step == TLS_SET || step == TLS_VERIFY) {
        if (step == TLS_VERIFY && !got_payload) {
            return "tls_config_missing";
        }
        printf("[4G] RX OK cmd=%s\n", step_command(step));
        waiting = attempts = got_payload = 0;
        if (++tls_setting == sizeof(tls_settings) / sizeof(tls_settings[0])) {
            tls_setting = 0;
            step++;
        }
        if (step == TLS_OPEN) {
            printf("[4G] TLS config verified context=1 socket=%d\n", tls_socket());
        } else {
            prepare_tls_config_command();
        }
        return NULL;
    }
    if (step >= CLOCK_QUERY && step <= SSL_CERT_LIST) {
#if CC_JOY_DEVICE_AUTH || CC_HTTPS_TEST_ENABLE
        if ((step == CLOCK_QUERY && !modem_clock_line[0]) || (step == TIMEZONE_QUERY && !modem_utc_ms)) {
            return "network_clock_missing";
        }
#endif
        printf("[4G] diagnostic cmd=%s result=OK\n", step_command(step));
        waiting = attempts = 0;
        if (step == SSL_CERT_LIST) {
            printf("[4G] TLS diagnostic END errors=%u\n", (unsigned)diagnostic_errors);
            printf("[4G] CA store %s name=%s\n", ca_exists ? "existing" : "new", ROOT_CA_NAME);
            snprintf(ca_write_command, sizeof(ca_write_command),
                     "AT+MSSLCERTWR=\"" ROOT_CA_NAME "\",0,%u", (unsigned)sizeof(root_ca_pem) - 1);
            step = ca_exists ? CA_READ : CA_WRITE;
            return NULL;
        }
#if CC_HTTPS_TEST_ENABLE
        if (step == TIMEZONE_QUERY) {
            https_service_ready = 1;
#if defined(CC_SCENIC_TEST_ENABLE) && CC_SCENIC_TEST_ENABLE && CC_HTTPS_TEST_ENABLE == 4
            if (scenic_resync) puts("[SCENIC] modem recovery complete; resume waiting for real GPS/BLE\n");
            scenic_resync=scenic_drain=0;
#endif
            step = SYNC;
#if defined(CC_SCENIC_TEST_ENABLE) && CC_SCENIC_TEST_ENABLE && CC_HTTPS_TEST_ENABLE == 4
            puts("[SCENIC] service ready; wait for REAL GPS and BLE; sample device ID; one request per boot\n");
#else
            puts("[HTTP][HTTPS] service ready; one empty JSON probe, no GPS/BLE/device data\n");
#endif
            return NULL;
        }
#endif
#if CC_JOY_DUPLEX
        if (step == TIMEZONE_QUERY) {
            step = SSL_CERT_LIST;
            return NULL;
        }
#endif
        step++;
        return NULL;
    }
    if (is_async_query()) {
        printf("[4G] RX OK cmd=%s\n", step_command(step));
#if CC_JOY_DUPLEX
        if (step == TLS_OPEN) {
            rx_at_open_ack = rx_bytes;
            open_wait_reported = 0;
        }
#endif
        waiting = 0;
        async_command_ok = 1;
        return complete_async_result();
    }
    if (step != SYNC && !got_payload &&
#if CC_JOY_DUPLEX
        step != ECHO_OFF &&
#endif
        step != CONTEXT_QUERY && step != ACTIVE_QUERY && step != ADDRESS_QUERY) {
        return step <= REVISION ? "missing_identity" : "missing_query_result";
    }
    printf("[4G] RX OK cmd=%s\n", step_command(step));
    waiting = got_payload = 0;
    if (step == SIM_QUERY && sim_state != SIM_READY) {
        if (sim_state == SIM_UNAVAILABLE) {
            return "sim_not_ready";
        }
        return attempts < SIM_TRIES ? NULL : "sim_start_timeout";
    }
    if (step == REG_QUERY && reg_status != 1 && reg_status != 5) {
        if (reg_status == 3) {
            return "registration_denied";
        }
        return last_send - registration_started < REG_WAIT_MS ? NULL : "registration_timeout";
    }
    if (step == CONTEXT_QUERY) {
        printf("[4G] pdp config lines=%u\n", (unsigned)config_lines);
    } else if (step == ACTIVE_QUERY) {
        printf("[4G] pdp active lines=%u\n", (unsigned)active_lines);
    } else if (step == ADDRESS_QUERY) {
        printf("[4G] pdp address lines=%u\n", (unsigned)address_lines);
        if (attach_state != 1) {
            return "packet_not_attached";
        }
        if (!active_context_count) {
            return "no_active_pdp";
        }
        if (!active_context_has_address) {
            return "no_active_pdp_ip";
        }
        puts("[4G] PASS packet data context IP\n");
        if (!cid1_has_address) {
            return "cid1_no_active_ip";
        }
#if CC_JOY_DUPLEX || CC_HTTPS_TEST_ENABLE
        cc_https_bind(https_owner_send);
#endif
#if CC_JOY_DUPLEX || CC_HTTPS_TEST_ENABLE
        /* MIPOPEN resolves the signed API and voice hostnames itself. */
        step = CLOCK_QUERY;
        attempts = 0;
        return NULL;
#endif
    }
    if (step == REVISION) {
#if CC_JOY_DUPLEX
        printf("[4G] UART1 verified baud=%u 8N1\n", modem_baud);
#endif
        puts("[4G] PASS AT model revision\n");
    }
    step++;
    attempts = 0;
    return NULL;
}

// SIM startup may return a plain ERROR in the modem's default error mode.
// With extended errors, retry busy/not-ready only. Preserve the raw error.
static int sim_start_error(const char *reply)
{
    if (!strcmp(reply, "ERROR")) {
        return 1;
    }
    if (strncmp(reply, "+CME ERROR:", 11)) {
        return 0;
    }
    const char *value = skip_spaces(reply + 11);
    return !strcmp(value, "14") || !strcmp(value, "SIM busy") ||
           !strcmp(value, "SIM not ready");
}

static void close_after_open_failure(const char *reason)
{
    open_failure = reason;
    failed_open_step = step;
#if CC_JOY_DUPLEX
    /* Open URCs carry only an instance number. A new modem boot separates a
     * late result for this socket from a later attempt to use the same ID. */
    if (step == TLS_OPEN) {
        reboot_before_retry = 1;
    }
#endif
    printf("[4G] %s open uncertain reason=%s, attempting close id=%d\n",
           current_socket_id() ? "TLS" : "TCP", reason, current_socket_id());
    step = step == TCP_OPEN ? TCP_CLOSE : TLS_CLOSE;
    waiting = attempts = async_command_ok = async_result = 0;
}

static void fail_http(const char *reason)
{
    if (!http_error) {
        http_error = reason;
#if CC_JOY_LIVE_MIC
#if CC_JOY_DUPLEX
        discard_buffered_wake(reason);
#endif
        if (voice_phase) {
#if CC_JOY_DUPLEX
            cc_duplex_mic_stop();
            cc_reply_interrupt();
#else
            cc_reply_abort();
#endif
        }
#endif
    }
}

// Consume HTTP bytes independent of UART chunks and modem receive records. Keep only
// the status prefix. Count through the empty CRLF line, including any interim heads.
static void accept_http_byte(u8 c)
{
    if (http_error || http_complete) {
        return;
    }
    if (++http_total > HTTP_HEADER_LIMIT) {
        fail_http("http_header_too_large");
        return;
    }
    http_header_bytes++;
    if (http_cr) {
        http_cr = 0;
        if (c != '\n') {
            fail_http("http_line_ending");
        } else if (!http_status) {
            const char *s = http_status_prefix;
            if (http_line_bytes < 13 || memcmp(s, "HTTP/1.", 7) ||
                (s[7] != '0' && s[7] != '1') || s[8] != ' ' ||
                s[9] < '1' || s[9] > '5' || s[10] < '0' || s[10] > '9' ||
                s[11] < '0' || s[11] > '9' || s[12] != ' ') {
                fail_http("http_invalid_status");
            } else {
                http_status = (s[9] - '0') * 100 + (s[10] - '0') * 10 + s[11] - '0';
            }
        } else if (!http_line_bytes) {
            if (http_status >= 200) {
                http_complete = 1;
            } else if (http_status == 101) {
                fail_http("http_unexpected_upgrade");
            } else {
                http_status = http_header_bytes = 0;
            }
        } else if (!http_colon) {
            fail_http("http_invalid_field");
        }
        http_line_bytes = http_colon = 0;
    } else if (c == '\r') {
        http_cr = 1;
    } else if ((c < 32 && c != '\t') || c == 127) {
        fail_http("http_invalid_character");
    } else {
        if (!http_status && http_line_bytes < sizeof(http_status_prefix)) {
            http_status_prefix[http_line_bytes] = c;
        } else if (http_status && !http_colon) {
            if (c == ':' && http_line_bytes) {
                http_colon = 1;
            } else if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                         (c >= '0' && c <= '9') || strchr("!#$%&'*+-.^_`|~", c))) {
                fail_http("http_invalid_field");
            }
        }
        http_line_bytes++;
    }
}

// Once the third comma of an rtcp URC arrives, its data can exceed line[].
// Consume exactly 2*n hex digits followed by a line ending before accepting it.
static int begin_rtcp(void)
{
    line[used] = 0;
    if (strncmp(line, "+MIPURC:", 8)) {
        return 0;
    }
    const char *p = skip_spaces(line + 8);
    if (strncmp(p, "\"rtcp\",", 7)) {
        return 0;
    }
    p += 7;
    int id = read_field(&p);
    if (id < 0 || *p++ != ',') {
        return 0;
    }
    int length = data_length(p, 65535);
    rtcp_active = 1;
    rtcp_https = cc_https_receive_begin(id, length);
    rtcp_ours = !rtcp_https && id == tls_socket() && step == HTTPS_HEAD;
    rtcp_hex_left = length < 0 ? 0 : 2 * (unsigned)length;
#if CC_JOY_DEVICE_AUTH
    int sent = ws_tx && ws_tx->sent_any;
#else
    int sent = attempts;
#endif
    if (rtcp_ours && (!sent || length < 0)) {
        fail_http("http_receive_record");
    }
    used = 0;
    return 1;
}

static int expect_socket_urc(void)
{
    if (cc_https_owns_socket(3)) return 1;
#if CC_JOY_DEVICE_AUTH
    /* An rtcp record may arrive after socket 2 closes, even while configuring
     * socket 1. Consume its hex without leaking its contents into AT logs. */
    return http_started || voice_phase;
#else
    return http_started;
#endif
}

static void accept_rtcp_digit(u8 c)
{
    if (rtcp_https) {
        cc_https_receive_hex(c);
        if (c == '\r' || c == '\n') rtcp_active = rtcp_https = 0;
        return;
    }
    if (c == '\r' || c == '\n') {
        if (rtcp_ours && rtcp_hex_left) {
            fail_http("http_receive_length");
        }
        rtcp_active = 0;
        return;
    }
    if (!rtcp_ours || http_error) {
        return;
    }
    if (!rtcp_hex_left) {
        fail_http("http_receive_length");
        return;
    }
    unsigned digit;
    if (c >= '0' && c <= '9') {
        digit = c - '0';
    } else if (c >= 'a' && c <= 'f') {
        digit = c - 'a' + 10;
    } else if (c >= 'A' && c <= 'F') {
        digit = c - 'A' + 10;
    } else {
        fail_http("http_receive_hex");
        return;
    }
    if (--rtcp_hex_left & 1) {
        rtcp_high = digit << 4;
    } else {
        u8 byte = rtcp_high | digit;
#if CC_JOY_DEVICE_AUTH
        int rc = voice_phase ? cc_ws_feed(&byte, 1) : cc_auth_feed(&byte, 1);
        if (rc < 0) {
            fail_http(voice_phase ? cc_ws_error() : cc_auth_error());
        } else if (rc == 1) {
            http_complete = 1;
        }
#else
        accept_http_byte(byte);
#endif
    }
}

static void accept_http_control(void)
{
    if (!strcmp(line, "OK") && attempts) {
        http_send_ok = 1;
    } else if (!strncmp(line, "+MIPSEND:", 9) && attempts) {
        const char *p = line + 9;
        int id = read_field(&p);
        if (id < 0 || (id == tls_socket() && (*p++ != ',' || data_length(p, 8192) != (int)socket_write_length))) {
            fail_http("http_send_length");
        } else if (id == tls_socket()) {
            http_send_count = 1;
        }
    } else if (!strcmp(line, "ERROR") || !strncmp(line, "+CME ERROR", 10)) {
        fail_http("http_send_error");
    } else if (!strncmp(line, "+MIPURC:", 8)) {
        const char *p = skip_spaces(line + 8);
        if (!strncmp(p, "\"drop\",", 7) || !strncmp(p, "\"rtcp\",", 7)) {
            p += 7;
            int id = read_field(&p);
            if (id == tls_socket() || id < 0) {
                // A well-framed rtcp record was consumed by the streaming parser.
                fail_http("http_receive_record");
            }
        }
    }
}

// Cached mode reports the final HEAD response as metadata without sending header text to UART.
static const char *accept_native_event(const char *p)
{
    char kind[12];
    if (!read_quoted_field(&p, kind, sizeof(kind)) || *p++ != ',') {
        return "native_invalid_event";
    }
    int id = read_field(&p);
    if (id < 0 || id > 3) {
        return "native_invalid_event";
    }
    if (id != native_id) {
        return NULL;
    }
    if (*p++ != ',') {
        return "native_invalid_event";
    }
    if (!strcmp(kind, "err")) {
        int err = data_length(p, 255);
        if (err < 1 || native_status || (native_err && native_err != err)) {
            return "native_invalid_event";
        }
        native_err = err;
    } else if (!strcmp(kind, "recv")) {
        int status = read_bounded_field(&p, 599);
        if (status < 200 || *p++ != ',') {
            return "native_invalid_response";
        }
        int bytes = read_bounded_field(&p, 8192);
        if (bytes <= 0 || *p++ != ',' || data_length(p, 8192) != 0 ||
            native_err || (native_status && native_status != status)) {
            return "native_invalid_response";
        }
        native_status = status;
        printf("[HTTP][4G] Native HTTPS received status=%d header_bytes=%d\n", status, bytes);
    } else {
        return "native_unexpected_event";
    }
    return NULL;
}

static const char *accept_native_line(void)
{
    if (step == NATIVE_DELETE && native_request_ok && (native_status || native_err) &&
        !strncmp(line, "+MHTTPURC:", 10)) {
        // A second, contradictory completion can follow the first in a later RX chunk.
        const char *err = accept_native_event(line + 10);
        if (err) {
            native_result = "inconclusive";
            printf("[HTTP][4G] Native HTTPS conflicting completion reason=%s\n", err);
        }
        return NULL;  // Still drain the DELETE command's own reply.
    }
    if (!attempts) {
        return NULL;
    }
    if (step == NATIVE_REQUEST && !strncmp(line, "+MHTTPURC:", 10)) {
        return accept_native_event(line + 10);
    }
    if (!strcmp(line, "ERROR") || !strncmp(line, "+CME ERROR", 10)) {
        printf("[HTTP][4G] Native HTTPS RX %s\n", line);
        if (step == NATIVE_CREATE && native_id < 0) {
            native_cleanup = "not_created";
        }
        return "native_modem_error";
    }
    if (step == NATIVE_CREATE && !strncmp(line, "+MHTTPCREATE:", 13)) {
        int id = data_length(line + 13, 3);
        if (id < 0 || (got_payload && native_id != id)) {
            return "native_create_invalid";
        }
        native_id = id;
        got_payload = 1;
    } else if (step == NATIVE_VERIFY && !strncmp(line, "+MHTTPCFG:", 10)) {
        const char *p = line + 10;
        char key[8];
        if (!read_quoted_field(&p, key, sizeof(key)) || *p++ != ',' ||
            strcmp(key, "ssl") || read_field(&p) != native_id || *p++ != ',' ||
            read_field(&p) != 1 || *p++ != ',' || data_length(p, 5) != 1) {
            return "native_ssl_mismatch";
        }
        got_payload = 1;
    } else if (!strcmp(line, "OK")) {
        waiting = 0;
        if ((step == NATIVE_CREATE || step == NATIVE_VERIFY) && !got_payload) {
            return "native_missing_result";
        }
        if (step == NATIVE_REQUEST) {
            native_request_ok = 1;
            return NULL;
        }
        if (step == NATIVE_CREATE) {
            native_owned = 1;
        } else if (step == NATIVE_VERIFY) {
            printf("[HTTP][4G] Native HTTPS TLS verified client=%d context=1\n", native_id);
        } else if (step == NATIVE_DELETE) {
            native_owned = 0;
            if (!native_cleanup_uncertain) {
                native_cleanup = "deleted";
            }
        }
        set_native_step(step + 1);
    }
    return NULL;
}

static const char *accept_line(void)
{
#if defined(CC_SCENIC_TEST_ENABLE) && CC_SCENIC_TEST_ENABLE && CC_HTTPS_TEST_ENABLE == 4
    if (scenic_modem_ready(line)) return NULL;
    if (scenic_drain) return NULL; /* Discard old boot/AT replies before resync. */
#endif
    if (!strcmp(line, "+MATREADY") && cc_https_busy()) cc_https_unbind("modem_restarted");
    if (cc_https_line(line)) return NULL;
    if (https_service_ready) {
        if (!strcmp(line, "+MATREADY")) {
            cc_https_unbind("modem_restarted");
            return "modem_restarted";
        }
        return NULL;
    }
#if CC_JOY_DUPLEX
    if (step == MODEM_REBOOT) {
        if (attempts && !strcmp(line, "+MATREADY")) {
            puts("[4G] modem ready after recovery; resync UART1\n");
            reboot_before_retry = baud_info_done = 0;
            step = SYNC;
            waiting = attempts = got_payload = 0;
        }
        return NULL;
    }
#endif
    if (!strcmp(line, step_command(step))) {
        return NULL;
    }
    if (step >= TLS_SET && !strcmp(line, "+MATREADY")) {
        return "modem_restarted";
    }
    if (step >= NATIVE_CREATE) {
        return accept_native_line();
    }
    if ((is_socket_open() || is_socket_close() || step == HTTPS_HEAD) &&
        !strncmp(line, "+MIPURC:", 8)) {
        const char *p = skip_spaces(line + 8);
        if (!strncmp(p, "\"disconn\",", 10)) {
            p += 10;
            int id = read_field(&p);
            if (id == current_socket_id()) {
                if (http_started) {
                    int cause = *p++ == ',' ? read_field(&p) : -1;
                    if (cause < 1 || cause > 3 || *p) {
                        fail_http("http_invalid_disconnect");
                    } else {
                        printf("[4G] tls disconnected id=%d cause=%d\n", id, cause);
                        http_peer_closed = 1;
                        http_close = cause == 1 ? "peer_closed" : "disconnected";
                        if (cause != 1) {
                            fail_http("http_abnormal_disconnect");
                        }
#if CC_JOY_DEVICE_AUTH
                        if (!voice_phase && !http_complete && !http_error && cause == 1) {
                            if (cc_auth_eof() == 1) {
                                http_complete = 1;
                            } else {
                                fail_http(cc_auth_error());
                            }
                        }
#endif
                        if (step == TLS_CLOSE) {
#if CC_JOY_DEVICE_AUTH
                            /* An untagged OK for a solicited MIPCLOSE can arrive
                             * after disconn. Drain it before issuing the next AT. */
                            if (!voice_phase && attempts && !async_command_ok && !http_close_error) {
                                return NULL;
                            }
#endif
                            step = DONE;
                        }
                    }
                    return NULL;
                }
                printf("[4G] %s disconnected id=%d details=%s\n", id ? "tls" : "tcp", id, p);
                if (is_socket_open() && attempts) {
                    tcp_disconnected = 1;
                }
            }
        }
    }
    if (step == TLS_559_STATE && !strncmp(line, "+MIPOPEN:", 9)) {
        // A duplicate domain result is harmless; a different result is ambiguous.
        const char *p = line + 9;
        int id = read_field(&p);
        if (id < 0 || (id == 1 && (*p++ != ',' || data_length(p, 65535) != 559))) {
            return "tls_open_conflicting_results";
        }
        return NULL;
    }
    if (step == HTTPS_HEAD) {
        accept_http_control();
        return NULL;
    }
#if CC_JOY_DEVICE_AUTH
    if (!voice_phase && step == TLS_CLOSE && http_peer_closed &&
        (!strcmp(line, "OK") || !strcmp(line, "ERROR") || !strncmp(line, "+CME ERROR", 10))) {
        step = DONE;
        return NULL;
    }
#endif
    if (http_close_error) {
        // With autofree=0, close may fail just before the peer-close URC reaches UART.
        return NULL;
    }
    if (is_async_query() && attempts &&
        (waiting || async_command_ok)) {
        if ((step == DNS_QUERY || step == DNS_WS_QUERY) &&
            !strncmp(line, "+MDNSGIP:", 9)) {
            return accept_dns_result(skip_spaces(line + 9));
        }
        if (is_socket_open() && !strncmp(line, "+MIPOPEN:", 9)) {
            return accept_tcp_result(skip_spaces(line + 9));
        }
        if (is_socket_close() && !strncmp(line, "+MIPCLOSE:", 10)) {
            return accept_tcp_result(skip_spaces(line + 10));
        }
    }
    int modem_error = !strcmp(line, "ERROR") || !strncmp(line, "+CME ERROR", 10);
    if (!waiting && !(is_async_query() && async_command_ok && modem_error)) {
        return NULL;
    }
    if (modem_error) {
#if CC_JOY_DUPLEX
        if (step == TLS_OPEN && !strncmp(line, "+CME ERROR:", 11) && data_length(line + 11, 65535) == 552) {
            close_after_open_failure("tls_socket_in_use");
            return NULL;
        }
        if (step == SYNC) {
            return NULL; /* Boot URCs or a mismatched rate can yield an error. */
        }
        if (step == IPR_CURRENT || step == IPR_RANGE) {
            printf("[4G] %s unavailable\n", step_command(step));
            return complete_command();
        }
#endif
        printf("[4G] RX %s\n", line);
#if CC_JOY_DEVICE_AUTH
        if (step == CLOCK_QUERY || step == TIMEZONE_QUERY) {
            return "network_clock_unavailable";
        }
#endif
        if (step >= CLOCK_QUERY && step <= SSL_CERT_LIST) {
            printf("[4G] diagnostic cmd=%s result=%s\n", step_command(step), line);
            diagnostic_errors++;
            if (step == SSL_CERT_LIST) {
                printf("[4G] TLS diagnostic END errors=%u\n", (unsigned)diagnostic_errors);
                return "ca_list_failed";
            }
            waiting = attempts = 0;
            step++;
            return NULL;
        }
        if (is_socket_open() && (async_result == ASYNC_SUCCESS || async_result == ASYNC_CONFLICT)) {
            close_after_open_failure("modem_error");
            return NULL;
        }
        if (step == SIM_QUERY && sim_start_error(line)) {
            waiting = got_payload = 0;
            return attempts < SIM_TRIES ? NULL : "sim_query_failed";
        }
        return "modem_error";
    }
    if (!strcmp(line, "OK")) {
        return complete_command();
    }
#if CC_JOY_DUPLEX
    if ((step == IPR_CURRENT || step == IPR_RANGE) && !strncmp(line, "+IPR:", 5)) {
        printf("[4G] %s %s\n", step_command(step), line);
        return NULL;
    }
#endif
    if (step == TLS_559_STATE && !strncmp(line, "+MIPSTATE:", 10)) {
        const char *p = line + 10;
        int id = read_field(&p);
        if (id < 0) {
            return "tls_socket_state_invalid";
        }
        if (id == 1) {
            printf("[4G] TLS 559 socket RX %s\n", line);
            // The manual's unused instance has three empty endpoint fields.
            for (unsigned i = 0; i < 4; i++) {
                if (*p++ != ',') {
                    return "tls_socket_not_initial";
                }
                p = skip_spaces(p);
            }
            char state[16];
            if (!read_quoted_field(&p, state, sizeof(state)) || *p || strcmp(state, "INITIAL")) {
                return "tls_socket_not_initial";
            }
            got_payload = 1;
        }
        return NULL;
    }
    if (step == TLS_VERIFY) {
        const char *prefix = !strncmp(tls_config_command, "AT+MIPCFG", 9) ? "+MIPCFG:" : "+MSSLCFG:";
        unsigned length = strlen(prefix);
        if (!strncmp(line, prefix, length)) {
            printf("[4G] TLS config RX %s\n", line);
            if (!tls_config_matches(line + length)) {
                return "tls_config_mismatch";
            }
            got_payload = 1;
        }
        return NULL;
    }
    if (step == CA_READ) {
        return "ca_read_unexpected";
    }
    if (step >= CLOCK_QUERY && step <= SSL_CERT_LIST) {
        printf("[4G] diagnostic cmd=%s RX %s\n", step_command(step), line);
#if CC_JOY_DEVICE_AUTH || CC_HTTPS_TEST_ENABLE
        if (step == CLOCK_QUERY && !strncmp(line, "+CCLK:", 6)) {
            if (modem_clock_line[0] || strlen(line) >= sizeof(modem_clock_line)) {
                return "network_clock_invalid";
            }
            strcpy(modem_clock_line, line);
            modem_clock_tick = timer_get_ms();
        } else if (step == TIMEZONE_QUERY && !strncmp(line, "+CTZU:", 6)) {
            int mode = data_length(line + 6, 2);
            if (modem_utc_ms || mode < 0 || cc_joy_clock_parse(modem_clock_line, mode, &modem_utc_ms)) {
                return "network_clock_invalid";
            }
        }
#endif
        if (step == SSL_CERT_LIST) {
            return accept_certificate_entry();
        }
    } else if (step == SIM_QUERY && !strncmp(line, "+CPIN:", 6)) {
        const char *value = skip_spaces(line + 6);
        if (*value) {
            printf("[4G] sim=%s\n", value);
            sim_state = SIM_UNAVAILABLE;
            if (!strcmp(value, "READY")) {
                sim_state = SIM_READY;
            } else if (!strcmp(value, "NOT READY")) {
                sim_state = SIM_INITIALIZING;
            }
            got_payload = 1;
        }
    } else if (step == SIGNAL_QUERY && !strncmp(line, "+CSQ:", 5)) {
        accept_numeric_reply(line + 5);
    } else if (step == REG_QUERY && !strncmp(line, "+CEREG:", 7)) {
        accept_numeric_reply(line + 7);
    } else if (step == ATTACH_QUERY && !strncmp(line, "+CGATT:", 7)) {
        accept_numeric_reply(line + 7);
    } else if (step == CONTEXT_QUERY && !strncmp(line, "+CGDCONT:", 9)) {
        const char *config = skip_spaces(line + 9);
        printf("[4G] pdp config %s\n", config);
        config_lines++;
    } else if (step == ACTIVE_QUERY && !strncmp(line, "+CGACT:", 7)) {
        accept_numeric_reply(line + 7);
    } else if (step == ADDRESS_QUERY && !strncmp(line, "+CGPADDR:", 9)) {
        accept_pdp_address(line + 9);
    } else if ((step == MODEL || step == REVISION) && line[0] != '+' && line[0] != '^') {
        for (unsigned i = 0; line[i]; i++) {
            if (line[i] >= '0' && line[i] <= '9') {
                printf("[4G] %s=%s\n", step == MODEL ? "model" : "revision", line);
                got_payload = 1;
                break;
            }
        }
    }
    return NULL;
}

static void modem_tick(void *priv)
{
#if CC_SCENIC_DIALOG_ACTIVE
    scenic_dialog_result();
#endif
#if CC_JOY_LIVE_MIC
#if CC_JOY_DUPLEX
    if (buffered_wake && (app_var.goto_poweroff_flag || cc_duplex_mic_pending() < 0)) {
        discard_buffered_wake(app_var.goto_poweroff_flag ? "poweroff" : "capture_stopped");
    } else if (buffered_wake && timer_get_ms() - wake_at >= BUFFERED_WAKE_MS) {
        discard_buffered_wake("connect_timeout");
    } else if (wake_pending && timer_get_ms() - wake_at >= WAKE_WAIT_MS) {
        wake_pending = 0;
        puts("[JD-DUPLEX] wake expired; say wake word again\n");
    }
#endif
    if (dialog_state != DIALOG_NETWORK && !cc_https_busy()) {
        /* Drain unsolicited modem messages while the UART is not in a command
         * transaction, including any final OK from the previous close. */
        uart_recv_bytes(UART_NUM_1, modem_rx_chunk, sizeof(modem_rx_chunk));
        rx_overflow = 0;
        if (app_var.goto_poweroff_flag) {
            dialog_state = DIALOG_OFF;
#if CC_JOY_DUPLEX
            cc_duplex_mic_stop();
            cc_reply_interrupt();
#else
            cc_voice_release();
#endif
            sys_timer_del(probe_timer);
            uart_deinit(UART_NUM_1);
#if CC_JOY_DUPLEX
        } else if (dialog_state == DIALOG_IDLE && !retry_on_wake_only &&
                   timer_get_ms() - retry_at >= retry_delay) {
            begin_mic_network();
#else
        } else if (dialog_state == DIALOG_CAPTURE) {
            int ready = cc_voice_ready();
            if (ready > 0) {
                begin_mic_network();
            } else if (ready < 0) {
                puts("[JD-MIC] capture failed\n");
                cc_voice_release();
                dialog_ready();
            }
        } else if (dialog_state == DIALOG_PLAYBACK && !chechong_opus_play_busy()) {
            dialog_ready();
#endif
        }
        return;
    }
#endif
#if CC_JOY_DEVICE_AUTH || CC_HTTPS_TEST_ENABLE
    if (app_var.goto_poweroff_flag) {
        /* Soft poweroff releases the modem rail. Stop scheduling further writes. */
        finish_probe("poweroff");
        return;
    }
#endif
    int n = uart_recv_bytes(UART_NUM_1, modem_rx_chunk, sizeof(modem_rx_chunk));
    if (n < 0 || rx_overflow) {
        const char *reason = n < 0 ? "rx_error" : "rx_overflow";
        printf("[HTTP][UART] receive fault reason=%s n=%d overflow=%u https=%d file=%d\n",
               reason, n, (unsigned)rx_overflow, cc_https_busy(), cc_https_is_file_download());
        if (cc_https_busy()) {
#if CC_JOY_DUPLEX
            reboot_before_retry = 1;
#endif
            finish_probe(reason);
            return;
        }
        if (step == HTTPS_HEAD) {
            fail_http(reason);
        } else if (native_owned) {
            native_cleanup_uncertain = 1;
            if (step == NATIVE_DELETE && attempts) {
                finish_probe(reason);
                return;
            }
            if (step < NATIVE_TERM || (step == NATIVE_TERM && attempts)) {
                finish_probe(reason);
            }
        } else {
            finish_probe(reason);
            return;
        }
        // RX framing is lost. Use the independent TX path for best-effort cleanup.
        n = 0;
        rx_overflow = rtcp_active = used = drop_line = 0;
    }
    u32 rx_time = timer_get_ms();
    // Count bytes delivered by UART1 before text framing, including binary and echo.
    if (n > 0) {
        if (rx_bytes < sizeof(rx_prefix)) {
            unsigned keep = MIN((unsigned)n, sizeof(rx_prefix) - rx_bytes);
            memcpy(rx_prefix + rx_bytes, modem_rx_chunk, keep);
        }
        rx_bytes += (unsigned)n;
    }
    for (int i = 0; i < n; i++) {
        u8 c = modem_rx_chunk[i];
        if (cc_https_cert_byte(c)) continue;
        if (cc_https_native_read_byte(c)) continue;
        if (!used && cc_https_prompt(c)) continue;
        if (c == ',' && !drop_line && used >= 12) {
            line[used] = 0;
            if (cc_https_cert_header(line) || cc_https_native_read_header(line) ||
                cc_https_native_stream_header(line)) {
                used = 0; continue;
            }
        }
        if (rtcp_active) {
            accept_rtcp_digit(c);
            continue;
        }
        if (expect_socket_urc() && c == ',' && !drop_line && used >= 15 && begin_rtcp()) {
            continue;
        }
        // MSSLCERTWR's prompt has no terminating newline.
        if (step == CA_WRITE && waiting && !ca_sent && !used && c == '>') {
            ca_prompt = 1;
            continue;
        }
        if (step == CA_WRITE && ca_prompt && !used && c == ' ') {
            continue;
        }
        if (step == CA_READ && waiting) {
            // Match the declared byte count and every PEM byte including CR/LF.
            // A separate terminal OK is still required after the payload.
            if (ca_read_header && ca_read_bytes < sizeof(root_ca_pem) - 1) {
                if (c != (u8)root_ca_pem[ca_read_bytes++]) {
                    finish_probe("ca_read_mismatch");
                    return;
                }
                ca_read_activity = rx_time;
                continue;
            }
            if (!ca_read_header && !drop_line && c == ',' && used >= 12 &&
                !memcmp(line, "+MSSLCERTRD:", 12)) {
                line[used] = 0;
                if (data_length(line + 12, 8192) != sizeof(root_ca_pem) - 1) {
                    finish_probe("ca_read_length");
                    return;
                }
                ca_read_header = 1;
                ca_read_activity = rx_time;
                used = 0;
                continue;
            }
        }
        if (c == '\r' || c == '\n') {
            while (used && line[used - 1] == ' ') {
                used--;
            }
            if (used && !drop_line) {
                line[used] = 0;
                const char *err = accept_line();
                if (err && http_started && step == TLS_CLOSE &&
                    (!strcmp(err, "modem_error") || !strcmp(err, "tls_close_failed"))) {
                    http_close_error = err;
                    http_close_error_at = rx_time;
                    err = NULL;
                }
                if (err || step == DONE) {
#if CC_JOY_DEVICE_AUTH
                    if (!err && step == DONE && start_voice_phase()) {
                        continue;
                    }
#endif
                    finish_probe(err);
                    return;
                }
            }
            if (drop_line && step == HTTPS_HEAD) {
                fail_http("http_invalid_modem_line");
            } else if (drop_line && step == NATIVE_REQUEST && attempts) {
                finish_probe("native_invalid_modem_line");
                return;
            } else if (drop_line && waiting && step >= CLOCK_QUERY && step < DONE) {
                finish_probe("diagnostic_line_invalid_or_too_long");
                return;
            }
            used = drop_line = 0;
        } else if ((c < 32 && c != '\t') || c > 126 || used >= sizeof(line) - 1) {
            drop_line = 1;
        } else if (!drop_line) {
            line[used++] = c == '\t' ? ' ' : c;
        }
    }
    /* A TLS open result in this batch can start an exchange. Sample after RX
     * so unsigned elapsed time stays valid even when the tick rolls over. */
    u32 now = timer_get_ms();
#if defined(CC_SCENIC_TEST_ENABLE) && CC_SCENIC_TEST_ENABLE && CC_HTTPS_TEST_ENABLE == 4
    if (scenic_drain) {
        if (n>0) scenic_rx_at=now;
        if (now-scenic_resync_at>=15000U) {
            finish_probe("scenic_resync_rx_not_quiet");return;
        }
        if (now-scenic_rx_at<1000U || uart_is_send_complete(UART_NUM_1)!=1) return;
        used=drop_line=0;scenic_drain=0;
        puts("[SCENIC] UART1 quiet; restarting AT/SIM/registration/PDP/time checks\n");
        return; /* First new AT is sent in a later tick, after the RX batch. */
    }
#endif
#if CC_HTTPS_TEST_ENABLE
    if (https_service_ready && !https_test_sent) {
#if defined(CC_SCENIC_TEST_ENABLE) && CC_SCENIC_TEST_ENABLE && CC_HTTPS_TEST_ENABLE == 4
        int queued = cc_scenic_test_queue(now);
        if (queued != 1) https_test_sent = 1; /* Wait for fresh BLE; only one submission. */
#else
#if CC_HTTPS_TEST_ENABLE == 2 || CC_HTTPS_TEST_ENABLE == 3 || CC_HTTPS_TEST_ENABLE == 4
        int queued = cc_https_native_probe_start();
#if CC_HTTPS_TEST_ENABLE == 4
        puts("[HTTP][HTTPS] probe mode=native plain HTTP port=8001 POST\n");
#else
        puts("[HTTP][HTTPS] probe mode=native MHTTPCREATE/MHTTPCONTENT/MHTTPREQUEST POST\n");
#endif
#else
        int queued = cc_https_post_json("{}", 2);
        puts("[HTTP][HTTPS] probe mode=socket MIPOPEN/MIPSEND POST\n");
#endif
        https_test_sent = 1; /* One attempt; do not flood logs/retry POST on allocation failure. */
        printf("[HTTP][HTTPS] probe queued rc=%d\n", queued);
#endif
    }
#endif
#if CC_SCENIC_DIALOG_ACTIVE
    scenic_dialog_upload(now);
#endif
    int https_grant = https_service_ready;
#if CC_SCENIC_DIALOG_ACTIVE
    https_grant = scenic_dialog_idle() && !ws_tx->queued;
#else
#if CC_JOY_LIVE_MIC
    https_grant |= dialog_state != DIALOG_NETWORK;
#endif
#if CC_JOY_DUPLEX
    /* New scenic commands yield to live mic/voice traffic. Their current AT
     * ACK still owns the UART, and incoming voice socket bytes keep flowing. */
    https_grant |= step == HTTPS_HEAD && voice_phase && ws_tx && ws_tx->standby_ready &&
                   !ws_tx->mic_started && !wake_pending && !ws_tx->queued;
#endif
#endif
    https_grant = https_grant && !waiting && !attempts && !rtcp_active && !used &&
                  uart_is_send_complete(UART_NUM_1) == 1;
    /* JSON construction/logging may queue an exchange AFTER the earlier
     * timestamp. Refresh now so now-started cannot underflow on its first poll. */
    now = timer_get_ms();
    int https_lease = cc_https_poll(now, https_grant);
    if (https_lease == 2) {
#if CC_JOY_DUPLEX
        reboot_before_retry = 1;
#endif
        finish_probe("https_at_state_uncertain_reset_required");
        return;
    }
#if CC_HTTPS_TEST_ENABLE
    if (https_service_ready) {
        struct cc_https_result result;
        if (!cc_https_is_file_download() && cc_https_get_result(&result) == 1) {
            printf("[HTTP][HTTPS] probe result status=%u bytes=%u transport=%s\n",
                   result.status, result.length, result.error ? result.error : "ok");
#if defined(CC_SCENIC_TEST_ENABLE) && CC_SCENIC_TEST_ENABLE && CC_HTTPS_TEST_ENABLE == 4
            if (cc_scenic_parse_result(&result) == 1) {
                cc_position_tone_request(CC_POSITION_TONE_UPLOAD);
                puts("[HTTP][SCENIC] upload success tone queued; dialogue has priority\n");
            }
#else
            /* Only this opt-in empty request logs a response body. Future
             * business callers own results; normal requests never log JSON. */
            for (unsigned offset = 0; offset < result.length; offset += 96) {
                unsigned size = MIN(96U, result.length - offset);
                printf("[HTTP][HTTPS] probe body %.*s\n", (int)size, result.body + offset);
            }
#endif
            cc_https_release();
        }
        return;
    }
#endif
    if (https_lease) return;
#if CC_JOY_LIVE_MIC
    if (dialog_state != DIALOG_NETWORK) return;
#endif
    if (step == NATIVE_REQUEST && attempts) {
        if (native_request_ok && (native_status || native_err)) {
            native_result = native_err ? "module_error" : "http";
            set_native_step(NATIVE_DELETE);
        } else {
            u32 timeout = native_request_ok ? NATIVE_REQUEST_TIMEOUT_MS : 3000u;
            if (now - last_send >= timeout) {
                finish_probe("native_request_timeout");
            }
            return;
        }
    }
    if (http_close_error) {
        if (now - http_close_error_at >= HTTP_CLOSE_GRACE_MS) {
            finish_probe(http_close_error);
        }
        return;
    }
    if (step == HTTPS_HEAD) {
#if CC_JOY_DEVICE_AUTH
        if (ws_tx && !http_error && attempts && http_send_ok && http_send_count) {
            ws_tx->queued -= socket_write_length;
            memmove(ws_tx->data, ws_tx->data + socket_write_length, ws_tx->queued);
            memset(ws_tx->data + ws_tx->queued, 0, socket_write_length);
            attempts = waiting = http_send_ok = http_send_count = 0;
        }
#if CC_JOY_DUPLEX
        if (voice_phase && ws_tx && !ws_tx->mic_started && !http_error && !http_peer_closed &&
            cc_ws_duplex_ready()) {
            if (!ws_tx->standby_ready) {
                ws_tx->standby_ready = 1;
                if (!buffered_wake) {
#if CC_SCENIC_DIALOG_ACTIVE
                    puts("[JD-DUPLEX] STANDBY mic=off; short press S4 to start/stop listening\n");
#else
                    puts("[JD-DUPLEX] STANDBY mic=off say wake word\n");
#endif
                }
                if (!server_tone_done) {
                    server_tone_done = 1;
                    if (!buffered_wake) {
                        int tone_rc = tone_play_by_path(TONE_RES_ROOT_PATH"tone/serve_conn.*", 1);
                        printf("[TONE] tone/serve_conn rc=%d\n", tone_rc);
                    }
                }
            }
            if (wake_pending && !tone_get_status()) {
                wake_pending = 0;
                if (!buffered_wake && cc_duplex_mic_start() < 0) {
                    fail_http("duplex_mic_start");
                } else {
                    ws_tx->mic_started = 1;
                    retry_delay = 0;
                    if (buffered_wake) {
                        buffered_wake = 0;
                        printf("[JD-DUPLEX] UPLINK_READY buffered_frames=%d wake_to_link_ms=%u\n",
                               cc_duplex_mic_pending(), timer_get_ms() - wake_at);
                    } else {
                        printf("[JD-DUPLEX] LISTENING speak now wake_ms=%u\n", timer_get_ms() - wake_at);
                    }
                }
            } else if (now - ws_tx->started >= RETRY_MAX_MS) {
                retry_delay = 0;
            }
        }
#endif
        if (voice_phase && ws_tx && !http_complete && !http_error && !http_peer_closed &&
            !ws_tx->queued && cc_ws_poll(now) < 0) {
            fail_http(cc_ws_error());
        }
        u32 exchange_timeout = WS_EXCHANGE_TIMEOUT_MS;
#if CC_JOY_DUPLEX
        if (ws_tx && ws_tx->standby_ready) {
            exchange_timeout = 0; /* The peer heartbeat covers standby and live speech. */
        }
#elif CC_JOY_LIVE_MIC
        if (voice_phase && ws_tx && !ws_tx->waiting_for_reply) {
            /* Every MIPSEND waits for two UART acknowledgements. A slow
             * upload must leave the server a full window to answer. */
            if (!ws_tx->queued && cc_ws_question_finished()) {
                ws_tx->waiting_for_reply = 1;
                ws_tx->started = now;
            } else {
                exchange_timeout = MIC_UPLOAD_TIMEOUT_MS;
            }
        }
#endif
        int complete = ws_tx && http_complete && !rtcp_active && !ws_tx->queued;
        if (ws_tx && !complete) {
            /* For the final WS close the peer disconnect may precede either
             * modem send acknowledgement. Wait for both before passing. */
            int awaiting_final_ack = http_complete && attempts && ws_tx->queued == socket_write_length;
            if (http_peer_closed && !awaiting_final_ack) {
                fail_http(voice_phase ? "ws_disconnected" : "auth_disconnected");
            } else if (attempts && now - last_send >= 5000u) {
                fail_http(voice_phase ? "ws_send_timeout" : "auth_send_timeout");
            } else if (exchange_timeout && now - ws_tx->started >= exchange_timeout) {
                fail_http(voice_phase ? "ws_exchange_timeout" : "auth_exchange_timeout");
            }
        }
#else
        if (http_peer_closed && !http_complete) {
            fail_http("http_peer_closed_incomplete");
        }
        int complete = http_complete && !rtcp_active && http_send_ok && http_send_count;
        if (!complete && attempts && now - last_send >= HTTP_TIMEOUT_MS) {
            fail_http(!http_send_count || !http_send_ok ? "http_send_timeout" : "http_receive_timeout");
        }
#endif
        if (http_error || complete) {
#if !CC_JOY_DEVICE_AUTH
            if (!http_error) {
                printf("[HTTP][4G] HTTPS HEAD response status=%u header_bytes=%u\n", http_status, http_header_bytes);
            }
#endif
            if (http_peer_closed) {
#if CC_JOY_DEVICE_AUTH
                if (start_voice_phase()) {
                    return;
                }
#endif
                step = DONE;
                finish_probe(NULL);
                return;
            }
#if CC_JOY_DUPLEX
            /* A downlink error can arrive in the middle of a long uplink
             * DMA write. Let UART finish that AT line before sending CLOSE. */
            if (attempts && uart_is_send_complete(UART_NUM_1) != 1 &&
                now - last_send < 5000u) {
                return;
            }
#endif
            step = TLS_CLOSE;
            waiting = attempts = async_command_ok = async_result = 0;
        } else if (attempts) {
            return;
        }
#if CC_JOY_DEVICE_AUTH
        if (step == HTTPS_HEAD) {
            if (!ws_tx->queued) {
                return;
            }
            unsigned limit = voice_phase ? SOCKET_WRITE_MAX : CONTROL_WRITE_MAX;
            prepare_socket_send(ws_tx->data, MIN(ws_tx->queued, limit));
        }
#endif
    }
    if (step == CA_WRITE && waiting && ca_prompt && !ca_sent) {
        unsigned len = sizeof(root_ca_pem) - 1;
        if (uart_is_send_complete(UART_NUM_1) != 1 ||
            uart_send_bytes(UART_NUM_1, root_ca_pem, len) != len) {
            finish_probe("ca_data_tx_error");
            return;
        }
        ca_sent = 1;
        last_send = now;
        printf("[4G] CA sent PEM bytes=%u\n", len);
        return;
    }
    u32 response_timeout = step == SYNC ? 1000u : 3000u;
#if CC_JOY_DUPLEX
    if (step == MODEM_REBOOT && waiting) {
        if (now - last_send >= MODEM_REBOOT_MS) {
            finish_probe("modem_ready_timeout");
        }
        return;
    }
    if (step == SYNC) {
        response_timeout = SYNC_PROBE_MS;
    }
#endif
    if (step == CA_WRITE || step == CA_READ) {
        response_timeout = 10000;
    }
    if (step == CA_READ && waiting && ca_read_header &&
        now - last_send < 40000 && now - ca_read_activity < response_timeout) {
        return;
    }
    if (waiting && now - last_send < response_timeout) {
        return;
    }
    if (!waiting && is_async_query() && async_command_ok) {
        u32 timeout = step <= DNS_WS_QUERY ? DNS_TIMEOUT_MS : TCP_TIMEOUT_MS;
        if (is_socket_open() && current_socket_id()) {
            // The modem allows up to 300 seconds for TLS in addition to TCP establishment.
            timeout = TLS_OPEN_TIMEOUT_MS;
        }
#if CC_JOY_DUPLEX
        if (step == TLS_OPEN) {
            timeout = DUPLEX_OPEN_MS;
            if (!open_wait_reported && now - last_send >= OPEN_REPORT_MS) {
                open_wait_reported = 1;
                printf("[4G] TLS open pending id=%d elapsed_ms=%u rx_since_ack=%u limit_ms=%u\n",
                       tls_socket(), now - last_send, rx_bytes - rx_at_open_ack, timeout);
            }
        } else if (step == TLS_CLOSE && open_failure) {
            timeout = DUPLEX_CLOSE_MS;
        }
#endif
        if (now - last_send < timeout) {
            return;
        }
        if (is_socket_open()) {
#if CC_JOY_DUPLEX
            if (step == TLS_OPEN) {
                printf("[4G] TLS open result missing id=%d elapsed_ms=%u rx_since_ack=%u\n",
                       tls_socket(), now - last_send, rx_bytes - rx_at_open_ack);
            }
#endif
            close_after_open_failure(current_socket_id() ? "tls_timeout" : "tcp_timeout");
        } else {
            const char *reason = current_socket_id() ? "tls_timeout" : "tcp_timeout";
            finish_probe(step <= DNS_WS_QUERY ? "dns_timeout" : reason);
        }
        return;
    }
#if CC_JOY_DUPLEX
    if (waiting && (step == IPR_CURRENT || step == IPR_RANGE)) {
        /* Recover command framing before using identity or network replies. */
        baud_info_done = 1;
        step = SYNC;
        waiting = got_payload = attempts = 0;
    }
    if (step == SYNC && waiting && attempts < SYNC_TRIES_TOTAL && !(attempts % SYNC_TRIES_PER_BAUD)) {
        u32 next_baud = modem_baud == UART_FAST_BAUD ? UART_BASE_BAUD : UART_FAST_BAUD;
        if (uart_is_send_complete(UART_NUM_1) != 1) {
            return;
        }
        if (uart_set_baudrate(UART_NUM_1, next_baud) <= 0 || uart_dma_rx_reset(UART_NUM_1) != UART_OK) {
            finish_probe("uart_baud_switch");
            return;
        }
        modem_baud = next_baud;
        used = drop_line = rx_overflow = 0;
        printf("[4G] UART1 probe baud=%u\n", modem_baud);
    }
    if (waiting && (step != SYNC || attempts >= SYNC_TRIES_TOTAL)) {
#else
    if (waiting && (step != SYNC || attempts >= 30)) {
#endif
        if (is_socket_open()) {
            printf("[4G] %s open command timed out; connection state unknown\n",
                   current_socket_id() ? "TLS" : "TCP");
#if CC_JOY_LIVE_MIC
            close_after_open_failure("open_ack_timeout");
            return;
#endif
        }
        finish_probe("timeout");
#if !CC_JOY_LIVE_MIC
        if (step == SYNC && rx_bytes == 0) {
            start_pb4_scope();
        }
#endif
        return;
    }
    if (!waiting && attempts) {
        u32 interval = step == SIM_QUERY ? SIM_INTERVAL_MS : REG_INTERVAL_MS;
        if (step == REG_QUERY) {
            u32 elapsed = last_send - registration_started;
            if (CC_JOY_DUPLEX && elapsed < REG_FAST_WINDOW_MS) {
                interval = REG_FAST_INTERVAL_MS;
            }
            /* Keep a final registration query at the original two-minute limit. */
            interval = MIN(interval, REG_WAIT_MS - elapsed);
        }
        if (now - last_send < interval) {
            return;
        }
    }
    if (uart_is_send_complete(UART_NUM_1) != 1) {
        if (step == HTTPS_HEAD) {
            fail_http("http_tx_busy");
        } else {
            finish_probe("tx_error");
        }
        return;
    }
    const char *command = step == HTTPS_HEAD ? http_send_command : step_command(step);
    unsigned len = strlen(command);
    if (len + 1 > sizeof(modem_tx)) {
        finish_probe("tx_too_long");
        return;
    }
    memcpy(modem_tx, command, len);
    modem_tx[len++] = '\r';
    if (step == NATIVE_CREATE) {
        native_cleanup = "unconfirmed";
    }
    if (uart_send_bytes(UART_NUM_1, modem_tx, len) != len) {
        if (step == HTTPS_HEAD) {
            fail_http("http_tx_error");
        } else {
            finish_probe("tx_error");
        }
        return;
    }
    if (step == REG_QUERY && !attempts) {
        registration_started = now;
    }
    attempts++;
    if (step == HTTPS_HEAD) {
#if CC_JOY_DEVICE_AUTH
        ws_tx->sent_any = 1;
#else
        printf("[HTTP][4G] TX HTTPS HEAD id=1 bytes=%u\n", (unsigned)sizeof(http_request) - 1);
#endif
    } else {
        printf("[4G] TX %s try=%u\n", step_command(step), (unsigned)attempts);
    }
    waiting = 1;
    last_send = now;
}

static int modem_probe_init(void)
{
    const struct uart_config cfg = {
        .baud_rate = 230400,
        .tx_pin = IO_PORTB_04,
        .rx_pin = IO_PORTB_05,
        .parity = UART_PARITY_DISABLE,
    };
    const struct uart_dma_config dma = {
        .rx_timeout_thresh = CC_JOY_LIVE_MIC ? 1000 : 4000, .frame_size = 64,
        .event_mask = UART_EVENT_RX_FIFO_OVF, .irq_callback = modem_irq,
        .irq_priority = 1, .rx_cbuffer = modem_rx_dma, .rx_cbuffer_size = sizeof(modem_rx_dma),
    };
    int port = uart_init_new(UART_NUM_1, &cfg);
    if (port < 0) {
        printf("[4G] FAIL uart1_open=%d\n", port);
        return port;
    }
    int err = uart_dma_init(port, &dma);
    if (err < 0) {
        printf("[4G] FAIL uart1_dma=%d\n", err);
        uart_deinit(port);
        return err;
    }
    // UART1 is ready with TX idle high. Switch only the two modem pads to MSYS.
    const u32 modem_pins = BIT(4) | BIT(5);
    u32 before = P11_PORT->PB_SEL;
    P11_PORT->PB_SEL &= ~modem_pins;
    u32 after = P11_PORT->PB_SEL;
    printf("[4G] P11 select PB4=%u->%u PB5=%u->%u\n",
           (unsigned)!!(before & BIT(4)), (unsigned)!!(after & BIT(4)),
           (unsigned)!!(before & BIT(5)), (unsigned)!!(after & BIT(5)));
    if (after & modem_pins) {
        uart_deinit(port);
        puts("[4G] FAIL modem pins still owned by P11\n");
        return -1;
    }
    // R35 holds U3 PWR_ON/OFF low. PC1 switches VBAT_LTE; PG0 holds DTR awake.
    gpio_direction_output(IO_PORTG_00, 0);
    gpio_direction_output(IO_PORTC_01, 1);
    probe_timer = sys_timer_add(NULL, modem_tick, MODEM_POLL_MS);
    if (!probe_timer) {
        gpio_direction_output(IO_PORTC_01, 0);
        uart_deinit(port);
        puts("[4G] FAIL no_timer\n");
        return -1;
    }
    printf("[4G] BEGIN PC1=on UART1 TX=PB4 RX=PB5 %u 8N1\n", (unsigned)cfg.baud_rate);
#if CC_SCENIC_DIALOG_ACTIVE
    puts("[HTTP][SCENIC] coexist mode: JD voice first, HTTP:8001 real GPS/BLE after each completed response plus 1 s cooldown\n");
#endif
#if CC_JOY_DUPLEX
    begin_mic_network();
#elif CC_JOY_LIVE_MIC
    dialog_ready();
#endif
    return 0;
}

late_initcall(modem_probe_init);
#else
int cc_dialog_audio_busy(void) { return 0; }
void cc_dialog_key_toggle(void) { }
#endif /* CC_JOY_MODEM_ENABLE */
#endif
