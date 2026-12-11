#include "app_config.h"
#include "system/includes.h"
#include "chechong_https.h"

/* Fixed endpoint: JSON cannot change Host, inject headers or AT commands.
 * JoyInside uses sockets 1/2, TLS context 1. This client uses socket 3/TLS 2.
 * ML307Y manual: the explicit MSSLCFG sni option is MR880A-only. Use hostname
 * opening and strict CA/time checks; ML307Y SNI/hostname behaviour needs field
 * validation. Never silently downgrade verification to make a test pass.
 */
#define HTTP_HOST "wx.aidaoyou.com.cn"
#define HTTP_PATH "/api.aspx?service=scenic_bt"
#define CA_FILE "cc_certum_v1.cer"
#define HTTP_SOCKET 3
#define TLS_CONTEXT 2
#define SEND_BYTES 96U
#define HEADER_LIMIT 8192U
#define WIRE_LIMIT 32768U
#define COMMAND_MS 5000U
#define OPEN_MS 30000U
#define RESPONSE_MS 30000U
#define TOTAL_MS 120000U
#include "chechong_https_ca.inc"

enum { H_LIST, H_WRITE, H_READ, H_SET, H_VERIFY, H_OPEN, H_SEND, H_REPLY, H_CLOSE, H_DONE };
enum { P_STATUS, P_HEADERS, P_FIXED, P_CLOSE, P_CHUNK_SIZE, P_CHUNK, P_CHUNK_CR, P_CHUNK_LF, P_TRAILER, P_DONE };
struct exchange {
    unsigned state, setting, started, command_at, response_at;
    unsigned request_size, sent, sending, status, body_size, headers, wire;
    unsigned parser, remaining, line_used, interim, ca_read, ca_left, hex_left;
    u8 pending, ack, payload, prompt, ca_sent, listed, peer_closed, closed, poison;
    u8 has_length, chunked, cr, hex_high, request_started, open_requested;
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
        "tls_open", "request_send", "response_wait", "socket_close", "done"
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
int cc_https_get_result(struct cc_https_result *out)
{
    if (!out) return -1;
    memset(out,0,sizeof(*out));
    if (!http || http->state!=H_DONE) return 0;
    out->ready=1;out->status=http->status;out->length=http->body_size;
    out->body=http->body;out->error=http->error;return 1;
}
void cc_https_release(void)
{
    if (http && http->state==H_DONE) { memset(http,0,sizeof(*http));free(http);http=NULL; }
}
void cc_https_unbind(const char *reason)
{
    send_at=NULL;
    if (cc_https_busy()) {
        fail(reason ? reason : "modem_offline");http->state=H_DONE;
        http->pending=http->ack=0;
        http->ca_left=http->hex_left=0;
        printf("[HTTPS] ABORT status=%u bytes=%u error=%s reset_required=%u\n",
               http->status,http->body_size,http->error,(unsigned)reset_required);
    }
}
int cc_https_owns_socket(int id) { return id==HTTP_SOCKET && tombstone; }
int cc_https_prompt(u8 c)
{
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
    if (cc_https_busy() && http->pending && !strcmp(line,http->command)) return 1;
    if (cc_https_busy() && http->pending && (!strcmp(line,"OK") || !strcmp(line,"ERROR") || !strncmp(line,"+CME ERROR",10))) {
        http->pending=0;http->ack=1;
        if (strcmp(line,"OK")) {
            /* Terminal errors have no socket ID. Report only while this
             * client owns the ACK; never log an echoed POST/HEX payload. */
            printf("[HTTPS] AT error stage=%s setting=%u reply=%s\n",
                   stage_name(http->state), http->setting, line);
            if (http->state==H_CLOSE && http->peer_closed) http->payload=http->closed=1;
            else fail("at_error");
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
            printf("[HTTPS] TLS open host=" HTTP_HOST " socket=%u context=%u result=%u elapsed_ms=%u\n",
                   (unsigned)HTTP_SOCKET, (unsigned)TLS_CONTEXT, n,
                   (unsigned)(timer_get_ms() - http->command_at));
            http->payload=1;
            if (n) { fail("tls_open_failed");http->open_requested=0; }
        } else if (!strncmp(line,"+MIPSEND:",9) && http->state==H_SEND) {
            if (!has || http->payload || n!=http->sending) fail("socket_send_length");
            http->payload=1;
        } else if (!strncmp(line,"+MIPCLOSE:",10) && http->state==H_CLOSE) {
            printf("[HTTPS] socket close id=%u result=%u\n", (unsigned)HTTP_SOCKET, n);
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
    http->state=H_DONE;
    printf("[HTTPS] END status=%u bytes=%u error=%s cleanup=%s\n",http->status,http->body_size,http->error?http->error:"none",!http->open_requested?"not_opened":http->closed?"closed":"unconfirmed");
}
int cc_https_poll(unsigned now,int grant)
{
    if (!cc_https_busy()) return 0;
    if (http->poison) return 2;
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
        return 1;
    }
    if (now-http->started>TOTAL_MS) fail("transaction_timeout");
    if (http->error && http->state!=H_CLOSE) {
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
            http->state=++http->setting<sizeof(settings)/sizeof(settings[0])?H_SET:H_OPEN;break;
        case H_OPEN:http->state=H_SEND;break;
        case H_SEND:http->sent+=http->sending;
            if (http->sent==http->request_size) { http->state=H_REPLY;http->response_at=now; }break;
        case H_CLOSE:if (!http->closed) return poisoned("close_unconfirmed");done();return 0;
        }
        http->payload=0;
    }
    if (http->error && http->state!=H_CLOSE) return 0;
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
    default:return 0;
    }
    if (n<=0 || (unsigned)n+1>=sizeof(http->command)) return poisoned("at_command_size");
    http->command[n]='\r';http->command[n+1]=0;
    int rc=send_at((const u8 *)http->command,n+1); /* Owner copies before returning. */
    http->command[n]=0;
    if (rc) return poisoned("at_tx");
    http->pending=1;http->command_at=now;http->payload=0;
    printf("[HTTPS] command stage=%u (%s) setting=%u\n",
           http->state,stage_name(http->state),http->setting);
    return 1;
}
