/**
 * socks5nio.c  - controla el flujo de un proxy SOCKSv5 (sockets no bloqueantes)
 */
#include<stdio.h>
#include <stdlib.h>  // malloc
#include <string.h>  // memset
#include <assert.h>  // assert
#include <stdbool.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>  // close
#include <pthread.h>

#include <sys/socket.h>
#include <arpa/inet.h>
#include <netdb.h>   // freeaddrinfo

#include "socks5.h"
#include "hello.h"
#include "auth.h"
#include "users.h"
#include "request.h"
#include "resolv.h"
#include "buffer.h"
#include "config.h"
#include "metrics.h"
#include "log.h"

#include "stm.h"
#include "socks5nio.h"
#include "passive.h"
#include"netutils.h"

#define N(x) (sizeof(x)/sizeof((x)[0]))


/** maquina de estados general */
enum socks_v5state {
    /**
     * recibe el mensaje `hello` del cliente, y lo procesa
     *
     * Intereses:
     *     - OP_READ sobre client_fd
     *
     * Transiciones:
     *   - HELLO_READ  mientras el mensaje no esté completo
     *   - HELLO_WRITE cuando está completo
     *   - ERROR       ante cualquier error (IO/parseo)
     */
    HELLO_READ,

    /**
     * envía la respuesta del `hello' al cliente.
     *
     * Intereses:
     *     - OP_WRITE sobre client_fd
     *
     * Transiciones:
     *   - HELLO_WRITE  mientras queden bytes por enviar
     *   - AUTH_READ    si se eligió usuario/contraseña (`05 02')
     *   - REQUEST_READ si se eligió sin autenticación (`05 00')
     *   - CLOSING      si se respondió `05 FF' (ningún método aceptable)
     *   - ERROR        ante cualquier error (IO/parseo)
     */
    HELLO_WRITE,

    /**
     * recibe las credenciales del cliente (RFC 1929) y las valida contra la
     * tabla de usuarios. Se entra con `auth_start', que antes de esperar
     * OP_READ consume lo que el cliente haya mandado junto con el hello.
     *
     * Intereses:
     *     - OP_READ sobre client_fd
     *
     * Transiciones:
     *   - AUTH_READ  mientras el mensaje no esté completo
     *   - AUTH_WRITE cuando está completo (con STATUS 00 o 01)
     *   - ERROR      ante error de IO o mensaje mal formado (VER != 01,
     *                ULEN/PLEN = 0): RFC 1929 no define reply para eso
     */
    AUTH_READ,

    /**
     * envía `01 STATUS' al cliente.
     *
     * Intereses:
     *     - OP_WRITE sobre client_fd
     *
     * Transiciones:
     *   - AUTH_WRITE   mientras queden bytes por enviar
     *   - REQUEST_READ si STATUS = 00
     *   - CLOSING      si STATUS != 00 (RFC 1929 §2: el servidor cierra)
     *   - ERROR        ante error de IO
     */
    AUTH_WRITE,

    /**
     * recibe el request del cliente y lo procesa. Se entra con
     * `request_start', que antes de esperar OP_READ consume lo que el
     * cliente haya mandado junto con el hello.
     *
     * Intereses:
     *     - OP_READ sobre client_fd
     *
     * Transiciones:
     *   - REQUEST_READ  mientras el mensaje no esté completo
     *   - RESOLV        si el destino es un FQDN (ATYP 03)
     *   - CONNECTING    si el destino es IPv4/IPv6 y el connect está en curso
     *   - REQUEST_WRITE si hay que responder un error (CMD/ATYP no
     *                   soportado, request inválido, connect fallido)
     *   - ERROR         ante cualquier error de IO
     */
    REQUEST_READ,

    /**
     * resuelve el FQDN del request con getaddrinfo en un thread aparte
     * (resolv.c). El thread avisa con selector_notify_block y se vuelve por
     * on_block_ready.
     *
     * Intereses:
     *     - OP_READ sobre client_fd mientras haya lugar en c2o y no haya
     *                dado EOF (igual que CONNECTING: detecta un cliente que
     *                se cae y guarda lo que mande por adelantado)
     *
     * Transiciones:
     *   - RESOLV        mientras el thread no termine (o ante un aviso viejo)
     *   - CONNECTING    si resolvió y el connect a la primera dirección está
     *                   en curso
     *   - REQUEST_WRITE si no resolvió (REP de gai_error_to_rep) o el
     *                   connect falló de entrada
     *   - ERROR         ante error de IO del cliente. Al liberar la conexión
     *                   el job se abandona (resolv_abandon)
     */
    RESOLV,

    /**
     * espera que termine el connect no bloqueante al origin.
     *
     * Intereses:
     *     - OP_WRITE sobre origin_fd
     *     - OP_READ  sobre client_fd mientras haya lugar en c2o y no haya
     *                dado EOF: así se detecta un cliente que se cae (error
     *                de recv) y lo que mande por adelantado queda en c2o
     *                en vez de quedar sin leer en el kernel.
     *
     * Transiciones:
     *   - REQUEST_WRITE con REP 00 (BND = getsockname) o el REP del errno
     *   - ERROR         ante error de IO del cliente o del selector
     */
    CONNECTING,

    /**
     * envía la respuesta del request al cliente.
     *
     * Intereses:
     *     - OP_WRITE sobre client_fd
     *     - OP_NOOP  sobre origin_fd (si existe)
     *
     * Transiciones:
     *   - REQUEST_WRITE mientras queden bytes por enviar
     *   - COPY          si se envió todo y REP = 00
     *   - CLOSING       si se envió todo y REP != 00
     *   - ERROR         ante error de IO
     */
    REQUEST_WRITE,

    /**
     * copia bytes entre client_fd y origin_fd, con backpressure y
     * half-close (ver AGENTS.md §5).
     *
     * Intereses (se recalculan después de cada IO):
     *     - client_fd: OP_READ si hay lugar en c2o, OP_WRITE si hay datos en o2c
     *     - origin_fd: OP_READ si hay lugar en o2c, OP_WRITE si hay datos en c2o
     *
     * Transiciones:
     *   - COPY  mientras quede alguna dirección abierta
     *   - DONE  cuando se cerraron ambas direcciones
     *   - ERROR solo ante error del selector. Un error de IO en un fd
     *           cierra ese lado (copy_fail): se sigue vaciando hacia el
     *           otro lo que ya estaba en el buffer y se descarta lo que el
     *           otro mande hasta su EOF, con plazo linger_timeout (config).
     */
    COPY,

    /**
     * cierre prolijo después de una respuesta de error (`05 FF' del hello o
     * REP != 00). Ya se hizo shutdown(SHUT_WR) del client_fd: el cliente
     * recibió el reply seguido de FIN. Se espera su EOF descartando lo que
     * mande, para que el close() no genere un RST que le haga perder el
     * reply. Plazo: linger_timeout de la config (RFC 1928 §6 pide cerrar a lo
     * sumo 10 s después del reply); vencido, socksv5_sweep cierra igual.
     *
     * Intereses:
     *     - OP_READ sobre client_fd
     *     - OP_NOOP sobre origin_fd (si existe)
     *
     * Transiciones:
     *   - CLOSING mientras el cliente siga mandando
     *   - DONE    cuando el cliente cierra (EOF)
     *   - ERROR   ante error de IO
     */
    CLOSING,

    // estados terminales
    DONE,
    ERROR,
};

