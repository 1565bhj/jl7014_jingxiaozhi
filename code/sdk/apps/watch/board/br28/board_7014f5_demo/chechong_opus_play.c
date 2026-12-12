#include "app_config.h"

#ifdef CONFIG_BOARD_CHECHONG
#include "system/includes.h"
#include "asm/timer.h"
#include "app_main.h"
#include "audio_config.h"
#include "audio_dec/audio_dec.h"
#include "audio_dec/audio_dec_bt.h"
#include "tone_player.h"
#include "chechong_joy_config.h"
#include "chechong_mic_capture.h"
#if CC_JOY_DUPLEX
#include "chechong_voice_input.h"
#endif
#include "chechong_opus_play.h"
#include "chechong_position_tone.h"

/* BR28 SDK profile 1 expects an 80-byte SILK packet and outputs 16 kHz PCM. */
struct __OPUSLIB_DEC_OPS {
    u32 (*need_buf)(void);
    u32 (*open)(u32 *work, int bitrate_index);
    u32 (*run)(u32 *work, char *packet, s16 *pcm);
};
extern const struct __OPUSLIB_DEC_OPS *getopuslibdec_ops(void);

enum {
    CLOUD_PACKET_BYTES = 48, SDK_PACKET_BYTES = 80, DECODER_GUARD_BYTES = 2,
    FRAME_SAMPLES = 320, SAMPLE_RATE = 16000,
    PREBUFFER_PACKETS = 16, PACKETS_PER_BLOCK = 32,
    MAX_REPLY_PACKETS = 1500 /* 30 seconds at 20 ms */
};
static const u8 phrase[][CLOUD_PACKET_BYTES] = {
#include "chechong_joyinside_reply.inc"
};
#define PACKET_COUNT (sizeof(phrase) / sizeof(phrase[0]))

/* RFC 6716 section 3.2.5. Keep the encoded SILK frame intact and express the
 * extra bytes as Opus padding. Accept only this probe's 20 ms mono WB format. */
static int pad_cloud_packet(const u8 *src, unsigned bytes, u8 *dst)
{
    unsigned header = 1, end = bytes;
    if (!src || !bytes || bytes > SDK_PACKET_BYTES) {
        return -1;
    }
    if (src[0] == 0x4b) {
        if (bytes < 2 || (src[1] & 0x3f) != 1) {
            return -1;
        }
        header = 2;
        if (src[1] & 0x40) {
            header = 3;
            if (bytes < header || src[2] > end - header) {
                return -1;
            }
            end -= src[2];
        }
    } else if (src[0] != 0x48) {
        return -1;
    }
    if (!dst) {
        return 0;
    }
    unsigned frame_bytes = end - header;
    if (bytes == SDK_PACKET_BYTES) {
        memcpy(dst, src, bytes);
        memset(dst + bytes, 0, DECODER_GUARD_BYTES);
        return 0;
    }
    dst[0] = 0x4b; /* SILK WB mono, 20 ms, code 3 */
    if (frame_bytes == SDK_PACKET_BYTES - 2) {
        dst[1] = 1; /* one frame exactly fills this packet, no padding */
        memcpy(dst + 2, src + header, frame_bytes);
        memset(dst + SDK_PACKET_BYTES, 0, DECODER_GUARD_BYTES);
        return 0;
    }
    dst[1] = 0x41; /* one frame with padding */
    dst[2] = SDK_PACKET_BYTES - 3 - frame_bytes;
    memcpy(dst + 3, src + header, frame_bytes);
    /* The SDK's range decoder may also read two bytes past its packet. */
    memset(dst + 3 + frame_bytes, 0, dst[2] + DECODER_GUARD_BYTES);
    return 0;
}

struct packet_block {
    struct packet_block *next;
    u8 data[];
};

/* CBR fixes the slot size for this round. Allocate just one block at a time. */
struct reply_buffer {
    struct packet_block *first, *last;
    u32 count; /* includes packets already consumed */
    u16 packet_bytes;
};
static struct reply_buffer receiving;

