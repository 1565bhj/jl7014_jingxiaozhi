#include "app_config.h"
#ifdef CONFIG_BOARD_CHECHONG
#include "system/includes.h"
#include "app_main.h"
#include "tone_player.h"
#include "media/application/audio_dec_app.h"
#include "audio_config.h"
#include "audio_dec/audio_dec_bt.h"
#include "chechong_https.h"
#include "chechong_dialog.h"
#include "chechong_opus_play.h"
#include "chechong_scenic_audio.h"

#define SCENIC_AUDIO_QUEUE_MAX 4
#define SCENIC_AUDIO_URL_MAX 1024
#define SCENIC_AUDIO_FILE "mnt/rec_sdfile/C/scenic_tmp.mp3"
#define SCENIC_AUDIO_RANGE_SIZE (200U * 1024U)
#define SCENIC_AUDIO_RECENT_MAX 8
#define SCENIC_AUDIO_DEDUP_MS (10U * 60U * 1000U)
static char urls[SCENIC_AUDIO_QUEUE_MAX][SCENIC_AUDIO_URL_MAX];
static char recent_urls[SCENIC_AUDIO_RECENT_MAX][SCENIC_AUDIO_URL_MAX];
static unsigned recent_at[SCENIC_AUDIO_RECENT_MAX], recent_next;
static unsigned head, count;
static enum { AUDIO_IDLE, AUDIO_DOWNLOADING, AUDIO_READY, AUDIO_PLAYING } state;
static unsigned diagnostic_at;
static unsigned download_offset;
static struct audio_dec_file_app_hdl *scenic_dec;
static unsigned scenic_dec_started;
static volatile unsigned scenic_dec_finished;
static unsigned scenic_dec_probe_logged;
static struct audio_dec_format_hdl scenic_mp3_format[] = {
    {"mp3", AUDIO_CODING_MP3},
    {0, 0},
};
static int (*scenic_dec_orig_evt_cb)(void *, enum audio_dec_app_event, int *);
typedef struct {
    FILE *reader;
    unsigned offset;
} scenic_stream_file_t;

static int scenic_stream_read(void *hdl, void *buf, u32 len)
{
    scenic_stream_file_t *stream = (scenic_stream_file_t *)hdl;
    unsigned available;
    unsigned n;
    unsigned wait_count = 0;
    if (!stream || !stream->reader || !buf || !len) return 0;
    for (;;) {
        available = cc_https_native_stream_written();
        if (available > stream->offset) {
            n = available - stream->offset;
            if (n > len) n = len;
            if (fseek(stream->reader, (int)stream->offset, SEEK_SET)) return 0;
            n = fread(stream->reader, buf, n);
            stream->offset += n;
            if (n) return (int)n;
        }
        if (cc_https_native_stream_done()) return 0;
        if (cc_https_native_stream_failed()) return 0;
        if (++wait_count > 250) {
            printf("[HTTP][SCENIC-AUDIO] stream read wait timeout off=%u written=%u\n",
                   stream->offset, available);
            return 0;
        }
        os_time_dly(2);
    }
}

static int scenic_stream_seek(void *hdl, int offset, int orig)
{
    scenic_stream_file_t *stream = (scenic_stream_file_t *)hdl;
    unsigned base;
    if (!stream) return -1;
    if (orig == SEEK_SET) base = 0;
    else if (orig == SEEK_CUR) base = stream->offset;
    else base = cc_https_native_stream_written();
    if (offset < 0 && (unsigned)(-offset) > base) return -1;
    stream->offset = offset < 0 ? base - (unsigned)(-offset) : base + (unsigned)offset;
    return 0;
}

static int scenic_stream_len(void *hdl)
{
    return (int)cc_https_native_stream_written();
}

static struct audio_dec_app_file_hdl scenic_stream_file_ops = {
    .read = scenic_stream_read,
    .seek = scenic_stream_seek,
    .len = scenic_stream_len,
};
static scenic_stream_file_t scenic_stream_file;

