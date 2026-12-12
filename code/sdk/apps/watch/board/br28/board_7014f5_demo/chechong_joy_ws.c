#include "app_config.h"
#ifdef CONFIG_BOARD_CHECHONG
#include "system/includes.h"
#include "system/user_cfg.h"
#include "mbedtls/base64.h"
#include "mbedtls/sha1.h"
#include "cJSON.h"
#include "chechong_joy_config.h"
#include "chechong_joy_ws.h"
#include "chechong_joy_question.h"
#include "chechong_opus_play.h"
#include "chechong_voice_input.h"

enum { WAIT_HTTP, WAIT_DEFAULT, WAIT_UPDATE, UPLOAD, WAIT_REPLY, COMPLETE };
enum { FIXED_QUESTION, RECORDED_MIC, DUPLEX_MIC };
enum { MESSAGE_MAX = 4096, REQUEST_MAX = 3072, CONTROL_MAX = 125, PING_INTERVAL_MS = 30000 };
enum { DUPLEX_FRAME_BYTES = 6 + CC_DUPLEX_OPUS_BYTES, DUPLEX_BATCH = 6 };
_Static_assert(CC_DUPLEX_OPUS_BYTES < 126, "live frames use short WebSocket lengths");
_Static_assert(sizeof(cc_joy_question[0]) <= CC_VOICE_PACKET_LIMIT, "fixed Opus packet exceeds upload buffer");
struct joy_ws {
    int (*send)(const unsigned char *, unsigned);
    char request_id[37], expected_accept[29];
    unsigned char head[4], control[8 + CONTROL_MAX]; /* reserve outgoing framing for ping replies */
    unsigned head_used, frame_size, received, message_size;
    unsigned packet_count, frame_ms, uploaded, uploaded_bytes, last_tx_ms;
    unsigned reply_packets, reply_bytes;
    unsigned char fin, opcode, message_opcode, stage;
    unsigned char source, asr_final, agent_started, tts_done, round_done;
#if CC_JOY_DUPLEX
    unsigned round_index, playback_index, heartbeat_ms;
    double round_start_ms, playback_start_ms;
    unsigned char has_playback, accept_audio, interrupted, clock_started, awaiting_pong;
#endif
    char round_id[96];
    /* Poll may run halfway through an incoming WebSocket message. */
    /* Manual-mode callers may supply a full 480-byte packet. */
    unsigned char upload[8 + CC_VOICE_PACKET_LIMIT];
    char message[MESSAGE_MAX + 1];
};
static struct joy_ws *ws;
static const char *failure;

static int fail(const char *reason)
{
    failure = reason;
    return -1;
}

const char *cc_ws_error(void)
{
    return failure ? failure : "none";
}

int cc_ws_question_finished(void)
{
    return ws && !failure && ws->stage >= WAIT_REPLY;
}

int cc_ws_duplex_ready(void)
{
    return ws && !failure && ws->source == DUPLEX_MIC && ws->stage == UPLOAD;
}

void cc_ws_duplex_pause(void)
{
#if CC_JOY_DUPLEX
    if (ws && ws->source == DUPLEX_MIC) {
        /* Never reset frame offsets while a downlink message may be partial. */
        ws->accept_audio = ws->has_playback = 0;
        ws->interrupted = ws->tts_done = ws->round_done = 1;
        ws->uploaded = ws->uploaded_bytes = 0;
    }
#endif
}

void cc_ws_free(void)
{
    if (ws) {
        free(ws);
        ws = NULL;
    }
}

static void uuid_v4(char out[37])
{
    static const char hex[] = "0123456789abcdef";
    unsigned char bytes[16];
    get_random_number(bytes, sizeof(bytes));
    bytes[6] = (bytes[6] & 15) | 64;
    bytes[8] = (bytes[8] & 63) | 128;
    for (unsigned i = 0; i < sizeof(bytes); ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) {
            *out++ = '-';
        }
        *out++ = hex[bytes[i] >> 4];
        *out++ = hex[bytes[i] & 15];
    }
    *out = 0;
}

static int challenge(char key[25])
{
    static const char guid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    unsigned char nonce[16], digest[20], joined[24 + sizeof(guid) - 1];
    size_t n;
    get_random_number(nonce, sizeof(nonce));
    if (mbedtls_base64_encode((unsigned char *)key, 25, &n, nonce, sizeof(nonce)) || n != 24) {
        return -1;
    }
    key[n] = 0;
    memcpy(joined, key, 24);
    memcpy(joined + 24, guid, sizeof(guid) - 1);
    if (mbedtls_sha1_ret(joined, sizeof(joined), digest) ||
        mbedtls_base64_encode((unsigned char *)ws->expected_accept, sizeof(ws->expected_accept),
                              &n, digest, sizeof(digest)) || n != 28) {
        return -1;
    }
    ws->expected_accept[n] = 0;
    return 0;
}

