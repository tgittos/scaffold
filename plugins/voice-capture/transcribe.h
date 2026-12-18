#ifndef TRANSCRIBE_H
#define TRANSCRIBE_H

#include "voice.h"

/* POSTs wav_path to the configured endpoint. Returns 0 with the response body
 * in *json_out (caller frees), -1 with err set, or -2 with err "record
 * abandoned" when cancel_fd became readable or hung up during the transfer. The
 * whole transfer is limited to timeout_ms; only http and https endpoints are
 * used. Never reads from cancel_fd. */
int voice_transcribe(const VoiceConfig *c, const char *wav_path, int cancel_fd, long timeout_ms,
                     char **json_out, char *err, size_t err_len);

#endif
