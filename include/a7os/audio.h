#ifndef A7OS_AUDIO_H
#define A7OS_AUDIO_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Direct ALSA kernel PCM playback / capture & mixer helpers (zero extra deps) */
bool a7_audio_play_beep(int freq_hz, int duration_ms);
bool a7_audio_record_wav(const char *wav_path, int duration_ms, int sample_rate);
bool a7_audio_play_wav(const char *wav_path);

bool a7_audio_set_mic_enable(bool enable);
bool a7_audio_set_mic_gain(int gain); /* 0..3 */

#ifdef __cplusplus
}
#endif

#endif /* A7OS_AUDIO_H */
