#ifndef A7_PLAYERD_CTL_H
#define A7_PLAYERD_CTL_H

#include <stdbool.h>
#include <stdint.h>

#define A7_PD_SOCK           "/run/a7os/a7-playerd.sock"
#define A7_PD_SHM            "/run/a7os/a7-playerd.shm"
#define A7_PD_OPEN_PLAYER_F  "/tmp/a7m_open_player"
#define A7_PD_IPC_MAGIC      0x41375044u
#define A7_PD_PREV_W         64
#define A7_PD_PREV_H         40

/* Must stay binary-compatible with a7m_shm_pub_t in a7-music/native/engine/player_ipc.h */
typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t seq_begin;
    uint32_t pid;

    uint32_t state;
    uint32_t loop_mode;
    int32_t  queue_index;
    int32_t  queue_count;
    int64_t  pos_ms;
    int64_t  dur_ms;
    uint32_t track_gen;
    uint32_t cover_gen;
    uint8_t  has_track;
    uint8_t  playing;
    uint8_t  has_cc_preview;
    uint8_t  auto_paused;
    char     title[128];
    char     artist[64];
    char     source[20];
    char     cover_key[128];
    uint16_t cc_preview_rgb565[A7_PD_PREV_W * A7_PD_PREV_H];
} a7_playerd_pub_t;

bool a7_playerd_read_state(a7_playerd_pub_t *out);
bool a7_playerd_toggle_pause(void);
bool a7_playerd_next(void);
bool a7_playerd_prev(void);
bool a7_playerd_stop(void);
bool a7_playerd_pause_release_audio(void);
bool a7_playerd_set_volume_pct(int pct);
void a7_playerd_request_open_player(void);

#endif /* A7_PLAYERD_CTL_H */
