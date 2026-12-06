#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <errno.h>
#include <limits.h>
#include <unistd.h>
#include <getopt.h>

#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include "buffer.h"
#include "netutils.h"
#include "admin_parser.h"

#define EXIT_ERR_REPLY 1
#define EXIT_ERR_USAGE 2

struct reader {
    int    fd;
    char   buf[ADMIN_LINE_MAX];
    size_t len;
};

static void
usage(const char *progname, const int status) {
    fprintf(stderr,
            "Usage: %s [OPTION]... COMMAND [ARG]...\n"
            "\n"
            "   -a <name>:<pass> Credencial del servicio de management.\n"
            "   -h               Imprime la ayuda y termina.\n"
            "   -L <conf addr>   Dirección del servicio de management (default 127.0.0.1).\n"
            "   -P <conf port>   Puerto del servicio de management (default 8080).\n"
            "   -v               Imprime información sobre la versión y termina.\n"
            "\n"
            "Comandos:\n"
            "   stats\n"
            "   users\n"
            "   adduser <usuario> <clave>\n"
            "   deluser <usuario>\n"
            "   passwd <usuario> <clave>\n"
            "   config\n"
            "   set <clave> <valor>\n"
            "\n"
            "Sale con 0 si el servidor responde +OK, 1 si responde -ERR y 2 ante\n"
            "un error de uso o de conexión.\n",
            progname);
    exit(status);
}

static void
version(void) {
    fprintf(stderr, "client version 0.0\n"
            "ITBA Protocolos de Comunicación 2026/2 -- Grupo 12\n"
            "Trabajo práctico de uso académico, sin licencia propia.\n");
}

static unsigned short
port(const char *s) {
    char      *end = NULL;
    errno = 0;
    const long sl  = strtol(s, &end, 10);

    if(end == s || '\0' != *end || ERANGE == errno || sl < 1 || sl > USHRT_MAX) {
        fprintf(stderr, "port should be in the range of 1-65535: %s\n", s);
        exit(EXIT_ERR_USAGE);
    }
    return (unsigned short) sl;
}

static int
connect_to(const char *addr, const unsigned short p) {
    struct sockaddr_storage ss;
    struct sockaddr_in     *in4 = (struct sockaddr_in *)  &ss;
    struct sockaddr_in6    *in6 = (struct sockaddr_in6 *) &ss;
    socklen_t               len;

    memset(&ss, 0, sizeof(ss));
    if(1 == inet_pton(AF_INET, addr, &in4->sin_addr)) {
        in4->sin_family = AF_INET;
        in4->sin_port   = htons(p);
        len             = sizeof(*in4);
    } else if(1 == inet_pton(AF_INET6, addr, &in6->sin6_addr)) {
        in6->sin6_family = AF_INET6;
        in6->sin6_port   = htons(p);
        len              = sizeof(*in6);
    } else {
        fprintf(stderr, "invalid address: %s\n", addr);
        return -1;
    }

    const int fd = socket(ss.ss_family, SOCK_STREAM, IPPROTO_TCP);
    if(fd == -1) {
        perror("socket");
        return -1;
    }
    if(-1 == connect(fd, (struct sockaddr *) &ss, len)) {
        perror("connect");
        close(fd);
        return -1;
    }
    return fd;
}

static int
read_line(struct reader *r, char *line, const size_t size) {
    for(;;) {
        char *lf = memchr(r->buf, '\n', r->len);
        if(lf != NULL) {
            size_t n = (size_t) (lf - r->buf);
            const size_t consumed = n + 1;
            if(n > 0 && '\r' == r->buf[n - 1]) {
                n--;
            }
            if(n >= size) {
                n = size - 1;
            }
            memcpy(line, r->buf, n);
            line[n] = '\0';
            r->len -= consumed;
            memmove(r->buf, r->buf + consumed, r->len);
            return 0;
        }
        if(r->len == sizeof(r->buf)) {
            fprintf(stderr, "line too long from server\n");
            return -1;
        }
        const ssize_t got = recv(r->fd, r->buf + r->len, sizeof(r->buf) - r->len, 0);
        if(got > 0) {
            r->len += (size_t) got;
        } else if(got == -1 && EINTR == errno) {
            continue;
        } else {
            fprintf(stderr, "connection closed by server\n");
            return -1;
        }
    }
}

