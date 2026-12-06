/**
 * passive.c - sockets pasivos del servidor (ver passive.h)
 */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <string.h>
#include <sys/socket.h>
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
