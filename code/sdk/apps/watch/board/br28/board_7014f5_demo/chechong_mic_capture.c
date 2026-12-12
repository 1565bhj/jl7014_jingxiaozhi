#include "app_config.h"

#ifdef CONFIG_BOARD_CHECHONG
#include "system/includes.h"
#include "asm/timer.h"
#include "app_main.h"
#include "audio_enc/audio_enc.h"
#include "audio_dec/audio_dec_bt.h"
#include "aec_user.h"
#include "tone_player.h"
#include "chechong_mic_capture.h"
#include "chechong_voice_input.h"
#include "chechong_opus_encode.h"
#include "chechong_opus_play.h"
#include "chechong_position_tone.h"
#include "chechong_residual_echo.h"
#include "chechong_rt_clock.h"
#include "chechong_rt_cpu_clock.h"
#include "chechong_rt_playback.h"

#define MIC_RATE           16000u
#define TONE_LEAD_MS         400u
#define MIC_CAPTURE_MS      6000u
#define MIC_FRAMES         (MIC_RATE * MIC_CAPTURE_MS / 1000u)
#define ADC_CHANNELS            2u
#define TONE_AT_FRAME      (MIC_RATE * TONE_LEAD_MS / 1000u)
#define MIC_GAIN               8
#define REF_GAIN               0
#define AEC_EXPORT_REF_GAIN    8
#define MIC_PREPARE_MS      1000u
#define MIC_TICK_MS           20u
#define VOICE_POST_TICK_MS     5u
#define VOICE_AGC_BATCH       16u
#define VOICE_OPUS_BATCH       6u
#define VOICE_OPUS_SLICE_US 3000u
#define MIC_EXPORT_BYTES      64u
#define MIC_TIMING_MARGIN_MS 100u

// BR28 tone.cfg has six G.729 digit prompts with ~4.3 s of encoded speech.
static const char *speech_list[] = {
    TONE_NUM_1, TONE_NUM_2, TONE_NUM_3, TONE_NUM_4, TONE_NUM_5, TONE_NUM_6, NULL
};
enum test_case { PLAY_ONLY, DOUBLE_TALK, NEAR_ONLY, QUIET, CASE_COUNT };
static const char *const case_names[] = { "play_only", "double_talk", "near_only", "quiet" };
// The first two recordings after the self-test are for near and far speech.
static enum test_case scenario = NEAR_ONLY;

#define RT_BLOCK       CHECHONG_AEC_FRAME_SAMPLES
#define RT_BLOCKS      (MIC_FRAMES / RT_BLOCK)
#define RT_FIFO_BLOCKS 4u
#define LIVE_FIFO_BLOCKS 16u
#define BLOCK_US       (RT_BLOCK * 1000000u / MIC_RATE)
#define HOP_US         (CC_RESIDUAL_HOP * 1000000u / MIC_RATE)

struct export_frame {
    s16 v4;
    union {
        s16 pg8;    // Synchronous reference retained until this AGC frame is processed.
        s16 agc;
    };
};

// BR28 aec.a, agc_adv.c.o. Use the single-mic CVP fallback gains from
// audio_aec_param_init and the vendor's 10 ms frame for gain-only operation.
struct agc_adv_para;
struct agc_adv_init_para {
    float max_lvl;
    float dt_gain_fade_in, dt_gain_fade_out, ndt_gain_fade_in, ndt_gain_fade_out;
    float ndt_max_gain, ndt_min_gain, ndt_speech_thr;
    float dt_max_gain, dt_min_gain, dt_speech_thr;
    int echo_look_ahead;
    float echo_present_thr;
    int echo_hold, frame_size, fs;
};
extern int agc_adv_QueryBufferSize(const struct agc_adv_init_para *params);
extern void agc_adv_Init(struct agc_adv_para *state, const struct agc_adv_init_para *params);
extern void agc_adv_Process(struct agc_adv_para *state, s16 *pg8, s16 *v4, s16 *out, int points);

#define AGC_FRAME (MIC_RATE / 100u)
#define AGC_PEAK_TARGET_DBFS (-12)
#define AGC_NDT_SPEECH_THR_DBFS (-47)
static const struct agc_adv_init_para agc_params = {
    .max_lvl = AGC_PEAK_TARGET_DBFS,
    .dt_gain_fade_in = 1.3f, .dt_gain_fade_out = 0.9f,
    .ndt_gain_fade_in = 1.3f, .ndt_gain_fade_out = 0.9f,
    .ndt_max_gain = 12.f, .ndt_speech_thr = AGC_NDT_SPEECH_THR_DBFS,
    .dt_max_gain = 12.f, .dt_speech_thr = -40.f, .echo_present_thr = -70.f,
    .frame_size = AGC_FRAME, .fs = MIC_RATE,
};
_Static_assert(sizeof(agc_params) == 64 && MIC_FRAMES % AGC_FRAME == 0 &&
               AGC_FRAME <= RT_BLOCK, "BR28 AGC parameter and frame layout");
static struct agc_adv_para *agc_state;
static unsigned agc_offset, agc_changed;
struct adc_block {
    s16 pair[RT_BLOCK * ADC_CHANNELS];
    u32 arrival_us;
};
struct processing_times {
    u32 linear_us, v4_us[2];
};
struct slow_block {
    u32 block, arrival_us, wait_us, response_us;
    struct processing_times processing;
};
_Static_assert(sizeof(struct export_frame) == 4 && MIC_FRAMES % RT_BLOCK == 0 &&
               RT_BLOCK == CC_RESIDUAL_HOP * 2 && CC_RESIDUAL_DELAY % CC_RESIDUAL_HOP == 0,
               "real-time block and delay alignment");