static int make_request(const char *bot, const char *token)
{
    static const char hex[] = "0123456789ABCDEF";
    /* Use the tail of the heap buffer as scratch while building the request. */
    char *escaped_bot = ws->message + REQUEST_MAX;
    char *key = escaped_bot + 3 * 128 + 1;
    char *session = key + 25;
    char *user = session + 37;
    unsigned n = 0;
    if (!bot || !bot[0] || strlen(bot) > 128 || !token || !token[0]) {
        return fail("credentials");
    }
    for (const unsigned char *p = (const unsigned char *)token; *p; ++p) {
        if (*p <= 32 || *p >= 127) {
            return fail("credentials");
        }
    }
    for (const unsigned char *p = (const unsigned char *)bot; *p; ++p) {
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
            (*p >= '0' && *p <= '9') || strchr("-._~", *p)) {
            escaped_bot[n++] = *p;
        } else {
            escaped_bot[n++] = '%';
            escaped_bot[n++] = hex[*p >> 4];
            escaped_bot[n++] = hex[*p & 15];
        }
    }
    escaped_bot[n] = 0;
    uuid_v4(ws->request_id);
    uuid_v4(session);
    uuid_v4(user);
    if (challenge(key)) {
        return fail("handshake_key");
    }
    int len = snprintf(ws->message, REQUEST_MAX,
        "GET /soulmate/voiceChat/v1?botId=%s&sessionId=%s_%s&requestId=%s&uid=%s%s HTTP/1.1\r\n"
        "Host: ws.joyinside.com\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
        "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\nAuthorization: Bearer %s\r\n\r\n",
        escaped_bot, escaped_bot, session, ws->request_id, user,
        ws->source == DUPLEX_MIC ? "" : "&needManualCall=true", key, token);
    if (len <= 0 || len >= REQUEST_MAX) {
        memset(ws->message, 0, REQUEST_MAX);
        return fail("request_size");
    }
    int rc = ws->send((unsigned char *)ws->message, len);
    memset(ws->message, 0, len);
    return rc ? fail("tx_queue") : 0;
}

static int start(const char *bot_id, const char *token, int (*queue_tx)(const unsigned char *, unsigned),
                 int source)
{
    cc_ws_free();
    failure = NULL;
    ws = zalloc(sizeof(*ws));
    if (!ws) {
        return fail("no_memory");
    }
    if (!queue_tx) {
        return fail("tx_callback");
    }
    ws->send = queue_tx;
    ws->source = source;
    if (source != DUPLEX_MIC) {
        ws->packet_count = source == RECORDED_MIC ? cc_voice_packets() : CC_JOY_QUESTION_PACKETS;
        ws->frame_ms = source == RECORDED_MIC ? CC_VOICE_FRAME_MS : CC_JOY_QUESTION_FRAME_MS;
        if (!ws->packet_count) {
            return fail("mic_empty");
        }
    }
    return make_request(bot_id, token);
}

int cc_ws_start(const char *bot_id, const char *token, int (*queue_tx)(const unsigned char *, unsigned))
{
    return start(bot_id, token, queue_tx, FIXED_QUESTION);
}

int cc_ws_start_mic(const char *bot_id, const char *token, int (*queue_tx)(const unsigned char *, unsigned))
{
    return start(bot_id, token, queue_tx, RECORDED_MIC);
}

#if CC_JOY_DUPLEX
int cc_ws_start_duplex(const char *bot_id, const char *token, int (*queue_tx)(const unsigned char *, unsigned))
{
    return start(bot_id, token, queue_tx, DUPLEX_MIC);
}
#endif

static int ascii_equal(const char *s, unsigned len, const char *lower)
{
    if (strlen(lower) != len) {
        return 0;
    }
    for (unsigned i = 0; i < len; ++i) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z') {
            c += 'a' - 'A';
        }
        if (c != lower[i]) {
            return 0;
        }
    }
    return 1;
}

static int has_token(const char *s, const char *name)
{
    while (*s) {
        while (*s == ' ' || *s == '\t' || *s == ',') {
            ++s;
        }
        const char *start = s;
        while (*s && *s != ',') {
            ++s;
        }
        const char *end = s;
        while (end > start && (end[-1] == ' ' || end[-1] == '\t')) {
            --end;
        }
        if (ascii_equal(start, end - start, name)) {
            return 1;
        }
    }
    return 0;
}

