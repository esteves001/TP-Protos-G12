/**
 * log.c - registro de acceso
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <arpa/inet.h>

#include "log.h"

/**
 * copia `s' en `dst' (a lo sumo `size' bytes, con `\0') reemplazando por
 * `?' los bytes de control y el espacio en blanco: los campos van
 * separados por tabulador y una línea es un registro.
 */
static void copy_printable(char *dst, const size_t size, const char *s) {
    size_t i = 0;
    for (; s[i] != '\0' && i + 1 < size; i++) {
        const unsigned char c = (unsigned char)s[i];
        dst[i]                = (c <= ' ' || c == 0x7f) ? '?' : (char)c;
    }
    dst[i] = '\0';
}

/** ip de `addr' como texto, o "-" si no es AF_INET/AF_INET6 */
static void addr_to_text(char *dst, const size_t size, const struct sockaddr *addr,
                         unsigned *port) {
    const void *p = NULL;
    *port         = 0;
    if (addr != NULL && AF_INET == addr->sa_family) {
        const struct sockaddr_in *in = (const struct sockaddr_in *)addr;
        p                            = &in->sin_addr;
        *port                        = ntohs(in->sin_port);
    } else if (addr != NULL && AF_INET6 == addr->sa_family) {
        const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *)addr;
        p                              = &in6->sin6_addr;
        *port                          = ntohs(in6->sin6_port);
    }
    if (p == NULL || NULL == inet_ntop(addr->sa_family, p, dst, size)) {
        strncpy(dst, "-", size);
        dst[size - 1] = '\0';
    }
}

int log_access_format(char *buf, const size_t size, const time_t when,
                      const struct sockaddr *client, const char *username,
                      const struct request *req, const enum socks5_rep rep) {
    char      date[sizeof("2026-12-06T18:00:00Z")];
    struct tm tm;
    if (NULL == gmtime_r(&when, &tm) ||
        0 == strftime(date, sizeof(date), "%Y-%m-%dT%H:%M:%SZ", &tm)) {
        strcpy(date, "-");
    }

    char user[UINT8_MAX + 1];
    if (username == NULL || '\0' == username[0]) {
        strcpy(user, "-");
    } else {
        copy_printable(user, sizeof(user), username);
    }

    char     client_ip[INET6_ADDRSTRLEN];
    unsigned client_port;
    addr_to_text(client_ip, sizeof(client_ip), client, &client_port);

    // destino tal como lo pidió el cliente
    char     dest[UINT8_MAX + 1];
    unsigned ignored;
    switch (req->atyp) {
        case SOCKS5_ATYP_IPV4:
            addr_to_text(dest, sizeof(dest), (const struct sockaddr *)&req->dest_addr.ipv4,
                         &ignored);
            break;
        case SOCKS5_ATYP_IPV6:
            addr_to_text(dest, sizeof(dest), (const struct sockaddr *)&req->dest_addr.ipv6,
                         &ignored);
            break;
        case SOCKS5_ATYP_DOMAINNAME:
            copy_printable(dest, sizeof(dest), req->dest_addr.fqdn);
            break;
        default:
            strcpy(dest, "-"); // ATYP desconocido: el parser no leyó DST.ADDR
            break;
    }

    const int n = snprintf(buf, size, "%s\t%s\tA\t%s\t%u\t%s\t%u\t%u", date, user, client_ip,
                           client_port, dest, (unsigned)ntohs(req->dest_port), (unsigned)rep);
    if (n < 0 || (size_t)n >= size) {
        return -1;
    }
    return n;
}

void log_access(const struct sockaddr *client, const char *username, const struct request *req,
                const enum socks5_rep rep) {
    char line[LOG_ACCESS_LINE_MAX + 1];
    if (-1 != log_access_format(line, sizeof(line), time(NULL), client, username, req, rep)) {
        // una sola llamada por línea: con stdout en modo línea (main.c) sale
        // entera y en el acto, aunque stdout sea un pipe o un archivo
        printf("%s\n", line);
    }
}
