#include "app_config.h"
#include "system/includes.h"
#include "chechong_https.h"
#include "chechong_joy_config.h"

/* Fixed endpoint: JSON cannot change Host, inject headers or AT commands.
 * JoyInside uses sockets 1/2, TLS context 1. This client uses socket 3/TLS 2.
 * ML307Y manual: the explicit MSSLCFG sni option is MR880A-only. Use hostname
 * opening and strict CA/time checks; ML307Y SNI/hostname behaviour needs field
 * validation. Never silently downgrade verification to make a test pass.
 */
/* A separate build-time control target keeps its host/path/CA together.
 * Both native probes POST only {}; mode 2 restores the scenic endpoint. */
#if CC_HTTPS_TEST_ENABLE == 3
#define HTTP_HOST "httpbin.io"
#define HTTP_PATH "/post"
#define CA_FILE "cc_amazon1_v1.cer"
#include "chechong_https_test_ca.inc"
#else
#define HTTP_HOST "wx.aidaoyou.com.cn"
#define HTTP_PATH "/api.aspx?service=scenic_bt"
#define CA_FILE "cc_certum_v1.cer"
#include "chechong_https_ca.inc"
#endif
#if CC_HTTPS_TEST_ENABLE == 4 || CC_SCENIC_DIALOG_ACTIVE
#define NATIVE_ORIGIN "http://" HTTP_HOST ":8001"
#define NATIVE_TLS 0
#else
#define NATIVE_ORIGIN "https://" HTTP_HOST ":443"
#define NATIVE_TLS 1
#endif
#define HTTP_SOCKET 3
#define TLS_CONTEXT 2
#define SEND_BYTES 96U
#define HEADER_LIMIT 8192U
#define WIRE_LIMIT 32768U
#define COMMAND_MS 5000U
#define OPEN_MS 30000U
#define RESPONSE_MS 30000U
/* Native POST response deadline, measured from MHTTPREQUEST submission. */
#define NATIVE_RESPONSE_MS 4000U
#define NATIVE_DOWNLOAD_RESPONSE_MS 60000U
#define NATIVE_DOWNLOAD_MAX (512U * 1024U)
#define NATIVE_DOWNLOAD_RANGE (200U * 1024U)
#define NATIVE_DOWNLOAD_BUFFER 256U
#define NATIVE_DOWNLOAD_FRAGMENT 512U
#define NATIVE_DOWNLOAD_INTERVAL_MS 1U
#define TOTAL_MS 120000U

enum { H_LIST, H_WRITE, H_READ, H_SET, H_VERIFY, H_OPEN, H_SEND, H_REPLY, H_CLOSE, H_DONE };
enum { N_CREATE = H_DONE + 1, N_SSL, N_SSL_VERIFY, N_CACHE, N_ENCODING,
       N_HEADER, N_TYPE, N_TIMEOUT, N_CID, N_NORMAL, N_CONTENT, N_REQUEST,
       N_WAIT, N_READ_HEADER, N_READ_BODY, N_TERM, N_DELETE, N_ECHO,
       N_CIPHER_LIST, N_CIPHER_CURRENT, N_FRAGMENT };