enum capture_phase { IDLE, SELF_TEST, WARMING, RECORDING, REPORTING, COMPARING_AGC, EXPORTING, ENCODING_OPUS, DUPLEX };
static enum capture_phase phase;
static u8 opus_capture_done;
#define VOICE_PACKETS (MIC_FRAMES / CC_OPUS_FRAME)
#define VOICE_PACKET_BYTES 80u // SDK quality 1, 32 kbit/s CBR, 20 ms per packet.
#define LIVE_PACKET_SLOTS 64u
#define CONNECT_PACKET_SLOTS 512u
#define LIVE_REF_HOPS (CC_RESIDUAL_DELAY / CC_RESIDUAL_HOP)
_Static_assert(CC_OPUS_FRAME == 2 * AGC_FRAME && LIVE_REF_HOPS > 0, "live AGC and Opus alignment");
static struct live_capture {
    s16 delayed_ref[LIVE_REF_HOPS][CC_RESIDUAL_HOP];
    unsigned ref_index, warm_hops;
    s16 ref[AGC_FRAME], v4[AGC_FRAME], pcm[CC_OPUS_FRAME];
    unsigned agc_used, pcm_used, pcm_read;
    const struct cc_opus_encoder_ops *encoder;
    struct cc_opus_encoder_io io;
    u8 *work;
    u8 encoded[CC_DUPLEX_OPUS_BYTES];
    unsigned packet_bytes;
    u8 packets[LIVE_PACKET_SLOTS][CC_DUPLEX_OPUS_BYTES];
    u8 (*connect_packets)[CC_DUPLEX_OPUS_BYTES];
    unsigned produced, consumed, peak;
    u32 last_stats_ms;
} *live;
_Static_assert(CC_OPUS_FRAME * 1000u == MIC_RATE * CC_VOICE_FRAME_MS &&
               CC_VOICE_PACKET_LIMIT == CC_OPUS_PACKET_LIMIT && MIC_FRAMES % CC_OPUS_FRAME == 0,
               "voice recording and transport Opus format");
static struct {
    enum { VOICE_IDLE, VOICE_RECORDING, VOICE_READY } state;
    u8 *data;
    unsigned count;
} voice;
static u8 shutting_down, adc_open, aec_acquired, playback_active, cpu_clock_active;
static u32 capture_id, started_at, offset, crc;
static u32 cpu_clock_before_hz, cpu_clock_during_hz;
static u16 timer_id;
static struct audio_adc_output_hdl output;
static u32 tone_request_frame, tone_end_frame;
static u8 tone_interrupted;
static struct cc_rt_playback_stats playback;
static struct export_frame *samples;
static void *residual_state;
static struct adc_block *fifo;
static unsigned fifo_capacity;
static struct slow_block *slow_blocks;
static unsigned slow_cursor;
static const char *report_error;
static s16 near_input[RT_BLOCK], far_input[RT_BLOCK], linear_output[RT_BLOCK];
static s16 test_mic[RT_BLOCK];

static void discard_voice(void)
{
    free(voice.data);
    memset(&voice, 0, sizeof(voice));
}

static int store_question(unsigned index, const u8 *packet, u16 bytes)
{
    if (index != voice.count || index >= VOICE_PACKETS || bytes != VOICE_PACKET_BYTES) {
        return -1;
    }
    if (!index) {
        voice.data = malloc(VOICE_PACKETS * VOICE_PACKET_BYTES);
        if (!voice.data) {
            return -1;
        }
    }
    memcpy(voice.data + index * VOICE_PACKET_BYTES, packet, bytes);
    voice.count++;
    return 0;
}

// One producer (ADC IRQ) publishes blocks, one task retires them after use.
// queued - completed includes the block currently being processed.
static DEFINE_SPINLOCK(rt_lock);
static OS_SEM work_ready, worker_idle;
static u8 worker_created, session_active, stopping, collecting;
static struct {
    unsigned received, queued, completed, dropped, peak_pending;
    u32 first_us, last_us, first_ms, last_ms, max_adc_gap_us, long_gaps;
    u32 last_queued_ms;
    u32 block_total_us, block_max_us, block_over_budget;
    u32 response_max_us, deadline_misses, slow_count;
    u32 hop_total_us, hop_max_us, hop_over_budget, live_hops, flush_hops;
    u32 clipped, changed, ref_peak, active_ref_blocks;
    const char *error;
    u8 finished;
} rt;

// Use the first wake after boot for a known echo. One frame per timer tick keeps
// power-key and call events responsive while using the same AEC as real captures.
enum { TEST_DELAY = 16, WINDOW_BLOCKS = 64, ECHO_WINDOWS = 5, NEAR_WINDOWS = 2 };
static u8 selftest_done;
static struct {
    u32 random;
    s16 delay[TEST_DELAY];
    unsigned blocks;
    const char *echo_result;
    struct {
        u64 ref_power, mic_power, out_power, error_power;
        unsigned changed, converged_blocks;
    } window;
} test;
_Static_assert(CHECHONG_AEC_FRAME_SAMPLES % TEST_DELAY == 0, "echo delay ring");

// The playback probe is armed after the first ADC block and disarmed before
// the next session. Its event times use that first block as time zero.
u32 cc_rt_capture_time_us(void)
{
    return cc_rt_clock_us() - rt.first_us;
}

static unsigned captured_frames(void)
{
    spin_lock(&rt_lock);
    unsigned frames = rt.received * RT_BLOCK;
    spin_unlock(&rt_lock);
    return frames;
}

static void mic_input(void *priv, s16 *data, int len)
{
    spin_lock(&rt_lock);
    if (!data && !len && (live ? collecting : rt.received < RT_BLOCKS)) {
        rt.error = "adc_preempted";
    } else if (collecting && (live || rt.received < RT_BLOCKS)) {
        if (!data || len != RT_BLOCK * sizeof(s16)) {
            rt.error = "invalid_adc_block";
        } else {
            u32 now = cc_rt_clock_us();
            if (!rt.received) {
                rt.first_us = now;
                rt.first_ms = timer_get_ms();
            } else {
                u32 gap = cc_rt_elapsed_us(rt.last_us, now);
                rt.max_adc_gap_us = MAX(rt.max_adc_gap_us, gap);
                rt.long_gaps += gap > BLOCK_US + BLOCK_US / 2;
            }
            rt.last_us = now;
            rt.last_ms = timer_get_ms();
            rt.received++;
            unsigned pending = rt.queued - rt.completed;
            if (rt.error || pending == fifo_capacity) {
                // The worker may own the oldest slot. On a live overrun drop
                // only this incoming mic/reference pair and resume on the next
                // free slot. Fixed recordings require every original sample.
                rt.dropped++;
                if (!rt.error && !live) {
                    rt.error = "fifo_overflow";
                } else if (!rt.error && rt.last_ms - rt.last_queued_ms > 1000u) {
                    rt.error = "adc_worker_stalled";
                }
            } else {
                struct adc_block *slot = &fifo[rt.queued % fifo_capacity];
                memcpy(slot->pair, data, sizeof(slot->pair));
                slot->arrival_us = now;
                rt.queued++;
                rt.last_queued_ms = rt.last_ms;
                rt.peak_pending = MAX(rt.peak_pending, pending + 1);
                spin_unlock(&rt_lock);
                if (!pending) {
                    os_sem_post(&work_ready);
                }
                return;
            }
        }
    }
    spin_unlock(&rt_lock);
}

static u16 live_pcm_in(void *priv, s16 *pcm, u16 count)
{
    struct live_capture *s = live;
    if (count > CC_OPUS_FRAME - s->pcm_read) {
        return 0;
    }
    memcpy(pcm, s->pcm + s->pcm_read, count * sizeof(*pcm));
    s->pcm_read += count;
    return count;
}

