#include "a7os/audio.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <sound/asound.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

struct a7_audio_rec {
    int          fd;
    FILE        *fp;
    char         path[256];
    unsigned int rate;
    unsigned int hw_chans;
    unsigned int period;
    size_t       total_frames;
    int16_t     *hw_buf;
    int16_t     *mono_buf;
};

#define A7_PCM_PLAY_DEV "/dev/snd/pcmC0D0p"
#define A7_PCM_CAP_DEV  "/dev/snd/pcmC0D0c"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static void mask_set(struct snd_mask *m, unsigned int bit) {
    if (bit < SNDRV_MASK_MAX) {
        m->bits[bit >> 5] |= (1u << (bit & 31u));
    }
}

static void mask_any(struct snd_mask *m) {
    memset(m->bits, 0xFF, sizeof(m->bits));
}

static void interval_any(struct snd_interval *iv) {
    iv->min = 0;
    iv->max = 0xFFFFFFFFu;
    iv->openmin = 0;
    iv->openmax = 0;
    iv->integer = 0;
    iv->empty = 0;
}

static void interval_set_val(struct snd_interval *iv, unsigned int v) {
    iv->min = v;
    iv->max = v;
    iv->openmin = 0;
    iv->openmax = 0;
    iv->integer = 1;
    iv->empty = 0;
}

static void hw_params_any(struct snd_pcm_hw_params *p) {
    memset(p, 0, sizeof(*p));
    for (int i = SNDRV_PCM_HW_PARAM_FIRST_MASK; i <= SNDRV_PCM_HW_PARAM_LAST_MASK; i++) {
        mask_any(&p->masks[i - SNDRV_PCM_HW_PARAM_FIRST_MASK]);
    }
    for (int i = SNDRV_PCM_HW_PARAM_FIRST_INTERVAL; i <= SNDRV_PCM_HW_PARAM_LAST_INTERVAL; i++) {
        interval_any(&p->intervals[i - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL]);
    }
    p->rmask = 0xFFFFFFFFu;
    p->cmask = 0;
    p->info = 0xFFFFFFFFu;
}

static void hw_params_set_mask(struct snd_pcm_hw_params *p, int var, unsigned int bit) {
    struct snd_mask *m = &p->masks[var - SNDRV_PCM_HW_PARAM_FIRST_MASK];
    memset(m->bits, 0, sizeof(m->bits));
    mask_set(m, bit);
}

static void hw_params_set_val(struct snd_pcm_hw_params *p, int var, unsigned int val) {
    interval_set_val(&p->intervals[var - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL], val);
}

static unsigned int hw_params_get_min(const struct snd_pcm_hw_params *p, int var) {
    return p->intervals[var - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL].min;
}

static int pcm_open_configure(const char *dev, int flags,
                              unsigned int rate, unsigned int channels,
                              unsigned int *out_period_frames) {
    int fd = open(dev, flags | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }

    struct snd_pcm_hw_params hw;
    hw_params_any(&hw);
    hw_params_set_mask(&hw, SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
    hw_params_set_mask(&hw, SNDRV_PCM_HW_PARAM_FORMAT, SNDRV_PCM_FORMAT_S16_LE);
    hw_params_set_mask(&hw, SNDRV_PCM_HW_PARAM_SUBFORMAT, SNDRV_PCM_SUBFORMAT_STD);
    hw_params_set_val(&hw, SNDRV_PCM_HW_PARAM_CHANNELS, channels);
    hw_params_set_val(&hw, SNDRV_PCM_HW_PARAM_RATE, rate);
    hw_params_set_val(&hw, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, 1024);
    hw_params_set_val(&hw, SNDRV_PCM_HW_PARAM_PERIODS, 4);

    if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hw) < 0) {
        close(fd);
        return -1;
    }

    unsigned int psize = hw_params_get_min(&hw, SNDRV_PCM_HW_PARAM_PERIOD_SIZE);
    unsigned int bsize = hw_params_get_min(&hw, SNDRV_PCM_HW_PARAM_BUFFER_SIZE);
    if (psize == 0) psize = 1024;
    if (bsize == 0) bsize = psize * 4;

    struct snd_pcm_sw_params sw;
    memset(&sw, 0, sizeof(sw));
    sw.tstamp_mode = SNDRV_PCM_TSTAMP_NONE;
    sw.period_step = 1;
    sw.avail_min = psize;
    sw.start_threshold = ((flags & O_ACCMODE) == O_RDWR && strstr(dev, "pcmC0D0p") != NULL) ? psize : 1;
    sw.stop_threshold = bsize;
    sw.silence_threshold = 0;
    sw.silence_size = 0;
    sw.boundary = bsize;
    while (sw.boundary * 2 <= 0x40000000UL) {
        sw.boundary *= 2;
    }

    if (ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sw) < 0) {
        close(fd);
        return -1;
    }

    if (ioctl(fd, SNDRV_PCM_IOCTL_PREPARE) < 0) {
        close(fd);
        return -1;
    }

    if (out_period_frames) {
        *out_period_frames = psize;
    }
    return fd;
}