static void free_blocks(struct packet_block *block)
{
    while (block) {
        struct packet_block *next = block->next;
        free(block);
        block = next;
    }
}

enum play_mode { PLAY_SAMPLE, PLAY_REPLY, STREAM_REPLY };
struct opus_playback {
    const struct __OPUSLIB_DEC_OPS *ops;
    struct audio_mixer_ch channel;
    u32 *work;
    u32 last_write_ms, index;
    u32 empty_since_ms, empty_max_ms, empty_40ms;
    u32 last_tick_ms, tick_gap_max_ms;
    u16 timer, offset, peak;
    struct reply_buffer audio;
    enum play_mode mode;
    u8 channel_open, waiting_for_packet;
    const char *source;
    u8 packet[SDK_PACKET_BYTES + DECODER_GUARD_BYTES];
    s16 pcm[FRAME_SAMPLES];
};
static struct opus_playback *playing;
/* A decoder/mixer error can occur between two network callbacks. Report it
 * to the same round even if no more packets arrive before its close. */
static u8 stream_failed;

static void finish(const char *result)
{
    struct opus_playback *p = playing;
    if (!p) {
        return;
    }
    playing = NULL;
    if (p->mode == STREAM_REPLY) {
        stream_failed = 1;
    }
    if (p->timer) {
        sys_timer_del(p->timer);
    }
    if (p->channel_open) {
        audio_mixer_ch_close(&p->channel);
        app_audio_state_exit(APP_AUDIO_STATE_WTONE);
    }
    printf("[OPUS-PLAY] END result=%s packets=%u samples=%u peak=%u source=%s\n",
           result, (unsigned)p->index, (unsigned)p->index * FRAME_SAMPLES, (unsigned)p->peak, p->source);
    if (p->mode != PLAY_SAMPLE && p->index) {
        printf("[OPUS-PLAY] TIMING empty_40ms=%u empty_max_ms=%u tick_gap_max_ms=%u\n",
               (unsigned)p->empty_40ms, (unsigned)p->empty_max_ms, (unsigned)p->tick_gap_max_ms);
    }
    free_blocks(p->audio.first);
    free(p->work);
    free(p);
}

void cc_reply_abort(void)
{
    if (playing && playing->mode == STREAM_REPLY) {
        finish("aborted");
    }
    stream_failed = 0;
    free_blocks(receiving.first);
    memset(&receiving, 0, sizeof(receiving));
}

void cc_reply_interrupt(void)
{
    /* COMPLETE can precede the last audible frame. A barge-in also cancels
     * that sealed reply, while leaving local samples and the microphone alone. */
    if (playing && playing->mode != PLAY_SAMPLE) {
        finish("interrupted");
    }
    cc_reply_abort();
}