static void scenic_audio_log_file_probe(unsigned audio_bytes)
{
    FILE *file = fopen(SCENIC_AUDIO_FILE, "r");
    unsigned char first[16] = {0}, last[16] = {0};
    unsigned first_n, last_n;
    if (!file) {
        puts("[HTTP][SCENIC-AUDIO] file probe open failed\n");
        return;
    }
    first_n = fread(file, first, sizeof(first));
    /* rec_sdfile seek offsets are relative to the MP3 payload and only
     * implement SEEK_SET reliably; avoid SEEK_END, which is treated as CUR. */
    if (audio_bytes >= sizeof(last) &&
        !fseek(file, (int)(audio_bytes - sizeof(last)), SEEK_SET))
        last_n = fread(file, last, sizeof(last));
    else
        last_n = 0;
    fclose(file);
    printf("[HTTP][SCENIC-AUDIO] file probe first=%u:", first_n);
    for (unsigned i = 0; i < first_n; i++) printf("%02X", first[i]);
    printf(" last=%u:", last_n);
    for (unsigned i = 0; i < last_n; i++) printf("%02X", last[i]);
    puts("\n");
}

static int queue_contains(const char *url)
{
    for (unsigned i = 0; i < count; i++) {
        unsigned slot = (head + i) % SCENIC_AUDIO_QUEUE_MAX;
        if (!strcmp(urls[slot], url)) return 1;
    }
    return 0;
}
static int recent_contains(const char *url, unsigned now)
{
    for (unsigned i = 0; i < SCENIC_AUDIO_RECENT_MAX; i++)
        if (recent_urls[i][0] && now - recent_at[i] < SCENIC_AUDIO_DEDUP_MS &&
            !strcmp(recent_urls[i], url)) return 1;
    return 0;
}
static void recent_add(const char *url)
{
    unsigned slot = recent_next++ % SCENIC_AUDIO_RECENT_MAX;
    strcpy(recent_urls[slot], url);
    recent_at[slot] = timer_get_ms();
}

static int dialogue_busy(void)
{
    return app_var.goto_poweroff_flag || cc_dialog_audio_busy() ||
           chechong_opus_play_busy() || bt_audio_is_running();
}