static bool pcm_write_all(int fd, const int16_t *samples, size_t frames, unsigned int channels) {
    size_t sent = 0;
    while (sent < frames) {
        struct snd_xferi x;
        memset(&x, 0, sizeof(x));
        x.buf = (void *)(samples + sent * channels);
        x.frames = frames - sent;
        if (ioctl(fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x) < 0) {
            if (errno == EPIPE) {
                if (ioctl(fd, SNDRV_PCM_IOCTL_PREPARE) < 0) {
                    return false;
                }
                continue;
            }
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (x.result <= 0) {
            break;
        }
        sent += (size_t)x.result;
    }
    return sent == frames;
}

bool a7_audio_play_beep(int freq_hz, int duration_ms) {
    if (freq_hz < 120) freq_hz = 120;
    if (freq_hz > 6000) freq_hz = 6000;
    if (duration_ms < 20) duration_ms = 20;
    if (duration_ms > 2000) duration_ms = 2000;

    static const unsigned int try_rates[] = { 48000, 44100, 16000 };
    static const unsigned int try_chans[] = { 2, 1 };

    int fd = -1;
    unsigned int rate = 48000;
    unsigned int chans = 2;
    unsigned int period = 1024;

    for (size_t ri = 0; ri < sizeof(try_rates) / sizeof(try_rates[0]) && fd < 0; ri++) {
        for (size_t ci = 0; ci < sizeof(try_chans) / sizeof(try_chans[0]) && fd < 0; ci++) {
            fd = pcm_open_configure(A7_PCM_PLAY_DEV, O_RDWR,
                                    try_rates[ri], try_chans[ci], &period);
            if (fd >= 0) {
                rate = try_rates[ri];
                chans = try_chans[ci];
            }
        }
    }
    if (fd < 0) {
        return false;
    }

    size_t total_frames = ((size_t)rate * (size_t)duration_ms) / 1000u;
    if (total_frames < period) {
        total_frames = period;
    }

    int16_t *buf = (int16_t *)calloc(total_frames * chans, sizeof(int16_t));
    if (!buf) {
        close(fd);
        return false;
    }

    size_t fade = total_frames / 10u;
    if (fade < 1) fade = 1;
    const double amp = 9000.0; /* Comfortable non-clipping amplitude */

    for (size_t i = 0; i < total_frames; i++) {
        double env = 1.0;
        if (i < fade) {
            env = 0.5 * (1.0 - cos(M_PI * (double)i / (double)fade));
        } else if (i + fade > total_frames) {
            env = 0.5 * (1.0 - cos(M_PI * (double)(total_frames - i) / (double)fade));
        }
        double s = sin(2.0 * M_PI * (double)freq_hz * (double)i / (double)rate);
        int16_t v = (int16_t)(amp * env * s);
        for (unsigned int c = 0; c < chans; c++) {
            buf[i * chans + c] = v;
        }
    }

    bool ok = pcm_write_all(fd, buf, total_frames, chans);
    if (ok) {
        (void)ioctl(fd, SNDRV_PCM_IOCTL_DRAIN);
    }
    free(buf);
    close(fd);
    return ok;
}

static void write_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void write_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint16_t read_le16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int a7_audio_calc_rms_pct(const int16_t *pcm, size_t samples) {
    if (!pcm || samples == 0) {
        return 0;
    }
    double sum_sq = 0.0;
    for (size_t i = 0; i < samples; i++) {
        double v = (double)pcm[i] / 32768.0;
        sum_sq += v * v;
    }
    double rms = sqrt(sum_sq / (double)samples);
    /* Boost slightly with perceptual curve so normal speech hits 30..85% */
    double norm = sqrt(rms * 4.0);
    if (norm < 0.0) norm = 0.0;
    if (norm > 1.0) norm = 1.0;
    int pct = (int)(norm * 100.0 + 0.5);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    return pct;
}

static void write_wav_header(FILE *fp, uint32_t rate, uint16_t chans, uint32_t data_bytes) {
    uint8_t hdr[44];
    memcpy(hdr + 0, "RIFF", 4);
    write_le32(hdr + 4, 36u + data_bytes);
    memcpy(hdr + 8, "WAVE", 4);
    memcpy(hdr + 12, "fmt ", 4);
    write_le32(hdr + 16, 16u);
    write_le16(hdr + 20, 1u);
    write_le16(hdr + 22, chans);
    write_le32(hdr + 24, rate);
    write_le32(hdr + 28, rate * chans * 2u);
    write_le16(hdr + 32, (uint16_t)(chans * 2u));
    write_le16(hdr + 34, 16u);
    memcpy(hdr + 36, "data", 4);
    write_le32(hdr + 40, data_bytes);
    (void)fseek(fp, 0, SEEK_SET);
    (void)fwrite(hdr, 1, sizeof(hdr), fp);
}

a7_audio_rec_t *a7_audio_rec_start(const char *wav_path, int sample_rate) {
    if (!wav_path || wav_path[0] == '\0') {
        return NULL;
    }
    if (sample_rate <= 0) {
        sample_rate = 16000;
    }

    (void)a7_audio_set_mic_enable(true);

    unsigned int chans = 2;
    unsigned int period = 1024;
    int fd = pcm_open_configure(A7_PCM_CAP_DEV, O_RDWR | O_NONBLOCK,
                                (unsigned int)sample_rate, chans, &period);
    if (fd < 0) {
        chans = 1;
        fd = pcm_open_configure(A7_PCM_CAP_DEV, O_RDWR | O_NONBLOCK,
                                (unsigned int)sample_rate, chans, &period);
    }
    if (fd < 0) {
        return NULL;
    }

    if (ioctl(fd, SNDRV_PCM_IOCTL_START) < 0 && errno != EALREADY) {
        close(fd);
        return NULL;
    }

    FILE *fp = fopen(wav_path, "wb");
    if (!fp) {
        close(fd);
        return NULL;
    }

    uint8_t blank[44];
    memset(blank, 0, sizeof(blank));
    if (fwrite(blank, 1, sizeof(blank), fp) != sizeof(blank)) {
        fclose(fp);
        (void)unlink(wav_path);
        close(fd);
        return NULL;
    }

    a7_audio_rec_t *rec = (a7_audio_rec_t *)calloc(1, sizeof(*rec));
    if (!rec) {
        fclose(fp);
        (void)unlink(wav_path);
        close(fd);
        return NULL;
    }

    rec->hw_buf = (int16_t *)malloc((size_t)period * chans * sizeof(int16_t));
    rec->mono_buf = (int16_t *)malloc((size_t)period * sizeof(int16_t));
    if (!rec->hw_buf || !rec->mono_buf) {
        free(rec->hw_buf);
        free(rec->mono_buf);
        free(rec);
        fclose(fp);
        (void)unlink(wav_path);
        close(fd);
        return NULL;
    }

    rec->fd = fd;
    rec->fp = fp;
    snprintf(rec->path, sizeof(rec->path), "%s", wav_path);
    rec->rate = (unsigned int)sample_rate;
    rec->hw_chans = chans;
    rec->period = period;
    rec->total_frames = 0;
    return rec;
}

int a7_audio_rec_step(a7_audio_rec_t *rec, int timeout_ms, int *out_rms_pct) {
    if (out_rms_pct) {
        *out_rms_pct = 0;
    }
    if (!rec || rec->fd < 0 || !rec->fp) {
        return -1;
    }

    if (timeout_ms >= 0) {
        struct pollfd pfd;
        pfd.fd = rec->fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int prc;
        do {
            prc = poll(&pfd, 1, timeout_ms);
        } while (prc < 0 && errno == EINTR);
        if (prc == 0) {
            return 0;
        }
        if (prc < 0) {
            return -1;
        }
    }

    struct snd_xferi x;
    memset(&x, 0, sizeof(x));
    x.buf = rec->hw_buf;
    x.frames = rec->period;
    if (ioctl(rec->fd, SNDRV_PCM_IOCTL_READI_FRAMES, &x) < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return 0;
        }
        if (errno == EPIPE) {
            if (ioctl(rec->fd, SNDRV_PCM_IOCTL_PREPARE) < 0 ||
                ioctl(rec->fd, SNDRV_PCM_IOCTL_START) < 0) {
                return -1;
            }
            return 0;
        }
        if (errno == EINTR) {
            return 0;
        }
        return -1;
    }

    if (x.result <= 0) {
        return 0;
    }

    size_t n = (size_t)x.result;
    if (rec->hw_chans == 2) {
        /* RV1106 A7 uses single-mic DiffadcL; right channel is unconnected and rails to -32768 */
        for (size_t i = 0; i < n; i++) {
            rec->mono_buf[i] = rec->hw_buf[i * 2];
        }
    } else {
        memcpy(rec->mono_buf, rec->hw_buf, n * sizeof(int16_t));
    }

    if (fwrite(rec->mono_buf, sizeof(int16_t), n, rec->fp) != n) {
        return -1;
    }
    rec->total_frames += n;
    if (out_rms_pct) {
        *out_rms_pct = a7_audio_calc_rms_pct(rec->mono_buf, n);
    }
    return (int)n;
}

