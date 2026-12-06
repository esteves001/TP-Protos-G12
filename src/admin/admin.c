#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>

#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include "admin.h"
#include "config.h"
#include "passive.h"
#include "stm.h"

#define N(x) (sizeof(x)/sizeof((x)[0]))

static const char *const greeting = "+OK socks5d admin v1";

static bool
append(buffer *wb, const char *data, const size_t len) {
    size_t   n;
    uint8_t *ptr;

    buffer_compact(wb);
    ptr = buffer_write_ptr(wb, &n);
    if(n < len) {
        return false;
    }
    memcpy(ptr, data, len);
    buffer_write_adv(wb, (ssize_t) len);
    return true;
}

static void
reply(buffer *wb, const char *text) {
    char      line[ADMIN_LINE_MAX];
    const int n = snprintf(line, sizeof(line), "%s\r\n", text);
    if(n > 0 && (size_t) n < sizeof(line)) {
        append(wb, line, (size_t) n);
    }
}

static size_t
data_line(char *line, const size_t size, const char *name,
          const bool with_value, const unsigned long long value) {
    size_t off = 0;
    int    n;

    if('.' == name[0]) {
        line[off++] = '.';
    }
    if(with_value) {
        n = snprintf(line + off, size - off - 2, "%s %llu", name, value);
    } else {
        n = snprintf(line + off, size - off - 2, "%s", name);
    }
    if(n < 0) {
        n = 0;
    } else if((size_t) n >= size - off - 2) {
        n = (int) (size - off - 3);
    }
    off += (size_t) n;
    line[off++] = '\r';
    line[off++] = '\n';
    return off;
}

static bool
listing_item(const struct admin_session *s, const size_t i, const char **name,
             bool *with_value, unsigned long long *value) {
    const struct admin_ops *ops = s->server->ops;
    unsigned long           v;

    switch(s->listing) {
        case ADMIN_LIST_STATS:
            *with_value = true;
            return ops->metric_at(i, name, value);
        case ADMIN_LIST_USERS:
            *with_value = false;
            return ops->user_at(i, name);
        case ADMIN_LIST_CONFIG:
            *with_value = true;
            if(!config_entry(i, name, &v)) {
                return false;
            }
            *value = v;
            return true;
        default:
            return false;
    }
}

void
admin_session_init(struct admin_session *s, const struct admin_server *server) {
    memset(s, 0, sizeof(*s));
    s->server  = server;
    s->listing = ADMIN_LIST_NONE;
}

void
admin_session_greet(struct admin_session *s, buffer *wb) {
    (void) s;
    reply(wb, greeting);
}

bool
admin_session_pending(const struct admin_session *s) {
    return ADMIN_LIST_NONE != s->listing;
}

void
admin_session_continue(struct admin_session *s, buffer *wb) {
    char               line[ADMIN_LINE_MAX];
    const char        *name;
    bool               with_value;
    unsigned long long value;

    while(ADMIN_LIST_NONE != s->listing) {
        if(listing_item(s, s->cursor, &name, &with_value, &value)) {
            const size_t len = data_line(line, sizeof(line), name,
                                         with_value, value);
            if(!append(wb, line, len)) {
                return;
            }
            s->cursor++;
        } else {
            if(!append(wb, ".\r\n", 3)) {
                return;
            }
            s->listing = ADMIN_LIST_NONE;
        }
    }
}

static void
start_listing(struct admin_session *s, const enum admin_listing listing,
              buffer *wb) {
    reply(wb, "+OK");
    s->listing = listing;
    s->cursor  = 0;
    admin_session_continue(s, wb);
}

static void
reply_user_result(buffer *wb, const enum admin_user_result r) {
    switch(r) {
        case ADMIN_USER_OK:
            reply(wb, "+OK");
            break;
        case ADMIN_USER_EXISTS:
            reply(wb, "-ERR 409 el usuario ya existe");
            break;
        case ADMIN_USER_NOT_FOUND:
            reply(wb, "-ERR 404 usuario inexistente");
            break;
        case ADMIN_USER_FULL:
            reply(wb, "-ERR 507 tabla de usuarios llena");
            break;
        default:
            reply(wb, "-ERR 503 operacion no disponible");
            break;
    }
}

