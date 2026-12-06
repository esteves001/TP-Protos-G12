/**
 * request.c - parser incremental del request (RFC 1928 §4) y marshall
 *             del reply (RFC 1928 §6)
 */
#include <errno.h>
#include <netdb.h> // EAI_*
#include <stdio.h>
#include <stdlib.h>  // abort
#include <string.h>  // memset, memcpy

#include "request.h"

/** VER + REP/CMD + RSV + ATYP */
#define REQUEST_HEADER_LEN 4

/** largo de DST.ADDR / BND.ADDR según el tipo */
#define IPV4_ADDR_LEN sizeof(struct in_addr)
#define IPV6_ADDR_LEN sizeof(struct in6_addr)
#define PORT_LEN      sizeof(in_port_t)

void
request_parser_init(struct request_parser *p) {
    p->state = request_version;
    p->n     = 0;
    p->i     = 0;
    memset(p->request, 0, sizeof(*p->request));
}

/** prepara la lectura de un campo de `n' bytes y pasa a `next' */
static enum request_state
field(struct request_parser *p, const uint16_t n, const enum request_state next) {
    p->n = n;
    p->i = 0;
    return next;
}

static enum request_state
atyp(struct request_parser *p, const uint8_t b) {
    p->request->atyp = b;
    switch(b) {
        case SOCKS5_ATYP_IPV4:
            p->request->dest_addr.ipv4.sin_family = AF_INET;
            return field(p, IPV4_ADDR_LEN, request_dstaddr);
        case SOCKS5_ATYP_IPV6:
            p->request->dest_addr.ipv6.sin6_family = AF_INET6;
            return field(p, IPV6_ADDR_LEN, request_dstaddr);
        case SOCKS5_ATYP_DOMAINNAME:
            return request_dstaddr_fqdn_len;
        default:
            return request_error_unsupported_atyp;
    }
}

/** guarda el byte i-ésimo de DST.ADDR según ATYP */
static enum request_state
dstaddr(struct request_parser *p, const uint8_t b) {
    struct request *r = p->request;
    uint8_t *dst;
    switch(r->atyp) {
        case SOCKS5_ATYP_IPV4:
            dst = (uint8_t *) &r->dest_addr.ipv4.sin_addr;
            break;
        case SOCKS5_ATYP_IPV6:
            dst = (uint8_t *) &r->dest_addr.ipv6.sin6_addr;
            break;
        case SOCKS5_ATYP_DOMAINNAME:
            dst = (uint8_t *) r->dest_addr.fqdn;
            break;
        default:
            // atyp() no deja llegar acá con otro ATYP
            fprintf(stderr, "request: unexpected atyp %d\n", r->atyp);
            abort();
    }
    dst[p->i++] = b;

    if(p->i < p->n) {
        return request_dstaddr;
    }
    if(SOCKS5_ATYP_DOMAINNAME == r->atyp) {
        r->dest_addr.fqdn[p->n] = '\0';
    }
    return field(p, PORT_LEN, request_dstport);
}

/** guarda el byte i-ésimo de DST.PORT (llega en network order) */
static enum request_state
dstport(struct request_parser *p, const uint8_t b) {
    struct request *r = p->request;
    ((uint8_t *) &r->dest_port)[p->i++] = b;

    if(p->i < p->n) {
        return request_dstport;
    }
    if(SOCKS5_ATYP_IPV4 == r->atyp) {
        r->dest_addr.ipv4.sin_port = r->dest_port;
    } else if(SOCKS5_ATYP_IPV6 == r->atyp) {
        r->dest_addr.ipv6.sin6_port = r->dest_port;
    }
    return SOCKS5_CMD_CONNECT == r->cmd ? request_done
                                        : request_error_unsupported_cmd;
}

enum request_state
request_parser_feed(struct request_parser *p, const uint8_t b) {
    switch(p->state) {
        case request_version:
            p->state = SOCKS5_VERSION == b ? request_cmd
                                           : request_error_unsupported_version;
            break;

        case request_cmd:
            // CMD != CONNECT no corta el parseo: hay que consumir el
            // request entero y recién ahí responder REP 07.
            p->request->cmd = b;
            p->state = request_rsv;
            break;

        case request_rsv:
            p->state = SOCKS5_RSV == b ? request_atyp
                                       : request_error_invalid_rsv;
            break;

        case request_atyp:
            p->state = atyp(p, b);
            break;

        case request_dstaddr_fqdn_len:
            p->state = 0 == b ? request_error_invalid_fqdn_len
                              : field(p, b, request_dstaddr);
            break;

        case request_dstaddr:
            p->state = dstaddr(p, b);
            break;

        case request_dstport:
            p->state = dstport(p, b);
            break;

        case request_done:
        case request_error_unsupported_cmd:
        case request_error_unsupported_atyp:
        case request_error_unsupported_version:
        case request_error_invalid_rsv:
        case request_error_invalid_fqdn_len:
            // nada que hacer: ya terminamos
            break;

        default:
            fprintf(stderr, "unknown request state %d\n", p->state);
            abort();
    }

    return p->state;
}

