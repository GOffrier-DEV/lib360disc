#ifndef DISC360_PCM_OUTPUT_H
#define DISC360_PCM_OUTPUT_H

#include <lib360disc/drive.h>

/* Each open returns a separate stream, including during DVD track switches
 * or a CD seek. The initial stream must be paused. Callbacks may run on the
 * decoding worker or the host thread. Supply thread-safe state and control.
 *
 * The format is native-endian signed 16-bit stereo. A successful submit may
 * borrow the samples until the buffer is played, or copy them immediately.
 * Report outstanding borrowed buffers in FIFO order and a monotonic samples
 * played count for this stream. close() must release every borrowed buffer
 * before returning. Do not reenter the playback handle in callbacks. */
typedef struct disc360_pcm_output {
    void* context;
    disc360_result (*open)(void* context, uint32_t sample_rate, void** stream);
    disc360_result (*submit)(void* stream, const int16_t* stereo, uint32_t frames);
    void (*get_state)(void* stream, uint64_t* frames_played, uint32_t* queued_buffers);
    disc360_result (*set_paused)(void* stream, int paused);
    void (*close)(void* stream);
} disc360_pcm_output;

#ifdef __cplusplus
extern "C" {
#endif
const disc360_pcm_output* disc360_xaudio2_output(void);
#ifdef __cplusplus
}
#endif

#endif