static void live_packet_out(void *priv, u8 *packet, u16 bytes)
{
    struct live_capture *s = live;
    if (!packet || s->packet_bytes || bytes != CC_DUPLEX_OPUS_BYTES) {
        s->packet_bytes = CC_DUPLEX_OPUS_BYTES + 1;
        return;
    }
    memcpy(s->encoded, packet, bytes);
    s->packet_bytes = bytes;
}

// Only the DSP worker calls the codec. Publish to app_core once the codec
// has consumed the entire frame and returned a single valid packet.
static void live_encode_frame(struct live_capture *s)
{
    s->pcm_read = s->packet_bytes = 0;
    u32 result = s->encoder->run(s->work);
    spin_lock(&rt_lock);
    unsigned used = s->produced - s->consumed;
    if (!rt.error) {
        if (result || s->pcm_read != CC_OPUS_FRAME || s->packet_bytes != CC_DUPLEX_OPUS_BYTES) {
            rt.error = "opus_frame";
        } else if (used == (s->connect_packets ? CONNECT_PACKET_SLOTS : LIVE_PACKET_SLOTS)) {
            rt.error = "opus_queue_full";
        } else {
            u8 *slot = s->connect_packets ? s->connect_packets[s->produced % CONNECT_PACKET_SLOTS] :
                                            s->packets[s->produced % LIVE_PACKET_SLOTS];
            memcpy(slot, s->encoded, CC_DUPLEX_OPUS_BYTES);
            s->produced++;
            s->peak = MAX(s->peak, used + 1);
        }
    }
    spin_unlock(&rt_lock);
}

static void live_agc_hop(struct live_capture *s, const s16 *v4, const s16 *ref)
{
    // V4 emits the hop from 384 samples ago. Hold the corresponding original
    // PG8 reference for the same time before passing the pair to the AGC.
    s16 *old_ref = s->delayed_ref[s->ref_index];
    if (s->warm_hops < LIVE_REF_HOPS) {
        s->warm_hops++;
    } else {
        unsigned pos = 0;
        while (pos < CC_RESIDUAL_HOP) {
            unsigned count = MIN(AGC_FRAME - s->agc_used, CC_RESIDUAL_HOP - pos);
            memcpy(s->ref + s->agc_used, old_ref + pos, count * sizeof(s16));
            memcpy(s->v4 + s->agc_used, v4 + pos, count * sizeof(s16));
            pos += count;
            s->agc_used += count;
            if (s->agc_used == AGC_FRAME) {
                agc_adv_Process(agc_state, s->ref, s->v4, s->pcm + s->pcm_used, AGC_FRAME);
                s->agc_used = 0;
                s->pcm_used += AGC_FRAME;
                if (s->pcm_used == CC_OPUS_FRAME) {
                    live_encode_frame(s);
                    s->pcm_used = 0;
                }
            }
        }
    }
    memcpy(old_ref, ref, CC_RESIDUAL_HOP * sizeof(*ref));
    s->ref_index = (s->ref_index + 1) % LIVE_REF_HOPS;
}

static u32 residual_hop(u32 start, const s16 *linear, const s16 *reference)
{
    u32 begin = cc_rt_clock_us();
    cc_residual_process(residual_state, linear, reference, far_input);
    u32 elapsed = cc_rt_elapsed_us(begin, cc_rt_clock_us());
    if (linear) {
        rt.live_hops++;
        rt.hop_total_us += elapsed;
        rt.hop_max_us = MAX(rt.hop_max_us, elapsed);
        rt.hop_over_budget += elapsed > HOP_US;
    } else {
        rt.flush_hops++;
    }
    if (live) {
        live_agc_hop(live, far_input, reference);
    } else if (start >= CC_RESIDUAL_DELAY) {
        struct export_frame *aligned = samples + (start - CC_RESIDUAL_DELAY);
        for (unsigned i = 0; i < CC_RESIDUAL_HOP; i++) {
            rt.changed += aligned[i].v4 != far_input[i];
            aligned[i].v4 = far_input[i];
        }
    }
    return elapsed;
}

static int process_block(const struct adc_block *input, unsigned start, struct processing_times *times)
{
    // -45 dBFS over one 256-sample block. Stop summing once it qualifies.
    const u32 gate_power = 8692403u;
    u32 ref_power = 0;
    for (unsigned i = 0; i < RT_BLOCK; i++) {
        // V4 replaces the raw MIC here once its delayed hop is ready.
        near_input[i] = input->pair[2 * i];
        int ref = input->pair[2 * i + 1];
        if (samples) {
            samples[start + i].v4 = near_input[i];
            samples[start + i].pg8 = ref;
        }
        if (ref_power < gate_power) {
            ref_power += ref * ref;
        }
        rt.ref_peak = MAX(rt.ref_peak, (u32)(ref < 0 ? -ref : ref));
        int scaled = ref * AEC_EXPORT_REF_GAIN;
        rt.clipped += scaled < -32768 || scaled > 32767;
        far_input[i] = MAX(-32768, MIN(32767, scaled));
    }
    rt.active_ref_blocks += ref_power >= gate_power;
    u32 begin = cc_rt_clock_us();
    int err = chechong_aec_process(near_input, far_input, linear_output);
    times->linear_us = cc_rt_elapsed_us(begin, cc_rt_clock_us());
    if (err) {
        return -1;
    }
    // The vendor AEC can mutate both inputs. Supply the unscaled, original
    // PG8 to V4, exactly as in the accepted post-capture implementation.
    for (unsigned i = 0; i < RT_BLOCK; i++) {
        near_input[i] = input->pair[2 * i + 1];
    }
    for (unsigned hop = 0; hop < RT_BLOCK; hop += CC_RESIDUAL_HOP) {
        times->v4_us[hop / CC_RESIDUAL_HOP] = residual_hop(start + hop, linear_output + hop, near_input + hop);
    }
    return 0;
}

