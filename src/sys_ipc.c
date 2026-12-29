#include "sys_ipc.h"
#include "sys_log.h"
#include "a7os/system.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define A7_IPC_MAX_CLIENTS 8
#define A7_IPC_LINE_MAX    512

typedef struct {
    int    fd;
    bool   subscribed;
    char   buf[A7_IPC_LINE_MAX];
    size_t len;
} ipc_client_t;

struct a7_ipc {
    int                listen_fd;
    char               sock_path[128];
    a7_ipc_dispatch_fn dispatch;
    void              *ud;
    ipc_client_t       clients[A7_IPC_MAX_CLIENTS];
};

static uint64_t ipc_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void mkdir_parent(const char *path) {
    char tmp[128];
    snprintf(tmp, sizeof(tmp), "%s", path);
    char *slash = strrchr(tmp, '/');
    if (!slash || slash == tmp) {
        return;
    }
    *slash = '\0';
    for (char *p = tmp + 1; *p != '\0'; p++) {
        if (*p == '/') {
            *p = '\0';
            (void)mkdir(tmp, 0755);
            *p = '/';
        }
    }
    (void)mkdir(tmp, 0755);
}

static void close_client(ipc_client_t *c) {
    if (c && c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
        c->subscribed = false;
        c->len = 0;
    }
}

static bool write_line(int fd, const char *json) {
    if (fd < 0 || !json) {
        return false;
    }
    char out[1024];
    int n = snprintf(out, sizeof(out), "%s\n", json);
    if (n <= 0 || (size_t)n >= sizeof(out)) {
        return false;
    }
    size_t sent = 0;
    while (sent < (size_t)n) {
        ssize_t w = send(fd, out + sent, (size_t)n - sent, MSG_NOSIGNAL);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (w == 0) return false;
        sent += (size_t)w;
    }
    return true;
}

a7_ipc_t *sys_ipc_init(const char *sock_path, a7_ipc_dispatch_fn fn, void *ud) {
    const char *path = (sock_path && sock_path[0]) ? sock_path : A7OS_IPC_SOCK_PATH;
    mkdir_parent(path);
    (void)unlink(path);

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        a7_logf("IPC", "socket() failed errno=%d", errno);
        return NULL;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    if (strlen(path) >= sizeof(addr.sun_path)) {
        a7_logf("IPC", "socket path too long: %s", path);
        close(fd);
        return NULL;
    }
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        a7_logf("IPC", "bind(%s) failed errno=%d", path, errno);
        close(fd);
        return NULL;
    }
    (void)chmod(path, 0660);

    if (listen(fd, A7_IPC_MAX_CLIENTS) != 0) {
        a7_logf("IPC", "listen() failed errno=%d", errno);
        close(fd);
        (void)unlink(path);
        return NULL;
    }

    a7_ipc_t *ipc = (a7_ipc_t *)calloc(1, sizeof(*ipc));
    if (!ipc) {
        close(fd);
        (void)unlink(path);
        return NULL;
    }
    ipc->listen_fd = fd;
    snprintf(ipc->sock_path, sizeof(ipc->sock_path), "%s", path);
    ipc->dispatch = fn;
    ipc->ud = ud;
    for (int i = 0; i < A7_IPC_MAX_CLIENTS; i++) {
        ipc->clients[i].fd = -1;
    }

    a7_logf("IPC", "listening on %s", ipc->sock_path);
    return ipc;
}

void sys_ipc_deinit(a7_ipc_t *ipc) {
    if (!ipc) {
        return;
    }
    for (int i = 0; i < A7_IPC_MAX_CLIENTS; i++) {
        close_client(&ipc->clients[i]);
    }
    if (ipc->listen_fd >= 0) {
        close(ipc->listen_fd);
        ipc->listen_fd = -1;
    }
    if (ipc->sock_path[0] != '\0') {
        (void)unlink(ipc->sock_path);
    }
    free(ipc);
}

static void handle_client_line(a7_ipc_t *ipc, ipc_client_t *c, const char *line) {
    a7_ipc_req_t req;
    if (!a7_ipc_parse_request(line, &req)) {
        (void)write_line(c->fd, "{\"ok\":false,\"error\":\"invalid_json\"}");
        return;
    }

    char resp[960];
    snprintf(resp, sizeof(resp), "{\"ok\":false,\"error\":\"unhandled\"}");
    bool sub = false;
    if (ipc->dispatch) {
        ipc->dispatch(&req, resp, sizeof(resp), &sub, ipc->ud);
    }
    if (sub) {
        c->subscribed = true;
    }
    if (!write_line(c->fd, resp)) {
        close_client(c);
    }
}