////////////////////////////////////////////////////////////////////
// Definición de variables para cada estado

/** usado por HELLO_READ, HELLO_WRITE */
struct hello_st {
    /** buffer utilizado para I/O */
    buffer               *rb, *wb;
    struct hello_parser   parser;
    /** el método de autenticación seleccionado */
    uint8_t               method;
} ;

/** usado por AUTH_READ, AUTH_WRITE */
struct auth_st {
    /** buffer utilizado para I/O */
    buffer               *rb, *wb;
    struct auth_parser    parser;
    /** STATUS con el que se responde: SUCCESS o FAILURE */
    uint8_t               status;
};

/** usado por REQUEST_READ, REQUEST_WRITE (client_fd) */
struct request_st {
    /** buffer utilizado para I/O */
    buffer                *rb, *wb;
    struct request_parser  parser;
    /** destino pedido por el cliente */
    struct request         request;
    /** REP con el que se responde. COPY solo si es SUCCEEDED */
    enum socks5_rep        status;
};

/**
 * usado por COPY. Hay uno por fd: el del cliente lee a c2o y escribe
 * desde o2c; el del origin lee a o2c y escribe desde c2o.
 */
struct copy {
    /** fd del que se lee y al que se escribe */
    int                   *fd;
    /** se llena con lo leído de `fd' */
    buffer                *rb;
    /** se vacía escribiendo en `fd' */
    buffer                *wb;
    /**
     * direcciones abiertas: OP_READ mientras `fd' no haya dado EOF,
     * OP_WRITE mientras no se le haya hecho shutdown(SHUT_WR).
     */
    fd_interest            duplex;
    /** el struct copy del otro fd */
    struct copy           *other;
};

/*
 * Si bien cada estado tiene su propio struct que le da un alcance
 * acotado, disponemos de la siguiente estructura para hacer una única
 * alocación cuando recibimos la conexión.
 *
 * Se utiliza un contador de referencias (references) para saber cuando debemos
 * liberarlo finalmente, y un pool para reusar alocaciones previas.
 */
struct socks5 {
    /** información del cliente */
    struct sockaddr_storage       client_addr;
    socklen_t                     client_addr_len;
    int                           client_fd;

    /** resolución de la dirección del origin server */
    struct addrinfo              *origin_resolution;
    /** información del origin server */
    int                           origin_fd;
    struct sockaddr_storage       origin_addr;
    socklen_t                     origin_addr_len;
    /**
     * el cliente dio EOF antes de COPY (p. ej. mandó request + datos y
     * cerró su lado mientras se conectaba). COPY arranca con esa dirección
     * ya cerrada.
     */
    bool                          client_eof;
    /**
     * usuario autenticado (RFC 1929), vacío si el método fue `00'. Lo usa
     * el registro de acceso (etapa 4). La clave no se guarda.
     */
    char                          username[AUTH_FIELD_MAX + 1];
    /**
     * resolución en curso (estado RESOLV), NULL fuera de él. Si la conexión
     * se libera con el job pendiente, socks5_destroy lo abandona.
     */
    struct resolv_job *resolv_job;
    /**
     * dirección de `origin_resolution' a la que se está conectando. NULL si
     * el destino fue una IP literal (no hay otras para probar).
     */
    struct addrinfo *origin_resolution_current;
    /**
     * venció el plazo de RESOLV o del connect en curso. Lo marca
     * socksv5_sweep antes de entregarle al estado su evento (block en
     * RESOLV, write en CONNECTING), que lo atiende como un fallo.
     */
    bool timed_out;

    /** maquinas de estados */
    struct state_machine          stm;

    /** estados para el client_fd */
    union {
        struct hello_st           hello;
        struct auth_st            auth;
        struct request_st         request;
        struct copy               copy;
    } client;
    /**
     * estados para el origin_fd. CONNECTING no necesita nada propio: usa
     * client.request (el reply va al mismo wb y el status es el del request).
     */
    union {
        struct copy               copy;
    } orig;

    buffer read_buffer, write_buffer;

    /** cantidad de referencias a este objeto. si es uno se debe destruir */
    unsigned references;

    /**
     * plazo (segundos de CLOCK_MONOTONIC) en el que socksv5_sweep cierra la
     * conexión aunque el peer no haya terminado. 0 = sin plazo.
     */
    time_t deadline;
    /**
     * COPY con un lado muerto (copy_fail) y el otro ya servido: el plazo
     * vigente es el de linger_timeout y no se renueva con el tráfico (lo
     * que mande el lado sano se descarta).
     */
    bool lingering;

    /** lista de conexiones vivas, la recorre socksv5_sweep */
    struct socks5 *active_prev, *active_next;

    /** siguiente en el pool */
    struct socks5 *next;

    size_t  buffer_size;
    /** buffers para ser usados read_buffer, write_buffer.*/
    uint8_t raw_buff[];
};

/**
 * Pool de objetos `struct socks5' para reusar alocaciones.
 * Solo se toca desde el thread del selector.
 */
static const unsigned  max_pool  = 50;
static unsigned        pool_size = 0;
static struct socks5  *pool      = 0;

/**
 * Conexiones vivas (desde socks5_new hasta que se suelta la última
 * referencia). Solo se toca desde el thread del selector.
 */
static struct socks5  *active    = 0;

static void
active_add(struct socks5 *s) {
    s->active_prev = NULL;
    s->active_next = active;
    if(active != NULL) {
        active->active_prev = s;
    }
    active = s;
}

static void
active_remove(struct socks5 *s) {
    if(s->active_prev != NULL) {
        s->active_prev->active_next = s->active_next;
    } else {
        active = s->active_next;
    }
    if(s->active_next != NULL) {
        s->active_next->active_prev = s->active_prev;
    }
    s->active_prev = s->active_next = NULL;
}

/** segundos de un reloj que no salta con cambios de hora */
static time_t
now_seconds(void) {
    struct timespec ts;
    if(-1 == clock_gettime(CLOCK_MONOTONIC, &ts)) {
        return time(NULL);      // no pasa en Linux; mejor esto que basura
    }
    return ts.tv_sec;
}

/** la conexión se cierra sola si el peer no termina en linger_timeout (config) */
static void
linger_deadline(struct socks5 *s) {
    s->deadline = now_seconds()
                + (time_t) config_get(CONFIG_LINGER_TIMEOUT);
}

/**
 * plazo para resolver el FQDN o para el intento de connect en curso:
 * connect_timeout (config). Lo atiende socksv5_sweep.
 */
static void connect_deadline(struct socks5 *s) {
    s->deadline = now_seconds() + (time_t)config_get(CONFIG_CONNECT_TIMEOUT);
}

/**
 * timeout de inactividad: idle_timeout (config). Se fija al aceptar (plazo
 * para HELLO, AUTH y REQUEST, que no se renueva: un cliente que manda de a
 * un byte no lo estira) y al entrar a COPY, donde se renueva con cada byte
 * que pasa en cualquier dirección. Vencido, socksv5_sweep cierra.
 */
static void idle_deadline(struct socks5 *s) {
    s->deadline = now_seconds() + (time_t)config_get(CONFIG_IDLE_TIMEOUT);
}

/** declaración forward: definida después de client_statbl */
static struct socks5 *
socks5_new(int client_fd);


/** realmente destruye */
static void
socks5_destroy_(struct socks5* s) {
    if(s->origin_resolution != NULL) {
        freeaddrinfo(s->origin_resolution);
        s->origin_resolution = 0;
    }
    free(s);
}

