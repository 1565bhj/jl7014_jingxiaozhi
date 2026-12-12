#ifndef CHECHONG_JOY_WS_H
#define CHECHONG_JOY_WS_H

/* The ML307Y transport copies outgoing bytes before returning (0 on success).
 * Call from one task, on a verified TLS connection to ws.joyinside.com.
 * Poll only when the TX queue and its in-flight modem write are empty.
 * Fixed and recorded questions queue a normal close after their single round. */
int cc_ws_start(const char *bot_id, const char *token,
                int (*queue_tx)(const unsigned char *, unsigned));
/* The caller retains the encoded microphone recording for the session. */
int cc_ws_start_mic(const char *bot_id, const char *token,
                    int (*queue_tx)(const unsigned char *, unsigned));
/* CC_JOY_DUPLEX keeps a single negotiated WSS for continuous cloud VAD.
 * Poll once ready for peer heartbeat even in standby. Local wake opens capture
 * and enables dialogue audio across round boundaries and TTS output. */
int cc_ws_start_duplex(const char *bot_id, const char *token,
                       int (*queue_tx)(const unsigned char *, unsigned));
int cc_ws_duplex_ready(void);
/* Close the audio gate until a new input round; retain framing/heartbeat. */
void cc_ws_duplex_pause(void);
int cc_ws_poll(unsigned now_ms); /* -1 error, 0 waiting or one frame queued */
int cc_ws_question_finished(void); /* CLIENT_AUDIO_FINISH successfully queued */
int cc_ws_feed(const unsigned char *data, unsigned len); /* -1 error, 0 waiting, 1 complete */
const char *cc_ws_error(void);
void cc_ws_free(void);

#endif