static void play_tick(void *priv)
{
    struct opus_playback *p = playing;
    if (!p) {
        return;
    }
    if (app_var.goto_poweroff_flag || tone_get_status() || bt_audio_is_running()) {
        finish("interrupted");
        return;
    }
    u32 now = timer_get_ms();
    /* Ignore the first callback and the timer ticks used only for final drain. */
    if (p->index && (p->index < p->audio.count || p->offset < sizeof(p->pcm))) {
        u32 gap = now - p->last_tick_ms;
        if (gap > p->tick_gap_max_ms) {
            p->tick_gap_max_ms = gap;
        }
    }
    p->last_tick_ms = now;
    if (p->index == p->audio.count && p->offset == sizeof(p->pcm)) {
        if (p->mode == STREAM_REPLY) {
            if (!p->waiting_for_packet) {
                p->waiting_for_packet = 1;
                p->empty_since_ms = now;
            }
            return;
        }
        /* Allow the mixer and hardware FIFO to finish playing the last block. */
        if (!audio_mixer_ch_data_len(&p->channel) && now - p->last_write_ms >= 150) {
            finish(p->peak ? "played" : "silent_pcm");
            return;
        }
    } else {
        if (p->waiting_for_packet) {
            p->waiting_for_packet = 0;
            p->last_write_ms = now; /* The mixer timeout starts when PCM is available. */
        }
        if (p->offset == sizeof(p->pcm)) {
            unsigned slot = p->index % PACKETS_PER_BLOCK;
            const u8 *packet = p->mode == PLAY_SAMPLE ? phrase[p->index] :
                               p->audio.first->data + slot * p->audio.packet_bytes;
            if (pad_cloud_packet(packet, p->audio.packet_bytes, p->packet)) {
                finish("packet_format");
                return;
            }
            if (p->ops->run(p->work, (char *)p->packet, p->pcm) != FRAME_SAMPLES) {
                finish("decode_error");
                return;
            }
            for (unsigned i = 0; i < FRAME_SAMPLES; ++i) {
                int sample = p->pcm[i];
                unsigned magnitude = sample < 0 ? -sample : sample;
                if (magnitude > p->peak) {
                    p->peak = magnitude;
                }
            }
            p->index++;
            if (p->audio.first && slot == PACKETS_PER_BLOCK - 1) {
                struct packet_block *done = p->audio.first;
                p->audio.first = done->next;
                if (!p->audio.first) {
                    p->audio.last = NULL;
                }
                free(done);
            }
            p->offset = 0;
        }
        struct audio_data_frame in = {
            .channel = 1, .sample_rate = SAMPLE_RATE,
            .data = p->pcm + p->offset / sizeof(s16),
            .data_len = sizeof(p->pcm) - p->offset,
        };
        int used = p->channel.entry.data_handler(&p->channel.entry, &in, NULL);
        if (used < 0 || used > in.data_len || (used & 1)) {
            finish("mixer_error");
            return;
        }
        if (used) {
            if (p->index == 1 && !p->offset) {
                printf("[OPUS-PLAY] FIRST_PCM source=%s\n", p->source);
            }
            p->offset += used;
            p->last_write_ms = now;
        }
    }
    if (now - p->last_write_ms > 1500) {
        finish("mixer_timeout");
    }
}

static int other_audio_busy(int cloud_reply)
{
    if (cloud_reply) cc_position_tone_yield();
    if (app_var.goto_poweroff_flag || tone_get_status() || bt_audio_is_running()) {
        return 1;
    }
#if CC_JOY_DUPLEX
    if (cloud_reply && cc_duplex_mic_active()) {
        return 0;
    }
#endif
    return chechong_mic_capture_busy();
}

static int start_playback(enum play_mode mode)
{
    struct opus_playback *p = zalloc(sizeof(*p));
    if (!p) {
        return -1;
    }
    playing = p;
    p->mode = mode;
    p->source = mode == PLAY_SAMPLE ? "joyinside_capture" : "joyinside_live";
    if (mode != PLAY_SAMPLE) {
        p->audio = receiving;
        memset(&receiving, 0, sizeof(receiving));
    } else {
        p->audio.count = PACKET_COUNT;
        p->audio.packet_bytes = CLOUD_PACKET_BYTES;
    }
    p->ops = getopuslibdec_ops();
    if (!p->ops || !p->ops->need_buf || !p->ops->open || !p->ops->run) {
        finish("decoder_unavailable");
        return -1;
    }
    p->work = zalloc(p->ops->need_buf());
    if (!p->work || p->ops->open(p->work, 1)) {
        finish("decoder_open");
        return -1;
    }
    if (audio_mixer_ch_open_head(&p->channel, &mixer)) {
        finish("mixer_open");
        return -1;
    }
    p->channel_open = 1;
    app_audio_state_switch(APP_AUDIO_STATE_WTONE, get_tone_vol());
    audio_mixer_ch_set_src(&p->channel, 1, 0);
    p->offset = sizeof(p->pcm);
    p->last_write_ms = timer_get_ms();
    p->timer = sys_timer_add(NULL, play_tick, 10);
    if (!p->timer) {
        finish("no_timer");
        return -1;
    }
    printf("[OPUS-PLAY] BEGIN source=%s rate=16000 frame_ms=20 packet_bytes=%u sdk_bytes=%u packets=%u streaming=%u\n",
           p->source, (unsigned)p->audio.packet_bytes, (unsigned)SDK_PACKET_BYTES,
           (unsigned)p->audio.count, (unsigned)(mode == STREAM_REPLY));
    return 0;
}

