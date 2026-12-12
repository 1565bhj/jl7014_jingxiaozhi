#ifndef CHECHONG_DIALOG_H
#define CHECHONG_DIALOG_H

/* Called by the offline wake-word UART timer on the application task. */
void chechong_dialog_wake(void);
/* app_core only: includes recording/connection/reply wait, not just PCM. */
int cc_dialog_audio_busy(void);
/* app_core: S4 short press toggles listening, retaining the WSS connection. */
void cc_dialog_key_toggle(void);

#endif