static int accept_http(void)
{
    char *s = ws->message;
    if (strncmp(s, "HTTP/1.1 ", 9) || s[9] < '1' || s[9] > '5' ||
        s[10] < '0' || s[10] > '9' || s[11] < '0' || s[11] > '9' ||
        (s[12] != ' ' && s[12] != '\r')) {
        return fail("http_status");
    }
    unsigned status = (s[9] - '0') * 100 + (s[10] - '0') * 10 + s[11] - '0';
    if (status != 101) {
        printf("[JD-WS] HTTP rejected status=%u\n", status);
        return fail("http_status");
    }
    int upgrade = 0, connection = 0, accept = 0;
    s = strstr(s, "\r\n") + 2;
    while (*s != '\r') {
        char *end = strstr(s, "\r\n");
        if (!end) {
            return fail("http_headers");
        }
        *end = 0;
        char *value = strchr(s, ':');
        if (!value || value == s) {
            return fail("http_headers");
        }
        unsigned key_len = value++ - s;
        while (*value == ' ' || *value == '\t') {
            ++value;
        }
        char *tail = end;
        while (tail > value && (tail[-1] == ' ' || tail[-1] == '\t')) {
            *--tail = 0;
        }
        if (ascii_equal(s, key_len, "upgrade")) {
            upgrade |= has_token(value, "websocket");
        } else if (ascii_equal(s, key_len, "connection")) {
            connection |= has_token(value, "upgrade");
        } else if (ascii_equal(s, key_len, "sec-websocket-accept")) {
            if (accept || strcmp(value, ws->expected_accept)) {
                return fail("http_accept");
            }
            accept = 1;
        } else if (ascii_equal(s, key_len, "sec-websocket-extensions") ||
                   ascii_equal(s, key_len, "sec-websocket-protocol")) {
            return fail("http_unsupported_extension");
        }
        s = end + 2;
    }
    if (!upgrade || !connection || !accept) {
        return fail("http_upgrade");
    }
    ws->message_size = 0;
    ws->stage = WAIT_DEFAULT;
    puts("[JD-WS] HTTP 101\n");
    return 0;
}

/* Mask follows the short/extended length. Payload immediately follows the mask. */
static void mask_payload(unsigned char *mask, unsigned size)
{
    get_random_number(mask, 4);
    for (unsigned i = 0; i < size; ++i) {
        mask[4 + i] ^= mask[i & 3];
    }
}

static int send_frame(unsigned opcode, unsigned char *buf, unsigned size)
{
    unsigned start = size < 126 ? 2 : 0;
    unsigned char *h = buf + start;
    h[0] = 0x80 | opcode;
    if (size < 126) {
        h[1] = 0x80 | size;
    } else {
        h[1] = 0xfe;
        h[2] = size >> 8;
        h[3] = size;
    }
    mask_payload(buf + 4, size);
    return ws->send(h, 8 + size - start) ? fail("tx_queue") : 0;
}

static int send_update(void)
{
    char mid[37];
    uuid_v4(mid);
    /* The received JSON tree owns its strings; its input buffer is free for TX. */
    unsigned char *buf = (unsigned char *)ws->message;
    int n = snprintf((char *)buf + 8, MESSAGE_MAX - 8,
        "{\"mid\":\"%s\",\"contentType\":\"EVENT\",\"content\":{\"eventType\":\"CLIENT_VOICE_CHAT_UPDATE\","
        "\"eventData\":{\"audio\":{\"binary\":true,\"input\":{\"codec\":\"opus\",\"sampleRate\":\"16000\"},"
        "\"output\":{\"codec\":\"opus\",\"sampleRate\":\"16000\",\"frameSizeMs\":\"20\",\"enableOpusCbr\":true}}}}}", mid);
    if (n <= 0 || n >= MESSAGE_MAX - 8) {
        return fail("update_size");
    }
    return send_frame(1, buf, n);
}

static int send_question_event(int ping)
{
    char mid[37];
    uuid_v4(mid);
    const char *format = ping ? "{\"mid\":\"%s\",\"contentType\":\"PING\"}" :
        "{\"mid\":\"%s\",\"contentType\":\"EVENT\",\"content\":{\"eventType\":\"CLIENT_AUDIO_FINISH\"}}";
    int n = snprintf((char *)ws->upload + 8, sizeof(ws->upload) - 8, format, mid);
    if (n <= 0 || (unsigned)n >= sizeof(ws->upload) - 8) {
        return fail("event_size");
    }
    return send_frame(1, ws->upload, n);
}