static void
reply_parse_error(buffer *wb, const enum admin_state st) {
    switch(st) {
        case admin_error_too_long:
            reply(wb, "-ERR 413 linea demasiado larga");
            break;
        case admin_error_arguments:
            reply(wb, "-ERR 400 cantidad de argumentos incorrecta");
            break;
        case admin_error_invalid:
            reply(wb, "-ERR 400 sintaxis invalida");
            break;
        default:
            reply(wb, "-ERR 400 comando desconocido");
            break;
    }
}

static void
auth(struct admin_session *s, const struct admin_parser *p, buffer *wb) {
    const struct admin_server *server = s->server;

    if(NULL != server->user && NULL != server->pass
       && 0 == strcmp(server->user, p->args[0])
       && 0 == strcmp(server->pass, p->args[1])) {
        s->authenticated = true;
        reply(wb, "+OK autenticado");
        return;
    }
    s->authenticated = false;
    s->failures++;
    if(s->failures >= ADMIN_AUTH_ATTEMPTS) {
        s->closing = true;
    }
    reply(wb, "-ERR 403 credenciales invalidas");
}

static void
set(const struct admin_parser *p, buffer *wb) {
    switch(config_set(p->args[0], p->args[1])) {
        case CONFIG_OK:
            reply(wb, "+OK");
            break;
        case CONFIG_UNKNOWN_KEY:
            reply(wb, "-ERR 404 clave de configuracion inexistente");
            break;
        default:
            reply(wb, "-ERR 422 valor invalido o fuera de rango");
            break;
    }
}

static void
unavailable(buffer *wb) {
    reply(wb, "-ERR 503 operacion no disponible");
}

void
admin_session_execute(struct admin_session *s, const struct admin_parser *p,
                      buffer *wb) {
    const struct admin_ops *ops = s->server->ops;

    if(admin_done != p->state) {
        reply_parse_error(wb, p->state);
        return;
    }
    if(ADMIN_CMD_AUTH == p->command) {
        auth(s, p, wb);
        return;
    }
    if(ADMIN_CMD_QUIT == p->command) {
        s->closing = true;
        reply(wb, "+OK chau");
        return;
    }
    if(!s->authenticated) {
        reply(wb, "-ERR 401 no autenticado");
        return;
    }
    switch(p->command) {
        case ADMIN_CMD_STATS:
            if(NULL == ops || NULL == ops->metric_at) {
                unavailable(wb);
            } else {
                start_listing(s, ADMIN_LIST_STATS, wb);
            }
            break;
        case ADMIN_CMD_USERS:
            if(NULL == ops || NULL == ops->user_at) {
                unavailable(wb);
            } else {
                start_listing(s, ADMIN_LIST_USERS, wb);
            }
            break;
        case ADMIN_CMD_ADDUSER:
            if(NULL == ops || NULL == ops->user_add) {
                unavailable(wb);
            } else {
                reply_user_result(wb, ops->user_add(p->args[0], p->args[1]));
            }
            break;
        case ADMIN_CMD_DELUSER:
            if(NULL == ops || NULL == ops->user_del) {
                unavailable(wb);
            } else {
                reply_user_result(wb, ops->user_del(p->args[0]));
            }
            break;
        case ADMIN_CMD_PASSWD:
            if(NULL == ops || NULL == ops->user_passwd) {
                unavailable(wb);
            } else {
                reply_user_result(wb, ops->user_passwd(p->args[0],
                                                       p->args[1]));
            }
            break;
        case ADMIN_CMD_CONFIG:
            start_listing(s, ADMIN_LIST_CONFIG, wb);
            break;
        case ADMIN_CMD_SET:
            set(p, wb);
            break;
        default:
            reply(wb, "-ERR 400 comando desconocido");
            break;
    }
}

enum admin_conn_state {
    ADMIN_READ,
    ADMIN_WRITE,
    ADMIN_DONE,
    ADMIN_ERROR,
};

