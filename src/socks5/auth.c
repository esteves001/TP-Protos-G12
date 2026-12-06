/**
 * auth.c - parser incremental de la subnegociación usuario/contraseña
 *          (RFC 1929 §2)
 */
#include <stdio.h>
#include <stdlib.h>  // abort

#include "auth.h"
#include "socks5.h"

void
auth_parser_init(struct auth_parser *p) {
    p->state     = auth_version;
    p->remaining = 0;
    p->i         = 0;
    p->ulen      = 0;
    p->plen      = 0;
    p->uname[0]  = 0;
    p->passwd[0] = 0;
}

enum auth_state
auth_parser_feed(struct auth_parser *p, const uint8_t b) {
    switch(p->state) {
        case auth_version:
            if(SOCKS5_USERPASS_VERSION == b) {
                p->state = auth_ulen;
            } else {
                p->state = auth_error_unsupported_version;
            }
            break;

        case auth_ulen:
            if(0 == b) {
                p->state = auth_error_empty_field;
            } else {
                p->ulen      = b;
                p->remaining = b;
                p->i         = 0;
                p->state     = auth_uname;
            }
            break;

        case auth_uname:
            // remaining <= 255 por construcción: nunca pasa de uname[254]
            p->uname[p->i++] = b;
            p->remaining--;
            if(0 == p->remaining) {
                p->uname[p->i] = 0;
                p->state       = auth_plen;
            }
            break;

        case auth_plen:
            if(0 == b) {
                p->state = auth_error_empty_field;
            } else {
                p->plen      = b;
                p->remaining = b;
                p->i         = 0;
                p->state     = auth_passwd;
            }
            break;

        case auth_passwd:
            p->passwd[p->i++] = b;
            p->remaining--;
            if(0 == p->remaining) {
                p->passwd[p->i] = 0;
                p->state        = auth_done;
            }
            break;

        case auth_done:
        case auth_error_unsupported_version:
        case auth_error_empty_field:
            // nada que hacer: ya terminamos
            break;

        default:
            fprintf(stderr, "unknown auth state %d\n", p->state);
            abort();
    }

    return p->state;
}

bool
auth_is_done(const enum auth_state state, bool *errored) {
    bool ret;
    switch(state) {
        case auth_error_unsupported_version:
        case auth_error_empty_field:
            if(NULL != errored) {
                *errored = true;
            }
            /* fallthrough */
        case auth_done:
            ret = true;
            break;
        default:
            ret = false;
            break;
    }
    return ret;
}

enum auth_state
auth_consume(buffer *b, struct auth_parser *p, bool *errored) {
    enum auth_state st = p->state;

    while(buffer_can_read(b)) {
        const uint8_t c = buffer_read(b);
        st = auth_parser_feed(p, c);
        if(auth_is_done(st, errored)) {
            break;
        }
    }
    return st;
}

int
auth_marshall(buffer *b, const uint8_t status) {
    size_t n;
    uint8_t *buff = buffer_write_ptr(b, &n);
    if(n < 2) {
        return -1;
    }
    buff[0] = SOCKS5_USERPASS_VERSION;
    buff[1] = status;
    buffer_write_adv(b, 2);
    return 2;
}