#if CC_JOY_DUPLEX
/* A 115200 baud modem write normally carries three complete WebSocket messages.
 * Catch up with up to six after a heartbeat or a slow modem acknowledgment.
 * The remote peer receives one independently masked 20 ms Opus packet per frame. */
static int poll_duplex(unsigned now_ms)
{
    _Static_assert(DUPLEX_BATCH * DUPLEX_FRAME_BYTES <= sizeof(ws->upload), "live upload buffer too small");
    if (!ws->clock_started) {
        ws->heartbeat_ms = ws->last_tx_ms = now_ms;
        ws->clock_started = 1;
    }
    if (now_ms - ws->heartbeat_ms >= PING_INTERVAL_MS) {
        if (ws->awaiting_pong) {
            return fail("heartbeat_timeout");
        }
        if (send_question_event(1)) {
            return -1;
        }
        ws->awaiting_pong = 1;
        ws->heartbeat_ms = now_ms;
        return 0;
    }
    if (!cc_duplex_mic_active() || now_ms - ws->last_tx_ms < 3 * CC_VOICE_FRAME_MS) {
        return 0;
    }
    unsigned count = 0;
    for (; count < DUPLEX_BATCH; ++count) {
        unsigned char *frame = ws->upload + count * DUPLEX_FRAME_BYTES;
        int bytes = cc_duplex_mic_packet(frame + 6, CC_DUPLEX_OPUS_BYTES);
        if (!bytes) {
            break;
        }
        if (bytes != CC_DUPLEX_OPUS_BYTES) {
            return fail("duplex_mic_packet");
        }
        frame[0] = 0x82;
        frame[1] = 0x80 | CC_DUPLEX_OPUS_BYTES;
        mask_payload(frame + 2, CC_DUPLEX_OPUS_BYTES);
    }
    if (count) {
        if (ws->send(ws->upload, count * DUPLEX_FRAME_BYTES)) {
            return fail("tx_queue");
        }
        ws->uploaded += count;
        ws->last_tx_ms = now_ms;
    }
    return 0;
}
#endif

int cc_ws_poll(unsigned now_ms)
{
    if (!ws || failure) {
        return -1;
    }
#if CC_JOY_DUPLEX
    if (ws->source == DUPLEX_MIC) {
        return ws->stage == UPLOAD ? poll_duplex(now_ms) : 0;
    }
#endif
    int ping = ws->stage == WAIT_REPLY;
    if ((!ping && ws->stage != UPLOAD) ||
        (ws->uploaded && now_ms - ws->last_tx_ms < (ping ? PING_INTERVAL_MS : ws->frame_ms))) {
        return 0;
    }
    if (ws->uploaded < ws->packet_count) {
        const unsigned char *packet;
        unsigned size;
        if (ws->source == RECORDED_MIC) {
            packet = NULL;
            size = cc_voice_packet(ws->uploaded, &packet);
            if (!packet || !size || size > CC_VOICE_PACKET_LIMIT) {
                return fail("mic_packet");
            }
        } else {
            packet = cc_joy_question[ws->uploaded];
            size = sizeof(cc_joy_question[0]);
        }
        memcpy(ws->upload + 8, packet, size);
        if (send_frame(2, ws->upload, size)) {
            return -1;
        }
        ++ws->uploaded;
        ws->uploaded_bytes += size;
        ws->last_tx_ms = now_ms;
        return 0;
    }
    if (send_question_event(ping)) {
        return -1;
    }
    ws->last_tx_ms = now_ms;
    if (ping) {
        return 0;
    }
    ws->stage = WAIT_REPLY;
    printf("[JD-WS] TX CLIENT_AUDIO_FINISH packets=%u bytes=%u source=%s\n",
           ws->uploaded, ws->uploaded_bytes, ws->source == RECORDED_MIC ? "live_mic" : "fixed_question");
    return 0;
}

#define FIELD cJSON_GetObjectItemCaseSensitive

static int string_eq(const cJSON *field, const char *expected)
{
    return cJSON_IsString(field) && !strcmp(field->valuestring, expected);
}

static int number_eq(const cJSON *field, const char *text, int value)
{
    return string_eq(field, text) || (cJSON_IsNumber(field) && field->valuedouble == value);
}

static int opus_direction(const cJSON *audio, const char *direction)
{
    const cJSON *fmt = FIELD(audio, direction);
    const cJSON *binary = FIELD(fmt, "binary");
    return string_eq(FIELD(fmt, "codec"), "opus") && number_eq(FIELD(fmt, "sampleRate"), "16000", 16000) &&
           cJSON_IsTrue(binary ? binary : FIELD(audio, "binary"));
}