void sys_ipc_poll(a7_ipc_t *ipc) {
    if (!ipc || ipc->listen_fd < 0) {
        return;
    }

    struct pollfd pfds[1 + A7_IPC_MAX_CLIENTS];
    int slot_map[1 + A7_IPC_MAX_CLIENTS];
    nfds_t nfds = 0;

    pfds[nfds].fd = ipc->listen_fd;
    pfds[nfds].events = POLLIN;
    pfds[nfds].revents = 0;
    slot_map[nfds] = -1;
    nfds++;

    for (int i = 0; i < A7_IPC_MAX_CLIENTS; i++) {
        if (ipc->clients[i].fd >= 0) {
            pfds[nfds].fd = ipc->clients[i].fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            slot_map[nfds] = i;
            nfds++;
        }
    }

    int rc = poll(pfds, nfds, 0);
    if (rc <= 0) {
        return;
    }

    /* Accept new clients */
    if (pfds[0].revents & POLLIN) {
        for (;;) {
            int cfd = accept4(ipc->listen_fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
            if (cfd < 0) {
                break;
            }
            int placed = -1;
            for (int i = 0; i < A7_IPC_MAX_CLIENTS; i++) {
                if (ipc->clients[i].fd < 0) {
                    ipc->clients[i].fd = cfd;
                    ipc->clients[i].subscribed = false;
                    ipc->clients[i].len = 0;
                    placed = i;
                    break;
                }
            }
            if (placed < 0) {
                (void)write_line(cfd, "{\"ok\":false,\"error\":\"busy\"}");
                close(cfd);
            }
        }
    }

    /* Read from active clients */
    for (nfds_t k = 1; k < nfds; k++) {
        int idx = slot_map[k];
        ipc_client_t *c = &ipc->clients[idx];
        if (c->fd < 0) {
            continue;
        }
        if (pfds[k].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            close_client(c);
            continue;
        }
        if (!(pfds[k].revents & POLLIN)) {
            continue;
        }

        for (;;) {
            if (c->len + 1 >= sizeof(c->buf)) {
                close_client(c);
                break;
            }
            ssize_t n = recv(c->fd, c->buf + c->len, sizeof(c->buf) - 1 - c->len, 0);
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    break;
                }
                if (errno == EINTR) {
                    continue;
                }
                close_client(c);
                break;
            }
            if (n == 0) {
                close_client(c);
                break;
            }
            c->len += (size_t)n;
            c->buf[c->len] = '\0';

            char *nl = NULL;
            while (c->fd >= 0 && (nl = strchr(c->buf, '\n')) != NULL) {
                *nl = '\0';
                handle_client_line(ipc, c, c->buf);
                size_t consumed = (size_t)(nl - c->buf) + 1u;
                size_t rem = c->len - consumed;
                if (rem > 0) {
                    memmove(c->buf, nl + 1, rem);
                }
                c->len = rem;
                c->buf[c->len] = '\0';
            }
            if (c->fd < 0) {
                break;
            }
        }
    }
}

void sys_ipc_broadcast_event(a7_ipc_t *ipc, const char *event_name) {
    if (!ipc || !event_name) {
        return;
    }
    char esc[64];
    a7_json_escape(event_name, esc, sizeof(esc));
    char msg[160];
    snprintf(msg, sizeof(msg), "{\"event\":\"%s\",\"ts_ms\":%llu}",
             esc, (unsigned long long)ipc_now_ms());

    for (int i = 0; i < A7_IPC_MAX_CLIENTS; i++) {
        if (ipc->clients[i].fd >= 0 && ipc->clients[i].subscribed) {
            if (!write_line(ipc->clients[i].fd, msg)) {
                close_client(&ipc->clients[i]);
            }
        }
    }
}

int sys_ipc_subscriber_count(const a7_ipc_t *ipc) {
    if (!ipc) {
        return 0;
    }
    int count = 0;
    for (int i = 0; i < A7_IPC_MAX_CLIENTS; i++) {
        if (ipc->clients[i].fd >= 0 && ipc->clients[i].subscribed) {
            count++;
        }
    }
    return count;
}
