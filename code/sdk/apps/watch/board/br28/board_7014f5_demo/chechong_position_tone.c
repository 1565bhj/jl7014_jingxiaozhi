#include "app_config.h"
#ifdef CONFIG_BOARD_CHECHONG
#include "system/includes.h"
#include "app_main.h"
#include "tone_player.h"
#include "audio_dec/audio_dec_bt.h"
#include "chechong_position_tone.h"
#include "chechong_dialog.h"
#include "chechong_opus_play.h"
#include "chechong_scenic_audio.h"
#include "chechong_mic_capture.h"

#define IDLE_MS 500U
static DEFINE_SPINLOCK(position_tone_lock);
static u8 pending, completed, active, closing;
static u8 idle_seen;
static u32 idle_at;
static const char *cue_path(unsigned kind)
{
    return kind==CC_POSITION_TONE_FIX ? TONE_RES_ROOT_PATH"tone/succ_posi.*" :
                                      TONE_RES_ROOT_PATH"tone/succ_posiup.*";
}
void cc_position_tone_request(enum cc_position_tone kind)
{
    if (kind!=CC_POSITION_TONE_FIX && kind!=CC_POSITION_TONE_UPLOAD) return;
    spin_lock(&position_tone_lock);
    if (!closing && !(completed&kind) && active!=kind) pending|=kind;
    spin_unlock(&position_tone_lock);
}
static void cue_closed(void *priv, int interrupted)
{
    unsigned kind=(unsigned long)priv;
    spin_lock(&position_tone_lock);
    if (active==kind) {
        active=0;
        if (!closing) {
            if (interrupted) pending|=kind;
            else completed|=kind;
        }
    }
    spin_unlock(&position_tone_lock);
    idle_seen=0;
    printf("[POSITION-TONE] %s kind=%u\n",interrupted?"deferred":"completed",kind);
}
void cc_position_tone_yield(void)
{
    /* All playback/state transitions except requests run on app_core.
     * File-specific stop cannot cancel server/connect/power-off tones. */
    idle_seen=0;
    cc_scenic_audio_yield();
    if (active) tone_play_stop_by_path((char *)cue_path(active));
}
static void position_tone_tick(void *priv)
{
    (void)priv;
    if (app_var.goto_poweroff_flag) {
        spin_lock(&position_tone_lock);closing=1;pending=0;spin_unlock(&position_tone_lock);
        cc_position_tone_yield();return;
    }
    int busy=cc_dialog_audio_busy() || chechong_opus_play_busy() ||
             chechong_mic_capture_busy() || bt_audio_is_running();
    if (busy) { cc_position_tone_yield();return; }
    if (active || tone_get_status()) { idle_seen=0;return; }
    u32 now=timer_get_ms();
    if (!idle_seen) { idle_seen=1;idle_at=now;return; }
    if (now-idle_at<IDLE_MS) return;
    unsigned kind=0;
    spin_lock(&position_tone_lock);
    if (pending&CC_POSITION_TONE_FIX) kind=CC_POSITION_TONE_FIX;
    else if (pending&CC_POSITION_TONE_UPLOAD) kind=CC_POSITION_TONE_UPLOAD;
    if (kind) { pending&=~kind;active=kind; }
    spin_unlock(&position_tone_lock);
    if (!kind) return;
    idle_seen=0;
    int rc=tone_play_with_callback_by_name((char *)cue_path(kind),0,cue_closed,(void *)(unsigned long)kind);
    if (rc) {
        /* A missing resource must not busy-loop or block dialogue. */
        spin_lock(&position_tone_lock);
        if (active==kind) { active=0;completed|=kind;pending&=~kind; }
        spin_unlock(&position_tone_lock);
    }
    printf("[POSITION-TONE] start kind=%u ret=%d\n",kind,rc);
}
static int position_tone_init(void)
{
    if (!sys_timer_add(NULL,position_tone_tick,100)) {
        puts("[POSITION-TONE] timer unavailable; cues disabled\n");return -1;
    }
    return 0;
}
late_initcall(position_tone_init);
#endif
