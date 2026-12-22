/**
 * XAudio2 Audio Output Backend
 */
#ifndef APU_XAUDIO2_H
#define APU_XAUDIO2_H

#include <stdint.h>

/* Default render endpoint channel count. Linux or a probe failure returns 2. */
int xa2_probe_output_channels(void);

/* Initialize XAudio2. Returns 1 on success, 0 on failure. */
int xa2_init(void);

/* Shut down XAudio2 and release all resources. */
void xa2_shutdown(void);

/* Returns 1 if XAudio2 is active. */
int xa2_is_active(void);

/* Submit interleaved 16-bit samples for the active channel count. Returns 1 if accepted. */
int xa2_submit_samples(const int16_t *samples, int num_samples);
/* Wait for an OnBufferEnd callback. Returns -1 on device failure. */
int xa2_wait_for_space(int milliseconds);

/* Get the preferred buffer size in samples. */
int xa2_get_buffer_size(void);

/* 1.1.6 [HEALTH], APU thread only: session totals (not reset by a device reopen). Any pointer may be NULL. */
void xa2_health_counters(unsigned *underruns, unsigned *backpressure, unsigned *dropped,
                         unsigned *stalls, unsigned *reopens);
/* 1.1.6, APU thread only: the APU was idle on purpose; the next empty queue is not an underrun. */
void xa2_note_idle(void);

/* 1.2.4, APU thread only: log the device volume/mute and this program's Windows volume-mixer
 * volume/mute when they changed since the last line. */
void xa2_log_levels(void);

#endif /* APU_XAUDIO2_H */