/**
 * destruye un  `struct socks5', tiene en cuenta las referencias
 * y el pool de objetos.
 */
static void
socks5_destroy(struct socks5 *s) {
    if(s == NULL) {
        // nada para hacer
    } else if(s->references == 1) {
        if(s != NULL) {
            if (s->resolv_job != NULL) {
                // se cierra mientras se resolvía: el thread lo libera si
                // todavía no terminó, y no avisa
                resolv_abandon(s->resolv_job);
                s->resolv_job = NULL;
            }
            active_remove(s);
            metrics_connection_closed();
            if(pool_size < max_pool) {
                if(s->origin_resolution != NULL) {
                    freeaddrinfo(s->origin_resolution);
                    s->origin_resolution = 0;
                }
                s->next = pool;
                pool    = s;
                pool_size++;
            } else {
                socks5_destroy_(s);
            }
        }
    } else {
        s->references -= 1;
    }
}

void
socksv5_pool_destroy(void) {
    struct socks5 *next, *s;
    for(s = pool; s != NULL ; s = next) {
        next = s->next;
        socks5_destroy_(s);
    }
    pool      = NULL;
    pool_size = 0;
}

/** obtiene el struct (socks5 *) desde la llave de selección  */
#define ATTACHMENT(key) ( (struct socks5 *)(key)->data)

/**
 * true si el errno de un recv/send fallido indica "volvé a intentar":
 * no es un error, se queda en el mismo estado esperando al selector.
 */
static bool
io_retry(const int e) {
    return EAGAIN == e || EWOULDBLOCK == e || EINTR == e;
}

/* declaración forward de los handlers de selección de una conexión
 * establecida entre un cliente y el proxy.
 */
static void socksv5_read   (struct selector_key *key);
static void socksv5_write  (struct selector_key *key);
static void socksv5_block  (struct selector_key *key);
static void socksv5_close  (struct selector_key *key);
static const struct fd_handler socks5_handler = {
    .handle_read   = socksv5_read,
    .handle_write  = socksv5_write,
    .handle_close  = socksv5_close,
    .handle_block  = socksv5_block,
};

/** Intenta aceptar la nueva conexión entrante*/
void
socksv5_passive_accept(struct selector_key *key) {
    struct sockaddr_storage       client_addr;
    socklen_t                     client_addr_len = sizeof(client_addr);
    struct socks5                *state           = NULL;

    const int client = accept(key->fd, (struct sockaddr*) &client_addr,
                                                          &client_addr_len);
    if(client == -1) {
        if(passive_out_of_fds(errno)) {
            // sin fds la conexión queda en el backlog y el pasivo sigue
            // listo: se deja de aceptar hasta que se libere una conexión
            // (socksv5_close) o pase un segundo (passive_retry)
            passive_pause(key->s, key->fd);
        }
        goto fail;
    }
    if(selector_fd_set_nio(client) == -1) {
        goto fail;
    }
    state = socks5_new(client);
    if(state == NULL) {
        // sin un estado, nos es imposible manejaro.
        // tal vez deberiamos apagar accept() hasta que detectemos
        // que se liberó alguna conexión.
        goto fail;
    }
    memcpy(&state->client_addr, &client_addr, client_addr_len);
    state->client_addr_len = client_addr_len;

    if(SELECTOR_SUCCESS != selector_register(key->s, client, &socks5_handler,
                                              OP_READ, state)) {
        goto fail;
    }
    return ;
fail:
    if(client != -1) {
        close(client);
    }
    socks5_destroy(state);
}

////////////////////////////////////////////////////////////////////////////////
// HELLO
////////////////////////////////////////////////////////////////////////////////

/**
 * callback del parser utilizado en `read_hello'. Política: si hay usuarios
 * cargados se exige usuario/contraseña (`02'); si no hay, se acepta solo
 * sin autenticación (`00'). Cualquier otro método ofrecido se ignora y, si
 * no apareció el requerido, queda `FF'.
 */
static void
on_hello_method(struct hello_parser *p, const uint8_t method) {
    uint8_t *selected  = p->data;
    const uint8_t required = (users_count() > 0)
                           ? SOCKS_HELLO_USERPASS
                           : SOCKS_HELLO_NOAUTHENTICATION_REQUIRED;

    if(required == method) {
       *selected = method;
    }
}

/** inicializa las variables de los estados HELLO_… */
static void
hello_read_init(const unsigned state, struct selector_key *key) {
    struct hello_st *d = &ATTACHMENT(key)->client.hello;

    (void) state;

    d->rb                              = &(ATTACHMENT(key)->read_buffer);
    d->wb                              = &(ATTACHMENT(key)->write_buffer);
    d->method                          = SOCKS_HELLO_NO_ACCEPTABLE_METHODS;
    d->parser.data                     = &d->method;
    d->parser.on_authentication_method = on_hello_method, hello_parser_init(
            &d->parser);
}

static unsigned
hello_process(const struct hello_st* d);

/** lee todos los bytes del mensaje de tipo `hello' y inicia su proceso */
static unsigned
hello_read(struct selector_key *key) {
    struct hello_st *d = &ATTACHMENT(key)->client.hello;
    unsigned  ret      = HELLO_READ;
        bool  error    = false;
     uint8_t *ptr;
      size_t  count;
     ssize_t  n;

    ptr = buffer_write_ptr(d->rb, &count);
    n = recv(key->fd, ptr, count, 0);
    if(n > 0) {
        buffer_write_adv(d->rb, n);
        const enum hello_state st = hello_consume(d->rb, &d->parser, &error);
        if(hello_is_done(st, 0)) {
            if(SELECTOR_SUCCESS == selector_set_interest_key(key, OP_WRITE)) {
                ret = hello_process(d);
            } else {
                ret = ERROR;
            }
        }
    } else if(n == -1 && io_retry(errno)) {
        // nada que hacer: esperar al próximo OP_READ
    } else {
        ret = ERROR;
    }

    return error ? ERROR : ret;
}

/** procesamiento del mensaje `hello' */
static unsigned
hello_process(const struct hello_st* d) {
    unsigned ret = HELLO_WRITE;

    // Si no hay método aceptable igual se responde `05 FF' (RFC 1928 §3)
    // y recién después de enviarlo hello_write pasa a CLOSING.
    if (-1 == hello_marshall(d->wb, d->method)) {
        ret  = ERROR;
    }
    return ret;
}

/** libera los recursos de HELLO_READ al salir del estado */
static void
hello_read_close(const unsigned state, struct selector_key *key) {
    // nada que liberar: el parser del hello no aloca memoria.
    (void) state;
    (void) key;
}

static unsigned
request_start(struct selector_key *key);

static unsigned
auth_start(struct selector_key *key);

static unsigned
closing_start(struct selector_key *key);

