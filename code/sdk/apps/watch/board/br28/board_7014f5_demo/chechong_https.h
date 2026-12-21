#ifndef CHECHONG_HTTPS_H
#define CHECHONG_HTTPS_H

/* All calls run in app_core. One copied request at a time. No automatic POST
 * retry: after a network failure the server may already have handled it. */
#define CC_HTTPS_REQUEST_MAX 2048U
#define CC_HTTPS_BODY_MAX 8192U
struct cc_https_result {
    int ready;
    unsigned status; /* Non-2xx is still a valid HTTP transport result. */
    unsigned length;
    const char *body; /* Owned until release. */
    const char *error; /* NULL iff framing, transport AND cleanup succeeded. */
};
int cc_https_post_json(const char *json, unsigned length); /* 0 queued, -1 busy/invalid, -2 offline */
/* Independent manual-native HTTP(S) probe. Only POSTs {}, never device data.
 * Reuses CA/context preparation, then MHTTP commands rather than MIP socket.
 * CC_HTTPS_TEST_ENABLE: 2=scenic HTTPS, 3=public echo HTTPS, 4=scenic HTTP:8001.
 * Mode 4 explicitly disables SSL and skips CA/TLS preparation.
 * All native modes use the same UART1 owner hooks. */
int cc_https_native_probe_start(void);
/* Copies up to CC_HTTPS_REQUEST_MAX JSON bytes; caller may free after return. */
int cc_https_native_post_json(const char *json, unsigned length);
/* Native JSON with source timestamp; refuse POST if data ages while queued. */
int cc_https_native_post_json_fresh(const char *json, unsigned length,
                                   unsigned captured_ms, unsigned max_age_ms);
/* Queue a native HTTPS GET and stream the response body into a local file. */
int cc_https_native_get_file(const char *url, const char *path);
/* Range variant used for large files. start/end are inclusive; append keeps
 * the existing local file and writes this segment after the previous one. */
int cc_https_native_get_file_range(const char *url, const char *path,
                                  unsigned start, unsigned end, int append);
int cc_https_is_file_download(void);
int cc_https_get_result(struct cc_https_result *out); /* 1 ready, 0 pending/idle, -1 NULL */
void cc_https_release(void); /* Completed requests only. */

/* Called only by the existing UART1 owner, never a second modem driver.
 * send must COPY into stable DMA memory. poll returns 1 while owning an AT
 * acknowledgement, 2 if ambiguous replies require modem reset. grant permits
 * a NEW command; a pending command always retains its acknowledgement lease.
 */
void cc_https_bind(int (*send)(const unsigned char *, unsigned));
void cc_https_unbind(const char *reason);
int cc_https_busy(void);
int cc_https_poll(unsigned now, int grant);
int cc_https_line(const char *line);
int cc_https_prompt(unsigned char c);
int cc_https_cert_header(const char *line);
int cc_https_cert_byte(unsigned char c);
/* Non-cached download URC prefix, excluding the final raw-data comma. */
int cc_https_native_stream_header(const char *line);
int cc_https_native_read_header(const char *line);
int cc_https_native_read_byte(unsigned char c);
int cc_https_receive_begin(int socket, int length);
void cc_https_receive_hex(unsigned char c);
int cc_https_owns_socket(int socket);

/* Streaming file download status for the MP3 decoder VFS. */
unsigned cc_https_native_stream_written(void);
int cc_https_native_stream_done(void);
int cc_https_native_stream_failed(void);

#endif
