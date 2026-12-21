#include "app_config.h"
#include "system/includes.h"
#include "chechong_scenic.h"

#if CC_SCENIC_BUSINESS_ACTIVE
#include "chechong_ble_scan.h"
#include "chechong_gps_uart.h"
#include "cJSON.h"
#include "chechong_scenic_audio.h"

#define FIELD cJSON_GetObjectItemCaseSensitive
#define SCENIC_MAX 16
#define SNAPSHOT_CHECK_MS 500U
#define WAIT_LOG_MS 10000U
static unsigned last_check, last_wait_log;
static int checked, wait_reason;

static int waiting_for(int reason, unsigned now)
{
    if (reason!=wait_reason || now-last_wait_log>=WAIT_LOG_MS) {
        puts(reason==1 ? "[SCENIC] waiting: GPS not fixed/lost/stale; no position uploaded\n" :
                        "[SCENIC] waiting: no fresh complete BLE names; no request sent\n");
        wait_reason=reason;last_wait_log=now;
    }
    return 1;
}

/* JL printf does not reliably honour %.*s. Copy bounded, terminated chunks.
 * Keep UTF-8 characters together and remove log-injecting control bytes. */
static void log_text(const char *field, const char *text)
{
    char chunk[97];
    if (!text || !*text) { printf("[HTTP][SCENIC] %s=(empty)\n",field);return; }
    unsigned offset=0, length=strlen(text);
    while (offset<length) {
        unsigned n=MIN(96U,length-offset);
        if (offset+n<length) {
            while (n && ((unsigned char)text[offset+n]&0xc0)==0x80) n--;
            if (!n) n=MIN(96U,length-offset);
        }
        memcpy(chunk,text+offset,n);chunk[n]=0;
        for (unsigned i=0;i<n;i++) if ((unsigned char)chunk[i]<32 || chunk[i]==127) chunk[i]=' ';
        printf("[SCENIC] %s[%u]=%s\n",field,offset,chunk);offset+=n;
    }
}
static int unique_fields(const cJSON *object)
{
    if (!cJSON_IsObject(object)) return 0;
    for (const cJSON *p=object->child;p;p=p->next) {
        if (!p->string) return 0;
        for (const cJSON *q=p->next;q;q=q->next)
            if (q->string && !strcmp(p->string,q->string)) return 0;
    }
    return 1;
}
/* Bound recursive parse/delete stack and node allocation before cJSON runs. */
static int bounded_json(const char *text, unsigned length)
{
    unsigned depth=0, tokens=0;int quoted=0;
    if (!text || !length || length>CC_HTTPS_BODY_MAX || text[length] || memchr(text,0,length)) return 0;
    for (unsigned i=0;i<length;i++) {
        unsigned char c=text[i];
        if (quoted && c<32) return 0; /* JSON strings require escaped controls. */
        if (quoted && c=='\\') {
            if (++i>=length) return 0;
            if (text[i]=='u' && length-i>=5 && !memcmp(text+i+1,"0000",4)) return 0;
        } else if (c=='"') { quoted=!quoted;if (quoted && ++tokens>256) return 0; }
        else if (!quoted && (c=='{' || c=='[')) { if (++depth>6 || ++tokens>256) return 0; }
        else if (!quoted && (c=='}' || c==']')) { if (!depth) return 0;depth--; }
        else if (!quoted && c==',') { if (++tokens>256) return 0; }
    }
    return !quoted && !depth;
}
/* Accept a single trailing comma before an object/array terminator. The
 * response buffer is owned by the HTTP layer, so normalization never edits it
 * in place and never touches commas inside JSON strings. */
