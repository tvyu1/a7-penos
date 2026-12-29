#include "a7os/ipc_client.h"
#include "a7os/system.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

bool a7_ipc_call(const char *req_json,
                 char *resp_buf,
                 size_t resp_sz,
                 int timeout_ms) {
    if (resp_buf && resp_sz > 0) resp_buf[0] = '\0';
    if (!req_json || req_json[0] == '\0') return false;

    const char *sock = getenv("A7OS_IPC_SOCK");
    if (!sock || sock[0] == '\0') {
        sock = A7OS_IPC_SOCK_PATH;
    }

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return false;

    if (timeout_ms <= 0) timeout_ms = 3000;
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(sock) >= sizeof(addr.sun_path)) {
        close(fd);
        return false;
    }
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", sock);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return false;
    }

    char out[768];
    int n = snprintf(out, sizeof(out), "%s\n", req_json);
    if (n <= 0 || (size_t)n >= sizeof(out)) {
        close(fd);
        return false;
    }
    size_t sent = 0;
    while (sent < (size_t)n) {
        ssize_t w = write(fd, out + sent, (size_t)n - sent);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return false;
        }
        if (w == 0) {
            close(fd);
            return false;
        }
        sent += (size_t)w;
    }

    if (!resp_buf || resp_sz <= 1) {
        close(fd);
        return true;
    }

    size_t pos = 0;
    while (pos + 1 < resp_sz) {
        char ch = 0;
        ssize_t r = read(fd, &ch, 1);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0 || ch == '\n') break;
        resp_buf[pos++] = ch;
    }
    resp_buf[pos] = '\0';
    close(fd);
    return pos > 0;
}
