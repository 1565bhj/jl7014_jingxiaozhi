#include "app_config.h"
#ifdef CONFIG_BOARD_CHECHONG
#include "system/includes.h"
#include "app_main.h"
#include "tone_player.h"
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
static void scenic_audio_done(void *priv, int interrupted)
{
    (void)priv;
    if (state != AUDIO_PLAYING) return;
    state = interrupted ? AUDIO_READY : AUDIO_IDLE;
    if (!interrupted && count) {
        recent_add(urls[head]);
        head = (head + 1) % SCENIC_AUDIO_QUEUE_MAX; count--;
    }
    printf("[SCENIC-AUDIO] %s; queued=%u\n", interrupted ? "deferred" : "completed", count);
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
    if (state == AUDIO_PLAYING) {
        tone_play_stop_by_path((char *)SCENIC_AUDIO_FILE);
        state = AUDIO_READY;
        puts("[SCENIC-AUDIO] yielded to dialogue\n");
    }
}
int cc_scenic_audio_busy(void)
{
    return state != AUDIO_IDLE || count != 0;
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
    if (dialog) {
        if (state == AUDIO_PLAYING) cc_scenic_audio_yield();
        return;
    }
    if (state == AUDIO_READY && !tone_get_status()) {
        int rc = tone_play_with_callback_by_name((char *)SCENIC_AUDIO_FILE, 0, scenic_audio_done, NULL);
        if (!rc) { state = AUDIO_PLAYING; puts("[HTTP][SCENIC-AUDIO] playback started\n"); }
        else { state = AUDIO_IDLE; if (count) { head = (head + 1) % SCENIC_AUDIO_QUEUE_MAX; count--; } }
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