static int normalize_trailing_commas(const char *input, unsigned length,
                                     char **output, unsigned *output_length)
{
    unsigned i, normalized_length = length;
    int quoted = 0, escaped = 0, changed = 0;
    if (!input || !output || !output_length) return 0;
    for (i = 0; i < length; i++) {
        unsigned char c = (unsigned char)input[i];
        if (quoted) {
            if (escaped) escaped = 0;
            else if (c == '\\') escaped = 1;
            else if (c == '"') quoted = 0;
            continue;
        }
        if (c == '"') { quoted = 1; continue; }
        if (c == ',') {
            unsigned j = i + 1;
            while (j < length && (input[j] == ' ' || input[j] == '\t' ||
                                  input[j] == '\r' || input[j] == '\n')) j++;
            if (j < length && (input[j] == '}' || input[j] == ']')) {
                normalized_length--;
                changed = 1;
            }
        }
    }
    if (!changed) {
        *output = NULL;
        *output_length = length;
        return 1;
    }
    char *copy = malloc(normalized_length + 1);
    if (!copy) return 0;
    unsigned out = 0;
    quoted = escaped = 0;
    for (i = 0; i < length; i++) {
        unsigned char c = (unsigned char)input[i];
        if (!quoted && c == ',') {
            unsigned j = i + 1;
            while (j < length && (input[j] == ' ' || input[j] == '\t' ||
                                  input[j] == '\r' || input[j] == '\n')) j++;
            if (j < length && (input[j] == '}' || input[j] == ']')) continue;
        }
        copy[out++] = (char)c;
        if (quoted) {
            if (escaped) escaped = 0;
            else if (c == '\\') escaped = 1;
            else if (c == '"') quoted = 0;
        } else if (c == '"') quoted = 1;
    }
    copy[out] = 0;
    *output = copy;
    *output_length = out;
    return 1;
}

