/**
 * passive.c - sockets pasivos del servidor (ver passive.h)
 */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "passive.h"
#include "selector.h" // selector_fd_set_nio

/** backlog de listen: alcanza para ráfagas de cientos de conexiones */
#define PASSIVE_BACKLOG 128

int passive_socket(const char *addr, const unsigned short port) {
    struct sockaddr_storage ss;
    struct sockaddr_in     *in4 = (struct sockaddr_in *)&ss;
    struct sockaddr_in6    *in6 = (struct sockaddr_in6 *)&ss;
    socklen_t               len;

    memset(&ss, 0, sizeof(ss));
    if (1 == inet_pton(AF_INET, addr, &in4->sin_addr)) {
        in4->sin_family = AF_INET;
        in4->sin_port   = htons(port);
        len             = sizeof(*in4);
    } else if (1 == inet_pton(AF_INET6, addr, &in6->sin6_addr)) {
        in6->sin6_family = AF_INET6;
        in6->sin6_port   = htons(port);
        len              = sizeof(*in6);
    } else {
        errno = EINVAL;
        return -1;
    }

    const int fd = socket(ss.ss_family, SOCK_STREAM, IPPROTO_TCP);
    if (fd == -1) {
        return -1;
    }
    // man 7 ip. No importa reportar nada si falla.
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &(int){1}, sizeof(int));
    if (ss.ss_family == AF_INET6 &&
        setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &(int){1}, sizeof(int)) < 0) {
        goto fail;
    }
    if (bind(fd, (struct sockaddr *)&ss, len) < 0 || listen(fd, PASSIVE_BACKLOG) < 0 ||
        selector_fd_set_nio(fd) == -1) {
        goto fail;
    }
    return fd;

fail:;
    const int err = errno;
    close(fd);
    errno = err;
    return -1;
}

/**
 * pasivos pausados por falta de fds. Hay a lo sumo tres (SOCKS en IPv4 e
 * IPv6 y el admin). Solo se toca desde el thread del selector.
 */
#define PASSIVE_MAX_PAUSED 4
static int      paused[PASSIVE_MAX_PAUSED];
static unsigned paused_count = 0;

bool passive_out_of_fds(const int err) {
    return EMFILE == err || ENFILE == err;
}

void passive_pause(fd_selector s, const int fd) {
    for (unsigned i = 0; i < paused_count; i++) {
        if (paused[i] == fd) {
            return; // ya estaba
        }
    }
    if (paused_count == PASSIVE_MAX_PAUSED) {
        return; // no pasa (hay tres pasivos); queda con OP_READ, como antes
    }
    if (SELECTOR_SUCCESS == selector_set_interest(s, fd, OP_NOOP)) {
        paused[paused_count++] = fd;
    }
}

void passive_resume(fd_selector s) {
    for (unsigned i = 0; i < paused_count; i++) {
        // si falla (no debería: el pasivo sigue registrado) no hay mucho
        // más que hacer; el reintento periódico vuelve a probar
        selector_set_interest(s, paused[i], OP_READ);
    }
    paused_count = 0;
}

void passive_retry(fd_selector s) {
    static time_t last = 0;
    if (0 == paused_count) {
        return;
    }
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    if (ts.tv_sec != last) {
        last = ts.tv_sec;
        passive_resume(s);
    }
}