enum { P_STATUS, P_HEADERS, P_FIXED, P_CLOSE, P_CHUNK_SIZE, P_CHUNK, P_CHUNK_CR, P_CHUNK_LF, P_TRAILER, P_DONE };
struct exchange {
    unsigned state, setting, started, command_at, response_at;
    unsigned request_size, sent, sending, status, body_size, headers, wire;
    unsigned parser, remaining, line_used, interim, ca_read, ca_left, hex_left;
    u8 pending, ack, payload, prompt, ca_sent, listed, peer_closed, closed, poison;
    u8 has_length, chunked, cr, hex_high, request_started, open_requested;
    u8 native, native_event, native_owned, native_deleted, native_input_sent;
    u8 native_download, native_tls;
    u8 download_range, download_append;
    u8 native_read_seen;
    u8 stream_header_seen, stream_body_seen, stream_body, stream_final;
    int native_id;
    unsigned native_error, native_header_size, native_body_size;
    unsigned native_header_read, native_raw_left, native_read_requested, native_raw_count;
    unsigned data_ms, data_max_age;
    unsigned download_written, download_buffered, download_reported;
    unsigned download_range_start, download_range_end;
    unsigned download_frames, download_write_ms, download_write_max_ms;
    FILE *download_file;
    char download_path[128];
    char native_origin[160];
    char native_path[384];
    u8 download_buffer[NATIVE_DOWNLOAD_BUFFER];
    char command[256];
    char request[CC_HTTPS_REQUEST_MAX + 384];
    char line[1025];
    char body[CC_HTTPS_BODY_MAX + 1];
    const char *error;
};
static struct exchange *http;
static int (*send_at)(const unsigned char *, unsigned);
static u8 tombstone, reset_required;
static const struct { const char *key, *value; int socket; } settings[] = {
    { "auth", "1", 0 }, { "version", "3", 0 }, { "negotime", "10", 0 },
    { "ignorestamp", "0", 0 }, { "ignoreverify", "0", 0 },
    { "session", "0", 0 }, { "cert", "\"" CA_FILE "\"", 0 },
    { "ssl", "1,2", 1 }, { "encoding", "1,1", 1 }, { "autofree", "0", 1 },
};
static const char *stage_name(unsigned state)
{
    static const char *const names[] = {
        "ca_list", "ca_write", "ca_read", "tls_set", "tls_verify",
        "tls_open", "request_send", "response_wait", "socket_close", "done",
        "native_create", "native_ssl", "native_ssl_verify", "native_cache", "native_encoding",
        "native_header", "native_type", "native_timeout", "native_cid", "native_normal",
        "native_content", "native_post", "native_wait", "native_read_header", "native_read_body",
        "native_term", "native_delete", "native_echo_off",
        "native_cipher_list", "native_cipher_current", "native_fragment"
    };
    return state < sizeof(names) / sizeof(names[0]) ? names[state] : "unknown";
}
static void fail(const char *why) { if (http && !http->error) http->error = why; }
static int poisoned(const char *why) { fail(why); http->poison = reset_required = 1; return 2; }
static const char *space(const char *p) { while (*p == ' ' || *p == '\t') p++; return p; }
static int number(const char **cursor, unsigned max, unsigned *out)
{
    const char *p = space(*cursor); unsigned n = 0;
    if (*p < '0' || *p > '9') return 0;
    while (*p >= '0' && *p <= '9') {
        unsigned d = *p++ - '0';
        if (d > max || n > (max - d) / 10) return 0;
        n = n * 10 + d;
    }
    *cursor = space(p); *out = n; return 1;
}
static int ci(const char *a, const char *b)
{
    while (*a && *b) {
        char c = *a++; if (c >= 'A' && c <= 'Z') c += 32;
        if (c != *b++) return 0;
    }
    return *a == *b;
}
static int finish_line(void)
{
    char *s = http->line;
    if (http->parser == P_STATUS) {
        if (http->line_used < 12 || (strncmp(s,"HTTP/1.1 ",9) && strncmp(s,"HTTP/1.0 ",9)) ||
            s[9] < '1' || s[9] > '5' || s[10] < '0' || s[10] > '9' || s[11] < '0' || s[11] > '9' ||
            (s[12] && s[12] != ' ')) return -1;
        http->status = (s[9]-'0')*100 + (s[10]-'0')*10 + s[11]-'0';
        http->parser = P_HEADERS; return 0;
    }
    if (http->parser == P_CHUNK_SIZE) {
        unsigned n = 0, digits = 0; char *p = s;
        while (*p && *p != ';') {
            unsigned d = *p >= '0' && *p <= '9' ? *p-'0' : *p >= 'a' && *p <= 'f' ? *p-'a'+10 : *p >= 'A' && *p <= 'F' ? *p-'A'+10 : 16;
            if (d == 16 || n > (CC_HTTPS_BODY_MAX-d)/16) return -1;
            n=n*16+d; p++; digits++;
        }
        if (!digits || n > CC_HTTPS_BODY_MAX-http->body_size) return -1;
        http->remaining=n; http->parser=n ? P_CHUNK : P_TRAILER; return 0;
    }
    if (!*s) {
        if (http->parser == P_TRAILER) { http->parser=P_DONE; return 0; }
        if (http->status < 200) {
            if (http->status == 101 || ++http->interim > 4 || http->has_length || http->chunked) return -1;
            http->status=0; http->parser=P_STATUS; return 0;
        }
        if (http->status == 204 || http->status == 304) {
            if (http->chunked || (http->has_length && http->remaining)) return -1;
            http->parser=P_DONE;
        } else http->parser=http->chunked ? P_CHUNK_SIZE : http->has_length ? (http->remaining ? P_FIXED : P_DONE) : P_CLOSE;
        return 0;
    }
    char *v = strchr(s, ':');
    if (!v || v==s) return -1;
    for (char *p=s;p<v;p++) {
        if (!((*p>='a' && *p<='z') || (*p>='A' && *p<='Z') || (*p>='0' && *p<='9') || strchr("!#$%&'*+-.^_`|~",*p))) return -1;
    }
    *v++=0; v=(char *)space(v); char *end=v+strlen(v);
    while (end>v && (end[-1]==' ' || end[-1]=='\t')) *--end=0;
    if (ci(s,"content-length")) {
        const char *p=v;
        if (http->parser==P_TRAILER || http->has_length || http->chunked || !number(&p,CC_HTTPS_BODY_MAX,&http->remaining) || *p) return -1;
        http->has_length=1;
    } else if (ci(s,"transfer-encoding")) {
        if (http->parser==P_TRAILER || http->has_length || http->chunked || !ci(v,"chunked")) return -1;
        http->chunked=1;
    } else if (ci(s,"content-encoding") && !ci(v,"identity")) return -1;
    return 0;
}
static void response_byte(u8 c)
{
    if (http->error) return;
    if (++http->wire > WIRE_LIMIT || http->parser==P_DONE) { fail("http_extra_or_wire_limit");return; }
    if (http->parser==P_CHUNK_CR || http->parser==P_CHUNK_LF) {
        if (c!=(http->parser==P_CHUNK_CR ? '\r' : '\n')) { fail("http_chunk_ending");return; }
        http->parser=c=='\r' ? P_CHUNK_LF : P_CHUNK_SIZE; return;
    }
    if (http->parser==P_FIXED || http->parser==P_CLOSE || http->parser==P_CHUNK) {
        if (!c || http->body_size>=CC_HTTPS_BODY_MAX) { fail("http_body_limit_or_nul");return; }
        http->body[http->body_size++]=c; http->body[http->body_size]=0;
        if (http->parser!=P_CLOSE && !--http->remaining) http->parser=http->parser==P_CHUNK ? P_CHUNK_CR : P_DONE;
        return;
    }
    if (++http->headers>HEADER_LIMIT) { fail("http_headers_limit");return; }
    if (http->cr) {
        http->cr=0;
        if (c!='\n') { fail("http_crlf");return; }
        http->line[http->line_used]=0;
        if (finish_line()) fail("http_status_header_or_chunk");
        http->line_used=0;
    } else if (c=='\r') http->cr=1;
    else if ((c<32 && c!='\t') || c>126 || http->line_used>=sizeof(http->line)-1) fail("http_line");
    else http->line[http->line_used++]=c;
}
void cc_https_bind(int (*send)(const unsigned char *, unsigned))
{
    send_at=send; tombstone=reset_required=0;
}
int cc_https_busy(void) { return http && http->state!=H_DONE; }
int cc_https_post_json(const char *json, unsigned size)
{
    if (!send_at || reset_required) return -2;
    if (http || !json || !size || size>CC_HTTPS_REQUEST_MAX || memchr(json,0,size)) return -1;
    http=zalloc(sizeof(*http)); if (!http) return -1;
    int n=snprintf(http->request,sizeof(http->request),"POST " HTTP_PATH " HTTP/1.1\r\nHost: " HTTP_HOST "\r\nContent-Type: application/json; charset=utf-8\r\nAccept-Encoding: identity\r\nConnection: close\r\nContent-Length: %u\r\n\r\n",size);
    if (n<0 || (unsigned)n+size>sizeof(http->request)) { free(http);http=NULL;return -1; }
    memcpy(http->request+n,json,size); http->request_size=n+size;
    http->state=H_LIST;http->started=timer_get_ms(); tombstone=1; return 0;
}
int cc_https_native_post_json(const char *json, unsigned size)
{
    if (!send_at || reset_required) return -2;
    if (http || !json || !size || size>CC_HTTPS_REQUEST_MAX || memchr(json,0,size)) return -1;
    http=zalloc(sizeof(*http));
    if (!http) return -1;
    http->native=1;http->native_id=-1;
    memcpy(http->request,json,size);http->request_size=size;
    http->state=N_ECHO;http->started=timer_get_ms();
    /* No raw socket is opened. HTTP instance IDs are allocated by the modem. */
    printf("[HTTP][HTTPS-NATIVE] BEGIN origin=" NATIVE_ORIGIN " ssl=%u context=%u body_bytes=%u\n",(unsigned)NATIVE_TLS,(unsigned)TLS_CONTEXT,size);
    return 0;
}
int cc_https_native_probe_start(void)
{
    return cc_https_native_post_json("{}",2);
}
static int native_parse_url(const char *url, char *origin, unsigned origin_size,
                            char *path, unsigned path_size, u8 *tls)
{
    const char *host, *slash;
    unsigned n;
    if (!url || !origin || !path || !tls) return -1;
    if (!strncmp(url, "https://", 8)) { host = url + 8; *tls = 1; }
    else if (!strncmp(url, "http://", 7)) { host = url + 7; *tls = 0; }
    else return -1;
    slash = strchr(host, '/');
    n = slash ? (unsigned)(slash - url) : (unsigned)strlen(url);
    if (n >= origin_size || n <= (unsigned)(host - url)) return -1;
    memcpy(origin, url, n); origin[n] = 0;
    if (!slash || !slash[0]) { if (path_size < 2) return -1; path[0] = '/'; path[1] = 0; }
    else { if (strlen(slash) >= path_size) return -1; strcpy(path, slash); }
    return 0;
}
int cc_https_native_get_file_range(const char *url, const char *path,
                                  unsigned start, unsigned end, int append)
{
    u8 tls;
    char origin[160], request_path[384];
    if (!send_at || reset_required || http || !url || !path || !*path ||
        native_parse_url(url, origin, sizeof(origin), request_path, sizeof(request_path), &tls)) return -1;
    http = zalloc(sizeof(*http));
    if (!http) return -1;
    if (strlen(path) >= sizeof(http->download_path)) { free(http); http = NULL; return -1; }
    strcpy(http->native_origin, origin); strcpy(http->native_path, request_path);
    if (end < start || end - start + 1U > NATIVE_DOWNLOAD_RANGE) {
        free(http); http = NULL; return -1;
    }
    /* rec_sdfile supports write/create and read/open; it does not implement a+
     * append semantics. Reopen the existing recording file as r+ and seek to
     * its end before writing the next HTTP range. */
    http->download_file = fopen(path, append ? "r+" : "w+");
    if (!http->download_file) { free(http); http = NULL; return -1; }
    if (append && fseek(http->download_file, 0, SEEK_END)) {
        printf("[HTTP][HTTPS-NATIVE] append seek failed path=%s\n", path);
        fclose(http->download_file); free(http); http = NULL; return -1;
    }
    printf("[HTTP][HTTPS-NATIVE] file open mode=%s append=%u\n",
           append ? "r+" : "w+", (unsigned)append);
    strcpy(http->download_path, path);
    http->native = 1; http->native_download = 1; http->native_tls = tls; http->native_id = -1;
    http->download_range = 1; http->download_append = append ? 1 : 0;
    http->download_range_start = start; http->download_range_end = end;
    http->state = N_ECHO; http->started = timer_get_ms();
    printf("[HTTP][HTTPS-NATIVE] DOWNLOAD BEGIN origin=%s path=%s tls=%u\n",
           http->native_origin, http->native_path, (unsigned)tls);
    printf("[HTTP][HTTPS-NATIVE] receive=stream cached=0 fragment=%u interval_ms=%u range=%u-%u append=%u max_bytes=%u\n",
           NATIVE_DOWNLOAD_FRAGMENT, NATIVE_DOWNLOAD_INTERVAL_MS, start, end,
           (unsigned)http->download_append, NATIVE_DOWNLOAD_MAX);
    return 0;
}
int cc_https_native_get_file(const char *url, const char *path)
{
    int rc = cc_https_native_get_file_range(url, path, 0,
                                            NATIVE_DOWNLOAD_RANGE - 1U, 0);
    if (!rc) {
        /* One-shot mode deliberately omits Range and accepts the server's
         * complete 200 response. The max range only sizes the local request
         * object; the streamed response is still bounded by MAX. */
        http->download_range = 0;
        printf("[HTTP][HTTPS-NATIVE] full download mode; no Range header\n");
    }
    return rc;
}
int cc_https_is_file_download(void)
{
    return http && http->native && http->native_download;
}
unsigned cc_https_native_stream_written(void)
{
    if (!http || !http->native_download) return 0;
    return http->download_written;
}