static int unsigned_value(const cJSON *field, unsigned max, unsigned *out)
{
    if (cJSON_IsNumber(field)) {
        double n=field->valuedouble;
        if (!(n>=0 && n<=max) || n!=(unsigned)n) return 0;
        *out=(unsigned)n;return 1;
    }
    if (!cJSON_IsString(field) || !*field->valuestring) return 0;
    const char *p=field->valuestring;unsigned n=0;
    for (;*p;p++) {
        unsigned d=(unsigned)(*p-'0');
        if (d>9 || d>max || n>(max-d)/10) return 0;
        n=n*10+d;
    }
    *out=n;return 1;
}
static int valid_string(const cJSON *field, unsigned max, int required)
{
    if (!field || cJSON_IsNull(field)) return !required;
    return cJSON_IsString(field) && strlen(field->valuestring)<=max && (!required || *field->valuestring);
}
static int valid_id(const cJSON *field)
{
    if (cJSON_IsNumber(field)) { unsigned n;return unsigned_value(field,2147483647U,&n) && n; }
    if (!cJSON_IsString(field) || !*field->valuestring || strlen(field->valuestring)>20) return 0;
    int nonzero=0;
    for (const char *p=field->valuestring;*p;p++) {
        if (*p<'0' || *p>'9') return 0;
        nonzero|=*p!='0';
    }
    return nonzero;
}
int cc_scenic_parse_result(const struct cc_https_result *result)
{
    if (!result || !result->ready) return -1;
    if (result->error) { printf("[HTTP][SCENIC] transport failed=%s\n",result->error);return -1; }
    printf("[HTTP][SCENIC] HTTP status=%u bytes=%u\n",result->status,result->length);
    if (result->status<200 || result->status>=300) {
        puts("[HTTP][SCENIC] HTTP non-success; no scenic accepted\n");return -1;
    }
    if (!bounded_json(result->body,result->length)) {
        puts("[HTTP][SCENIC] JSON rejected: empty/length/depth/token limit\n");return -1;
    }
    char *normalized_body = NULL;
    unsigned normalized_length = 0;
    if (!normalize_trailing_commas(result->body,result->length,&normalized_body,&normalized_length)) {
        puts("[HTTP][SCENIC] JSON rejected: trailing comma normalization allocation failed\n");
        return -1;
    }
    const char *parse_body = normalized_body ? normalized_body : result->body;
    cJSON *root=cJSON_ParseWithLengthOpts(parse_body,normalized_length+1,NULL,1);
    if (normalized_body) puts("[SCENIC] JSON accepted with trailing comma normalization\n");
    const char *problem="schema";int outcome=-1;
    if (!unique_fields(root)) { problem="JSON/root/duplicate keys";goto end; }
    const cJSON *status=FIELD(root,"result"),*code=FIELD(root,"code");
    const cJSON *message=FIELD(root,"errorinfo"),*alternative=FIELD(root,"message");
    unsigned value,other;
    if (!status) status=code;
    if (!unsigned_value(status,999999,&value)) { problem="missing/invalid result or code";goto end; }
    if (FIELD(root,"result") && code && (!unsigned_value(code,999999,&other) || value!=other)) {
        problem="conflicting result/code";goto end;
    }
    if (!valid_string(message,2048,0) || !valid_string(alternative,2048,0)) { problem="error message type/length";goto end; }
    printf("[HTTP][SCENIC] schema=%s status=%u\n",FIELD(root,"result")?"result/errorinfo":"code/message",value);
    if (cJSON_IsString(message)) log_text("errorinfo",message->valuestring);
    if (cJSON_IsString(alternative)) log_text("message",alternative->valuestring);
    if (value) {
        puts("[HTTP][SCENIC] business non-success/no-hit; backend details above (not a transport failure)\n");
        outcome=0;goto end;
    }
    unsigned declared;
    const cJSON *items=FIELD(root,"scenics"),*time=FIELD(root,"server_time");
    if (!unsigned_value(FIELD(root,"count"),2147483647U,&declared) || !cJSON_IsArray(items) ||
        !valid_string(time,64,0)) {
        problem="count/scenics/server_time";goto end;
    }
    unsigned count=cJSON_GetArraySize(items);
    if (count>SCENIC_MAX) { problem="scenics array limit";goto end; }
    /* The backend has returned count=2 with one item. Report the mismatch;
     * only the actual, fully validated array determines which hits exist. */
    if (declared!=count)
        printf("[SCENIC] warning count mismatch: declared=%u actual=%u; using actual array\n",declared,count);
    /* Validate the entire list before claiming any hit. */
    for (const cJSON *item=items->child;item;item=item->next) {
        if (!unique_fields(item) || !valid_id(FIELD(item,"id")) ||
            !valid_string(FIELD(item,"name"),256,1) || !valid_string(FIELD(item,"intro"),4096,0) ||
            !valid_string(FIELD(item,"audio"),1024,0)) { problem="scenic field/type/length";goto end; }
    }
    printf("[SCENIC] parsed count=%u (%s)\n",count,count?"命中景点":"无命中");
    if (cJSON_IsString(time)) log_text("server_time",time->valuestring);
    unsigned index=0;
    for (const cJSON *item=items->child;item;item=item->next) {
        const cJSON *id=FIELD(item,"id"),*intro=FIELD(item,"intro"),*audio=FIELD(item,"audio");
        if (cJSON_IsString(id)) printf("[SCENIC] hit[%u] id=%s\n",index++,id->valuestring);
        else printf("[SCENIC] hit[%u] id=%u\n",index++,(unsigned)id->valuedouble);
        log_text("景点名称",FIELD(item,"name")->valuestring);
        log_text("讲解词",cJSON_IsString(intro)?intro->valuestring:NULL);
        log_text("音频地址",cJSON_IsString(audio)?audio->valuestring:NULL);
        if (cJSON_IsString(audio) && audio->valuestring[0])
            cc_scenic_audio_enqueue(audio->valuestring);
    }
    outcome=1;
end:
    if (outcome<0) { printf("[HTTP][SCENIC] response rejected=%s\n",problem);log_text("raw",result->body); }
    cJSON_Delete(root);free(normalized_body);return outcome;
}
int cc_scenic_test_queue(unsigned now)
{
#if CC_SCENIC_SIMULATED_UPLOAD
    static const char simulated_body[] = "{\"device_id\":\"JXZ-TERM-0001\",\"lon\":113.77757900000000,\"lat\":22.690645300000000,\"ble\":[{\"name\":\"LEXAC92ECB2B276\",\"rssi\":-70},{\"name\":\"Sf112515c5816d367C\",\"rssi\":-78},{\"name\":\"BYD_BLE5\",\"rssi\":-78},{\"name\":\"CARKEY504\",\"rssi\":-79},{\"name\":\"MiCar6BEA\",\"rssi\":-80},{\"name\":\"TL_BGPSBEOZB_B125\",\"rssi\":-81},{\"name\":\"TXZ65828(BLE)\",\"rssi\":-82},{\"name\":\"CTCSJ07528\",\"rssi\":-83},{\"name\":\"3244-ble\",\"rssi\":-84},{\"name\":\"ZXH_BA04_FEC01CFF\",\"rssi\":-84},{\"name\":\"BYD BLE3\",\"rssi\":-85},{\"name\":\"BTM1639862\",\"rssi\":-87},{\"name\":\"HBB8895167864SOC030\",\"rssi\":-87},{\"name\":\"CARKEY225\",\"rssi\":-87}]}";
    (void)now;
    printf("[HTTP][SCENIC] SIMULATED GPS/BLE body_bytes=%u\n", (unsigned)(sizeof(simulated_body)-1));
    log_text("request", simulated_body);
    int rc = cc_https_native_post_json(simulated_body, sizeof(simulated_body)-1);
    printf("[HTTP][SCENIC] simulated queued rc=%d\n", rc);
    return rc;
#else
    if (checked && now-last_check<SNAPSHOT_CHECK_MS) return 1;
    checked=1;last_check=now;
    struct cc_gps_snapshot gps;
    if (cc_gps_get_snapshot(&gps)!=1) return waiting_for(1,now);
    /* Only fresh, valid RMC positions are returned by this API. HDOP is not
     * an accuracy in metres, so unknown gps_acc is omitted from the request. */
    if (gps.longitude_e7 < -1800000000 || gps.longitude_e7 > 1800000000 ||
        gps.latitude_e7 < -900000000 || gps.latitude_e7 > 900000000) {
        puts("[SCENIC] GPS coordinate out of range; no request sent\n");return -1;
    }
    /* Large BLE snapshots/JSON live on heap, not the UART owner's small stack. */
    struct cc_ble_snapshot *scan=malloc(sizeof(*scan));
    if (!scan) { puts("[SCENIC] allocation failed\n");return -1; }
    int n=cc_ble_get_snapshot(scan);unsigned valid=0;
    if (n>=0) for (unsigned i=0;i<scan->count;i++)
        if (scan->devices[i].name_complete && scan->devices[i].name[0]) valid++;
    if (!valid) {
        free(scan);
        return waiting_for(2,now);
    }
    cJSON *root=cJSON_CreateObject(),*list=NULL;char *body=NULL;int rc=-1;unsigned selected=0;
    if (!root || !cJSON_AddStringToObject(root,"device_id",CC_SCENIC_TEST_DEVICE_ID) ||
        !cJSON_AddNumberToObject(root,"lon",gps.longitude_e7/10000000.0) ||
        !cJSON_AddNumberToObject(root,"lat",gps.latitude_e7/10000000.0) ||
        !(list=cJSON_AddArrayToObject(root,"ble"))) goto done;
    for (unsigned i=0;i<scan->count;i++) {
        const struct cc_ble_device *d=&scan->devices[i];
        if (!d->name_complete || !d->name[0]) continue;
        int duplicate=0;
        for (const cJSON *p=list->child;p;p=p->next)
            if (!strcmp(FIELD(p,"name")->valuestring,d->name)) { duplicate=1;break; }
        if (duplicate) continue; /* Snapshot sorted strongest first. */
        cJSON *item=cJSON_CreateObject();
        if (!item || !cJSON_AddStringToObject(item,"name",d->name) ||
            !cJSON_AddNumberToObject(item,"rssi",d->rssi) || !cJSON_AddItemToArray(list,item)) {
            cJSON_Delete(item);goto done;
        }
        selected++;
    }
    body=malloc(CC_HTTPS_REQUEST_MAX+1);
    if (!body || !cJSON_PrintPreallocated(root,body,CC_HTTPS_REQUEST_MAX+1,0)) goto done;
    printf("[SCENIC] GPS=REAL age_ms=%u UTC=%s %s; BLE=REAL count=%u; gps_acc=unknown (omitted)\n",
           (unsigned)gps.age_ms,gps.utc_date,gps.utc_time,selected);
#if CC_SCENIC_DIALOG_ACTIVE
    printf("[HTTP][SCENIC] TEST sample device_id=%s; periodic fresh GPS/BLE in standby\n",CC_SCENIC_TEST_DEVICE_ID);
#else
    printf("[HTTP][SCENIC] TEST sample device_id=%s; one request per boot\n",CC_SCENIC_TEST_DEVICE_ID);
#endif
    log_text("request",body);
    /* JSON construction and serial logs take time. Recheck the live fix and
     * the captured position's age immediately before copying it to the queue. */
    struct cc_gps_snapshot latest;
    if (cc_gps_get_snapshot(&latest)!=1 || (unsigned)(timer_get_ms()-gps.updated_ms)>CC_GPS_MAX_AGE_MS) {
        rc=waiting_for(1,timer_get_ms());goto done;
    }
    rc=cc_https_native_post_json_fresh(body,strlen(body),gps.updated_ms,CC_GPS_MAX_AGE_MS);
    printf("[HTTP][SCENIC] queued rc=%d\n",rc);
done:
    if (rc<0) puts("[HTTP][SCENIC] request not queued: allocation/length/transport unavailable\n");
    free(body);cJSON_Delete(root);free(scan);return rc;
#endif
}
#else
int cc_scenic_test_queue(unsigned now) { (void)now;return -1; }
int cc_scenic_parse_result(const struct cc_https_result *result) { (void)result;return -1; }
#endif