static void capture_worker(void *priv)
{
    // Drain the entire queue per wake; the signal itself need not count blocks.
    int wait = 1;
    for (;;) {
        if (wait) {
            os_sem_pend(&work_ready, 0);
        }
        wait = 1;
        spin_lock(&rt_lock);
        if (stopping) {
            session_active = stopping = 0;
            spin_unlock(&rt_lock);
            os_sem_post(&worker_idle);
            continue;
        }
        if (!session_active || rt.error || rt.completed == rt.queued) {
            spin_unlock(&rt_lock);
            continue;
        }
        unsigned index = rt.completed;
        const struct adc_block *input = &fifo[index % fifo_capacity];
        spin_unlock(&rt_lock);
        wait = 0;

        struct processing_times times;
        u32 begin = cc_rt_clock_us();
        int err = process_block(input, index * RT_BLOCK, &times);
        u32 end = cc_rt_clock_us();
        u32 cost = cc_rt_elapsed_us(begin, end);
        u32 response = cc_rt_elapsed_us(input->arrival_us, end);
        if (slow_blocks && !err && (response > BLOCK_US || times.v4_us[0] > HOP_US || times.v4_us[1] > HOP_US)) {
            // This worker owns the slot until completed advances. At most one
            // entry per captured block, including blocks delayed only in FIFO.
            struct slow_block *slow = &slow_blocks[rt.slow_count++];
            slow->block = index;
            slow->arrival_us = input->arrival_us - rt.first_us;
            slow->wait_us = begin - input->arrival_us;
            slow->response_us = response;
            slow->processing = times;
        }
        spin_lock(&rt_lock);
        if (err) {
            if (!rt.error) {
                rt.error = "aec_process";
            }
            spin_unlock(&rt_lock);
            continue;
        }
        rt.completed++;
        rt.block_total_us += cost;
        rt.block_max_us = MAX(rt.block_max_us, cost);
        rt.block_over_budget += cost > BLOCK_US;
        rt.response_max_us = MAX(rt.response_max_us, response);
        rt.deadline_misses += response > BLOCK_US;
        int flush = !live && rt.completed == RT_BLOCKS && !stopping && !rt.error;
        spin_unlock(&rt_lock);
        if (flush) {
            for (u32 tail = 0; tail < CC_RESIDUAL_DELAY; tail += CC_RESIDUAL_HOP) {
                residual_hop(MIC_FRAMES + tail, NULL, NULL);
            }
            spin_lock(&rt_lock);
            rt.finished = 1;
            spin_unlock(&rt_lock);
        }
    }
}

static int prepare_worker(void)
{
    if (!worker_created) {
        if (os_sem_create(&work_ready, 0)) {
            return -1;
        }
        if (os_sem_create(&worker_idle, 0)) {
            os_sem_del(&work_ready, 0);
            return -1;
        }
        // app_core is priority 1. Keep this worker at the same priority so
        // equal-priority time slicing can run the tone-launch timer callback.
        if (os_task_create(capture_worker, NULL, 1, 1024, 0, "cc_rt_aec")) {
            os_sem_del(&worker_idle, 0);
            os_sem_del(&work_ready, 0);
            return -1;
        }
        worker_created = 1;
    }
    spin_lock(&rt_lock);
    session_active = 1;
    spin_unlock(&rt_lock);
    return 0;
}

static void stop_processing(void)
{
    spin_lock(&rt_lock);
    collecting = 0;
    spin_unlock(&rt_lock);
    if (adc_open) {
        chechong_adc_pair_close(&output);
        adc_open = 0;
    }
    spin_lock(&rt_lock);
    int join = session_active;
    stopping = join;
    spin_unlock(&rt_lock);
    if (join) {
        os_sem_post(&work_ready);
        os_sem_pend(&worker_idle, 0);
    }
    if (aec_acquired) {
        chechong_aec_close();
        aec_acquired = 0;
    }
    free(fifo);
    fifo = NULL;
    free(residual_state);
    residual_state = NULL;
}

static void print_rt_summary(void)
{
    printf("[RT] ADC id=%u received=%u queued=%u processed=%u dropped=%u peak_pending=%u capacity=%u "
           "span_us=%u span_ms=%u max_gap_us=%u gaps_over_24ms=%u\n",
           capture_id, rt.received, rt.queued, rt.completed, rt.dropped, rt.peak_pending,
           RT_FIFO_BLOCKS, rt.last_us - rt.first_us, rt.last_ms - rt.first_ms, rt.max_adc_gap_us,
           rt.long_gaps);
    printf("[RT] REF id=%u pg8_peak=%u active_blocks=%u clip_total=%u\n",
           capture_id, rt.ref_peak, rt.active_ref_blocks, rt.clipped);
    printf("[RT] BLOCK id=%u budget_us=%u total_us=%u max_us=%u over=%u response_max_us=%u deadline_misses=%u\n",
           capture_id, (unsigned)BLOCK_US, rt.block_total_us, rt.block_max_us, rt.block_over_budget,
           rt.response_max_us, rt.deadline_misses);
    printf("[RT] V4 id=%u live_hops=%u flush_hops=%u budget_us=%u total_us=%u max_us=%u over=%u\n",
           capture_id, rt.live_hops, rt.flush_hops, (unsigned)HOP_US, rt.hop_total_us,
           rt.hop_max_us, rt.hop_over_budget);
    if (slow_blocks) {
        printf("[RT] TRACE id=%u slow_blocks=%u\n", capture_id, rt.slow_count);
    }
    if (tone_request_frame) {
        printf("[RT] PLAY id=%u end_frame=%u interrupted=%u dac_files=%u dac_primed_files=%u "
               "dac_polls=%u dac_empty_polls=%u\n",
               capture_id, tone_end_frame, (unsigned)tone_interrupted, playback.files, playback.primed_files,
               playback.polls, playback.empty_polls);
        for (unsigned i = 0; i < CC_RT_DIGIT_COUNT; i++) {
            const struct cc_rt_digit_timing *digit = &playback.digits[i];
            printf("[RT] DIGIT id=%u digit=%u valid=%u start_us=%u first_pcm_us=%u close_us=%u\n",
                   capture_id, i + 1, digit->valid, digit->start_us, digit->first_pcm_us, digit->close_us);
        }
    }
}

static void end_playback_probe(void)
{
    if (playback_active) {
        cc_rt_playback_end(&playback);
        playback_active = 0;
    }
}

static int start_cpu_clock(void)
{
    if (cc_rt_cpu_clock_start(&cpu_clock_before_hz, &cpu_clock_during_hz)) {
        return -1;
    }
    cpu_clock_active = 1;
    printf("[RT] CLOCK id=%u before_hz=%u during_hz=%u request_floor_hz=96000000\n",
           capture_id, cpu_clock_before_hz, cpu_clock_during_hz);
    return 0;
}

static void stop_cpu_clock(void)
{
    if (cpu_clock_active) {
        u32 after_hz = cc_rt_cpu_clock_stop();
        cpu_clock_active = 0;
        printf("[RT] CLOCK_END id=%u restored_hz=%u\n", capture_id, after_hz);
    }
}