static int final_transcript(const cJSON *content)
{
    const cJSON *text = FIELD(content, "text");
    if (!cJSON_IsString(text)) {
        return fail("asr_empty");
    }
    char *s = text->valuestring;
    for (char *p = s; *p; ++p) {
        if ((unsigned char)*p < 32 || *p == 127) {
            *p = ' ';
        }
    }
    while (*s == ' ') {
        ++s;
    }
    if (!*s) {
        return ws->source == DUPLEX_MIC ? 0 : fail("asr_empty");
    }
    ws->asr_final = 1;
    printf("[JD-WS] ASR final text=%s\n", s);
    return 0;
}

#if CC_JOY_DUPLEX
/* The documented last decimal component is the sequence within this WSS.
 * A high-water mark rejects late events without retaining an unbounded ID list. */
static int round_sequence(const char *id, unsigned *sequence)
{
    const char *p = strrchr(id, '_');
    if (!p || !*++p) {
        return -1;
    }
    unsigned value = 0;
    for (; *p; ++p) {
        if (*p < '0' || *p > '9' || value > (0xffffffffu - (unsigned)(*p - '0')) / 10) {
            return -1;
        }
        value = value * 10 + (*p - '0');
    }
    *sequence = value;
    return 0;
}

/* Compare the spoken reply with subsequent ASR when diagnosing acoustic echo.
 * Keep each log line short on the shared CPU and preserve UTF-8 boundaries. */
static void log_tts_subtitle(const cJSON *content)
{
    const cJSON *text = FIELD(FIELD(content, "eventData"), "text");
    if (!cJSON_IsString(text) || !text->valuestring[0]) {
        return;
    }
    const char *src = text->valuestring;
    char preview[73];
    unsigned n = 0;
    while (n < sizeof(preview) - 1 && src[n]) {
        unsigned char c = src[n];
        preview[n++] = c < 32 || c == 127 ? ' ' : (char)c;
    }
    while (n && ((unsigned char)src[n] & 0xc0) == 0x80) {
        --n;
    }
    preview[n] = '\0';
    printf("[JD-WS] TTS subtitle round=%u text=%s%s\n", ws->round_index,
           preview, src[n] ? "..." : "");
}

static int duplex_round(const cJSON *root, const cJSON *type, const cJSON *content, const cJSON *kind)
{
    if (string_eq(type, "PONG")) {
        ws->awaiting_pong = 0;
        return 0;
    }
    /* A preconnected device has no active local dialogue yet. In particular,
     * a server-side greeting must not open the playback gate before wake. */
    if (!cc_duplex_mic_active() || !ws->uploaded) {
        return 0;
    }
    if (string_eq(type, "ASR")) {
        return string_eq(FIELD(content, "textType"), "IS_FINAL") ? final_transcript(content) : 0;
    }
    if (string_eq(kind, "EMPTY_CONTENT") || string_eq(kind, "USER_AUDIT_FAIL")) {
        printf("[JD-WS] RX %s continue listening\n", kind->valuestring);
        return 0;
    }
    int interrupt = string_eq(kind, "CALL_AGENT_INTERRUPTED");
    int sentence = string_eq(kind, "TTS_SENTENCE_START");
    int start = string_eq(kind, "CALL_AGENT_START_EVENT");
    int tts = string_eq(kind, "TTS_COMPLETE");
    int complete = string_eq(kind, "COMPLETE");
    if (!interrupt && !sentence && !start && !tts && !complete) {
        return 0;
    }
    /* Raw binary messages carry no ID. A late or malformed subtitle closes
     * this gate until a subtitle for the current turn arrives. */
    if (sentence) {
        ws->accept_audio = 0;
    }
    const cJSON *round = FIELD(content, "roundId");
    const char *id = cJSON_IsString(round) ? round->valuestring : "";
    unsigned seq = 0;
    if (*id) {
        if (strlen(id) >= sizeof(ws->round_id) || round_sequence(id, &seq)) {
            return 0;
        }
        for (const char *p = id; *p; ++p) {
            if ((unsigned char)*p < 33 || (unsigned char)*p > 126) {
                return 0;
            }
        }
    }
    const cJSON *timestamp = FIELD(root, "t");
    double time_ms = cJSON_IsNumber(timestamp) ? timestamp->valuedouble : 0;
    if (interrupt) {
        /* Some notifications identify the new input round; some omit the ID.
         * Use server time to recognize a delayed, unlabelled interruption. */
        const cJSON *onset = FIELD(FIELD(content, "eventData"), "startTime");
        if (cJSON_IsNumber(onset) && onset->valuedouble > 0) {
            time_ms = onset->valuedouble;
        }
        int stop = ws->has_playback && (*id ? seq >= ws->playback_index :
                                       !time_ms || time_ms >= ws->playback_start_ms);
        int targets_current = ws->round_id[0] && (*id ? seq >= ws->round_index :
                              !time_ms || time_ms >= ws->round_start_ms) &&
                              (ws->has_playback ? ws->playback_index == ws->round_index :
                               ws->accept_audio || (*id && seq == ws->round_index));
        if (targets_current) {
            ws->interrupted = 1;
            ws->accept_audio = 0;
        }
        if (stop) {
            cc_reply_interrupt();
            ws->has_playback = 0;
        }
        printf("[JD-WS] RX CALL_AGENT_INTERRUPTED roundId=%s action=%s\n",
               *id ? id : "none", stop ? "abort_reply" : "continue");
        return 0;
    }
    if (!*id) {
        return 0;
    }
    if (!ws->round_id[0] || seq > ws->round_index) {
        if (!start && !sentence) {
            return 0;
        }
        strcpy(ws->round_id, id);
        ws->round_index = seq;
        ws->round_start_ms = time_ms;
        ws->reply_packets = ws->reply_bytes = 0;
        ws->accept_audio = ws->interrupted = ws->tts_done = ws->round_done = 0;
        printf("[JD-WS] roundId=%s\n", id);
    }
    if (strcmp(ws->round_id, id) || ws->interrupted) {
        return 0;
    }
    if (sentence) {
        ws->accept_audio = !ws->tts_done;
        if (ws->accept_audio) {
            log_tts_subtitle(content);
        }
    }
    if (tts && !ws->tts_done) {
        ws->tts_done = 1;
        ws->accept_audio = 0;
        if (ws->reply_packets && cc_reply_play()) {
            return fail("reply_play");
        }
    }
    if (complete && !ws->round_done) {
        ws->round_done = 1;
        printf("[JD-WS] RX COMPLETE roundId=%s packets=%u bytes=%u continue listening\n",
               id, ws->reply_packets, ws->reply_bytes);
    }
    return 0;
}

