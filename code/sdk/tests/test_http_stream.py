"""Host regression for the production ML307Y receive/state machine (requires gcc).

Only SDK configuration, timer and file IO are replaced. The real C parser and
transaction state machine are compiled unchanged. No network/hardware is used.
Run: python tests/test_http_stream.py
"""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
BOARD = ROOT / "apps/watch/board/br28/board_7014f5_demo"
PREAMBLE = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned char u8;
#define CC_HTTPS_TEST_ENABLE 4
#define CC_SCENIC_DIALOG_ACTIVE 1
#define MIN(a,b) ((a)<(b)?(a):(b))
#define zalloc(n) calloc(1,n)
static unsigned now_ms;
static unsigned timer_get_ms(void) { return now_ms; }
static int write_fail;
static unsigned sdk_write(FILE *f, const void *p, unsigned n) {
    return write_fail ? 0 : (unsigned)fwrite(p,1,n,f);
}
#define fwrite(f,p,n) sdk_write(f,p,n)
static const char scenic_ca[] = "test-only-ca";
'''

HARNESS = r'''
static char rx[2048], last_at[512];
static unsigned used;
static int tx(const u8 *p, unsigned n) {
    assert(n < sizeof(last_at));
    memcpy(last_at,p,n); last_at[n]=0; return 0;
}
static void reset_rx(void) { used=0; now_ms=0; write_fail=0; }
/* Same comma-before-payload routing as modem_tick, fed one byte at a time.
 * Every AT prefix, CR/LF and MP3 sample may cross a UART read boundary. */