static int start_live_encoder(struct live_capture *s)
{
    s->encoder = get_opus_enc_ops();
    if (!s->encoder || !s->encoder->need_buf || !s->encoder->open || !s->encoder->run) {
        return -1;
    }
    u32 bytes = s->encoder->need_buf(CC_OPUS_RATE);
    s->work = bytes ? zalloc(bytes) : NULL;
    if (!s->work) {
        return -1;
    }
    s->io.priv = s;
    s->io.input = live_pcm_in;
    s->io.output = live_packet_out;
    return s->encoder->open(s->work, &s->io, CC_DUPLEX_OPUS_QUALITY, CC_OPUS_RATE) ? -1 : 0;
}

// The fixed-window tests and the duplex stream use the same ADC, AEC
// reference gain and V4. Allocate only the recording buffers each one uses.
static const char *open_capture_input(void)
{
    fifo_capacity = live ? LIVE_FIFO_BLOCKS : RT_FIFO_BLOCKS;
    fifo = malloc(fifo_capacity * sizeof(*fifo));
    residual_state = malloc(cc_residual_bytes());
    if (!fifo || !residual_state) {
        return "no_ram";
    }
    cc_residual_init(residual_state);
    if (chechong_aec_open()) {
        return "aec_open";
    }
    aec_acquired = 1;
    if (cc_rt_clock_start()) {
        return "rt_clock";
    }
    if (prepare_worker()) {
        return "worker_create";
    }
    output.handler = mic_input;
    if (chechong_adc_pair_open(&output, MIC_RATE, MIC_GAIN, REF_GAIN)) {
        return "adc_open";
    }
    adc_open = 1;
    return NULL;
}

int cc_duplex_mic_active(void)
{
    return phase == DUPLEX;
}

void cc_duplex_mic_stop(void)
{
    if (phase != DUPLEX) {
        return;
    }
    stop_processing();
    stop_cpu_clock();
    if (live) {
        printf("[JD-MIC] LIVE_END in=%u out=%u adc_dropped=%u adc_peak=%u opus_peak=%u reason=%s\n",
               live->produced, live->consumed, rt.dropped, rt.peak_pending, live->peak,
               rt.error ? rt.error : "stop");
        printf("[JD-MIC] LIVE_DSP adc_capacity=%u processed=%u proc_max_us=%u response_max_us=%u "
               "ref_peak=%u ref_active_blocks=%u ref_clipped=%u\n",
               fifo_capacity, rt.completed, rt.block_max_us, rt.response_max_us,
               rt.ref_peak, rt.active_ref_blocks, rt.clipped);
        free(live->work);
        free(live->connect_packets);
        free(live);
        live = NULL;
    }
    free(agc_state);
    agc_state = NULL;
    phase = IDLE;
}

static int start_duplex_mic(int buffer_before_connect)
{
    cc_position_tone_yield();
    if (phase != IDLE || voice.state != VOICE_IDLE || shutting_down || app_var.goto_poweroff_flag ||
        bt_audio_is_running() || tone_get_status() || chechong_opus_play_busy()) {
        return -1;
    }
    phase = DUPLEX;
    capture_id++;
    memset(&rt, 0, sizeof(rt));
    live = zalloc(sizeof(*live));
    int size = agc_adv_QueryBufferSize(&agc_params);
    agc_state = size > 0 ? malloc(size) : NULL;
    const char *error = NULL;
    if (live && buffer_before_connect) {
        live->connect_packets = malloc(CONNECT_PACKET_SLOTS * sizeof(*live->connect_packets));
    }
    if (!live || !agc_state || (buffer_before_connect && !live->connect_packets)) {
        error = "no_ram";
    } else if (start_live_encoder(live)) {
        error = "opus_open";
    } else {
        agc_adv_Init(agc_state, &agc_params);
        error = open_capture_input();
        if (!error && start_cpu_clock()) {
            error = "cpu_clock";
        }
    }
    if (error) {
        printf("[JD-MIC] LIVE_FAIL reason=%s\n", error);
        cc_duplex_mic_stop();
        return -1;
    }
    spin_lock(&rt_lock);
    started_at = timer_get_ms();
    live->last_stats_ms = started_at;
    collecting = 1;
    spin_unlock(&rt_lock);
    printf("[JD-MIC] LIVE_START rate=%u frame_ms=%u packet_bytes=%u\n",
           MIC_RATE, CC_VOICE_FRAME_MS, CC_DUPLEX_OPUS_BYTES);
    return 0;
}

int cc_duplex_mic_start(void)
{
    return start_duplex_mic(0);
}

int cc_duplex_mic_start_buffered(void)
{
    return start_duplex_mic(1);
}

int cc_duplex_mic_pending(void)
{
    if (!cc_duplex_mic_active()) {
        return -1;
    }
    spin_lock(&rt_lock);
    int count = rt.error ? -1 : (int)(live->produced - live->consumed);
    spin_unlock(&rt_lock);
    return count;
}

int cc_duplex_mic_packet(u8 *dst, unsigned capacity)
{
    if (!dst || capacity < CC_DUPLEX_OPUS_BYTES || !cc_duplex_mic_active()) {
        return -1;
    }
    spin_lock(&rt_lock);
    u32 now = timer_get_ms();
    if (!rt.error && now - (rt.received ? rt.last_ms : started_at) > 1000u) {
        rt.error = "adc_timeout";
    }
    int result = 0;
    void *drained = NULL;
    if (rt.error) {
        result = -1;
    } else if (live->consumed != live->produced) {
        const u8 *slot = live->connect_packets ? live->connect_packets[live->consumed % CONNECT_PACKET_SLOTS] :
                                                 live->packets[live->consumed % LIVE_PACKET_SLOTS];
        memcpy(dst, slot, CC_DUPLEX_OPUS_BYTES);
        live->consumed++;
        result = CC_DUPLEX_OPUS_BYTES;
    }
    if (live->connect_packets && live->consumed == live->produced) {
        drained = live->connect_packets;
        live->connect_packets = NULL;
    }
    int report = now - live->last_stats_ms >= 10000u;
    unsigned in = 0, out = 0, pending = 0, dropped = 0;
    if (report) {
        live->last_stats_ms = now;
        in = live->produced;
        out = live->consumed;
        pending = rt.queued - rt.completed;
        dropped = rt.dropped;
    }
    spin_unlock(&rt_lock);
    if (drained) {
        free(drained);
    }
    if (report) {
        printf("[JD-MIC] LIVE_STATS in=%u out=%u adc_pending=%u adc_dropped=%u opus_pending=%u\n",
               in, out, pending, dropped, in - out);
    }
    return result;
}

static void stop_recording(void)
{
    stop_processing();
    end_playback_probe();
    if (tone_request_frame && !tone_end_frame) {
        tone_play_stop_by_path((char *)speech_list[0]);
    }
    stop_cpu_clock();
}