bool a7_audio_rec_stop(a7_audio_rec_t *rec, uint32_t *out_duration_ms) {
    if (!rec) {
        return false;
    }
    uint32_t dur_ms = (rec->rate > 0)
                          ? (uint32_t)(((uint64_t)rec->total_frames * 1000ULL) / rec->rate)
                          : 0u;
    if (out_duration_ms) {
        *out_duration_ms = dur_ms;
    }

    if (rec->fd >= 0) {
        (void)ioctl(rec->fd, SNDRV_PCM_IOCTL_DROP);
        close(rec->fd);
        rec->fd = -1;
    }

    bool ok = false;
    if (rec->fp) {
        uint64_t bytes_u64 = (uint64_t)rec->total_frames * 2ULL;
        uint32_t data_bytes = (bytes_u64 > 0xFFFFFFD0ULL) ? 0xFFFFFFD0u : (uint32_t)bytes_u64;
        write_wav_header(rec->fp, rec->rate, 1u, data_bytes);
        ok = (fclose(rec->fp) == 0) && (rec->total_frames > 0);
        rec->fp = NULL;
    }

    free(rec->hw_buf);
    free(rec->mono_buf);
    free(rec);
    return ok;
}

void a7_audio_rec_abort(a7_audio_rec_t *rec) {
    if (!rec) {
        return;
    }
    char path[256];
    snprintf(path, sizeof(path), "%s", rec->path);
    (void)a7_audio_rec_stop(rec, NULL);
    if (path[0] != '\0') {
        (void)unlink(path);
    }
}