/** escribe la respuesta del `hello' al cliente */
static unsigned
hello_write(struct selector_key *key) {
    struct hello_st *d = &ATTACHMENT(key)->client.hello;
    unsigned  ret      = HELLO_WRITE;
     uint8_t *ptr;
      size_t  count;
     ssize_t  n;

    ptr = buffer_read_ptr(d->wb, &count);
    n = send(key->fd, ptr, count, MSG_NOSIGNAL);
    if(n == -1) {
        if(!io_retry(errno)) {
            ret = ERROR;
        }
    } else {
        buffer_read_adv(d->wb, n);
        if(!buffer_can_read(d->wb)) {
            // auth_start/request_start/closing_start pisan client.hello
            // (union): `d' ya no vale después de llamarlos.
            switch(d->method) {
                case SOCKS_HELLO_USERPASS:
                    ret = auth_start(key);
                    break;
                case SOCKS_HELLO_NOAUTHENTICATION_REQUIRED:
                    ret = request_start(key);
                    break;
                default:
                    ret = closing_start(key);
                    break;
            }
        }
    }

    return ret;
}

////////////////////////////////////////////////////////////////////////////////
// AUTH (RFC 1929)
////////////////////////////////////////////////////////////////////////////////

/**
 * el mensaje está completo y bien formado: decide el STATUS contra la tabla
 * de usuarios, serializa el reply y pasa a OP_WRITE.
 */
static unsigned
auth_process(struct selector_key *key) {
    struct socks5 *s = ATTACHMENT(key);
    struct auth_st *d = &s->client.auth;

    // comparación por octetos con largo (RFC 1929 §2): un 0x00 adentro de
    // UNAME o PASSWD no corta nada y nunca matchea una entrada de la tabla
    if(users_check(d->parser.uname,  d->parser.ulen,
                   d->parser.passwd, d->parser.plen)) {
        d->status = SOCKS5_USERPASS_SUCCESS;
        // si matcheó, uname no tiene 0x00 adentro: es un C string válido
        memcpy(s->username, d->parser.uname, d->parser.ulen);
        s->username[d->parser.ulen] = 0;
    } else {
        d->status = SOCKS5_USERPASS_FAILURE;
        metrics_auth_failed();
    }
    if(-1 == auth_marshall(d->wb, d->status)) {
        return ERROR;
    }
    if(SELECTOR_SUCCESS != selector_set_interest_key(key, OP_WRITE)) {
        return ERROR;
    }
    return AUTH_WRITE;
}

/**
 * consume lo que haya en rb. Si el mensaje terminó lo procesa; si no, pide
 * OP_READ y espera el resto.
 */
static unsigned
auth_parse(struct selector_key *key) {
    struct auth_st *d = &ATTACHMENT(key)->client.auth;
    bool error = false;

    // auth_consume se detiene al terminar el mensaje: lo que el cliente
    // haya mandado detrás (el request) queda en rb para request_start.
    const enum auth_state st = auth_consume(d->rb, &d->parser, &error);
    if(error) {
        return ERROR;
    }
    if(auth_is_done(st, NULL)) {
        return auth_process(key);
    }
    if(SELECTOR_SUCCESS != selector_set_interest_key(key, OP_READ)) {
        return ERROR;
    }
    return AUTH_READ;
}

/**
 * entrada al estado AUTH_READ. No es un on_arrival porque necesita devolver
 * el próximo estado: si el cliente mandó las credenciales junto con el
 * hello ya están en rb y no va a llegar ningún OP_READ para procesarlas.
 */
static unsigned
auth_start(struct selector_key *key) {
    struct socks5  *s = ATTACHMENT(key);
    struct auth_st *d = &s->client.auth;

    d->rb     = &s->read_buffer;
    d->wb     = &s->write_buffer;
    d->status = SOCKS5_USERPASS_FAILURE;
    auth_parser_init(&d->parser);

    return auth_parse(key);
}

/** lee bytes de las credenciales */
static unsigned
auth_read(struct selector_key *key) {
    struct auth_st *d = &ATTACHMENT(key)->client.auth;
    size_t   count;
    uint8_t *ptr = buffer_write_ptr(d->rb, &count);

    const ssize_t n = recv(key->fd, ptr, count, 0);
    if(n > 0) {
        buffer_write_adv(d->rb, n);
        return auth_parse(key);
    }
    if(n == -1 && io_retry(errno)) {
        return AUTH_READ;
    }
    return ERROR;               // EOF antes de completar, o error
}

/** escribe `01 STATUS' al cliente */
static unsigned
auth_write(struct selector_key *key) {
    struct auth_st *d = &ATTACHMENT(key)->client.auth;
    size_t   count;
    uint8_t *ptr = buffer_read_ptr(d->wb, &count);

    const ssize_t n = send(key->fd, ptr, count, MSG_NOSIGNAL);
    if(n == -1) {
        return io_retry(errno) ? AUTH_WRITE : ERROR;
    }
    buffer_read_adv(d->wb, n);
    if(buffer_can_read(d->wb)) {
        return AUTH_WRITE;      // send parcial: falta mandar el resto
    }
    // request_start/closing_start pisan client.auth (union): `d' ya no vale.
    if(SOCKS5_USERPASS_SUCCESS == d->status) {
        return request_start(key);
    }
    return closing_start(key);  // RFC 1929 §2: ante falla el servidor cierra
}

////////////////////////////////////////////////////////////////////////////////
// REQUEST
////////////////////////////////////////////////////////////////////////////////

/**
 * prepara el envío del reply: lo serializa en `wb' y pasa client_fd a
 * OP_WRITE. Se usa tanto desde client_fd (errores del request) como desde
 * origin_fd (resultado del connect), por eso no toma el selector_key del
 * evento.
 *
 * Acá se decide el REP, así que acá se escribe la línea del registro de
 * acceso y se cuenta el request: es el último momento en que el request
 * (con el FQDN tal como lo pidió el cliente) está entero, porque COPY pisa
 * `client.request' (unión). Se registra lo que se va a responder, aunque el
 * send del reply falle después.
 *
 * @param bnd BND.ADDR/BND.PORT del reply, o NULL para 0.0.0.0:0
 */
static unsigned
request_reply(fd_selector sel, struct socks5 *s, const enum socks5_rep rep,
              const struct sockaddr *bnd) {
    struct request_st *d = &s->client.request;

    d->status = rep;
    log_access((const struct sockaddr *) &s->client_addr, s->username,
               &d->request, rep);
    metrics_request_replied(rep);
    if(-1 == request_marshall(d->wb, rep, bnd)) {
        return ERROR;
    }
    if(SELECTOR_SUCCESS != selector_set_interest(sel, s->client_fd, OP_WRITE)) {
        return ERROR;
    }
    return REQUEST_WRITE;
}

/** request_reply para cuando se está en client_fd y no hay BND */
static unsigned
request_reply_error(struct selector_key *key, const enum socks5_rep rep) {
    return request_reply(key->s, ATTACHMENT(key), rep, NULL);
}

/**
 * interés de client_fd durante CONNECTING: leer mientras haya lugar en c2o
 * y el cliente no haya dado EOF.
 */
static fd_interest
connecting_client_interest(struct socks5 *s) {
    return (!s->client_eof && buffer_can_write(&s->read_buffer))
           ? OP_READ : OP_NOOP;
}

/**
 * crea el socket a `origin_addr' y arranca el connect no bloqueante. Si
 * queda en curso registra origin_fd con OP_WRITE.
 *
 * @return 0 si el connect quedó en curso, o el errno con el que falló de
 *         entrada (-1 si falló algo propio, como registrar el fd: REP 01)
 */