static int reject_reply(const char *reason, unsigned bytes)
{
    printf("[OPUS-PLAY] ABORT source=joyinside_live reason=%s packet_bytes=%u\n", reason, bytes);
    cc_reply_abort();
    return -1;
}

int cc_reply_append(const unsigned char *packet, unsigned bytes)
{
    if (stream_failed) {
        return reject_reply("stream_failed", bytes);
    }
    if ((playing && playing->mode != STREAM_REPLY) || other_audio_busy(1)) {
        return reject_reply("audio_busy", bytes);
    }
    struct reply_buffer *queue = playing ? &playing->audio : &receiving;
    u32 pending = queue->count;
#if CC_JOY_DUPLEX
    if (playing && cc_duplex_mic_active()) {
        pending -= playing->index;
    }
#endif
    if (pending >= MAX_REPLY_PACKETS) {
        return reject_reply("reply_too_long", bytes);
    }
    if (pad_cloud_packet(packet, bytes, NULL) || (queue->count && bytes != queue->packet_bytes)) {
        return reject_reply("packet_format", bytes);
    }
    unsigned slot = queue->count % PACKETS_PER_BLOCK;
    if (!slot) {
        struct packet_block *block = malloc(sizeof(*block) + PACKETS_PER_BLOCK * bytes);
        if (!block) {
            return reject_reply("no_ram", bytes);
        }
        block->next = NULL;
        if (queue->last) {
            queue->last->next = block;
        } else {
            queue->first = block;
            queue->packet_bytes = bytes;
        }
        queue->last = block;
    }
    memcpy(queue->last->data + slot * bytes, packet, bytes);
    /* Only a subsequent packet proves this was a mid-reply wait. COMPLETE or
     * interruption after the last packet should not count as a network gap. */
    if (playing && playing->waiting_for_packet && queue->count == playing->index) {
        u32 wait = timer_get_ms() - playing->empty_since_ms;
        if (wait >= 40) {
            ++playing->empty_40ms;
        }
        if (wait > playing->empty_max_ms) {
            playing->empty_max_ms = wait;
        }
    }
    queue->count++;
#if CC_JOY_LIVE_MIC
    if (queue->count == 1) {
        puts("[OPUS-PLAY] FIRST_PACKET source=joyinside_live\n");
    }
    if (queue->count == PREBUFFER_PACKETS && start_playback(STREAM_REPLY)) {
        return reject_reply("start", bytes);
    }
#endif
    return 0;
}

int cc_reply_play(void)
{
    if (stream_failed) {
        return reject_reply("stream_failed", 0);
    }
    if ((playing && playing->mode != STREAM_REPLY) || other_audio_busy(1)) {
        return reject_reply("audio_busy", 0);
    }
    if (playing) {
        playing->mode = PLAY_REPLY;
        return 0;
    }
    if (!receiving.count) {
        return reject_reply("empty_reply", 0);
    }
    if (start_playback(PLAY_REPLY)) {
        return reject_reply("start", 0);
    }
    return 0;
}

int chechong_opus_play_start(void)
{
    if (receiving.count || playing || stream_failed || other_audio_busy(0)) {
        return -1;
    }
    return start_playback(PLAY_SAMPLE);
}

int chechong_opus_play_busy(void)
{
    return playing || receiving.count;
}

void chechong_opus_play_stop(void)
{
    cc_reply_abort();
    finish("stopped");
}
#endif