static void feed(const void *p, unsigned n) {
    const u8 *b=p;
    for (unsigned i=0;i<n;i++) {
        u8 c=b[i];
        if (cc_https_native_read_byte(c)) continue;
        if (c==',' && used>=12) {
            rx[used]=0;
            if (cc_https_native_read_header(rx) || cc_https_native_stream_header(rx)) {
                used=0; continue;
            }
        }
        if (c=='\r') continue;
        if (c=='\n') {
            rx[used]=0;
            if (used) cc_https_line(rx);
            used=0;
        } else { assert(used+1 < sizeof(rx)); rx[used++]=c; }
    }
}
static void text(const char *s) { feed(s,(unsigned)strlen(s)); }
static void start_stream(void) {
    reset_rx(); cc_https_bind(tx);
    http=zalloc(sizeof(*http)); assert(http);
    http->state=N_WAIT; http->native=http->native_download=http->native_owned=1;
    http->native_id=0; http->download_file=tmpfile(); assert(http->download_file);
}
static void header(unsigned status) {
    char s[160];
    snprintf(s,sizeof(s),"+MHTTPURC: \"header\",0,%u,19,HTTP/1.1 200 OK\r\n\r\n\r\n",status);
    text(s);
}
static void body(unsigned total,unsigned sum,const void *b,unsigned n) {
    char s[100];
    snprintf(s,sizeof(s),"+MHTTPURC: \"content\",0,%u,%u,%u,",total,sum,n);
    text(s); feed(b,n); text("\r\n");
}
static void dispose(void) {
    fclose(http->download_file); free(http); http=NULL;
}
static void binary_download(unsigned size,int chunked) {
    start_stream(); header(200);
    unsigned char *expected=malloc(size), *actual=malloc(size);
    assert(expected && actual);
    for (unsigned i=0;i<size;i++) expected[i]=(u8)i;
    const char fake[]="\r\nOK\r\n+MHTTPURC: \"err\",0,8\r\n";
    memcpy(expected+100,fake,sizeof(fake));
    for (unsigned offset=0;offset<size;) {
        unsigned n=MIN(512U,size-offset); offset+=n;
        body(chunked?0:size,offset,expected+offset-n,n);
    }
    if (chunked) {
        assert(!http->native_event);
        /* Chunked terminal URC without the optional raw-data comma. */
        char s[100]; snprintf(s,sizeof(s),"+MHTTPURC: \"content\",0,0,%u,0\r\n",size); text(s);
    }
    assert(!http->error && !http->poison && !http->native_raw_left);
    assert(http->native_event && http->download_written==size);
    rewind(http->download_file);
    assert(fread(actual,1,size,http->download_file)==size);
    assert(!memcmp(actual,expected,size));
    /* Completion deletes the instance without issuing MHTTPREAD. */
    assert(cc_https_poll(1,1)==1 && http->state==N_DELETE);
    assert(!strcmp(last_at,"AT+MHTTPDEL=0\r"));
    text("OK\r\n"); cc_https_poll(2,1);
    struct cc_https_result result;
    assert(cc_https_get_result(&result)==1 && result.length==size && !result.error);
    cc_https_release(); free(expected); free(actual);
}
static void failures(void) {
    unsigned char b[512]={0};
    start_stream(); header(200); body(1024,513,b,512);
    assert(http->error && !http->native_raw_left && !http->download_written);
    dispose();
    start_stream(); header(404);
    assert(http->error && http->status==404 && !http->native_raw_left); dispose();
    start_stream(); header(200); body(1024,512,b,512);
    assert(!http->native_event && !http->error);
    cc_https_poll(NATIVE_DOWNLOAD_RESPONSE_MS+1,0);
    assert(http->error && http->state==N_TERM); dispose();
    start_stream(); header(200);
    text("+MHTTPURC: \"content\",0,512,512,512,"); feed(b,100);
    assert(cc_https_poll(COMMAND_MS+1,0)==2 && http->poison); dispose();
    start_stream(); header(200); write_fail=1; body(512,512,b,512);
    assert(http->error && !http->native_event && !http->native_raw_left); dispose();
    start_stream(); header(200);
    text("+MHTTPURC: \"content\",0,524289,512,512,");
    assert(http->poison); dispose();
}
static void cached_json(void) {
    reset_rx(); cc_https_bind(tx); http=zalloc(sizeof(*http));
    http->native=http->pending=1; http->native_id=0; http->state=N_READ_BODY;
    http->native_body_size=http->native_read_requested=2;
    text("+MHTTPREAD: 0,1,0,2,{}\r\nOK\r\n");
    assert(!http->error && !strcmp(http->body,"{}") && http->ack);
    free(http); http=NULL;
}
static void reply_before_ack(void) {
    unsigned char b[17]={0};
    start_stream();
    http->state=N_REQUEST; http->pending=1; http->request_started=1;
    header(200); body(sizeof(b),sizeof(b),b,sizeof(b));
    assert(http->native_event && http->pending && !http->error);
    text("OK\r\n"); cc_https_poll(1,1);
    assert(http->state==N_DELETE && !http->error);
    dispose();
}
static void configuration(void) {
    reset_rx(); cc_https_bind(tx);
    assert(!cc_https_native_get_file("http://test.invalid/audio.mp3","test.tmp"));
    http->native_id=0; http->native_owned=1; http->state=N_CACHE;
    cc_https_poll(0,1); assert(!strcmp(last_at,"AT+MHTTPCFG=\"cached\",0,0\r"));
    text("OK\r\n"); cc_https_poll(1,1);
    assert(!strcmp(last_at,"AT+MHTTPCFG=\"fragment\",0,512,20\r"));
    text("OK\r\n"); cc_https_poll(2,1);
    assert(http->state==N_ENCODING);
    dispose(); remove("test.tmp");
    assert(!cc_https_native_post_json("{}",2)); http->native_id=0; http->state=N_CACHE;
    cc_https_poll(0,1);
    assert(!strcmp(last_at,"AT+MHTTPCFG=\"cached\",0,1,8192\r"));
    free(http); http=NULL;
}
int main(void) {
    configuration();
    binary_download(32779,0); binary_download(16401,1);
    binary_download(512U*1024U,0);
    failures(); cached_json(); reply_before_ack();
    puts("PASS: noncached GET, binary >8KB and 512KB, chunked, abort/error, cached JSON regression");
    return 0;
}
'''


def main():
    compiler = shutil.which("gcc")
    if not compiler:
        raise SystemExit("gcc is required for this host regression")
    source = (BOARD / "chechong_https.c").read_text(encoding="utf-8")
    # Preserve all production code, but replace SDK and CA includes with host IO.
    source = re.sub(r'^#include .*$', '', source, flags=re.MULTILINE)
    with tempfile.TemporaryDirectory(prefix="jxz_http_stream_") as directory:
        temp = Path(directory)
        (temp / "test.c").write_text(
            PREAMBLE + '\n#include "chechong_https.h"\n' + source + HARNESS,
            encoding="utf-8",
        )
        shutil.copyfile(BOARD / "chechong_https.h", temp / "chechong_https.h")
        executable = temp / "test.exe"
        subprocess.run([compiler, "-std=c99", "-O0", "-g", "-fuse-ld=bfd", str(temp / "test.c"),
                        "-o", str(executable)], check=True)
        result = subprocess.run([str(executable)], cwd=temp, capture_output=True, text=True)
        if result.returncode:
            print(result.stdout)
            print(result.stderr)
            raise SystemExit(result.returncode)
        print(result.stdout.splitlines()[-1])


if __name__ == "__main__":
    main()