static int origin_try_connect(fd_selector sel, struct socks5 *s) {
    int err = -1;

    const int fd = socket(s->origin_addr.ss_family, SOCK_STREAM, IPPROTO_TCP);
    if(fd == -1) {
        // p. ej. EAFNOSUPPORT: destino IPv6 en un host sin IPv6
        return errno;
    }
    if(selector_fd_set_nio(fd) == -1) {
        goto fail;
    }
    // no bloqueante: lo normal es -1/EINPROGRESS y el resultado llega con
    // OP_WRITE. Si conecta en el acto (0) el camino es el mismo: SO_ERROR
    // dará 0.
    if(-1 == connect(fd, (const struct sockaddr *) &s->origin_addr,
                     s->origin_addr_len) && EINPROGRESS != errno) {
        err = errno;
        goto fail;
    }
    if (SELECTOR_SUCCESS != selector_register(sel, fd, &socks5_handler, OP_WRITE, s)) {
        goto fail;
    }
    // desde acá origin_fd es del selector: lo cierra socksv5_done (u
    // origin_close si se pasa a la próxima dirección)
    s->origin_fd = fd;
    s->references++;
    return 0;

fail:
    close(fd); // nunca se registró
    return err;
}

/**
 * pasa `origin_addr' a la próxima dirección del FQDN.
 * @return false si el destino era una IP literal o no quedan direcciones
 */
static bool origin_next(struct socks5 *s) {
    if (s->origin_resolution_current == NULL || s->origin_resolution_current->ai_next == NULL) {
        return false;
    }
    s->origin_resolution_current = s->origin_resolution_current->ai_next;
    memcpy(&s->origin_addr, s->origin_resolution_current->ai_addr,
           s->origin_resolution_current->ai_addrlen);
    s->origin_addr_len = s->origin_resolution_current->ai_addrlen;
    return true;
}

/**
 * conecta al origin probando, mientras falle de entrada, las direcciones
 * que queden del FQDN (consigna: si una no está disponible, intentar con
 * otras). Si alguna queda en curso pasa a CONNECTING; si fallan todas
 * responde el REP del último error.
 *
 * No usa el selector_key del evento: se llama desde client_fd (REQUEST_READ,
 * RESOLV) y desde origin_fd (CONNECTING, tras un connect fallido).
 */
static unsigned origin_connect(fd_selector sel, struct socks5 *s) {
    int err;

    do {
        err = origin_try_connect(sel, s);
        if (0 == err) {
            // mientras se conecta se sigue leyendo al cliente (ver CONNECTING)
            if (SELECTOR_SUCCESS !=
                selector_set_interest(sel, s->client_fd, connecting_client_interest(s))) {
                return ERROR;
            }
            connect_deadline(s); // un plazo por intento
            return CONNECTING;
        }
    } while (origin_next(s));

    // sin plazo hasta que CLOSING fije el suyo: uno vencido de un intento
    // anterior haría que el sweep cierre antes de mandar el reply
    s->deadline = 0;
    return request_reply(sel, s, errno_to_rep(err), NULL);
}

/**
 * lanza la resolución del FQDN en otro thread y pasa a RESOLV. El aviso
 * llega a client_fd (key->fd) con `s' como data.
 */
static unsigned request_resolv(struct selector_key *key) {
    struct socks5     *s = ATTACHMENT(key);
    struct request_st *d = &s->client.request;

    s->resolv_job =
        resolv_start(key->s, key->fd, s, d->request.dest_addr.fqdn, d->request.dest_port);
    if (s->resolv_job == NULL) {
        return request_reply_error(key, SOCKS5_REP_GENERAL_FAILURE);
    }
    connect_deadline(s);
    if (SELECTOR_SUCCESS != selector_set_interest_key(key, connecting_client_interest(s))) {
        return ERROR;
    }
    return RESOLV;
}

/** el request está completo (bien o mal): decide cómo seguir */
static unsigned
request_process(struct selector_key *key, const enum request_state st) {
    struct socks5     *s = ATTACHMENT(key);
    struct request_st *d = &s->client.request;

    if(request_done != st) {
        // CMD != CONNECT -> 07, ATYP desconocido -> 08, resto -> 01
        return request_reply_error(key, request_state_to_rep(st));
    }

    switch(d->request.atyp) {
        case SOCKS5_ATYP_IPV4:
            memcpy(&s->origin_addr, &d->request.dest_addr.ipv4,
                   sizeof(d->request.dest_addr.ipv4));
            s->origin_addr_len = sizeof(d->request.dest_addr.ipv4);
            return origin_connect(key->s, s);
        case SOCKS5_ATYP_IPV6:
            // el parser ya dejó familia, dirección y puerto; flowinfo y
            // scope_id en 0 (request_parser_init limpia el request)
            memcpy(&s->origin_addr, &d->request.dest_addr.ipv6, sizeof(d->request.dest_addr.ipv6));
            s->origin_addr_len = sizeof(d->request.dest_addr.ipv6);
            return origin_connect(key->s, s);
        case SOCKS5_ATYP_DOMAINNAME:
            return request_resolv(key);
        default:
            return request_reply_error(key, SOCKS5_REP_ATYP_NOT_SUPPORTED);
    }
}

/**
 * alimenta el parser con lo que haya en el buffer. Si el request no está
 * completo espera más bytes en REQUEST_READ.
 */
static unsigned
request_parse(struct selector_key *key) {
    struct request_st *d = &ATTACHMENT(key)->client.request;

    // request_consume se detiene al terminar el request: lo que el cliente
    // haya mandado detrás queda en rb, que en COPY es c2o.
    const enum request_state st = request_consume(d->rb, &d->parser, NULL);
    if(request_is_done(st, NULL)) {
        return request_process(key, st);
    }
    if(SELECTOR_SUCCESS != selector_set_interest_key(key, OP_READ)) {
        return ERROR;
    }
    return REQUEST_READ;
}

/**
 * entrada al estado REQUEST_READ. No es un on_arrival porque necesita
 * devolver el próximo estado: si el cliente mandó el request junto con el
 * hello ya está en rb y no va a llegar ningún OP_READ para procesarlo.
 */
static unsigned
request_start(struct selector_key *key) {
    struct socks5     *s = ATTACHMENT(key);
    struct request_st *d = &s->client.request;

    d->rb             = &s->read_buffer;
    d->wb             = &s->write_buffer;
    d->status         = SOCKS5_REP_GENERAL_FAILURE;
    d->parser.request = &d->request;
    request_parser_init(&d->parser);

    return request_parse(key);
}

/** lee bytes del request */
static unsigned
request_read(struct selector_key *key) {
    struct request_st *d = &ATTACHMENT(key)->client.request;
    size_t   count;
    uint8_t *ptr = buffer_write_ptr(d->rb, &count);

    const ssize_t n = recv(key->fd, ptr, count, 0);
    if(n > 0) {
        buffer_write_adv(d->rb, n);
        return request_parse(key);
    }
    if(n == -1 && io_retry(errno)) {
        return REQUEST_READ;
    }
    return ERROR;               // EOF antes de completar el request, o error
}

////////////////////////////////////////////////////////////////////////////////
// CONNECTING
////////////////////////////////////////////////////////////////////////////////

/**
 * origin_fd quedó escribible: el connect terminó, bien o mal.
 *
 * SO_ERROR == 0 no alcanza para dar el connect por exitoso: también vale 0
 * mientras el connect sigue en curso. Si el aviso fue espurio (no debería
 * pasar desde que selector_unregister_fd limpia los slave_*, pero no cuesta
 * nada verificarlo) getpeername da ENOTCONN y se sigue esperando.
 *
 * También la llama socksv5_sweep cuando vence el plazo del intento
 * (s->timed_out): se toma como un connect fallido con ETIMEDOUT.
 */
