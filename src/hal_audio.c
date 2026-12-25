#include "a7os/audio.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <sound/asound.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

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
    sw.start_threshold = (flags == O_RDWR) ? psize : 1;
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

bool a7_audio_record_wav(const char *wav_path, int duration_ms, int sample_rate) {
    if (!wav_path || wav_path[0] == '\0') {
        return false;
    }
    if (duration_ms < 100) duration_ms = 100;
    if (duration_ms > 30000) duration_ms = 30000;
    if (sample_rate <= 0) sample_rate = 16000;

    unsigned int chans = 2;
    unsigned int period = 1024;
    int fd = pcm_open_configure(A7_PCM_CAP_DEV, O_RDWR, (unsigned int)sample_rate, chans, &period);
    if (fd < 0) {
        chans = 1;
        fd = pcm_open_configure(A7_PCM_CAP_DEV, O_RDWR, (unsigned int)sample_rate, chans, &period);
    }
    if (fd < 0) {
        return false;
    }

    size_t target_frames = ((size_t)sample_rate * (size_t)duration_ms) / 1000u;
    FILE *fp = fopen(wav_path, "wb");
    if (!fp) {
        close(fd);
        return false;
    }

    uint8_t hdr[44];
    memset(hdr, 0, sizeof(hdr));
    (void)fwrite(hdr, 1, sizeof(hdr), fp);

    int16_t *chunk = (int16_t *)malloc((size_t)period * chans * sizeof(int16_t));
    if (!chunk) {
        fclose(fp);
        close(fd);
        return false;
    }

    size_t captured = 0;
    while (captured < target_frames) {
        size_t want = target_frames - captured;
        if (want > period) want = period;
        struct snd_xferi x;
        memset(&x, 0, sizeof(x));
        x.buf = chunk;
        x.frames = want;
        if (ioctl(fd, SNDRV_PCM_IOCTL_READI_FRAMES, &x) < 0) {
            if (errno == EPIPE) {
                if (ioctl(fd, SNDRV_PCM_IOCTL_PREPARE) < 0) {
                    break;
                }
                continue;
            }
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (x.result <= 0) {
            break;
        }
        if (fwrite(chunk, sizeof(int16_t) * chans, (size_t)x.result, fp) != (size_t)x.result) {
            break;
        }
        captured += (size_t)x.result;
    }

    free(chunk);
    close(fd);

    uint32_t data_bytes = (uint32_t)(captured * chans * 2u);
    memcpy(hdr + 0, "RIFF", 4);
    write_le32(hdr + 4, 36u + data_bytes);
    memcpy(hdr + 8, "WAVE", 4);
    memcpy(hdr + 12, "fmt ", 4);
    write_le32(hdr + 16, 16u);
    write_le16(hdr + 20, 1u);
    write_le16(hdr + 22, (uint16_t)chans);
    write_le32(hdr + 24, (uint32_t)sample_rate);
    write_le32(hdr + 28, (uint32_t)sample_rate * chans * 2u);
    write_le16(hdr + 32, (uint16_t)(chans * 2u));
    write_le16(hdr + 34, 16u);
    memcpy(hdr + 36, "data", 4);
    write_le32(hdr + 40, data_bytes);

    (void)fseek(fp, 0, SEEK_SET);
    (void)fwrite(hdr, 1, sizeof(hdr), fp);
    bool ok = (fclose(fp) == 0) && (captured > 0);
    return ok;
}

bool a7_audio_play_wav(const char *wav_path) {
    if (!wav_path || wav_path[0] == '\0') {
        return false;
    }
    FILE *fp = fopen(wav_path, "rb");
    if (!fp) {
        return false;
    }
    uint8_t hdr[44];
    if (fread(hdr, 1, sizeof(hdr), fp) != sizeof(hdr) ||
        memcmp(hdr, "RIFF", 4) != 0 || memcmp(hdr + 8, "WAVE", 4) != 0) {
        fclose(fp);
        return false;
    }
    uint16_t fmt = read_le16(hdr + 20);
    uint16_t chans = read_le16(hdr + 22);
    uint32_t rate = read_le32(hdr + 24);
    uint16_t bits = read_le16(hdr + 34);
    if (fmt != 1 || bits != 16 || (chans != 1 && chans != 2) || rate < 8000 || rate > 96000) {
        fclose(fp);
        return false;
    }

    unsigned int period = 1024;
    int fd = pcm_open_configure(A7_PCM_PLAY_DEV, O_RDWR, rate, chans, &period);
    if (fd < 0) {
        fclose(fp);
        return false;
    }

    int16_t *chunk = (int16_t *)malloc((size_t)period * chans * sizeof(int16_t));
    if (!chunk) {
        close(fd);
        fclose(fp);
        return false;
    }

    bool ok = true;
    for (;;) {
        size_t got = fread(chunk, sizeof(int16_t) * chans, period, fp);
        if (got == 0) {
            break;
        }
        if (!pcm_write_all(fd, chunk, got, chans)) {
            ok = false;
            break;
        }
    }
    if (ok) {
        (void)ioctl(fd, SNDRV_PCM_IOCTL_DRAIN);
    }

    free(chunk);
    close(fd);
    fclose(fp);
    return ok;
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
    const char *v = enable ? "1" : "0";
    bool a = run_tinymix_set("21", v);
    bool b = run_tinymix_set("22", v);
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