struct admin_conn {
    struct state_machine  stm;
    struct admin_session  session;
    struct admin_parser   parser;
    buffer                rb, wb;
    uint8_t               raw_rb[ADMIN_LINE_MAX];
    uint8_t               raw_wb[ADMIN_LINE_MAX];
    int                   fd;
    /** segundos de CLOCK_MONOTONIC en los que admin_sweep la cierra */
    time_t                deadline;
    /** lista de sesiones abiertas, la recorre admin_sweep */
    struct admin_conn    *prev, *next;
};

#define ATTACHMENT(key) ((struct admin_conn *) (key)->data)

/**
 * sesiones abiertas (desde el accept hasta handle_close). Solo se tocan
 * desde el thread del selector.
 */
static struct admin_conn *conns      = NULL;
static unsigned           conn_count = 0;

static time_t
now_seconds(void) {
    struct timespec ts;
    if(-1 == clock_gettime(CLOCK_MONOTONIC, &ts)) {
        return time(NULL);
    }
    return ts.tv_sec;
}

static void
idle_deadline(struct admin_conn *c) {
    c->deadline = now_seconds() + (time_t) config_get(CONFIG_IDLE_TIMEOUT);
}

static void
conn_add(struct admin_conn *c) {
    c->prev = NULL;
    c->next = conns;
    if(conns != NULL) {
        conns->prev = c;
    }
    conns = c;
    conn_count++;
}

static void
conn_remove(struct admin_conn *c) {
    if(c->prev != NULL) {
        c->prev->next = c->next;
    } else {
        conns = c->next;
    }
    if(c->next != NULL) {
        c->next->prev = c->prev;
    }
    c->prev = c->next = NULL;
    conn_count--;
}

static bool
io_retry(const int e) {
    return EAGAIN == e || EWOULDBLOCK == e || EINTR == e;
}

static unsigned
admin_process(struct selector_key *key) {
    struct admin_conn *c = ATTACHMENT(key);

    if(admin_is_done(admin_consume(&c->rb, &c->parser, NULL), NULL)) {
        admin_session_execute(&c->session, &c->parser, &c->wb);
        admin_parser_init(&c->parser);
        if(SELECTOR_SUCCESS != selector_set_interest_key(key, OP_WRITE)) {
            return ADMIN_ERROR;
        }
        return ADMIN_WRITE;
    }
    if(SELECTOR_SUCCESS != selector_set_interest_key(key, OP_READ)) {
        return ADMIN_ERROR;
    }
    return ADMIN_READ;
}

static unsigned
admin_read(struct selector_key *key) {
    struct admin_conn *c = ATTACHMENT(key);
    size_t             count;
    uint8_t           *ptr;

    buffer_compact(&c->rb);
    ptr = buffer_write_ptr(&c->rb, &count);
    const ssize_t n = recv(key->fd, ptr, count, 0);
    if(n > 0) {
        buffer_write_adv(&c->rb, n);
        const unsigned st = admin_process(key);
        // autenticada, el plazo de inactividad se renueva con lo que mande
        // el cliente. Antes del AUTH no: el plazo corre desde el accept y
        // un cliente que manda basura de a poco no lo estira.
        if(c->session.authenticated) {
            idle_deadline(c);
        }
        return st;
    }
    if(n == 0) {
        return ADMIN_DONE;
    }
    return io_retry(errno) ? ADMIN_READ : ADMIN_ERROR;
}

static unsigned
admin_write(struct selector_key *key) {
    struct admin_conn *c = ATTACHMENT(key);
    size_t             count;
    uint8_t           *ptr = buffer_read_ptr(&c->wb, &count);

    const ssize_t n = send(key->fd, ptr, count, MSG_NOSIGNAL);
    if(n == -1) {
        return io_retry(errno) ? ADMIN_WRITE : ADMIN_ERROR;
    }
    buffer_read_adv(&c->wb, n);
    if(buffer_can_read(&c->wb)) {
        return ADMIN_WRITE;
    }
    if(admin_session_pending(&c->session)) {
        admin_session_continue(&c->session, &c->wb);
        return ADMIN_WRITE;
    }
    if(c->session.closing) {
        return ADMIN_DONE;
    }
    return admin_process(key);
}