static unsigned
connecting_write(struct selector_key *key) {
    struct socks5 *s = ATTACHMENT(key);

    int       err = 0;
    socklen_t len = sizeof(err);
    if (s->timed_out) {
        s->timed_out = false;
        err          = ETIMEDOUT;
    } else if (-1 == getsockopt(key->fd, SOL_SOCKET, SO_ERROR, &err, &len)) {
        err = errno;
    }
    if(0 == err) {
        struct sockaddr_storage peer;
        socklen_t               peer_len = sizeof(peer);
        if(-1 == getpeername(key->fd, (struct sockaddr *) &peer, &peer_len)) {
            if(ENOTCONN == errno) {
                return CONNECTING;  // sigue en curso: esperar otro OP_WRITE
            }
            err = errno;
        }
    }
    // el intento terminó: su plazo ya no corre (origin_connect fija uno
    // nuevo si se prueba otra dirección; CLOSING, el suyo)
    s->deadline = 0;
    // origin_fd no tiene nada que hacer hasta COPY. Si el connect falló
    // queda registrado sin intereses y lo cierra socksv5_done.
    if(SELECTOR_SUCCESS != selector_set_interest_key(key, OP_NOOP)) {
        return ERROR;
    }
    if(0 != err) {
        if (origin_next(s)) {
            // quedan direcciones del FQDN: se descarta este intento. El
            // unregister suelta la referencia de este fd (socksv5_close).
            const int fd = s->origin_fd;
            s->origin_fd = -1;
            if (SELECTOR_SUCCESS != selector_unregister_fd(key->s, fd)) {
                return ERROR;
            }
            close(fd);
            // `key' (el fd viejo) ya no vale
            return origin_connect(key->s, s);
        }
        return request_reply(key->s, s, errno_to_rep(err), NULL);
    }

    struct sockaddr_storage  bnd;
    socklen_t                bnd_len = sizeof(bnd);
    const struct sockaddr   *bnd_ptr = (struct sockaddr *) &bnd;
    if(-1 == getsockname(s->origin_fd, (struct sockaddr *) &bnd, &bnd_len)) {
        bnd_ptr = NULL;         // se responde 0.0.0.0:0
    }
    return request_reply(key->s, s, SOCKS5_REP_SUCCEEDED, bnd_ptr);
}

/**
 * client_fd legible mientras se conecta. Lo que llegue va a c2o (se
 * reenvía en COPY). EOF no es error: el cliente puede haber mandado todo y
 * cerrado su lado (half-close); se recuerda para COPY. Un error de recv
 * (p. ej. ECONNRESET) sí: el cliente se fue y no tiene sentido seguir.
 */
static bool early_client_read(struct selector_key *key) {
    struct socks5 *s   = ATTACHMENT(key);
    buffer        *c2o = &s->read_buffer;
    size_t   count;
    uint8_t *ptr = buffer_write_ptr(c2o, &count);

    const ssize_t n = recv(key->fd, ptr, count, 0);
    if(n > 0) {
        buffer_write_adv(c2o, n);
    } else if(n == 0) {
        s->client_eof = true;
    } else if(!io_retry(errno)) {
        return false;
    }
    return SELECTOR_SUCCESS == selector_set_interest_key(key, connecting_client_interest(s));
}

static unsigned connecting_read(struct selector_key *key) {
    return early_client_read(key) ? CONNECTING : ERROR;
}

////////////////////////////////////////////////////////////////////////////////
// RESOLV
////////////////////////////////////////////////////////////////////////////////

/** client_fd legible mientras se resuelve: igual que en CONNECTING */
static unsigned resolv_read(struct selector_key *key) {
    return early_client_read(key) ? RESOLV : ERROR;
}

/**
 * terminó la resolución (aviso del thread a client_fd). Si no resolvió se
 * responde el REP del error; si resolvió se conecta a la primera dirección.
 *
 * También la llama socksv5_sweep cuando vence el plazo (s->timed_out): se
 * abandona el job y se responde REP 04, como un EAI_AGAIN.
 */
static unsigned resolv_block(struct selector_key *key) {
    struct socks5   *s   = ATTACHMENT(key);
    struct addrinfo *res = NULL;
    enum socks5_rep  rep = SOCKS5_REP_GENERAL_FAILURE;

    if (s->timed_out) {
        s->timed_out = false;
        s->deadline  = 0;
        resolv_abandon(s->resolv_job); // lo libera el thread al terminar
        s->resolv_job = NULL;
        return request_reply_error(key, SOCKS5_REP_HOST_UNREACHABLE);
    }
    if (!resolv_take(s->resolv_job, &res, &rep)) {
        return RESOLV; // aviso viejo: el job todavía no terminó
    }
    s->resolv_job = NULL;
    s->deadline   = 0; // origin_connect fija el del primer intento
    if (res == NULL) {
        return request_reply_error(key, rep);
    }
    // la lista es de la conexión: la libera socks5_destroy
    s->origin_resolution         = res;
    s->origin_resolution_current = res;
    memcpy(&s->origin_addr, res->ai_addr, res->ai_addrlen);
    s->origin_addr_len = res->ai_addrlen;
    return origin_connect(key->s, s);
}

////////////////////////////////////////////////////////////////////////////////
// REQUEST_WRITE
////////////////////////////////////////////////////////////////////////////////

static unsigned
copy_start(struct selector_key *key);

/** envía el reply del request al cliente */
static unsigned
request_write(struct selector_key *key) {
    struct request_st *d = &ATTACHMENT(key)->client.request;
    size_t   count;
    uint8_t *ptr = buffer_read_ptr(d->wb, &count);

    const ssize_t n = send(key->fd, ptr, count, MSG_NOSIGNAL);
    if(n == -1) {
        return io_retry(errno) ? REQUEST_WRITE : ERROR;
    }
    buffer_read_adv(d->wb, n);
    if(buffer_can_read(d->wb)) {
        return REQUEST_WRITE;
    }
    if(SOCKS5_REP_SUCCEEDED != d->status) {
        // ya se avisó al cliente: cerrar sin pisar el reply con un RST.
        // closing_start pisa client.request (union): `d' ya no vale.
        return closing_start(key);
    }
    // copy_start pisa client.request (union): `d' ya no vale.
    return copy_start(key);
}

////////////////////////////////////////////////////////////////////////////////
// COPY
////////////////////////////////////////////////////////////////////////////////

/** el struct copy del fd que disparó el evento */
static struct copy *
copy_ptr(struct selector_key *key) {
    struct socks5 *s = ATTACHMENT(key);
    return key->fd == s->client_fd ? &s->client.copy : &s->orig.copy;
}

/** intereses de un fd según el estado de sus buffers (AGENTS.md §5) */
static fd_interest
copy_interest(const struct copy *d) {
    fd_interest ret = OP_NOOP;
    if((d->duplex & OP_READ) && buffer_can_write(d->rb)) {
        ret |= OP_READ;
    }
    if((d->duplex & OP_WRITE) && buffer_can_read(d->wb)) {
        ret |= OP_WRITE;
    }
    return ret;
}

/**
 * half-close: si el que llena `d->wb' ya dio EOF y no queda nada por
 * escribirle a `d->fd', se le hace shutdown(SHUT_WR) para que también vea
 * EOF. Es la única forma de cerrar una dirección.
 */