static void release_capture(void)
{
    if (timer_id) {
        sys_timer_del(timer_id);
        timer_id = 0;
    }
    if (phase == WARMING || phase == RECORDING) {
        stop_recording();
    } else if (phase == ENCODING_OPUS) {
        cc_opus_encode_stop();
        clock_remove_set(CHECHONG_RT_CLK);
    } else if (phase == COMPARING_AGC && voice.state == VOICE_RECORDING) {
        clock_remove_set(CHECHONG_RT_CLK);
    } else if (phase == SELF_TEST && aec_acquired) {
        chechong_aec_close();
        aec_acquired = 0;
    }
    free(slow_blocks);
    slow_blocks = NULL;
    free(agc_state);
    agc_state = NULL;
    free(samples);
    samples = NULL;
    if (voice.state == VOICE_RECORDING) {
        discard_voice();
    }
    phase = IDLE;
}

static void report_tick(void)
{
    if (slow_cursor < rt.slow_count) {
        const struct slow_block *s = &slow_blocks[slow_cursor++];
        const struct processing_times *t = &s->processing;
        u32 other = s->response_us - s->wait_us - t->linear_us - t->v4_us[0] - t->v4_us[1];
        printf("[RT] SLOW id=%u block=%u frame=%u arrival_us=%u wait_us=%u linear_us=%u "
               "v4a_us=%u v4b_us=%u other_us=%u response_us=%u\n",
               capture_id, s->block, s->block * RT_BLOCK, s->arrival_us, s->wait_us, t->linear_us,
               t->v4_us[0], t->v4_us[1], other, s->response_us);
        return;
    }
    if (report_error) {
        printf("[MIC] ABORT id=%u reason=%s\n", capture_id, report_error);
        release_capture();
        return;
    }
    free(slow_blocks);
    slow_blocks = NULL;
    int size = agc_adv_QueryBufferSize(&agc_params);
    agc_state = size > 0 ? malloc(size) : NULL;
    if (!agc_state) {
        printf("[MIC] ABORT id=%u reason=agc_alloc bytes=%d\n", capture_id, size);
        release_capture();
        return;
    }
    agc_adv_Init(agc_state, &agc_params);
    agc_offset = agc_changed = 0;
    phase = COMPARING_AGC;
    if (voice.state == VOICE_RECORDING) {
        // The ADC and worker are idle. Service stored PCM on a shorter timer.
        clock_add_set(CHECHONG_RT_CLK);
        sys_timer_modify(timer_id, VOICE_POST_TICK_MS);
    }
    printf("[AGC] BEGIN id=%u stage=post_capture frame=%u max_db=12 ref=pg8 peak_target_dbfs=%d ndt_speech_thr_dbfs=%d\n",
           capture_id, (unsigned)AGC_FRAME, AGC_PEAK_TARGET_DBFS, AGC_NDT_SPEECH_THR_DBFS);
}

static void read_agc_samples(u32 pos, s16 *pcm, u16 count)
{
    for (unsigned i = 0; i < count; i++) {
        pcm[i] = samples[pos + i].agc;
    }
}

static void agc_tick(void)
{
    // ADC and its worker have stopped. Reuse their scratch buffers and bound
    // the work per timer tick so the power key is serviced between batches.
    unsigned batch = voice.state == VOICE_RECORDING ? VOICE_AGC_BATCH : 8u;
    for (unsigned frame = 0; frame < batch && agc_offset < MIC_FRAMES;
         frame++, agc_offset += AGC_FRAME) {
        struct export_frame *p = samples + agc_offset;
        for (unsigned i = 0; i < AGC_FRAME; i++) {
            near_input[i] = p[i].v4;
            far_input[i] = p[i].pg8;
        }
        agc_adv_Process(agc_state, far_input, near_input, linear_output, AGC_FRAME);
        for (unsigned i = 0; i < AGC_FRAME; i++) {
            p[i].agc = linear_output[i];
            agc_changed += p[i].v4 != p[i].agc;
        }
    }
    if (agc_offset < MIC_FRAMES) {
        return;
    }
    printf("[AGC] END id=%u samples=%u changed=%u\n", capture_id, agc_offset, agc_changed);
    free(agc_state);
    agc_state = NULL;
    if (voice.state == VOICE_RECORDING || !opus_capture_done) {
        phase = ENCODING_OPUS;
        if (voice.state != VOICE_RECORDING) {
            clock_add_set(CHECHONG_RT_CLK);
        }
        if (cc_opus_encode_start(capture_id, MIC_FRAMES, read_agc_samples,
                                 voice.state == VOICE_RECORDING ? store_question : NULL)) {
            release_capture();
        }
        return;
    }
    offset = 0;
    crc = 0xffffffffu;
    phase = EXPORTING;
    printf("[MIC] BEGIN id=%u rate=%u samples=%u channels=2 order=v4,agc aec_ref_gain=%u postfilter=v4 agc=jl\n",
           capture_id, MIC_RATE, MIC_FRAMES, (unsigned)AEC_EXPORT_REF_GAIN);
}

static void finish_recording(const char *error)
{
    stop_recording();
    phase = REPORTING;
    report_error = error;
    slow_cursor = 0;
    print_rt_summary();
}

static void abort_capture(const char *reason)
{
    if (phase == RECORDING) {
        finish_recording(reason);
        if (!shutting_down) {
            report_tick();
            return;
        }
    }
    if (phase == SELF_TEST) {
        printf("[AEC-TEST] ABORT reason=%s blocks=%u\n", reason, test.blocks);
    } else {
        if (phase == REPORTING && slow_cursor < rt.slow_count) {
            printf("[RT] TRACE_STOP id=%u emitted=%u slow_blocks=%u\n", capture_id, slow_cursor, rt.slow_count);
        }
        printf("[MIC] ABORT id=%u reason=%s\n", capture_id, reason);
    }
    release_capture();
}

// Keep the input and its power before the vendor call, whose PCM arguments
// are mutable. Use a separate output buffer just like the microphone path.
static void selftest_input(int echo)
{
    for (unsigned i = 0; i < CHECHONG_AEC_FRAME_SAMPLES; i++) {
        test.random = test.random * 1664525u + 1013904223u;
        int noise = (int)(test.random >> 18) - 8192;
        int ref = echo ? noise : 0;
        int mic = echo ? test.delay[i % TEST_DELAY] / 2 : noise / 2;
        test.delay[i % TEST_DELAY] = ref;
        far_input[i] = ref;
        near_input[i] = mic;
        test_mic[i] = mic;
        linear_output[i] = (s16)~mic;
        test.window.ref_power += ref * ref;
        test.window.mic_power += mic * mic;
    }
}