static const struct state_definition admin_statbl[] = {
    {
        .state          = ADMIN_READ,
        .on_read_ready  = admin_read,
    },{
        .state          = ADMIN_WRITE,
        .on_write_ready = admin_write,
    },{
        .state          = ADMIN_DONE,
    },{
        .state          = ADMIN_ERROR,
    }
};

static void
admin_finish(struct selector_key *key) {
    const int fd = key->fd;
    if(SELECTOR_SUCCESS != selector_unregister_fd(key->s, fd)) {
        abort();
    }
    close(fd);
}

static void
admin_conn_read(struct selector_key *key) {
    const unsigned st = stm_handler_read(&ATTACHMENT(key)->stm, key);
    if(ADMIN_DONE == st || ADMIN_ERROR == st) {
        admin_finish(key);
    }
}

static void
admin_conn_write(struct selector_key *key) {
    const unsigned st = stm_handler_write(&ATTACHMENT(key)->stm, key);
    if(ADMIN_DONE == st || ADMIN_ERROR == st) {
        admin_finish(key);
    }
}

static void
admin_conn_close(struct selector_key *key) {
    conn_remove(ATTACHMENT(key));
    free(ATTACHMENT(key));
    passive_resume(key->s); // su fd queda libre (ver socksv5_close)
}

static const struct fd_handler admin_handler = {
    .handle_read  = admin_conn_read,
    .handle_write = admin_conn_write,
    .handle_close = admin_conn_close,
};

void
admin_passive_accept(struct selector_key *key) {
    const struct admin_server *server = key->data;
    struct sockaddr_storage    addr;
    socklen_t                  addr_len = sizeof(addr);
    struct admin_conn         *c        = NULL;

    const int fd = accept(key->fd, (struct sockaddr *) &addr, &addr_len);
    if(fd == -1) {
        if(passive_out_of_fds(errno)) {
            passive_pause(key->s, key->fd); // ver socksv5_passive_accept
        }
        goto fail;
    }
    if(selector_fd_set_nio(fd) == -1) {
        goto fail;
    }
    if(conn_count >= ADMIN_MAX_CONNECTIONS) {
        // un solo send no bloqueante: en un socket recién aceptado la
        // línea entra entera en el buffer. Si no entrara, se cierra igual.
        static const char busy[] = "-ERR 429 demasiadas sesiones de administracion\r\n";
        send(fd, busy, sizeof(busy) - 1, MSG_NOSIGNAL);
        goto fail;
    }
    c = malloc(sizeof(*c));
    if(c == NULL) {
        goto fail;
    }
    memset(c, 0, sizeof(*c));
    c->stm.initial   = ADMIN_WRITE;
    c->stm.max_state = ADMIN_ERROR;
    c->stm.states    = admin_statbl;
    stm_init(&c->stm);
    buffer_init(&c->rb, N(c->raw_rb), c->raw_rb);
    buffer_init(&c->wb, N(c->raw_wb), c->raw_wb);
    admin_parser_init(&c->parser);
    admin_session_init(&c->session, server);
    admin_session_greet(&c->session, &c->wb);
    c->fd = fd;
    idle_deadline(c);

    if(SELECTOR_SUCCESS != selector_register(key->s, fd, &admin_handler,
                                             OP_WRITE, c)) {
        goto fail;
    }
    conn_add(c);
    return;
fail:
    if(fd != -1) {
        close(fd);
    }
    free(c);
}

void
admin_sweep(fd_selector s) {
    // plazos en segundos: con revisar una vez por segundo alcanza
    static time_t last = 0;
    const time_t  now  = now_seconds();
    if(now == last) {
        return;
    }
    last = now;

    struct admin_conn *c, *next;
    for(c = conns; c != NULL; c = next) {
        next = c->next; // admin_finish la saca de la lista y la libera
        if(now >= c->deadline) {
            struct selector_key key = {
                .s    = s,
                .fd   = c->fd,
                .data = c,
            };
            admin_finish(&key);
        }
    }
}