static void
copy_shutdown_if_drained(struct copy *d) {
    if((d->duplex & OP_WRITE) && !(d->other->duplex & OP_READ)
       && !buffer_can_read(d->wb)) {
        // si falla (p. ej. el peer ya cerró) igual damos la dirección por
        // cerrada: no hay nada más para mandarle.
        shutdown(*d->fd, SHUT_WR);
        d->duplex &= ~OP_WRITE;
    }
}

/**
 * true si un lado murió (copy_fail) y al otro ya se le entregó todo: solo
 * queda esperar su EOF descartando lo que mande. En el cierre normal esto
 * no pasa: un lado queda en OP_NOOP recién cuando el otro ya dio EOF.
 */
static bool
copy_only_lingering(const struct copy *d) {
    return (OP_NOOP == d->duplex && OP_READ == d->other->duplex)
        || (OP_NOOP == d->other->duplex && OP_READ == d->duplex);
}

/** recalcula los intereses de ambos fds y decide si seguir copiando */
static unsigned
copy_next(struct selector_key *key, struct copy *d) {
    struct socks5 *s = ATTACHMENT(key);

    if(OP_NOOP == d->duplex && OP_NOOP == d->other->duplex) {
        return DONE;            // ambas direcciones cerradas
    }
    if(!s->lingering && copy_only_lingering(d)) {
        // el plazo corre recién ahora: mientras quedaban datos por entregar
        // al lado sano no se lo apura (rige el de inactividad)
        s->lingering = true;
        linger_deadline(s);
    }
    if(SELECTOR_SUCCESS != selector_set_interest(key->s, *d->fd,
                                                 copy_interest(d))
       || SELECTOR_SUCCESS != selector_set_interest(key->s, *d->other->fd,
                                                    copy_interest(d->other))) {
        return ERROR;
    }
    return COPY;
}

/**
 * entrada al estado COPY. No es un on_arrival porque setear los intereses
 * puede fallar y on_arrival no puede devolver ERROR. Los datos que el
 * cliente mandó detrás del request ya están en c2o: el interés OP_WRITE
 * de origin_fd sale de ahí solo.
 */
static unsigned
copy_start(struct selector_key *key) {
    struct socks5 *s = ATTACHMENT(key);
    struct copy   *c = &s->client.copy;
    struct copy   *o = &s->orig.copy;

    // c2o = read_buffer, o2c = write_buffer
    *c = (struct copy) {
        .fd     = &s->client_fd,
        .rb     = &s->read_buffer,
        .wb     = &s->write_buffer,
        .duplex = OP_READ | OP_WRITE,
        .other  = o,
    };
    *o = (struct copy) {
        .fd     = &s->origin_fd,
        .rb     = &s->write_buffer,
        .wb     = &s->read_buffer,
        .duplex = OP_READ | OP_WRITE,
        .other  = c,
    };
    if(s->client_eof) {
        // el cliente cerró su lado mientras se conectaba: no se le lee más
        // y al origin se le hace shutdown apenas reciba lo que quedó en c2o
        c->duplex &= ~OP_READ;
        copy_shutdown_if_drained(o);
    }
    idle_deadline(s);
    return copy_next(key, c);
}

/**
 * error de IO en `d->fd' (ECONNRESET, EPIPE, ...): ese lado está muerto, no
 * se le lee ni se le escribe más, y lo que estaba pendiente para él se
 * descarta. Lo que ya se leyó de él y sigue en el buffer hacia el otro lado
 * se entrega igual (p. ej. el final de una respuesta HTTP si el origin
 * cerró mientras el cliente seguía mandando): se trata como un EOF de `d'.
 *
 * Al otro lado se le sigue leyendo, pero descartando (ver copy_read): si se
 * dejara de leerle, al cerrar quedarían datos suyos sin leer y Linux
 * cerraría con RST, que puede hacerle perder lo último que se le entregó.
 * copy_next le pone plazo a esa espera (linger_timeout de la config) cuando
 * ya no queda nada por entregarle.
 */
static unsigned
copy_fail(struct selector_key *key, struct copy *d) {
    d->duplex = OP_NOOP;
    buffer_reset(d->wb);
    copy_shutdown_if_drained(d->other);
    return copy_next(key, d);
}

/** lee de key->fd hacia su buffer */
static unsigned
copy_read(struct selector_key *key) {
    struct copy *d = copy_ptr(key);
    size_t   count;
    uint8_t *ptr = buffer_write_ptr(d->rb, &count);

    const ssize_t n = recv(key->fd, ptr, count, 0);
    if(n > 0) {
        // si el destino murió (copy_fail) se descarta: no se avanza el buffer
        if(d->other->duplex & OP_WRITE) {
            buffer_write_adv(d->rb, n);
        }
        if(!ATTACHMENT(key)->lingering) {
            idle_deadline(ATTACHMENT(key)); // hubo actividad
        }
    } else if(n == 0) {
        // EOF: no se lee más de acá. Al otro lado se le hace shutdown
        // cuando termine de recibir lo que quedó en el buffer.
        d->duplex &= ~OP_READ;
        copy_shutdown_if_drained(d->other);
    } else if(!io_retry(errno)) {
        return copy_fail(key, d);
    }
    return copy_next(key, d);
}

/** escribe en key->fd lo que haya en su buffer */
static unsigned
copy_write(struct selector_key *key) {
    struct copy *d = copy_ptr(key);
    size_t   count;
    uint8_t *ptr = buffer_read_ptr(d->wb, &count);

    const ssize_t n = send(key->fd, ptr, count, MSG_NOSIGNAL);
    if(n >= 0) {
        buffer_read_adv(d->wb, n);
        if(n > 0 && !ATTACHMENT(key)->lingering) {
            idle_deadline(ATTACHMENT(key)); // hubo actividad
        }
        // se cuentan los bytes que el peer aceptó, no los que se leyeron:
        // lo que queda en el buffer al cerrar no viajó
        if(key->fd == ATTACHMENT(key)->client_fd) {
            metrics_bytes_origin_to_client((size_t) n);
        } else {
            metrics_bytes_client_to_origin((size_t) n);
        }
        copy_shutdown_if_drained(d);
    } else if(!io_retry(errno)) {
        return copy_fail(key, d);
    }
    return copy_next(key, d);
}

////////////////////////////////////////////////////////////////////////////////
// CLOSING
////////////////////////////////////////////////////////////////////////////////

/**
 * entrada a CLOSING, después de enviar una respuesta de error.
 *
 * Si se hiciera close() con datos del cliente sin leer en el socket, Linux
 * mandaría RST en vez de FIN, y hay stacks que ante un RST descartan lo que
 * tenían sin leer: el cliente vería "connection reset" en vez del reply.
 * Por eso se hace shutdown(SHUT_WR) (el FIN sale justo detrás del reply) y
 * se espera el EOF del cliente leyendo solo cuando el selector avisa. Si no
 * llega en linger_timeout (config), socksv5_sweep cierra igual.
 */
static unsigned
closing_start(struct selector_key *key) {
    struct socks5 *s = ATTACHMENT(key);

    if(-1 == shutdown(s->client_fd, SHUT_WR)) {
        return ERROR;           // el cliente ya no está: nada que cuidar
    }
    if(SELECTOR_SUCCESS != selector_set_interest(key->s, s->client_fd,
                                                 OP_READ)) {
        return ERROR;
    }
    linger_deadline(s);
    return CLOSING;
}