int cc_https_native_stream_done(void)
{
    if (!http || !http->native_download) return 0;
    return http->state == H_DONE;
}

int cc_https_native_stream_failed(void)
{
    return http && http->native_download && http->state == H_DONE && http->error != NULL;
}
int cc_https_native_post_json_fresh(const char *json, unsigned size,
                                   unsigned captured_ms, unsigned max_age_ms)
{
    if (!max_age_ms) return -1;
    int rc=cc_https_native_post_json(json,size);
    if (!rc) { http->data_ms=captured_ms;http->data_max_age=max_age_ms; }
    return rc;
}
static int download_flush(void)
{
    if (!http || !http->download_file || !http->download_buffered) return 0;
    if (http->error) return -1;
    unsigned write_at = timer_get_ms();
    unsigned written = fwrite(http->download_file, http->download_buffer, http->download_buffered);
    unsigned elapsed = timer_get_ms() - write_at;
    http->download_write_ms += elapsed;
    if (elapsed > http->download_write_max_ms) http->download_write_max_ms = elapsed;
    if (written != http->download_buffered) {
        fail("download_file_write"); return -1;
    }
    http->download_written += http->download_buffered;
    http->download_buffered = 0;
    return 0;
}
static void download_close(void)
{
    if (!http || !http->download_file) return;
    download_flush();
    fclose(http->download_file);
    http->download_file = NULL;
}
int cc_https_get_result(struct cc_https_result *out)
{
    if (!out) return -1;
    memset(out,0,sizeof(*out));
    if (!http || http->state!=H_DONE) return 0;
    out->ready=1;out->status=http->status;
    out->length=http->native_download ? http->download_written : http->body_size;
    out->body=http->native_download ? NULL : http->body;
    out->error=http->error;return 1;
}
void cc_https_release(void)
{
    if (http && http->state==H_DONE) { download_close(); memset(http,0,sizeof(*http));free(http);http=NULL; }
}
void cc_https_unbind(const char *reason)
{
    send_at=NULL;
    if (cc_https_busy()) {
        fail(reason ? reason : "modem_offline");http->state=H_DONE;
        http->pending=http->ack=0;
        http->ca_left=http->hex_left=http->native_raw_left=0;
        printf("[HTTP][HTTPS] ABORT status=%u bytes=%u error=%s reset_required=%u\n",
               http->status,http->body_size,http->error,(unsigned)reset_required);
    }
}
int cc_https_owns_socket(int id) { return id==HTTP_SOCKET && tombstone; }
int cc_https_prompt(u8 c)
{
    if (cc_https_busy() && http->native && http->state==N_CONTENT &&
        http->pending && !http->native_input_sent && c=='>') {
        http->prompt=1;return 1;
    }
    if (!http || http->state!=H_WRITE || !http->pending || http->ca_sent || c!='>') return 0;
    http->prompt=1; return 1;
}
int cc_https_cert_header(const char *line)
{
    if (!http || http->state!=H_READ || !http->pending || strncmp(line,"+MSSLCERTRD:",12)) return 0;
    const char *p=line+12;unsigned n;
    if (!number(&p,8192,&n) || *p) { poisoned("ca_header");return 1; }
    http->ca_left=n;http->ca_read=0;http->payload=1;
    if (n!=sizeof(scenic_ca)-1) fail("ca_read_length");
    return 1;
}
int cc_https_cert_byte(u8 c)
{
    if (!http || !http->ca_left) return 0;
    if (http->ca_read>=sizeof(scenic_ca)-1 || c!=(u8)scenic_ca[http->ca_read]) fail("ca_read_mismatch");
    http->ca_read++;http->ca_left--;return 1;
}
int cc_https_native_read_header(const char *line)
{
    if (!cc_https_busy() || !http->native || !http->pending ||
        (http->state!=N_READ_HEADER && http->state!=N_READ_BODY) ||
        strncmp(line,"+MHTTPREAD:",11)) return 0;
    /* Owner probes at commas. Only the fourth numeric field ends this prefix;
     * the following data is binary/UTF-8, not a newline-delimited AT reply. */
    unsigned commas=0;
    for (const char *q=line;*q;q++) commas+=*q==',';
    if (commas!=3) return 0;
    const char *p=line+11;unsigned id,type,unread,count;
    if (!number(&p,3,&id) || *p++!=',' || !number(&p,1,&type) || *p++!=',' ||
        !number(&p,8192,&unread) || *p++!=',' || !number(&p,8192,&count) || *p ||
        (int)id!=http->native_id || type!=(unsigned)(http->state==N_READ_BODY) ||
        http->native_read_seen) {
        poisoned("native_read_header");return 1;
    }
    http->native_read_seen=1;
    http->native_raw_left=count;http->native_raw_count=count;
    unsigned total=type?http->native_body_size:http->native_header_size;
    unsigned read=type ? (http->native_download ? http->download_written + http->download_buffered : http->body_size) : http->native_header_read;
    if (!count || count>http->native_read_requested || count>total-read || unread!=total-read-count) {
        poisoned("native_read_length");
    }
    printf("[HTTP][HTTPS-NATIVE] READ id=%u type=%u unread=%u bytes=%u\n",id,type,unread,count);
    return 1;
}
/* Non-cached MHTTPURC payloads are length-delimited, never text lines.
 * Called by the UART owner at the comma immediately before raw data. */