static int duplex_audio(void)
{
    /* S4 stops capture before release powers off the still-connected modem. */
    if (!ws->accept_audio || !cc_duplex_mic_active()) {
        return 0;
    }
    if (ws->has_playback && ws->playback_index != ws->round_index) {
        /* Leave a normal sealed reply playing up to the first new audio. */
        cc_reply_interrupt();
        ws->has_playback = 0;
    }
    if (!ws->message_size || cc_reply_append((unsigned char *)ws->message, ws->message_size)) {
        return fail("reply_packet");
    }
    ws->has_playback = 1;
    ws->playback_index = ws->round_index;
    ws->playback_start_ms = ws->round_start_ms;
    ++ws->reply_packets;
    ws->reply_bytes += ws->message_size;
    return 0;
}
#endif

static int round_message(const cJSON *type, const cJSON *content, const cJSON *kind)
{
    const cJSON *round = FIELD(content, "roundId");
    const char *id = cJSON_IsString(round) ? round->valuestring : "";
    if (strlen(id) >= sizeof(ws->round_id)) {
        return fail("round_id");
    }
    for (const char *p = id; *p; ++p) {
        if ((unsigned char)*p < 33 || (unsigned char)*p > 126) {
            return fail("round_id");
        }
    }
    if (string_eq(kind, "CALL_AGENT_INTERRUPTED")) {
        /* This notification targets TTS output. It must not claim the ID of the
         * uploaded question or cancel its input while there is no reply yet. */
        int other_round = *id && ws->round_id[0] && strcmp(id, ws->round_id);
        int has_reply = ws->agent_started || ws->reply_packets || ws->tts_done || ws->round_done;
        int stop = !other_round && has_reply;
        printf("[JD-WS] RX CALL_AGENT_INTERRUPTED roundId=%s uploaded=%u reply_packets=%u action=%s\n",
               *id ? id : "none", ws->uploaded, ws->reply_packets, stop ? "abort_reply" : "continue");
        return stop ? fail("round_interrupted") : 0;
    }
    if (*id) {
        if (ws->round_id[0] && strcmp(ws->round_id, id)) {
            return fail("round_id");
        }
        if (!ws->round_id[0]) {
            strcpy(ws->round_id, id);
            printf("[JD-WS] roundId=%s\n", id);
        }
    }
    if (string_eq(type, "AGENT") || string_eq(kind, "CALL_AGENT_START_EVENT") ||
        string_eq(kind, "TTS_SENTENCE_START")) {
        ws->agent_started = 1;
    }
    if (string_eq(type, "ASR") && string_eq(FIELD(content, "textType"), "IS_FINAL")) {
        return final_transcript(content);
    }
    if (!string_eq(type, "EVENT")) {
        return 0;
    }
    if (string_eq(kind, "EMPTY_CONTENT")) {
        return fail("empty_content");
    }
    if (string_eq(kind, "USER_AUDIT_FAIL")) {
        return fail("user_audit_fail");
    }
    int tts = string_eq(kind, "TTS_COMPLETE");
    int complete = string_eq(kind, "COMPLETE");
    if (!tts && !complete) {
        return 0;
    }
    if (ws->stage != WAIT_REPLY) {
        return fail("round_order");
    }
    ws->tts_done |= tts;
    ws->round_done |= complete;
    printf("[JD-WS] RX %s\n", kind->valuestring);
    if (!ws->tts_done || !ws->round_done) {
        return 0;
    }
    if (!ws->asr_final || !ws->reply_packets) {
        return fail(ws->asr_final ? "reply_empty" : "asr_missing");
    }
    unsigned char close[10] = {0};
    close[8] = 3;
    close[9] = 232; /* 1000, normal closure */
    if (send_frame(8, close, 2)) {
        return -1;
    }
    ws->stage = COMPLETE;
    printf("[JD-WS] ROUND received packets=%u bytes=%u\n", ws->reply_packets, ws->reply_bytes);
    return 1;
}