/** descarta lo que mande el cliente hasta su EOF (o hasta el plazo) */
static unsigned
closing_read(struct selector_key *key) {
    struct socks5 *s     = ATTACHMENT(key);
    buffer        *trash = &s->read_buffer;   // ya no se usa: descarte
    size_t   count;

    buffer_reset(trash);
    uint8_t *ptr = buffer_write_ptr(trash, &count);
    const ssize_t n = recv(key->fd, ptr, count, 0);
    if(n == 0) {
        return DONE;            // el cliente cerró: close() sin RST
    }
    if(n < 0) {
        return io_retry(errno) ? CLOSING : ERROR;
    }
    return CLOSING;
}

/** definición de handlers para cada estado */
static const struct state_definition client_statbl[] = {
    {
        .state         = HELLO_READ,
        .on_arrival    = hello_read_init,
        .on_departure  = hello_read_close,
        .on_read_ready = hello_read,
    },
    {
        .state          = HELLO_WRITE,
        .on_write_ready = hello_write,
    },
    {
        // sin on_arrival: se entra por auth_start (ver ahí por qué)
        .state         = AUTH_READ,
        .on_read_ready = auth_read,
    },
    {
        .state          = AUTH_WRITE,
        .on_write_ready = auth_write,
    },
    {
        // sin on_arrival: se entra por request_start (ver ahí por qué)
        .state         = REQUEST_READ,
        .on_read_ready = request_read,
    },
    {
        .state          = RESOLV,
        .on_read_ready  = resolv_read,
        .on_block_ready = resolv_block,
    },
    {
        .state          = CONNECTING,
        .on_read_ready  = connecting_read,
        .on_write_ready = connecting_write,
    },
    {
        .state          = REQUEST_WRITE,
        .on_write_ready = request_write,
    },
    {
        // sin on_arrival: se entra por copy_start (ver ahí por qué)
        .state          = COPY,
        .on_read_ready  = copy_read,
        .on_write_ready = copy_write,
    },
    {
        // sin on_arrival: se entra por closing_start (ver ahí por qué)
        .state         = CLOSING,
        .on_read_ready = closing_read,
    },
    {
        .state = DONE,
    },
    {
        .state = ERROR,
    }};

/**
 * Crea un nuevo `struct socks5' para `client_fd', tomándolo del pool si
 * hay alguno disponible. Retorna NULL si no hay memoria.
 */
static struct socks5 *
socks5_new(int client_fd) {
    const size_t   size = config_get(CONFIG_BUFFER_SIZE);
    struct socks5 *ret  = NULL;

    if(pool != NULL) {
        ret       = pool;
        pool      = pool->next;
        ret->next = 0;
        pool_size--;
        if(ret->buffer_size != size) {
            socks5_destroy_(ret);
            ret = NULL;
        }
    }
    if(ret == NULL) {
        ret = malloc(sizeof(*ret) + 2 * size);
    }
    if(ret == NULL) {
        goto finally;
    }
    memset(ret, 0x00, sizeof(*ret));
    ret->buffer_size = size;

    ret->origin_fd       = -1;
    ret->client_fd       = client_fd;
    ret->client_addr_len = sizeof(ret->client_addr);

    ret->stm    .initial   = HELLO_READ;
    ret->stm    .max_state = ERROR;
    ret->stm    .states    = client_statbl;
    stm_init(&ret->stm);

    buffer_init(&ret->read_buffer,  size, ret->raw_buff);
    buffer_init(&ret->write_buffer, size, ret->raw_buff + size);

    ret->references = 1;
    idle_deadline(ret); // plazo para HELLO, AUTH y REQUEST
    active_add(ret);
    metrics_connection_opened();
finally:
    return ret;
}

///////////////////////////////////////////////////////////////////////////////
// Handlers top level de la conexión pasiva.
// son los que emiten los eventos a la maquina de estados.
static void
socksv5_done(struct selector_key* key);

static void
socksv5_read(struct selector_key *key) {
    struct state_machine *stm   = &ATTACHMENT(key)->stm;
    const enum socks_v5state st = stm_handler_read(stm, key);

    if(ERROR == st || DONE == st) {
        socksv5_done(key);
    }
}

static void
socksv5_write(struct selector_key *key) {
    struct state_machine *stm   = &ATTACHMENT(key)->stm;
    const enum socks_v5state st = stm_handler_write(stm, key);

    if(ERROR == st || DONE == st) {
        socksv5_done(key);
    }
}

static void
socksv5_block(struct selector_key *key) {
    struct socks5        *s   = ATTACHMENT(key);
    struct state_machine *stm = &s->stm;

    // el selector garantiza fd y data, pero no que el aviso sea del job
    // actual: si la conexión se liberó y su struct volvió del pool para el
    // mismo fd, puede llegar el aviso de un job abandonado. Solo RESOLV
    // espera avisos (stm_handler_block aborta en un estado sin
    // on_block_ready) y resolv_take descarta los de un job no terminado.
    if (RESOLV != stm_state(stm) || NULL == s->resolv_job) {
        return;
    }
    const enum socks_v5state st = stm_handler_block(stm, key);

    if(ERROR == st || DONE == st) {
        socksv5_done(key);
    }
}

static void
socksv5_close(struct selector_key *key) {
    socks5_destroy(ATTACHMENT(key));
    // el fd se cierra apenas vuelve esto: si un accept se había pausado
    // por falta de fds, ya puede aceptar
    passive_resume(key->s);
}

static void
socksv5_done(struct selector_key* key) {
    const int fds[] = {
        ATTACHMENT(key)->client_fd,
        ATTACHMENT(key)->origin_fd,
    };
    for(unsigned i = 0; i < N(fds); i++) {
        if(fds[i] != -1) {
            if(SELECTOR_SUCCESS != selector_unregister_fd(key->s, fds[i])) {
                abort();
            }
            close(fds[i]);
        }
    }
}

void
socksv5_sweep(fd_selector selector) {
    // los plazos tienen resolución de segundos: con revisar una vez por
    // segundo alcanza, aunque el selector vuelva muchas veces por segundo
    static time_t last = 0;
    const time_t  now  = now_seconds();
    if(now == last) {
        return;
    }
    last = now;

    struct socks5 *s, *next;
    for(s = active; s != NULL; s = next) {
        // socksv5_done saca a `s' de la lista (y puede devolverlo al pool)
        next = s->active_next;
        if(0 != s->deadline && now >= s->deadline) {
            s->deadline             = 0;
            struct selector_key key = {
                .s    = selector,
                .fd   = s->client_fd,
                .data = s,
            };
            // RESOLV y CONNECTING atienden su plazo con la máquina de
            // estados: se les entrega su evento con timed_out marcado y
            // deciden (próxima dirección, REP 04/06). Los handlers top level
            // llaman a socksv5_done si el estado termina en DONE/ERROR.
            switch (stm_state(&s->stm)) {
                case RESOLV:
                    s->timed_out = true;
                    socksv5_block(&key);
                    break;
                case CONNECTING:
                    s->timed_out = true;
                    key.fd       = s->origin_fd;
                    socksv5_write(&key);
                    break;
                default:
                    // inactividad (HELLO, AUTH, REQUEST o COPY), CLOSING o
                    // la espera tras copy_fail: se cierra
                    socksv5_done(&key);
                    break;
            }
        }
    }
}
