#ifndef CHECHONG_POSITION_TONE_H
#define CHECHONG_POSITION_TONE_H

enum cc_position_tone {
    CC_POSITION_TONE_FIX = 1,
    CC_POSITION_TONE_UPLOAD = 2,
};
/* Task-safe request, coalesced once per type/boot; never plays on caller task. */
void cc_position_tone_request(enum cc_position_tone kind);
/* app_core only: stop only our current cue and retain it for later.
 * Call before admitting a new microphone capture or platform audio packet. */
void cc_position_tone_yield(void);
#endif