bool a7_audio_record_wav(const char *wav_path, int duration_ms, int sample_rate) {
    if (!wav_path || wav_path[0] == '\0') {
        return false;
    }
    if (duration_ms < 100) duration_ms = 100;
    if (duration_ms > 30000) duration_ms = 30000;
    if (sample_rate <= 0) sample_rate = 16000;

    a7_audio_rec_t *rec = a7_audio_rec_start(wav_path, sample_rate);
    if (!rec) {
        return false;
    }

    size_t target_frames = ((size_t)sample_rate * (size_t)duration_ms) / 1000u;
    int idle_rounds = 0;
    while (rec->total_frames < target_frames) {
        int r = a7_audio_rec_step(rec, 100, NULL);
        if (r < 0) {
            break;
        }
        if (r == 0) {
            if (++idle_rounds > 20) {
                break;
            }
        } else {
            idle_rounds = 0;
        }
    }
    return a7_audio_rec_stop(rec, NULL);
}

bool a7_audio_probe_wav(const char *wav_path, a7_wav_info_t *out) {
    if (!wav_path || wav_path[0] == '\0' || !out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    FILE *fp = fopen(wav_path, "rb");
    if (!fp) {
        return false;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return false;
    }
    long fsz = ftell(fp);
    if (fsz <= 44 || fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return false;
    }
    uint64_t fsz_u64 = (uint64_t)fsz;
    uint8_t riff[12];
    if (fread(riff, 1, sizeof(riff), fp) != sizeof(riff) ||
        memcmp(riff, "RIFF", 4) != 0 || memcmp(riff + 8, "WAVE", 4) != 0) {
        fclose(fp);
        return false;
    }
    bool have_fmt = false, have_data = false;
    uint16_t audio_fmt = 0;
    while (!have_fmt || !have_data) {
        long cur = ftell(fp);
        if (cur < 0 || (uint64_t)cur + 8u > fsz_u64) break;
        uint8_t chdr[8];
        if (fread(chdr, 1, sizeof(chdr), fp) != sizeof(chdr)) {
            break;
        }
        uint32_t csz = read_le32(chdr + 4);
        long body_pos = ftell(fp);
        if (body_pos < 0 || (uint64_t)body_pos > fsz_u64) break;
        uint64_t avail = fsz_u64 - (uint64_t)body_pos;
        if (memcmp(chdr, "fmt ", 4) == 0 && csz >= 16u && avail >= 16u) {
            if (csz > 0x7FFFFFF0u) break;
            uint8_t fbuf[16];
            if (fread(fbuf, 1, sizeof(fbuf), fp) != sizeof(fbuf)) break;
            audio_fmt = read_le16(fbuf + 0);
            out->channels = read_le16(fbuf + 2);
            out->sample_rate = read_le32(fbuf + 4);
            out->bits_per_sample = read_le16(fbuf + 14);
            have_fmt = true;
            uint64_t skip = (uint64_t)(csz - 16u) + (uint64_t)(csz & 1u);
            if (skip > 0u) {
                if (skip > 0x7FFFFFF0ULL || skip > avail - 16u ||
                    fseek(fp, (long)skip, SEEK_CUR) != 0) break;
            }
        } else if (memcmp(chdr, "data", 4) == 0) {
            uint64_t eff = (csz <= 0x7FFFFFF0u && (uint64_t)csz <= avail)
                               ? (uint64_t)csz
                               : avail;
            out->data_bytes = (eff > 0x7FFFFFF0ULL) ? 0x7FFFFFF0u : (uint32_t)eff;
            have_data = true;
            break;
        } else {
            if (csz > 0x7FFFFFF0u) break;
            uint64_t skip = (uint64_t)csz + (uint64_t)(csz & 1u);
            if (skip > 0x7FFFFFF0ULL || skip > avail ||
                fseek(fp, (long)skip, SEEK_CUR) != 0) break;
        }
    }
    fclose(fp);
    if (!have_fmt || audio_fmt != 1u || out->bits_per_sample != 16u ||
        (out->channels != 1u && out->channels != 2u) ||
        out->sample_rate < 8000u || out->sample_rate > 96000u) {
        return false;
    }
    uint32_t bps = out->sample_rate * out->channels * 2u;
    if (bps > 0u && out->data_bytes > 0u) {
        out->duration_ms = (uint32_t)(((uint64_t)out->data_bytes * 1000ULL) / (uint64_t)bps);
    }
    return true;
}

bool a7_audio_play_wav_ex(const char *wav_path, const volatile bool *cancel_flag) {
    if (!wav_path || wav_path[0] == '\0') {
        return false;
    }
    FILE *fp = fopen(wav_path, "rb");
    if (!fp) {
        return false;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return false;
    }
    long fsz = ftell(fp);
    if (fsz <= 44 || fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return false;
    }
    uint64_t fsz_u64 = (uint64_t)fsz;
    uint8_t riff[12];
    if (fread(riff, 1, sizeof(riff), fp) != sizeof(riff) ||
        memcmp(riff, "RIFF", 4) != 0 || memcmp(riff + 8, "WAVE", 4) != 0) {
        fclose(fp);
        return false;
    }
    uint16_t fmt = 0, chans = 0, bits = 0;
    uint32_t rate = 0, data_bytes = 0;
    bool have_fmt = false, have_data = false;
    while (!have_fmt || !have_data) {
        long cur = ftell(fp);
        if (cur < 0 || (uint64_t)cur + 8u > fsz_u64) break;
        uint8_t chdr[8];
        if (fread(chdr, 1, sizeof(chdr), fp) != sizeof(chdr)) break;
        uint32_t csz = read_le32(chdr + 4);
        long body_pos = ftell(fp);
        if (body_pos < 0 || (uint64_t)body_pos > fsz_u64) break;
        uint64_t avail = fsz_u64 - (uint64_t)body_pos;
        if (memcmp(chdr, "fmt ", 4) == 0 && csz >= 16u && avail >= 16u) {
            if (csz > 0x7FFFFFF0u) break;
            uint8_t fbuf[16];
            if (fread(fbuf, 1, sizeof(fbuf), fp) != sizeof(fbuf)) break;
            fmt = read_le16(fbuf + 0);
            chans = read_le16(fbuf + 2);
            rate = read_le32(fbuf + 4);
            bits = read_le16(fbuf + 14);
            have_fmt = true;
            uint64_t skip = (uint64_t)(csz - 16u) + (uint64_t)(csz & 1u);
            if (skip > 0u) {
                if (skip > 0x7FFFFFF0ULL || skip > avail - 16u ||
                    fseek(fp, (long)skip, SEEK_CUR) != 0) break;
            }
        } else if (memcmp(chdr, "data", 4) == 0) {
            uint64_t eff = (csz <= 0x7FFFFFF0u && (uint64_t)csz <= avail)
                               ? (uint64_t)csz
                               : avail;
            data_bytes = (eff > 0x7FFFFFF0ULL) ? 0x7FFFFFF0u : (uint32_t)eff;
            have_data = true;
            break;
        } else {
            if (csz > 0x7FFFFFF0u) break;
            uint64_t skip = (uint64_t)csz + (uint64_t)(csz & 1u);
            if (skip > 0x7FFFFFF0ULL || skip > avail ||
                fseek(fp, (long)skip, SEEK_CUR) != 0) break;
        }
    }
    if (!have_fmt || !have_data || fmt != 1 || bits != 16 ||
        (chans != 1 && chans != 2) || rate < 8000 || rate > 96000) {
        fclose(fp);
        return false;
    }

    unsigned int period = 1024;
    unsigned int hw_chans = chans;
    unsigned int hw_rate = rate;
    int fd = pcm_open_configure(A7_PCM_PLAY_DEV, O_RDWR, hw_rate, hw_chans, &period);
    if (fd < 0 && hw_chans == 1u) {
        /* RV1106 acodec I2S playback requires 2 channels; upmix mono -> stereo */
        hw_chans = 2u;
        fd = pcm_open_configure(A7_PCM_PLAY_DEV, O_RDWR, hw_rate, hw_chans, &period);
    }
    if (fd < 0 && hw_rate != 48000u) {
        hw_rate = 48000u;
        hw_chans = 2u;
        fd = pcm_open_configure(A7_PCM_PLAY_DEV, O_RDWR, hw_rate, hw_chans, &period);
    }
    if (fd < 0) {
        fclose(fp);
        return false;
    }

    int16_t *chunk = (int16_t *)malloc((size_t)period * chans * sizeof(int16_t));
    size_t max_out_frames = (size_t)period;
    if (hw_rate != rate) {
        max_out_frames = (size_t)(((uint64_t)period * hw_rate + rate - 1u) / rate) + 4u;
    }
    int16_t *out_buf = (hw_chans != chans || hw_rate != rate)
                           ? (int16_t *)malloc(max_out_frames * hw_chans * sizeof(int16_t))
                           : NULL;
    if (!chunk || ((hw_chans != chans || hw_rate != rate) && !out_buf)) {
        free(chunk);
        free(out_buf);
        close(fd);
        fclose(fp);
        return false;
    }

    bool ok = true;
    size_t remain_frames = data_bytes / (sizeof(int16_t) * chans);
    while (remain_frames > 0) {
        if (cancel_flag && *cancel_flag) {
            (void)ioctl(fd, SNDRV_PCM_IOCTL_DROP);
            break;
        }
        size_t want = (remain_frames < period) ? remain_frames : (size_t)period;
        size_t got = fread(chunk, sizeof(int16_t) * chans, want, fp);
        if (got == 0) {
            break;
        }

        const int16_t *send_ptr = chunk;
        size_t send_frames = got;
        if (out_buf) {
            if (hw_rate == rate) {
                /* Mono -> stereo upmix */
                for (size_t i = 0; i < got; i++) {
                    int16_t s = chunk[i];
                    out_buf[i * 2u] = s;
                    out_buf[i * 2u + 1u] = s;
                }
                send_frames = got;
            } else {
                /* Simple linear resample + channel upmix to hw_rate / hw_chans */
                size_t out_n = (size_t)(((uint64_t)got * hw_rate) / rate);
                if (out_n == 0) out_n = 1;
                if (out_n > max_out_frames) out_n = max_out_frames;
                for (size_t i = 0; i < out_n; i++) {
                    uint64_t pos_fp = ((uint64_t)i * rate * 256ULL) / hw_rate;
                    size_t idx0 = (size_t)(pos_fp >> 8);
                    size_t idx1 = (idx0 + 1u < got) ? (idx0 + 1u) : (got - 1u);
                    int32_t frac = (int32_t)(pos_fp & 0xFFu);
                    if (chans == 1u) {
                        int32_t s0 = chunk[idx0];
                        int32_t s1 = chunk[idx1];
                        int16_t s = (int16_t)(s0 + (((s1 - s0) * frac) >> 8));
                        out_buf[i * hw_chans] = s;
                        if (hw_chans == 2u) out_buf[i * hw_chans + 1u] = s;
                    } else {
                        for (unsigned int c = 0; c < hw_chans; c++) {
                            unsigned int sc = (c < chans) ? c : 0u;
                            int32_t s0 = chunk[idx0 * chans + sc];
                            int32_t s1 = chunk[idx1 * chans + sc];
                            out_buf[i * hw_chans + c] =
                                (int16_t)(s0 + (((s1 - s0) * frac) >> 8));
                        }
                    }
                }
                send_frames = out_n;
            }
            send_ptr = out_buf;
        }

        if (!pcm_write_all(fd, send_ptr, send_frames, hw_chans)) {
            ok = false;
            break;
        }
        remain_frames -= got;
    }
    if (ok && !(cancel_flag && *cancel_flag)) {
        (void)ioctl(fd, SNDRV_PCM_IOCTL_DRAIN);
    }

    free(out_buf);
    free(chunk);
    close(fd);
    fclose(fp);
    return ok;
}

bool a7_audio_play_wav(const char *wav_path) {
    return a7_audio_play_wav_ex(wav_path, NULL);
}

static bool run_tinymix_set(const char *ctl, const char *val) {
    if (access("/usr/bin/tinymix", X_OK) != 0) {
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        return false;
    }
    if (pid == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            (void)dup2(dn, STDIN_FILENO);
            (void)dup2(dn, STDOUT_FILENO);
            (void)dup2(dn, STDERR_FILENO);
            if (dn > STDERR_FILENO) close(dn);
        }
        char *argv[] = { (char *)"/usr/bin/tinymix", (char *)"set", (char *)ctl, (char *)val, NULL };
        execv(argv[0], argv);
        _exit(127);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

bool a7_audio_set_mic_enable(bool enable) {
    /* RV1106 codec tinymix ctl 21/22: 0 = Work, 1 = Mute */
    const char *v = enable ? "0" : "1";
    bool a = run_tinymix_set("21", v);
    bool b = run_tinymix_set("22", v);
    if (enable) {
        /* Enable ADC HPF Cut-off (ctl 7 = On) to strip DC offset, and ensure clear ALC volume */
        (void)run_tinymix_set("7", "1");
        (void)run_tinymix_set("3", "12");
    }
    return a || b;
}

bool a7_audio_set_mic_gain(int gain) {
    if (gain < 0) gain = 0;
    if (gain > 3) gain = 3;
    char buf[8];
    snprintf(buf, sizeof(buf), "%d", gain);
    bool a = run_tinymix_set("1", buf);
    bool b = run_tinymix_set("2", buf);
    return a || b;
}
