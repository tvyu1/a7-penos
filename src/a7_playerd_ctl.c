#include "a7_playerd_ctl.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

/* Matches a7m_ipc_cmd_t / a7m_ipc_hdr_t in a7-music/native/engine/player_ipc.h */
enum {
    PD_CMD_TOGGLE_PAUSE     = 5,
    PD_CMD_PAUSE_RELEASE_AO = 7,
    PD_CMD_STOP             = 9,
    PD_CMD_NEXT             = 10,
    PD_CMD_PREV             = 11,
    PD_CMD_SET_VOLUME_PCT   = 17
};

typedef struct {
    uint32_t magic;
    uint32_t cmd;
    int64_t  arg1;
    int64_t  arg2;
    uint32_t payload_len;
    uint32_t reserved;
} pd_ipc_hdr_t;

static bool write_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = write(fd, p + sent, len - sent);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        sent += (size_t)n;
    }
    return true;
}

static bool read_all(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    while (got < len) {
        ssize_t n = read(fd, p + got, len - got);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        got += (size_t)n;
    }
    return true;
}

static bool send_simple_cmd(uint32_t cmd, int64_t arg1, int timeout_ms) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;

    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", A7_PD_SOCK);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return false;
    }

    pd_ipc_hdr_t req;
    memset(&req, 0, sizeof(req));
    req.magic = A7_PD_IPC_MAGIC;
    req.cmd = cmd;
    req.arg1 = arg1;

    pd_ipc_hdr_t resp;
    memset(&resp, 0, sizeof(resp));
    bool ok = write_all(fd, &req, sizeof(req)) &&
              read_all(fd, &resp, sizeof(resp)) &&
              resp.magic == A7_PD_IPC_MAGIC;
    close(fd);
    return ok;
}

bool a7_playerd_read_state(a7_playerd_pub_t *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));

    int fd = open(A7_PD_SHM, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;

    ssize_t n = pread(fd, out, sizeof(*out), 0);
    close(fd);
    if (n != (ssize_t)sizeof(*out)) return false;
    if (out->magic != A7_PD_IPC_MAGIC || out->pid <= 1u) return false;
    if (kill((pid_t)out->pid, 0) != 0) return false;
    return true;
}

bool a7_playerd_toggle_pause(void) {
    return send_simple_cmd(PD_CMD_TOGGLE_PAUSE, 0, 300);
}

bool a7_playerd_next(void) {
    return send_simple_cmd(PD_CMD_NEXT, 0, 300);
}

bool a7_playerd_prev(void) {
    return send_simple_cmd(PD_CMD_PREV, 0, 300);
}

bool a7_playerd_stop(void) {
    return send_simple_cmd(PD_CMD_STOP, 0, 300);
}

bool a7_playerd_pause_release_audio(void) {
    return send_simple_cmd(PD_CMD_PAUSE_RELEASE_AO, 0, 600);
}

bool a7_playerd_set_volume_pct(int pct) {
    return send_simple_cmd(PD_CMD_SET_VOLUME_PCT, pct, 250);
}

void a7_playerd_request_open_player(void) {
    int fd = open(A7_PD_OPEN_PLAYER_F, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd >= 0) {
        (void)write(fd, "1\n", 2);
        close(fd);
    }
}
