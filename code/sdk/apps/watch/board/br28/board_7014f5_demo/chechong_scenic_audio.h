#ifndef CHECHONG_SCENIC_AUDIO_H
#define CHECHONG_SCENIC_AUDIO_H

/* Queue downloaded scenic MP3s behind the live JD dialogue audio. */
void cc_scenic_audio_enqueue(const char *url);
void cc_scenic_audio_poll(void);
void cc_scenic_audio_yield(void);
int cc_scenic_audio_busy(void);

#endif