static int scenic_audio_dec_evt_cb(void *priv, enum audio_dec_app_event event, int *param)
{
    if (event == AUDIO_DEC_APP_EVENT_DEC_PROBE && scenic_dec && scenic_dec->dec &&
        !scenic_dec_probe_logged) {
        scenic_dec_probe_logged = 1;
        printf("[SCENIC-AUDIO] decoder probe fmt_coding=%u ops_coding=%u sr=%u ch=%u out_ch=%u\n",
               scenic_dec->dec->decoder.fmt.coding_type,
               scenic_dec->dec->decoder.dec_ops ? scenic_dec->dec->decoder.dec_ops->coding_type : 0,
               scenic_dec->dec->decoder.fmt.sample_rate,
               scenic_dec->dec->ch_num,
               scenic_dec->dec->out_ch_num);
        printf("[SCENIC-AUDIO] output samplerate=%d\n", app_audio_output_samplerate_get());
    } else if (event == AUDIO_DEC_APP_EVENT_START_OK && scenic_dec && scenic_dec->dec) {
        scenic_dec_started = 1;
        printf("[SCENIC-AUDIO] decoder start ok fmt_coding=%u ops_coding=%u sr=%u ch=%u out_ch=%u status=%d\n",
               scenic_dec->dec->decoder.fmt.coding_type,
               scenic_dec->dec->decoder.dec_ops ? scenic_dec->dec->decoder.dec_ops->coding_type : 0,
               scenic_dec->dec->decoder.fmt.sample_rate,
               scenic_dec->dec->ch_num,
               scenic_dec->dec->out_ch_num,
               audio_dec_app_get_status(scenic_dec->dec));
        printf("[SCENIC-AUDIO] output samplerate=%d\n", app_audio_output_samplerate_get());
    } else if (event == AUDIO_DEC_APP_EVENT_START_ERR) {
        scenic_dec_finished = 1;
        puts("[SCENIC-AUDIO] decoder start error\n");
    } else if (event == AUDIO_DEC_APP_EVENT_PLAY_END) {
        scenic_dec_finished = 1;
        puts("[SCENIC-AUDIO] decoder play end event\n");
    } else if (event == AUDIO_DEC_APP_EVENT_DEC_CLOSE) {
        puts("[SCENIC-AUDIO] decoder close event\n");
    }
    return scenic_dec_orig_evt_cb ? scenic_dec_orig_evt_cb(priv, event, param) : 0;
}
void cc_scenic_audio_enqueue(const char *url)
{
    if (!url || strncmp(url, "https://", 8) || strlen(url) >= SCENIC_AUDIO_URL_MAX) return;
    unsigned now = timer_get_ms();
    if (queue_contains(url) || recent_contains(url, now)) {
        printf("[SCENIC-AUDIO] duplicate suppressed url=%s\n", url);
        return;
    }
    if (count >= SCENIC_AUDIO_QUEUE_MAX) { puts("[SCENIC-AUDIO] queue full; drop URL\n"); return; }
    unsigned slot = (head + count) % SCENIC_AUDIO_QUEUE_MAX;
    strcpy(urls[slot], url); count++;
    printf("[SCENIC-AUDIO] queued index=%u count=%u\n", slot, count);
}
void cc_scenic_audio_yield(void)
{
    if (state == AUDIO_PLAYING && scenic_dec) {
        audio_dec_file_app_close(scenic_dec);
        scenic_dec = NULL;
        scenic_dec_started = 0;
        scenic_dec_finished = 0;
        scenic_dec_probe_logged = 0;
        scenic_dec_orig_evt_cb = NULL;
        if (scenic_stream_file.reader) { fclose(scenic_stream_file.reader); scenic_stream_file.reader = NULL; }
        state = AUDIO_READY;
        puts("[SCENIC-AUDIO] yielded to dialogue\n");
    }
}
int cc_scenic_audio_busy(void)
{
    return state != AUDIO_IDLE || count != 0;
}
static int scenic_audio_start_stream_decoder(void)
{
    unsigned written = cc_https_native_stream_written();
    if (written < 32768U || scenic_dec) return 0;
    scenic_stream_file.reader = fopen(SCENIC_AUDIO_FILE, "r");
    scenic_stream_file.offset = 0;
    if (!scenic_stream_file.reader) {
        puts("[HTTP][SCENIC-AUDIO] stream reader open failed\n");
        return -1;
    }
    scenic_dec = audio_dec_file_app_create((char *)SCENIC_AUDIO_FILE, 0);
    if (!scenic_dec) {
        fclose(scenic_stream_file.reader);
        scenic_stream_file.reader = NULL;
        puts("[HTTP][SCENIC-AUDIO] stream decoder create failed\n");
        return -1;
    }
    scenic_dec->format = scenic_mp3_format;
    scenic_dec->dec->dec_type = AUDIO_CODING_MP3;
    scenic_dec->file_hdl = &scenic_stream_file;
    scenic_dec->dec->file_hdl = &scenic_stream_file;
    scenic_dec->dec->file = &scenic_stream_file_ops;
    scenic_dec_orig_evt_cb = scenic_dec->dec->evt_cb;
    scenic_dec->dec->evt_cb = scenic_audio_dec_evt_cb;
    scenic_dec_finished = 0;
    scenic_dec_started = 0;
    scenic_dec_probe_logged = 0;
    printf("[HTTP][SCENIC-AUDIO] stream decoder start buffered=%u\n", written);
    int rc = audio_dec_file_app_open(scenic_dec);
    printf("[HTTP][SCENIC-AUDIO] stream decoder open rc=%d\n", rc);
    if (rc) {
        scenic_dec = NULL;
        scenic_dec_orig_evt_cb = NULL;
        fclose(scenic_stream_file.reader);
        scenic_stream_file.reader = NULL;
        return -1;
    }
    state = AUDIO_PLAYING;
    return 1;
}
void cc_scenic_audio_poll(void)
{
    struct cc_https_result result;
    unsigned now = timer_get_ms();
    int dialog = dialogue_busy();
    if (count && now - diagnostic_at >= 1000) {
        diagnostic_at = now;
        printf("[HTTP][SCENIC-AUDIO] wait state=%d queued=%u dialog=%d tone=%d https=%d\n",
               state, count, dialog, tone_get_status(), cc_https_busy());
    }
    if (state == AUDIO_DOWNLOADING && cc_https_get_result(&result) == 1) {
        int ok = !result.error && result.length &&
                 ((result.status == 200 && !download_offset) || result.status == 206);
        int full_segment = ok && result.status == 206 &&
                           result.length == SCENIC_AUDIO_RANGE_SIZE;
        unsigned segment_bytes = result.length;
        unsigned segment_status = result.status;
        printf("[HTTP][SCENIC-AUDIO] download result status=%u bytes=%u error=%s\n",
               result.status, result.length, result.error ? result.error : "none");
        cc_https_release();
        if (full_segment && count) {
            download_offset += segment_bytes;
            int rc = cc_https_native_get_file_range(urls[head], SCENIC_AUDIO_FILE,
                                                    download_offset,
                                                    download_offset + SCENIC_AUDIO_RANGE_SIZE - 1U,
                                                    1);
            if (!rc) {
                state = AUDIO_DOWNLOADING;
                printf("[HTTP][SCENIC-AUDIO] next range start=%u bytes=%u\n",
                       download_offset, segment_bytes);
                return;
            }
            printf("[HTTP][SCENIC-AUDIO] next range failed rc=%d offset=%u\n",
                   rc, download_offset);
            ok = 0;
        }
        state = ok ? AUDIO_READY : AUDIO_IDLE;
        if (ok) scenic_audio_log_file_probe(result.length);
        if (!ok && count) { head = (head + 1) % SCENIC_AUDIO_QUEUE_MAX; count--; }
        printf("[HTTP][SCENIC-AUDIO] download %s status=%u bytes=%u queued=%u\n",
               ok ? "ok" : "failed", segment_status, segment_bytes, count);
    }
    if (state == AUDIO_DOWNLOADING && !dialog && !tone_get_status() &&
        !scenic_dec && cc_https_native_stream_written() >= 32768U) {
        int stream_rc = scenic_audio_start_stream_decoder();
        if (stream_rc < 0) {
            cc_https_release();
            state = AUDIO_IDLE;
            if (count) { head = (head + 1) % SCENIC_AUDIO_QUEUE_MAX; count--; }
        }
    }
    if (state == AUDIO_PLAYING && scenic_dec) {
        int dec_status = scenic_dec_finished ? AUDIO_DEC_APP_STATUS_STOP :
                         audio_dec_app_get_status(scenic_dec->dec);
        if (!scenic_dec_finished && dec_status == AUDIO_DEC_APP_STATUS_PLAY) {
            scenic_dec_started = 1;
        }
        if (scenic_dec_finished ||
            (dec_status == AUDIO_DEC_APP_STATUS_STOP && scenic_dec_started)) {
            printf("[SCENIC-AUDIO] ordinary decoder playback ended status=%d\n", dec_status);
            scenic_dec = NULL;
            scenic_dec_started = 0;
            scenic_dec_finished = 0;
            scenic_dec_orig_evt_cb = NULL;
            if (scenic_stream_file.reader) { fclose(scenic_stream_file.reader); scenic_stream_file.reader = NULL; }
            if (cc_https_native_stream_done()) cc_https_release();
            state = AUDIO_IDLE;
            if (count) {
                recent_add(urls[head]);
                head = (head + 1) % SCENIC_AUDIO_QUEUE_MAX;
                count--;
            }
        }
    }
    if (dialog) {
        if (state == AUDIO_PLAYING) cc_scenic_audio_yield();
        return;
    }
    if (state == AUDIO_READY && !tone_get_status()) {
        scenic_dec = audio_dec_file_app_create((char *)SCENIC_AUDIO_FILE, 0);
        if (!scenic_dec) {
            printf("[SCENIC-AUDIO] ordinary decoder create failed file=%s\n", SCENIC_AUDIO_FILE);
            state = AUDIO_IDLE;
            if (count) { head = (head + 1) % SCENIC_AUDIO_QUEUE_MAX; count--; }
            return;
        }
        /* This downloaded file is known to be MP3. Force the file decoder
         * format instead of allowing a stale/default format to select G729. */
        scenic_dec->format = scenic_mp3_format;
        scenic_dec->dec->dec_type = AUDIO_CODING_MP3;
        printf("[SCENIC-AUDIO] force decoder format=MP3 coding=%u dec_type=%u\n",
               AUDIO_CODING_MP3, scenic_dec->dec->dec_type);
        scenic_dec_orig_evt_cb = scenic_dec->dec->evt_cb;
        scenic_dec->dec->evt_cb = scenic_audio_dec_evt_cb;
        scenic_dec_finished = 0;
        scenic_dec_started = 0;
        scenic_dec_probe_logged = 0;
        int rc = audio_dec_file_app_open(scenic_dec);
        printf("[SCENIC-AUDIO] decoder open rc=%d fmt_coding=%u ops_coding=%u sr=%u ch=%u out_ch=%u status=%d\n",
               rc,
               scenic_dec->dec->decoder.fmt.coding_type,
               scenic_dec->dec->decoder.dec_ops ? scenic_dec->dec->decoder.dec_ops->coding_type : 0,
               scenic_dec->dec->decoder.fmt.sample_rate,
               scenic_dec->dec->ch_num,
               scenic_dec->dec->out_ch_num,
               audio_dec_app_get_status(scenic_dec->dec));
        printf("[SCENIC-AUDIO] output samplerate=%d\n", app_audio_output_samplerate_get());
        if (!rc) {
            state = AUDIO_PLAYING;
            printf("[SCENIC-AUDIO] ordinary decoder playback started file=%s\n", SCENIC_AUDIO_FILE);
        } else {
            printf("[SCENIC-AUDIO] ordinary decoder open failed rc=%d\n", rc);
            scenic_dec = NULL;
            scenic_dec_orig_evt_cb = NULL;
            scenic_dec_finished = 0;
            scenic_dec_probe_logged = 0;
            state = AUDIO_IDLE;
            if (count) { head = (head + 1) % SCENIC_AUDIO_QUEUE_MAX; count--; }
        }
        return;
    }
    if (state == AUDIO_IDLE && count && !cc_https_busy() && !tone_get_status()) {
        download_offset = 0;
        int rc = cc_https_native_get_file(urls[head], SCENIC_AUDIO_FILE);
        if (!rc) { state = AUDIO_DOWNLOADING; puts("[HTTP][SCENIC-AUDIO] full download started\n"); }
        else {
            printf("[HTTP][SCENIC-AUDIO] download request failed rc=%d file=%s url=%s\n",
                   rc, SCENIC_AUDIO_FILE, urls[head]);
            head = (head + 1) % SCENIC_AUDIO_QUEUE_MAX; count--;
        }
    }
}
static int scenic_audio_init(void)
{
    int timer_id = sys_timer_add(NULL, (void (*)(void *))cc_scenic_audio_poll, 100);
    printf("[SCENIC-AUDIO] init timer_id=%d\n", timer_id);
    return timer_id ? 0 : -1;
}
late_initcall(scenic_audio_init);
#endif
