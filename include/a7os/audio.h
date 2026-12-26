#ifndef A7OS_AUDIO_H
#define A7OS_AUDIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct a7_audio_rec a7_audio_rec_t;

typedef struct {
    uint32_t sample_rate;
    uint16_t channels;
    uint16_t bits_per_sample;
    uint32_t data_bytes;
    uint32_t duration_ms;
} a7_wav_info_t;

/* Direct ALSA kernel PCM playback / capture & mixer helpers (zero extra deps) */
bool a7_audio_play_beep(int freq_hz, int duration_ms);
bool a7_audio_record_wav(const char *wav_path, int duration_ms, int sample_rate);
bool a7_audio_play_wav(const char *wav_path);
bool a7_audio_play_wav_ex(const char *wav_path, const volatile bool *cancel_flag);
bool a7_audio_probe_wav(const char *wav_path, a7_wav_info_t *out);

/* Streaming interruptible 16-bit mono WAV recorder (auto-downmixes stereo DMIC) */
a7_audio_rec_t *a7_audio_rec_start(const char *wav_path, int sample_rate);
/* Reads up to one PCM period (waits up to timeout_ms). Returns frames written,
 * 0 if no period ready yet, or -1 on error. */
int             a7_audio_rec_step(a7_audio_rec_t *rec, int timeout_ms, int *out_rms_pct);
bool            a7_audio_rec_stop(a7_audio_rec_t *rec, uint32_t *out_duration_ms);
void            a7_audio_rec_abort(a7_audio_rec_t *rec);

/* Pure-logic RMS level helper (0..100, host testable) */
int a7_audio_calc_rms_pct(const int16_t *pcm, size_t samples);

bool a7_audio_set_mic_enable(bool enable);
bool a7_audio_set_mic_gain(int gain); /* 0..3 */

#ifdef __cplusplus
}
#endif

#endif /* A7OS_AUDIO_H */