static void stream_payload_end(void)
{
    if (!http->stream_body || http->error) return;
    unsigned received = http->download_written + http->download_buffered;
    if (received - http->download_reported >= 8192U || http->stream_final) {
        http->download_reported = received;
        printf("[HTTP][HTTPS-NATIVE] stream received=%u total=%u frames=%u elapsed_ms=%u write_ms=%u write_max_ms=%u\n",
               received, http->native_body_size, http->download_frames,
               timer_get_ms() - http->started, http->download_write_ms,
               http->download_write_max_ms);
    }
    if (http->stream_final) {
        download_flush();
        http->native_event = 1;
    }
}
int cc_https_native_stream_header(const char *line)
{
    if (!cc_https_busy() || !http->native_download || !http->native_owned ||
        strncmp(line, "+MHTTPURC:", 10)) return 0;
    const char *p = space(line + 10);
    int body = !strncmp(p, "\"content\",", 10);
    int header = !strncmp(p, "\"header\",", 9);
    if (!body && !header) return 0;
    unsigned commas = 0;
    for (const char *q = p; *q; q++) commas += *q == ',';
    if (commas != (body ? 4U : 3U)) return 0;
    p += body ? 10 : 9;
    unsigned id, value, sum = 0, length;
    if (!number(&p, 3, &id)) { poisoned("stream_id"); return 1; }
    if ((int)id != http->native_id) return 0;
    if (*p++ != ',' || !number(&p, body ? NATIVE_DOWNLOAD_MAX : 599U, &value) ||
        *p++ != ',' || !number(&p, body ? NATIVE_DOWNLOAD_MAX : HEADER_LIMIT, &sum)) {
        poisoned("stream_prefix"); return 1;
    }
    if (body) {
        if (*p++ != ',' || !number(&p, NATIVE_DOWNLOAD_FRAGMENT, &length) || *p) {
            poisoned("stream_fragment_length"); return 1;
        }
    } else {
        length = sum;
        if (*p || !length) { poisoned("stream_header_length"); return 1; }
    }
    /* Drain complete announced payloads even during abort/cleanup. */
    http->native_raw_left = http->native_raw_count = length;
    http->stream_body = body;
    http->stream_final = 0;
    http->response_at = timer_get_ms();
    if (http->error || http->state == N_TERM || http->state == N_DELETE) return 1;
    if ((http->state != N_REQUEST && http->state != N_WAIT) || http->native_event) {
        fail("stream_event_state"); return 1;
    }
    if (header) {
        if (http->stream_header_seen || value < 200) {
            fail("stream_header_order"); return 1;
        }
        http->stream_header_seen = 1;
        http->status = value;
        http->native_header_size = length;
        printf("[HTTP][HTTPS-NATIVE] stream header status=%u bytes=%u\n", value, length);
        if (value < 200 || value >= 300 || (http->download_range && value != 206))
            fail(http->download_range ? "download_range_status" : "download_http_status");
    } else {
        unsigned received = http->download_written + http->download_buffered;
        if (!http->stream_header_seen ||
            (http->stream_body_seen && value != http->native_body_size) ||
            sum < received || sum - received != length ||
            (value && (sum > value || !length)) ||
            received > NATIVE_DOWNLOAD_MAX - length) {
            fail("stream_body_length_or_order"); return 1;
        }
        http->stream_body_seen = 1;
        http->download_frames++;
        http->native_body_size = value;
        /* content_len=0: chunked response ends with a zero-length URC. */
        http->stream_final = value ? sum == value : length == 0;
        if (!length) stream_payload_end();
    }
    return 1;
}
int cc_https_native_read_byte(u8 c)
{
    if (!cc_https_busy() || !http->native_raw_left) return 0;
    http->native_raw_left--;
    if (!http->poison && !http->error) {
        int body = http->native_download ? http->stream_body : http->state == N_READ_BODY;
        if (body) {
            if (http->native_download) {
                if (http->download_written + http->download_buffered >= NATIVE_DOWNLOAD_MAX)
                    fail("download_body_limit");
                else {
                    http->download_buffer[http->download_buffered++] = c;
                    if (http->download_buffered == sizeof(http->download_buffer)) download_flush();
                }
            } else if (!c || http->body_size >= CC_HTTPS_BODY_MAX) fail("native_body_nul_or_limit");
            else { http->body[http->body_size++] = c; http->body[http->body_size] = 0; }
        } else {
            http->native_header_read++;
            /* Header bytes only: never print the MP3 binary payload. */
            if (http->native_download) {
                if (c == '\n') {
                    http->line[http->line_used] = 0;
                    printf("[HTTP][HTTPS-NATIVE] response header: %s\n", http->line);
                    http->line_used = 0;
                } else if (c != '\r' && http->line_used < sizeof(http->line) - 1U) {
                    http->line[http->line_used++] = (c >= 32 && c < 127) ? c : '?';
                }
            }
        }
    }
    if (http->native_download && !http->native_raw_left) stream_payload_end();
    return 1;
}
static const char *native_error_name(unsigned n)
{
    switch (n) {
    case 1:return "dns_failed";case 2:return "server_connect_failed";
    case 3:return "server_connect_timeout";case 4:return "ssl_handshake_failed";
    case 5:return "abnormal_disconnect";case 6:return "response_timeout";
    case 7:return "response_parse_failed";case 8:return "cache_full";
    case 9:return "data_lost";case 10:return "file_write_failed";
    default:return "unknown_module_error";
    }
}
static int native_line(const char *line)
{
    if (!cc_https_busy() || !http->native) return 0;
    /* Read-only diagnostics run before the probe. Keep the module's raw
     * capability/current-setting replies; these are not negotiated results. */
    if (http->pending && http->state==N_CIPHER_LIST && !strncmp(line,"+MSSLCIPHER:",12)) {
        printf("[HTTP][HTTPS-DIAG] supported reply=%s\n",line);
        http->payload=1;return 1;
    }
    if (http->pending && http->state==N_CIPHER_CURRENT && !strncmp(line,"+MSSLCFG:",9)) {
        printf("[HTTP][HTTPS-DIAG] configured reply=%s\n",line);
        http->payload=1;return 1;
    }
    if (http->state==N_CREATE && http->pending && !strncmp(line,"+MHTTPCREATE:",13)) {
        const char *p=line+13;unsigned id;
        if (!number(&p,3,&id) || *p || http->native_id>=0) poisoned("native_create_result");
        else {
            http->native_id=id;http->native_owned=1;http->payload=1;
            printf("[HTTP][HTTPS-NATIVE] CREATED id=%u\n",id);
        }
        return 1;
    }
    if (http->state==N_SSL_VERIFY && http->pending && !strncmp(line,"+MHTTPCFG:",10)) {
        const char *p=space(line+10);unsigned id,enabled,context;
        if (strncmp(p,"\"ssl\",",6)) { fail("native_ssl_readback");return 1; }
        p+=6;
        if (!number(&p,3,&id) || *p++!=',' || !number(&p,1,&enabled) ||
            (int)id!=http->native_id || enabled!=(http->native_download ? http->native_tls : NATIVE_TLS)) {
            fail("native_ssl_readback");return 1;
        }
        /* Disabled SSL may omit the unused context ID on readback. */
        if (*p==',') {
            p++;
            if (!number(&p,5,&context) || ((http->native_download ? http->native_tls : NATIVE_TLS) && context!=TLS_CONTEXT)) {
                fail("native_ssl_readback");return 1;
            }
        } else if (NATIVE_TLS) { fail("native_ssl_readback");return 1; }
        if (*p) fail("native_ssl_readback");else http->payload=1;
        return 1;
    }
    /* Empty content URCs may end at CR/LF without a data comma. */
    if (cc_https_native_stream_header(line)) return 1;
    if (!strncmp(line,"+MHTTPURC:",10)) {
        const char *p=space(line+10);int recv=!strncmp(p,"\"recv\",",7);
        int err=!strncmp(p,"\"err\",",6);
        if (!recv && !err) { fail("native_unexpected_urc");return 1; }
        p+=recv?7:6;unsigned id,value;
        if (!number(&p,3,&id)) { poisoned("native_urc_id");return 1; }
        if ((int)id!=http->native_id) return 0;
        if (*p++!=',' || !number(&p,recv?599:255,&value)) { fail("native_urc_format");return 1; }
        if (http->state==N_TERM || http->state==N_DELETE) return 1; /* Final URC after cancellation. */
        if ((http->state!=N_REQUEST && http->state!=N_WAIT) || http->native_event) {
            fail("native_event_conflict");return 1;
        }
        if (err) {
            if (!value || *p) fail("native_error_format");
            else {
                http->native_error=value;http->native_event=1;
                fail(native_error_name(value));
                printf("[HTTP][HTTPS-NATIVE] URC err id=%u code=%u reason=%s\n",id,value,native_error_name(value));
                if (http->native_download) {
                    unsigned received = http->download_written + http->download_buffered;
                    printf("[HTTP][HTTPS-NATIVE] disconnect range=%u-%u total=%u received=%u missing=%u buffered=%u raw_left=%u frames=%u idle_ms=%u elapsed_ms=%u write_ms=%u write_max_ms=%u\n",
                           http->download_range_start, http->download_range_end,
                           http->native_body_size, received,
                           http->native_body_size > received ? http->native_body_size - received : 0,
                           http->download_buffered, http->native_raw_left, http->download_frames,
                           timer_get_ms() - http->response_at, timer_get_ms() - http->started,
                           http->download_write_ms, http->download_write_max_ms);
                }
            }
        } else {
            unsigned headers,body;
            if (value<200 || *p++!=',' || !number(&p,8192,&headers) || *p++!=',' ||
                !number(&p,CC_HTTPS_BODY_MAX,&body) || *p || headers+body>8192 || !headers)
                fail("native_recv_format_or_limit");
            else {
                http->status=value;http->native_header_size=headers;http->native_body_size=body;
                http->native_event=1;
                printf("[HTTP][HTTPS-NATIVE] URC recv id=%u status=%u header_bytes=%u body_bytes=%u\n",id,value,headers,body);
            }
        }
        return 1;
    }
    return 0;
}
int cc_https_receive_begin(int id,int length)
{
    if (!cc_https_owns_socket(id)) return 0;
    if (!http || http->state==H_DONE) return 1;
    http->hex_left=length<0 ? 0 : (unsigned)length*2;
    if (length<0 || !http->request_started) fail("http_receive_record");
    return 1;
}
void cc_https_receive_hex(u8 c)
{
    if (!http || http->state==H_DONE) return;
    if (c=='\r' || c=='\n') { if (http->hex_left) fail("http_receive_length");http->hex_left=0;return; }
    if (!http->hex_left) { fail("http_receive_extra_hex");return; }
    unsigned d=c>='0' && c<='9' ? c-'0' : c>='a' && c<='f' ? c-'a'+10 : c>='A' && c<='F' ? c-'A'+10 : 16;
    if (d==16) { fail("http_receive_hex");return; }
    if (--http->hex_left & 1) http->hex_high=d<<4;
    else response_byte(http->hex_high|d);
}
/* Route our tagged socket URCs first; untagged terminal replies belong only
 * to the command currently holding the UART owner's acknowledgement lease. */