bool
request_is_done(const enum request_state state, bool *errored) {
    bool ret;
    switch(state) {
        case request_error_unsupported_cmd:
        case request_error_unsupported_atyp:
        case request_error_unsupported_version:
        case request_error_invalid_rsv:
        case request_error_invalid_fqdn_len:
            if(NULL != errored) {
                *errored = true;
            }
            /* fallthrough */
        case request_done:
            ret = true;
            break;
        default:
            ret = false;
            break;
    }
    return ret;
}

enum request_state
request_consume(buffer *b, struct request_parser *p, bool *errored) {
    enum request_state st = p->state;

    while(buffer_can_read(b)) {
        const uint8_t c = buffer_read(b);
        st = request_parser_feed(p, c);
        if(request_is_done(st, errored)) {
            break;
        }
    }
    return st;
}

enum socks5_rep
request_state_to_rep(const enum request_state state) {
    switch(state) {
        case request_done:
            return SOCKS5_REP_SUCCEEDED;
        case request_error_unsupported_cmd:
            return SOCKS5_REP_COMMAND_NOT_SUPPORTED;
        case request_error_unsupported_atyp:
            return SOCKS5_REP_ATYP_NOT_SUPPORTED;
        default:
            return SOCKS5_REP_GENERAL_FAILURE;
    }
}

enum socks5_rep
errno_to_rep(const int e) {
    switch(e) {
        case 0:
            return SOCKS5_REP_SUCCEEDED;
        case ENETUNREACH:
        case ENETDOWN:
        case EAFNOSUPPORT: // socket(AF_INET6) en un host sin IPv6
            return SOCKS5_REP_NETWORK_UNREACHABLE;
        case EHOSTUNREACH:
            return SOCKS5_REP_HOST_UNREACHABLE;
        case ECONNREFUSED:
            return SOCKS5_REP_CONNECTION_REFUSED;
        case ETIMEDOUT:
            return SOCKS5_REP_TTL_EXPIRED;
        default:
            return SOCKS5_REP_GENERAL_FAILURE;
    }
}

enum socks5_rep gai_error_to_rep(const int gai_error, const int saved_errno) {
    switch (gai_error) {
        case 0:
            return SOCKS5_REP_SUCCEEDED;
        case EAI_NONAME: // el nombre no existe
        case EAI_FAIL:   // falla no recuperable del DNS
        case EAI_AGAIN:  // falla temporal del DNS (no se reintenta)
#ifdef EAI_NODATA        // GNU: el nombre existe pero no tiene IPs
        case EAI_NODATA:
#endif
#ifdef EAI_ADDRFAMILY // GNU: no tiene IPs de la familia pedida
        case EAI_ADDRFAMILY:
#endif
            return SOCKS5_REP_HOST_UNREACHABLE;
        case EAI_SYSTEM:
            return errno_to_rep(saved_errno);
        default:
            return SOCKS5_REP_GENERAL_FAILURE;
    }
}

int
request_marshall(buffer *b, const enum socks5_rep rep,
                 const struct sockaddr *bnd) {
    static const struct in_addr any = { .s_addr = 0 };
    const uint8_t   *addr = (const uint8_t *) &any;
    size_t           addr_len = IPV4_ADDR_LEN;
    in_port_t        port = 0;
    uint8_t          atyp = SOCKS5_ATYP_IPV4;

    if(SOCKS5_REP_SUCCEEDED == rep && NULL != bnd) {
        if(AF_INET == bnd->sa_family) {
            const struct sockaddr_in *in = (const struct sockaddr_in *) bnd;
            addr = (const uint8_t *) &in->sin_addr;
            port = in->sin_port;
        } else if(AF_INET6 == bnd->sa_family) {
            const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *) bnd;
            atyp     = SOCKS5_ATYP_IPV6;
            addr     = (const uint8_t *) &in6->sin6_addr;
            addr_len = IPV6_ADDR_LEN;
            port     = in6->sin6_port;
        }
    }

    const size_t len = REQUEST_HEADER_LEN + addr_len + PORT_LEN;
    size_t n;
    uint8_t *buff = buffer_write_ptr(b, &n);
    if(n < len) {
        return -1;
    }
    buff[0] = SOCKS5_VERSION;
    buff[1] = rep;
    buff[2] = SOCKS5_RSV;
    buff[3] = atyp;
    memcpy(buff + REQUEST_HEADER_LEN, addr, addr_len);
    memcpy(buff + REQUEST_HEADER_LEN + addr_len, &port, PORT_LEN);
    buffer_write_adv(b, len);
    return (int) len;
}