static int event(const cJSON *root)
{
    const cJSON *code = FIELD(root, "code");
    if (!cJSON_IsNumber(code) || code->valuedouble != 200) {
        if (cJSON_IsNumber(code)) {
            printf("[JD-WS] event rejected code=%d\n", code->valueint);
        }
        return fail("event_code");
    }
    const cJSON *type = FIELD(root, "contentType");
    const cJSON *content = FIELD(root, "content");
    const cJSON *kind = string_eq(type, "EVENT") ? FIELD(content, "eventType") : NULL;
    if (string_eq(kind, "REPEAT_CLIENT_SESSION")) {
        return fail("repeat_session");
    }
    int defaults = string_eq(kind, "CFG_BOT_EVENT");
    int updated = string_eq(kind, "SERVER_VOICE_CHAT_UPDATED");
    if (!defaults && !updated && ws->stage < UPLOAD) {
        return 0;
    }
    if (!string_eq(FIELD(root, "requestId"), ws->request_id)) {
#if CC_JOY_DUPLEX
        if (ws->source == DUPLEX_MIC && ws->stage == UPLOAD) {
            if (string_eq(kind, "TTS_SENTENCE_START")) {
                ws->accept_audio = 0;
            }
            return 0;
        }
#endif
        return fail("request_id");
    }
    if (!defaults && !updated) {
#if CC_JOY_DUPLEX
        if (ws->source == DUPLEX_MIC) {
            return duplex_round(root, type, content, kind);
        }
#endif
        return round_message(type, content, kind);
    }
    const cJSON *data = FIELD(content, "eventData");
    if (!cJSON_IsObject(data) || (defaults && ws->stage != WAIT_DEFAULT) ||
        (updated && ws->stage != WAIT_UPDATE)) {
        return fail("event_order");
    }
    if (defaults) {
        puts("[JD-WS] CFG_BOT_EVENT code=200\n");
        if (send_update()) {
            return -1;
        }
        ws->stage = WAIT_UPDATE;
        return 0;
    }
    const cJSON *audio = FIELD(data, "audio");
    const cJSON *out = FIELD(audio, "output");
    if (!opus_direction(audio, "input") || !opus_direction(audio, "output") ||
        !number_eq(FIELD(out, "frameSizeMs"), "20", 20) || !cJSON_IsTrue(FIELD(out, "enableOpusCbr"))) {
        return fail("opus_configuration");
    }
    ws->stage = UPLOAD;
    puts("[JD-WS] PASS SERVER_VOICE_CHAT_UPDATED code=200 input=opus/16000 output=opus/16000 frame_ms=20 cbr=true binary=true\n");
    if (ws->source == DUPLEX_MIC) {
        puts("[JD-WS] DUPLEX READY mode=cloud_vad frame_ms=20\n");
        return 0;
    }
    printf("[JD-WS] TX question packets=%u frame_ms=%u source=%s\n",
           ws->packet_count, ws->frame_ms, ws->source == RECORDED_MIC ? "live_mic" : "fixed_question");
    return 0;
}