int cc_https_line(const char *line)
{
    const char *p=NULL;unsigned id,n;
    if (native_line(line)) return 1;
    if (cc_https_busy() && http->pending && !strcmp(line,http->command)) return 1;
    if (cc_https_busy() && http->pending && (!strcmp(line,"OK") || !strcmp(line,"ERROR") || !strncmp(line,"+CME ERROR",10))) {
        http->pending=0;http->ack=1;
        if (strcmp(line,"OK")) {
            /* Terminal errors have no socket ID. Report only while this
             * client owns the ACK; never log an echoed POST/HEX payload. */
            printf("[HTTP][HTTPS] AT error stage=%s setting=%u reply=%s\n",
                   stage_name(http->state), http->setting, line);
            if (http->state==H_CLOSE && http->peer_closed) http->payload=http->closed=1;
            else if (http->native && (http->state==N_CIPHER_LIST || http->state==N_CIPHER_CURRENT)) {
                /* Some firmware rejects capability queries. Its terminal
                 * ERROR is synchronized, so retain the known-good POST test. */
                printf("[HTTP][HTTPS-DIAG] query rejected stage=%s reply=%s\n",stage_name(http->state),line);
            }
            else if (http->native && http->state==N_DELETE) poisoned("native_delete_failed");
            else if (!(http->native && http->state==N_TERM)) fail("at_error");
        }
        return 1;
    }
    if (!strncmp(line,"+MIPOPEN:",9)) p=line+9;
    else if (!strncmp(line,"+MIPSEND:",9)) p=line+9;
    else if (!strncmp(line,"+MIPCLOSE:",10)) p=line+10;
    if (p) {
        if (!number(&p,255,&id) || !cc_https_owns_socket(id)) return 0;
        if (!cc_https_busy()) return 1;
        int has=*p==','; if (has) p++;
        if ((has && !number(&p,65535,&n)) || *p) { poisoned("socket_reply_format");return 1; }
        if (!has) n=0;
        if (!strncmp(line,"+MIPOPEN:",9) && http->state==H_OPEN) {
            if (!has || http->payload) { poisoned("socket_open_conflict");return 1; }
            printf("[HTTP][HTTPS] TLS open host=" HTTP_HOST " socket=%u context=%u result=%u elapsed_ms=%u\n",
                   (unsigned)HTTP_SOCKET, (unsigned)TLS_CONTEXT, n,
                   (unsigned)(timer_get_ms() - http->command_at));
            http->payload=1;
            if (n) { fail("tls_open_failed");http->open_requested=0; }
        } else if (!strncmp(line,"+MIPSEND:",9) && http->state==H_SEND) {
            if (!has || http->payload || n!=http->sending) fail("socket_send_length");
            http->payload=1;
        } else if (!strncmp(line,"+MIPCLOSE:",10) && http->state==H_CLOSE) {
            printf("[HTTP][HTTPS] socket close id=%u result=%u\n", (unsigned)HTTP_SOCKET, n);
            http->payload=1;if (n) fail("socket_close_failed");else http->closed=1;
        }
        return 1;
    }
    if (!strncmp(line,"+MIPURC:",8)) {
        p=space(line+8);int disconnected=!strncmp(p,"\"disconn\",",10);
        int dropped=!strncmp(p,"\"drop\",",7), received=!strncmp(p,"\"rtcp\",",7);
        if (!disconnected && !dropped && !received) return 0;
        p+=disconnected?10:7;
        if (!number(&p,255,&id) || !cc_https_owns_socket(id)) return 0;
        if (!cc_https_busy()) return 1;
        if (!disconnected || *p++!=',' || !number(&p,3,&n) || n<1 || *p) fail("socket_urc");
        else {
            http->peer_closed=1;
            if (n!=1) fail("socket_abnormal_close");
            else if (http->parser==P_CLOSE) http->parser=P_DONE;
            else if (http->parser!=P_DONE) fail("http_incomplete");
            if (n==1 && http->state==H_CLOSE) http->closed=http->payload=1;
        }
        return 1;
    }
    if (http && http->pending && http->state==H_LIST && !strncmp(line,"+MSSLLIST:",10)) {
        if (strstr(line,"\"" CA_FILE "\"")) http->listed=1;
        return 1;
    }
    if (http && http->pending && http->state==H_VERIFY && (!strncmp(line,"+MSSLCFG:",9) || !strncmp(line,"+MIPCFG:",8))) {
        char expected[128];const char *key=settings[http->setting].key;
        snprintf(expected,sizeof(expected),"%s:\"%s\",%d,%s",settings[http->setting].socket?"+MIPCFG":"+MSSLCFG",key,settings[http->setting].socket?HTTP_SOCKET:TLS_CONTEXT,settings[http->setting].value);
        char compact[192];unsigned k=0;int quoted=0;
        for (const char *q=line;*q && k<sizeof(compact)-1;q++) {
            if (*q=='\"') quoted=!quoted;
            if (quoted || (*q!=' ' && *q!='\t')) compact[k++]=*q;
        }
        compact[k]=0;
        if (!strcmp(key,"cert")) {
            char *tail=compact+strlen(expected);
            if (strncmp(compact,expected,strlen(expected)) ||
                (strcmp(tail,",\"NULL\",\"NULL\"") && strcmp(tail,",\"\",\"\""))) fail("tls_readback_mismatch");
            else http->payload=1;
        } else if (strcmp(compact,expected)) fail("tls_readback_mismatch");
        else http->payload=1;
        return 1;
    }
    return 0;
}
static void done(void)
{
    if (http->native_download) download_close();
    http->state=H_DONE;
    if (http->native) {
        printf("[HTTP][HTTPS-NATIVE] END id=%d status=%u bytes=%u module_error=%u error=%s cleanup=%s\n",
               http->native_id,http->status,
               http->native_download ? http->download_written : http->body_size,http->native_error,
               http->error?http->error:"none",http->native_deleted?"deleted":http->native_owned?"unconfirmed":"not_created");
        return;
    }
    printf("[HTTP][HTTPS] END status=%u bytes=%u error=%s cleanup=%s\n",http->status,http->body_size,http->error?http->error:"none",!http->open_requested?"not_opened":http->closed?"closed":"unconfirmed");
}
int cc_https_poll(unsigned now,int grant)
{
    if (!cc_https_busy()) return 0;
    if (http->poison) return 2;
    if (http->native_download && http->native_raw_left &&
        now - http->response_at >= COMMAND_MS) return poisoned("stream_payload_timeout");
    if (http->pending) {
        if (now-http->command_at>=COMMAND_MS) return poisoned("at_ack_timeout");
        if (http->state==H_WRITE && http->prompt && !http->ca_sent) {
            /* Finish this command even if live voice has become active. It
             * cannot send another AT until certificate data and OK complete. */
            int rc=send_at((const u8 *)scenic_ca,sizeof(scenic_ca)-1);
            if (rc>0) return 1; /* Owner DMA has not finished the prompt command. */
            if (rc<0) return poisoned("ca_tx");
            http->ca_sent=1;http->command_at=now;
        }
        if (http->native && http->state==N_CONTENT && http->prompt && !http->native_input_sent) {
            /* Exact-length raw JSON prompt mode; do not append CR or CTRL-Z. */
            int rc=send_at((const u8 *)http->request,http->request_size);
            if (rc>0) return 1;
            if (rc<0) return poisoned("native_content_tx");
            http->native_input_sent=1;http->command_at=now;
        }
        return 1;
    }
    if (now-http->started>TOTAL_MS) fail("transaction_timeout");
    /* A user conversation can defer our next command. Never send an old
     * captured position afterwards; finish any raw/ACK lease before cleanup. */
    if (http->native && !http->request_started && http->data_max_age &&
        now-http->data_ms>http->data_max_age) fail("position_expired_before_post");
    if (http->native && http->error && http->state!=N_TERM && http->state!=N_DELETE) {
        if (http->ca_left || http->native_raw_left) {
            if (http->native_download && http->native_raw_left &&
                now - http->response_at < COMMAND_MS) return 0;
            return poisoned("native_raw_incomplete");
        }
        if (!http->native_owned) {
            /* CREATE accepted without an ID may have allocated an instance. */
            if (http->state==N_CREATE && http->ack) return poisoned("native_create_uncertain");
            done();return 0;
        }
        http->state=http->request_started?N_TERM:N_DELETE;
        http->ack=http->payload=0;
    }
    if (!http->native && http->error && http->state!=H_CLOSE) {
        if (http->ca_left) return poisoned("ca_read_incomplete");
        if (!http->open_requested) { done();return 0; }
        if (http->state==H_OPEN && !http->payload) return poisoned("open_state_uncertain");
        http->state=H_CLOSE;http->ack=http->payload=0;
    }
    if (http->ack) {
        if (http->state==H_OPEN || http->state==H_SEND || http->state==H_CLOSE) {
            if (!http->payload) {
                if (now-http->command_at >= (http->state==H_OPEN?OPEN_MS:COMMAND_MS)) return poisoned("socket_result_timeout");
                return 0;
            }
        }
        http->ack=0;
        switch (http->state) {
        case H_LIST:http->state=http->listed?H_READ:H_WRITE;break;
        case H_WRITE:if (!http->ca_sent) { fail("ca_prompt_missing");break; }http->state=H_READ;break;
        case H_READ:if (!http->payload || http->ca_left || http->ca_read!=sizeof(scenic_ca)-1) { fail("ca_read_incomplete");break; }http->state=H_SET;break;
        case H_SET:http->state=H_VERIFY;break;
        case H_VERIFY:
            if (!http->payload) { fail("tls_readback_missing");break; }
            http->setting++;
            if (http->native) http->state=http->setting<7?H_SET:N_CREATE;
            else http->state=http->setting<sizeof(settings)/sizeof(settings[0])?H_SET:H_OPEN;
            break;
        case H_OPEN:http->state=H_SEND;break;
        case H_SEND:http->sent+=http->sending;
            if (http->sent==http->request_size) { http->state=H_REPLY;http->response_at=now; }break;
        case H_CLOSE:if (!http->closed) return poisoned("close_unconfirmed");done();return 0;
        case N_CREATE:
            if (!http->payload || !http->native_owned) return poisoned("native_create_missing_id");
            http->state=N_SSL;break;
        case N_SSL:http->state=N_SSL_VERIFY;break;
        case N_SSL_VERIFY:
            if (!http->payload) { fail("native_ssl_missing");break; }
            http->state=N_CACHE;break;
        case N_CACHE:http->state = http->native_download ? N_FRAGMENT : N_ENCODING;break;
        case N_FRAGMENT:http->state = N_ENCODING;break;
        case N_ENCODING:case N_HEADER:case N_TYPE:case N_TIMEOUT:case N_CID:
            http->state++;break;
        case N_NORMAL:
            http->state=http->native_download ? N_REQUEST : N_CONTENT;break;
        case N_CONTENT:
            if (!http->native_input_sent) { fail("native_content_prompt_missing");break; }
            http->state=N_REQUEST;break;
        case N_REQUEST:http->state=N_WAIT;break;
        case N_READ_HEADER:case N_READ_BODY:
            if (!http->native_read_seen || http->native_raw_left) return poisoned("native_read_incomplete");
            if (http->state==N_READ_HEADER && http->native_header_read==http->native_header_size)
                http->state=http->native_body_size?N_READ_BODY:N_DELETE;
            else if (http->state==N_READ_BODY &&
                     (http->native_download ? http->download_written + http->download_buffered : http->body_size) == http->native_body_size) {
                if (http->native_download) download_flush();
                http->state=N_DELETE;
            }
            http->native_read_seen=0;
            break;
        case N_TERM:http->state=N_DELETE;break;
        case N_DELETE:http->native_owned=0;http->native_deleted=1;done();return 0;
        case N_ECHO:
            if (!(http->native_download ? http->native_tls : NATIVE_TLS)) {
                puts("[HTTP][HTTPS-NATIVE] plain HTTP; skip CA/TLS/cipher preparation\n");
                http->state=N_CREATE;
            } else {
                puts("[HTTP][HTTPS-DIAG] target TLS1.2 suite=0xC030 ECDHE-RSA-AES256-GCM-SHA384; queries only\n");
                http->state=N_CIPHER_LIST;
            }
            break;
        case N_CIPHER_LIST:case N_CIPHER_CURRENT:
            if (!http->payload) printf("[HTTP][HTTPS-DIAG] no query data stage=%s; capability/configuration unknown\n",stage_name(http->state));
            http->state=http->state==N_CIPHER_LIST?N_CIPHER_CURRENT:H_LIST;
            break;
        }
        http->payload=0;
    }
    if (http->error && http->state!=H_CLOSE && http->state!=N_TERM && http->state!=N_DELETE) return 0;
    if (http->native && http->state==N_WAIT) {
        if (http->native_event) {
            if (http->native_download) {
                download_flush();
                http->state = http->error ? N_TERM : N_DELETE;
            } else http->state=N_READ_HEADER;
        }
        else if (now-http->response_at >= (http->native_download ? NATIVE_DOWNLOAD_RESPONSE_MS : NATIVE_RESPONSE_MS)) {
            fail("native_response_timeout");http->state=N_TERM;
        } else return 0;
    }
    if (http->state==H_REPLY) {
        if (http->parser==P_DONE && !http->hex_left) http->state=H_CLOSE;
        else if (now-http->response_at>=RESPONSE_MS) { fail("http_response_timeout");http->state=H_CLOSE; }
        else return 0;
    }
    if (http->state==H_CLOSE && http->peer_closed) {
        http->closed=1;done();return 0;
    }
    if (!grant) return 0;
    int n=0;
    switch (http->state) {
    case H_LIST:n=snprintf(http->command,sizeof(http->command),"AT+MSSLLIST=1");break;
    case H_WRITE:n=snprintf(http->command,sizeof(http->command),"AT+MSSLCERTWR=\"" CA_FILE "\",0,%u",(unsigned)sizeof(scenic_ca)-1);break;
    case H_READ:n=snprintf(http->command,sizeof(http->command),"AT+MSSLCERTRD=\"" CA_FILE "\"");break;
    case H_SET:case H_VERIFY:
        n=snprintf(http->command,sizeof(http->command),"AT+%s=\"%s\",%d%s%s",settings[http->setting].socket?"MIPCFG":"MSSLCFG",settings[http->setting].key,settings[http->setting].socket?HTTP_SOCKET:TLS_CONTEXT,http->state==H_SET?",":"",http->state==H_SET?settings[http->setting].value:"");break;
    case H_OPEN:
        n=snprintf(http->command,sizeof(http->command),"AT+MIPOPEN=3,\"TCP\",\"" HTTP_HOST "\",443,10,0");
        http->open_requested=1;break;
    case H_SEND: {
        http->sending=MIN(SEND_BYTES,http->request_size-http->sent);
        n=snprintf(http->command,sizeof(http->command),"AT+MIPSEND=3,%u,\"",http->sending);
        static const char hex[]="0123456789ABCDEF";
        for (unsigned i=0;i<http->sending;i++) {
            u8 c=http->request[http->sent+i];http->command[n++]=hex[c>>4];http->command[n++]=hex[c&15];
        }
        http->command[n++]='\"';http->command[n]=0;http->request_started=1;break;
    }
    case H_CLOSE:n=snprintf(http->command,sizeof(http->command),"AT+MIPCLOSE=3");break;
    case N_CREATE:n=snprintf(http->command,sizeof(http->command),"AT+MHTTPCREATE=\"%s\"",
                              http->native_download ? http->native_origin : NATIVE_ORIGIN);break;
    case N_SSL:
        if (http->native_download ? http->native_tls : NATIVE_TLS)
            n=snprintf(http->command,sizeof(http->command),"AT+MHTTPCFG=\"ssl\",%d,1,%u",http->native_id,(unsigned)TLS_CONTEXT);
        else n=snprintf(http->command,sizeof(http->command),"AT+MHTTPCFG=\"ssl\",%d,0",http->native_id);
        break;
    case N_SSL_VERIFY:n=snprintf(http->command,sizeof(http->command),"AT+MHTTPCFG=\"ssl\",%d",http->native_id);break;
    case N_CACHE:
        if (http->native_download)
            n=snprintf(http->command,sizeof(http->command),"AT+MHTTPCFG=\"cached\",%d,0",http->native_id);
        else n=snprintf(http->command,sizeof(http->command),"AT+MHTTPCFG=\"cached\",%d,1,8192",http->native_id);
        break;
    case N_FRAGMENT:
        n=snprintf(http->command,sizeof(http->command),"AT+MHTTPCFG=\"fragment\",%d,%u,%u",
                   http->native_id,NATIVE_DOWNLOAD_FRAGMENT,NATIVE_DOWNLOAD_INTERVAL_MS);break;
    case N_ENCODING:n=snprintf(http->command,sizeof(http->command),"AT+MHTTPCFG=\"encoding\",%d,0,0",http->native_id);break;
    case N_HEADER:
        n=snprintf(http->command,sizeof(http->command),
                   "AT+MHTTPCFG=\"header\",%d,\"Connection: %s\"",
                   http->native_id, http->native_download ? "keep-alive" : "close");
        break;
    case N_TYPE:
        if (http->native_download && http->download_range) {
            n=snprintf(http->command,sizeof(http->command),
                       "AT+MHTTPHEADER=%d,0,0,\"Range: bytes=%u-%u\"",
                       http->native_id, http->download_range_start,
                       http->download_range_end);
        } else if (http->native_download) {
            n=snprintf(http->command,sizeof(http->command),
                       "AT+MHTTPHEADER=%d,0,0,\"Accept: audio/mpeg\"",
                       http->native_id);
        } else n=snprintf(http->command,sizeof(http->command),
                          "AT+MHTTPHEADER=%d,0,0,\"Content-Type: application/json; charset=utf-8\"",
                          http->native_id);
        break;
    case N_TIMEOUT:n=snprintf(http->command,sizeof(http->command),"AT+MHTTPCFG=\"timeout\",%d,60,%u,10",
                              http->native_id,(unsigned)(http->native_download ? NATIVE_DOWNLOAD_RESPONSE_MS/1000U : NATIVE_RESPONSE_MS/1000U));break;
    case N_CID:n=snprintf(http->command,sizeof(http->command),"AT+MHTTPCFG=\"cid\",%d,1",http->native_id);break;
    case N_NORMAL:n=snprintf(http->command,sizeof(http->command),"AT+MHTTPCFG=\"chunked\",%d,0",http->native_id);break;
    case N_CONTENT:n=snprintf(http->command,sizeof(http->command),"AT+MHTTPCONTENT=%d,0,%u",http->native_id,http->request_size);http->prompt=0;break;
    case N_REQUEST:
        if (http->native_download)
            n=snprintf(http->command,sizeof(http->command),"AT+MHTTPREQUEST=%d,1,0,\"%s\"",http->native_id,http->native_path);
        else
            n=snprintf(http->command,sizeof(http->command),"AT+MHTTPREQUEST=%d,2,0,\"" HTTP_PATH "\"",http->native_id);
        http->request_started=1;http->response_at=now;break;
    case N_READ_HEADER:case N_READ_BODY: {
        unsigned type=http->state==N_READ_BODY;
        unsigned body_read = http->native_download ? http->download_written + http->download_buffered : http->body_size;
        unsigned left=type?http->native_body_size-body_read:http->native_header_size-http->native_header_read;
        http->native_read_requested=MIN(128U,left);
        n=snprintf(http->command,sizeof(http->command),"AT+MHTTPREAD=%d,%u,%u",http->native_id,type,http->native_read_requested);
        break;
    }
    case N_TERM:n=snprintf(http->command,sizeof(http->command),"AT+MHTTPTERM=%d",http->native_id);break;
    case N_DELETE:n=snprintf(http->command,sizeof(http->command),"AT+MHTTPDEL=%d",http->native_id);break;
    case N_ECHO:n=snprintf(http->command,sizeof(http->command),"ATE0");break;
    case N_CIPHER_LIST:n=snprintf(http->command,sizeof(http->command),"AT+MSSLCIPHER=?");break;
    case N_CIPHER_CURRENT:n=snprintf(http->command,sizeof(http->command),"AT+MSSLCFG=\"ciphersuite\",%u",(unsigned)TLS_CONTEXT);break;
    default:return 0;
    }
    if (n<=0 || (unsigned)n+1>=sizeof(http->command)) return poisoned("at_command_size");
    http->command[n]='\r';http->command[n+1]=0;
    int rc=send_at((const u8 *)http->command,n+1); /* Owner copies before returning. */
    http->command[n]=0;
    if (rc) return poisoned("at_tx");
    http->pending=1;http->command_at=now;http->payload=0;
    if (http->native && http->state>=N_CREATE) {
        /* Native probe commands contain neither credentials nor user data. */
        printf("[HTTP][HTTPS-NATIVE] TX %s\n",http->command);
    }
    printf("[HTTP][HTTPS] command stage=%u (%s) setting=%u\n",
           http->state,stage_name(http->state),http->setting);
    return 1;
}