static int
send_line(const int fd, const char *text) {
    uint8_t raw[ADMIN_LINE_MAX + 2];
    buffer  b;
    size_t  n;

    buffer_init(&b, sizeof(raw), raw);
    uint8_t  *ptr = buffer_write_ptr(&b, &n);
    const int len = snprintf((char *) ptr, n, "%s\r\n", text);
    if(len < 0 || (size_t) len >= n) {
        fprintf(stderr, "command too long\n");
        return -1;
    }
    buffer_write_adv(&b, len);
    const int err = sock_blocking_write(fd, &b);
    if(err != 0) {
        fprintf(stderr, "send: %s\n", strerror(err));
        return -1;
    }
    return 0;
}

static bool
starts_with(const char *s, const char *prefix) {
    return 0 == strncmp(s, prefix, strlen(prefix));
}

static bool
is_multiline(const char *command) {
    return 0 == strcasecmp(command, "stats")
        || 0 == strcasecmp(command, "users")
        || 0 == strcasecmp(command, "config");
}

static int
read_reply(struct reader *r, const bool multiline) {
    char line[ADMIN_LINE_MAX];

    if(read_line(r, line, sizeof(line)) == -1) {
        return EXIT_ERR_USAGE;
    }
    if(starts_with(line, "-ERR")) {
        fprintf(stderr, "%s\n", line);
        return EXIT_ERR_REPLY;
    }
    if(!starts_with(line, "+OK")) {
        fprintf(stderr, "unexpected reply: %s\n", line);
        return EXIT_ERR_USAGE;
    }
    if(!multiline) {
        if(' ' == line[3]) {
            printf("%s\n", line + 4);
        }
        return EXIT_SUCCESS;
    }
    for(;;) {
        if(read_line(r, line, sizeof(line)) == -1) {
            return EXIT_ERR_USAGE;
        }
        if(0 == strcmp(line, ".")) {
            return EXIT_SUCCESS;
        }
        printf("%s\n", '.' == line[0] ? line + 1 : line);
    }
}

int
main(const int argc, char **argv) {
    const char     *addr = "127.0.0.1";
    unsigned short  p    = 8080;
    char           *user = NULL;
    char           *pass = NULL;
    char            command[ADMIN_LINE_MAX];
    char            line[ADMIN_LINE_MAX];
    int             c;

    while((c = getopt(argc, argv, "a:hL:P:v")) != -1) {
        switch(c) {
            case 'a':
                user = optarg;
                pass = strchr(optarg, ':');
                if(pass == NULL) {
                    fprintf(stderr, "password not found\n");
                    exit(EXIT_ERR_USAGE);
                }
                *pass++ = '\0';
                break;
            case 'h':
                usage(argv[0], EXIT_SUCCESS);
                break;
            case 'L':
                addr = optarg;
                break;
            case 'P':
                p = port(optarg);
                break;
            case 'v':
                version();
                exit(EXIT_SUCCESS);
            default:
                usage(argv[0], EXIT_ERR_USAGE);
        }
    }
    if(optind >= argc) {
        fprintf(stderr, "missing command\n");
        usage(argv[0], EXIT_ERR_USAGE);
    }

    size_t off = 0;
    for(int i = optind; i < argc; i++) {
        const int n = snprintf(command + off, sizeof(command) - off, "%s%s",
                               i == optind ? "" : " ", argv[i]);
        if(n < 0 || (size_t) n >= sizeof(command) - off) {
            fprintf(stderr, "command too long\n");
            exit(EXIT_ERR_USAGE);
        }
        off += (size_t) n;
    }

    struct reader r = { .fd = connect_to(addr, p), .len = 0 };
    if(r.fd == -1) {
        exit(EXIT_ERR_USAGE);
    }

    int ret = EXIT_ERR_USAGE;
    if(read_line(&r, line, sizeof(line)) == -1) {
        goto finally;
    }
    if(!starts_with(line, "+OK")) {
        fprintf(stderr, "unexpected greeting: %s\n", line);
        goto finally;
    }
    if(user != NULL) {
        const int n = snprintf(line, sizeof(line), "AUTH %s %s", user, pass);
        if(n < 0 || (size_t) n >= sizeof(line)) {
            fprintf(stderr, "credential too long\n");
            goto finally;
        }
        if(send_line(r.fd, line) == -1) {
            goto finally;
        }
        if(read_line(&r, line, sizeof(line)) == -1) {
            goto finally;
        }
        if(!starts_with(line, "+OK")) {
            fprintf(stderr, "%s\n", line);
            ret = EXIT_ERR_REPLY;
            goto finally;
        }
    }
    if(send_line(r.fd, command) == -1) {
        goto finally;
    }
    ret = read_reply(&r, is_multiline(argv[optind]));
    if(0 != strcasecmp(argv[optind], "quit") && send_line(r.fd, "QUIT") == 0) {
        read_line(&r, line, sizeof(line));
    }
finally:
    close(r.fd);
    return ret;
}