/* Bound cJSON's recursive parse and delete depth on the application task stack. */
static int parse_event(void)
{
    int depth = 0, quoted = 0;
    for (unsigned i = 0; i < ws->message_size; ++i) {
        char c = ws->message[i];
        if (quoted && c == '\\') {
            ++i;
        } else if (c == '"') {
            quoted = !quoted;
        } else if (!quoted && (c == '{' || c == '[')) {
            if (++depth > 12) {
                return fail("json_depth");
            }
        } else if (!quoted && (c == '}' || c == ']')) {
            if (--depth < 0) {
                return fail("json");
            }
        }
    }
    ws->message[ws->message_size] = 0;
    cJSON *root = cJSON_ParseWithLengthOpts(ws->message, ws->message_size + 1, NULL, 1);
    if (!root) {
        return fail("json");
    }
    int rc = event(root);
    cJSON_Delete(root);
    return rc;
}

static int finish_frame(void)
{
    switch (ws->opcode) {
    case 1:
    case 2:
    case 0:
        if (ws->fin) {
            int rc = 0;
            if (ws->message_opcode == 2) {
#if CC_JOY_DUPLEX
                if (ws->source == DUPLEX_MIC && ws->stage == UPLOAD) {
                    rc = duplex_audio();
                } else
#endif
                {
                    if (ws->stage != WAIT_REPLY || ws->tts_done) {
                        return fail("reply_order");
                    }
                    if (!ws->message_size || cc_reply_append((unsigned char *)ws->message, ws->message_size)) {
                        return fail("reply_packet");
                    }
                    ++ws->reply_packets;
                    ws->reply_bytes += ws->message_size;
                }
            } else {
                rc = parse_event();
            }
            ws->message_size = 0;
            ws->message_opcode = 0;
            return rc;
        }
        break;
    case 8:
        if (ws->frame_size >= 2) {
            printf("[JD-WS] peer close code=%u\n", ws->control[8] * 256u + ws->control[9]);
        }
        return fail("peer_close");
    case 9:
        return send_frame(10, ws->control, ws->frame_size);
    }
    return 0;
}

static int frame_byte(unsigned char byte)
{
    if (ws->head_used < 2 ||
        (ws->head_used < 4 && (ws->head[1] & 127) == 126)) {
        ws->head[ws->head_used++] = byte;
        if (ws->head_used == 1) {
            return 0;
        }
        unsigned first = ws->head[0], length = ws->head[1];
        ws->fin = first >> 7;
        ws->opcode = first & 15;
        if ((first & 0x70) || (length & 0x80) || length == 127) {
            return fail("frame_header");
        }
        if (length == 126 && ws->head_used < 4) {
            return 0;
        }
        ws->frame_size = length == 126 ? ws->head[2] * 256u + ws->head[3] : length;
        if (length == 126 && ws->frame_size < 126) {
            return fail("frame_length");
        }
        if (ws->opcode >= 8) {
            if (ws->opcode > 10 || !ws->fin || ws->frame_size > CONTROL_MAX ||
                (ws->opcode == 8 && ws->frame_size == 1)) {
                return fail("control_frame");
            }
        } else {
            if (ws->opcode > 2 || (ws->opcode == 0) != (ws->message_opcode != 0) ||
                ws->frame_size > MESSAGE_MAX - ws->message_size) {
                return fail("data_frame");
            }
            if (ws->opcode != 0) {
                ws->message_opcode = ws->opcode;
            }
        }
        ws->received = 0;
        if (ws->frame_size) {
            return 0;
        }
    } else {
        if (ws->opcode < 8) {
            if (ws->message_opcode == 1 && !byte) {
                return fail("json");
            }
            ws->message[ws->message_size++] = byte;
        } else {
            ws->control[8 + ws->received] = byte;
        }
        if (++ws->received < ws->frame_size) {
            return 0;
        }
    }
    ws->head_used = 0;
    return finish_frame();
}

int cc_ws_feed(const unsigned char *data, unsigned len)
{
    if (!ws || failure || (!data && len)) {
        return -1;
    }
    if (ws->stage == COMPLETE) {
        return 1;
    }
    for (unsigned i = 0; i < len; ++i) {
        if (ws->stage == WAIT_HTTP) {
            unsigned char c = data[i];
            if (ws->message_size == MESSAGE_MAX || !c) {
                return fail("http_headers");
            }
            ws->message[ws->message_size++] = c;
            if (ws->message_size >= 4 && !memcmp(ws->message + ws->message_size - 4, "\r\n\r\n", 4)) {
                ws->message[ws->message_size] = 0;
                if (accept_http()) {
                    return -1;
                }
            }
        } else {
            int rc = frame_byte(data[i]);
            if (rc) {
                return rc;
            }
        }
    }
    return 0;
}
#endif