static int erle_db10(float db)
{
    // Reserve a sentinel for a non-finite or implausible vendor metric.
    return (db >= -200.f && db <= 200.f) ? (int)(db * 10.f) : -9999;
}

static void selftest_tick(void)
{
    const unsigned window_samples = WINDOW_BLOCKS * CHECHONG_AEC_FRAME_SAMPLES;
    int echo = test.blocks < ECHO_WINDOWS * WINDOW_BLOCKS;
    struct chechong_aec_status status;
    selftest_input(echo);
    if (chechong_aec_process_with_status(near_input, far_input, linear_output, &status)) {
        abort_capture("aec_process");
        return;
    }
    for (unsigned i = 0; i < CHECHONG_AEC_FRAME_SAMPLES; i++) {
        int out = linear_output[i];
        int error = out - test_mic[i];  // |synthetic mic| <= 4096
        test.window.out_power += out * out;
        test.window.error_power += error * error;
        test.window.changed += error != 0;
    }
    test.window.converged_blocks += status.converged != 0;
    test.blocks++;
    if (test.blocks % WINDOW_BLOCKS) {
        return;
    }
    unsigned window = test.blocks / WINDOW_BLOCKS;
    printf("[AEC-TEST] WINDOW n=%u stage=%s ref_ms=%u mic_ms=%u out_ms=%u err_ms=%u "
           "changed=%u converged_blocks=%u main_db10=%d shadow_db10=%d\n",
           window, echo ? "echo" : "near", (unsigned)(test.window.ref_power / window_samples),
           (unsigned)(test.window.mic_power / window_samples), (unsigned)(test.window.out_power / window_samples),
           (unsigned)(test.window.error_power / window_samples), test.window.changed,
           test.window.converged_blocks, erle_db10(status.main_erle_db), erle_db10(status.shadow_erle_db));

    if (window == ECHO_WINDOWS) {
        test.echo_result = "weak";
        if (!test.window.changed) {
            test.echo_result = "unchanged";
        } else if (test.window.out_power * 4 <= test.window.mic_power) {
            test.echo_result = "attenuated";
        }
    }
    if (window == ECHO_WINDOWS + NEAR_WINDOWS) {
        const char *near_result = test.window.error_power * 100 <= test.window.mic_power ? "preserved" : "altered";
        printf("[AEC-TEST] END echo=%s near=%s blocks=%u\n", test.echo_result, near_result, test.blocks);
        selftest_done = 1;
        release_capture();
        if (chechong_opus_play_start()) {
            puts("[OPUS-PLAY] ABORT reason=start\n");
        }
        return;
    }
    memset(&test.window, 0, sizeof(test.window));
}

static void export_chunk(void)
{
    static const char hex[] = "0123456789ABCDEF";
    const u32 total = MIC_FRAMES * sizeof(*samples);
    const u8 *bytes = (const u8 *)samples + offset;
    // The app_core timer owns this buffer for the synchronous log write.
    static char line[MIC_EXPORT_BYTES * 2 + 1];
    u32 len = MIN(MIC_EXPORT_BYTES, total - offset);

    for (u32 i = 0; i < len; i++) {
        u8 value = bytes[i];
        line[2 * i] = hex[value >> 4];
        line[2 * i + 1] = hex[value & 0xf];
        crc ^= value;
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
        }
    }
    line[2 * len] = '\0';
    printf("[MIC] DATA id=%u offset=%u hex=%s\n", capture_id, offset, line);
    offset += len;
    if (offset == total) {
        printf("[MIC] REF id=%u aec_ref_gain=%u clip_total=%u changed_total=%u\n",
               capture_id, (unsigned)AEC_EXPORT_REF_GAIN, rt.clipped, rt.changed);
        printf("[MIC] END id=%u bytes=%u crc32=%08x\n", capture_id, total, ~crc);
        scenario = (scenario + 1) % CASE_COUNT;
        release_capture();
    }
}

static void test_tone_done(void *priv, int interrupted)
{
    if ((u32)priv == capture_id && phase == RECORDING) {
        tone_end_frame = captured_frames();
        tone_interrupted = interrupted != 0;
        end_playback_probe();
    }
}

static void capture_tick(void *priv)
{
    if (app_var.goto_poweroff_flag) {
        chechong_mic_capture_shutdown();
        return;
    }
    if (phase == SELF_TEST) {
        if (bt_audio_is_running() || tone_get_status()) {
            abort_capture("audio_busy");
        } else {
            selftest_tick();
        }
        return;
    }
    if (phase == REPORTING) {
        report_tick();
        return;
    }
    if (phase == COMPARING_AGC) {
        agc_tick();
        return;
    }
    if (phase == ENCODING_OPUS) {
        unsigned limit = voice.state == VOICE_RECORDING ? VOICE_OPUS_BATCH : 1;
        u32 begin = cc_rt_clock_us();
        int result = 0;
        for (unsigned i = 0; i < limit; ++i) {
            result = cc_opus_encode_tick();
            // Yield between whole codec frames so app_core can process S4 and UART events.
            if (result || (voice.state == VOICE_RECORDING &&
                           cc_rt_clock_us() - begin >= VOICE_OPUS_SLICE_US)) {
                break;
            }
        }
        if (result != 0) {
            if (voice.state == VOICE_RECORDING) {
                if (result > 0 && voice.count == VOICE_PACKETS) {
                    voice.state = VOICE_READY;
                    printf("[JD-MIC] ENCODED packets=%u bytes=%u frame_ms=%u\n",
                           voice.count, voice.count * VOICE_PACKET_BYTES, CC_VOICE_FRAME_MS);
                }
            } else {
                opus_capture_done = result > 0;
            }
            release_capture();
        }
        return;
    }
    if (phase == EXPORTING) {
        export_chunk();
        return;
    }
    spin_lock(&rt_lock);
    const char *error = rt.error;
    unsigned frames = rt.received * RT_BLOCK;
    int done = rt.finished;
    spin_unlock(&rt_lock);
    if (error) {
        abort_capture(error);
        return;
    }
    if (bt_audio_is_running() || (tone_get_status() && (!tone_request_frame || tone_end_frame))) {
        abort_capture("audio_busy");
        return;
    }
    u32 elapsed = timer_get_ms() - started_at;
    if (phase == WARMING && elapsed >= MIC_PREPARE_MS) {
        if (start_cpu_clock()) {
            abort_capture("cpu_clock");
            return;
        }
        printf("[MIC] RECORD id=%u case=%s duration_ms=%u mic_gain=%u ref_gain=%u\n",
               capture_id, voice.state == VOICE_RECORDING ? "question" : case_names[scenario],
               MIC_CAPTURE_MS, (unsigned)MIC_GAIN, (unsigned)REF_GAIN);
        started_at = timer_get_ms();
        phase = RECORDING;
        spin_lock(&rt_lock);
        collecting = 1;
        spin_unlock(&rt_lock);
    } else if (phase == RECORDING) {
        if (tone_interrupted) {
            abort_capture("tone_interrupted");
        } else if (voice.state != VOICE_RECORDING && scenario <= DOUBLE_TALK &&
                   !tone_request_frame && frames >= TONE_AT_FRAME) {
            tone_request_frame = frames;
            if (frames > TONE_AT_FRAME + MIC_RATE / 10) {
                abort_capture("late_tone_request");
                return;
            }
            cc_rt_playback_begin();
            playback_active = 1;
            int err = tone_play_with_callback_by_list(speech_list, 1, test_tone_done, (void *)capture_id);
            printf("[MIC] SPEAKER id=%u digits=1-6 request_frame=%u result=%d\n", capture_id, frames, err);
            if (err) {
                abort_capture("tone_request");
            }
        } else if (done) {
            u32 span = rt.last_us - rt.first_us;
            u32 coarse_us = (rt.last_ms - rt.first_ms) * 1000;
            u32 difference = span > coarse_us ? span - coarse_us : coarse_us - span;
            if (!cc_rt_clock_valid() || difference > MIC_TIMING_MARGIN_MS * 1000) {
                abort_capture("clock_discontinuity");
                return;
            }
            if (span < (MIC_CAPTURE_MS - MIC_TIMING_MARGIN_MS) * 1000 ||
                span > (MIC_CAPTURE_MS + MIC_TIMING_MARGIN_MS) * 1000 ||
                rt.max_adc_gap_us > MIC_TIMING_MARGIN_MS * 1000) {
                abort_capture("adc_timing");
                return;
            }
            if (voice.state != VOICE_RECORDING && scenario <= DOUBLE_TALK &&
                (tone_end_frame < tone_request_frame + MIC_RATE * 4 ||
                 tone_end_frame > MIC_FRAMES - MIC_RATE / 10)) {
                abort_capture("tone_timing");
                return;
            }
            finish_recording(NULL);
            report_tick();
        } else if (elapsed >= MIC_CAPTURE_MS + 500) {
            abort_capture(frames == MIC_FRAMES ? "worker_timeout" : "adc_timeout");
        }
    }
}

int chechong_mic_capture_busy(void)
{
    return phase != IDLE;
}

static void capture_request(int for_dialogue)
{
    cc_position_tone_yield();
    if (shutting_down || app_var.goto_poweroff_flag) {
        return;
    }
    if (chechong_opus_play_busy()) {
        puts("[OPUS-PLAY] busy\n");
        return;
    }
    if (phase != IDLE) {
        if (phase == SELF_TEST) {
            puts("[AEC-TEST] busy\n");
        } else {
            printf("[MIC] busy id=%u\n", capture_id);
        }
        return;
    }
    if (!for_dialogue && !selftest_done) {
        if (bt_audio_is_running() || tone_get_status()) {
            puts("[AEC-TEST] ABORT reason=audio_busy blocks=0\n");
            return;
        }
        int err = chechong_aec_open();
        if (err) {
            printf("[AEC-TEST] ABORT reason=aec_open result=%d blocks=0\n", err);
            return;
        }
        aec_acquired = 1;
        memset(&test, 0, sizeof(test));
        test.random = 1;
        phase = SELF_TEST;
        timer_id = sys_timer_add(NULL, capture_tick, MIC_TICK_MS);
        if (!timer_id) {
            abort_capture("no_timer");
            return;
        }
        printf("[AEC-TEST] BEGIN rate=%u block=%u delay_samples=%u gain=1/2 window_blocks=%u\n",
               MIC_RATE, (unsigned)CHECHONG_AEC_FRAME_SAMPLES, (unsigned)TEST_DELAY, (unsigned)WINDOW_BLOCKS);
        return;
    }
    capture_id++;
    if (bt_audio_is_running() || tone_get_status()) {
        printf("[MIC] ABORT id=%u reason=audio_busy\n", capture_id);
        return;
    }
    phase = WARMING;
    memset(&rt, 0, sizeof(rt));
    memset(&playback, 0, sizeof(playback));
    tone_request_frame = tone_end_frame = 0;
    tone_interrupted = 0;
    samples = malloc(MIC_FRAMES * sizeof(*samples));
    slow_blocks = for_dialogue ? NULL : malloc(RT_BLOCKS * sizeof(*slow_blocks));
    if (!samples || (!for_dialogue && !slow_blocks)) {
        abort_capture("no_ram");
        return;
    }
    const char *error = open_capture_input();
    if (error) {
        abort_capture(error);
        return;
    }
    started_at = timer_get_ms();
    timer_id = sys_timer_add(NULL, capture_tick, MIC_TICK_MS);
    if (!timer_id) {
        abort_capture("no_timer");
        return;
    }
    printf("[MIC] PREPARE id=%u case=%s wait_ms=%u\n", capture_id,
           for_dialogue ? "question" : case_names[scenario], MIC_PREPARE_MS);
}

void chechong_mic_capture_request(void)
{
    if (voice.state == VOICE_IDLE) {
        capture_request(0);
    }
}

int cc_voice_record(void)
{
    if (voice.state != VOICE_IDLE || phase != IDLE) {
        return -1;
    }
    voice.state = VOICE_RECORDING;
    capture_request(1);
    if (phase == IDLE) {
        discard_voice();
        return -1;
    }
    return 0;
}

int cc_voice_ready(void)
{
    if (voice.state == VOICE_RECORDING) {
        return 0;
    }
    return voice.state == VOICE_READY ? 1 : -1;
}

unsigned cc_voice_packets(void)
{
    return voice.state == VOICE_READY ? voice.count : 0;
}

unsigned cc_voice_packet(unsigned index, const u8 **data)
{
    if (!data) {
        return 0;
    }
    *data = NULL;
    if (index >= cc_voice_packets()) {
        return 0;
    }
    *data = voice.data + index * VOICE_PACKET_BYTES;
    return VOICE_PACKET_BYTES;
}

void cc_voice_release(void)
{
    if (voice.state == VOICE_RECORDING) {
        release_capture();
    } else {
        discard_voice();
    }
}

void chechong_mic_capture_shutdown(void)
{
    shutting_down = 1;
    chechong_opus_play_stop();
    if (phase == DUPLEX) {
        cc_duplex_mic_stop();
    } else if (phase != IDLE) {
        abort_capture("shutdown");
    }
    discard_voice();
}
#endif
