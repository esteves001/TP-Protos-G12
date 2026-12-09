/**
 * selector.c - un muliplexor de entrada salida
 */
#include <stdio.h>  // perror
#include <stdlib.h> // malloc
#include <string.h> // memset
#include <assert.h> // :)
#include <errno.h>  // :)
#include <pthread.h>

#include <stdint.h> // SIZE_MAX
#include <unistd.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/resource.h> // getrlimit
#include <poll.h>
#include <limits.h>       // INT_MAX
#include "selector.h"

#define N(x) (sizeof(x)/sizeof((x)[0]))

#define ERROR_DEFAULT_MSG "something failed"

/** retorna una descripción humana del fallo */
const char *
selector_error(const selector_status status) {
    const char *msg;
    switch(status) {
        case SELECTOR_SUCCESS:
            msg = "Success";
            break;
        case SELECTOR_ENOMEM:
            msg = "Not enough memory";
            break;
        case SELECTOR_MAXFD:
            msg = "Can't handle any more file descriptors";
            break;
        case SELECTOR_IARGS:
            msg = "Illegal argument";
            break;
        case SELECTOR_IO:
            msg = "I/O error";
            break;
        default:
            msg = ERROR_DEFAULT_MSG;
    }
    return msg;
}


// configuración de la librería (timeout de la espera)
struct selector_init conf;

selector_status
selector_init(const struct selector_init  *c) {
    // El esqueleto instalaba acá un handler para la señal con la que los
    // threads avisaban al selector (técnica de "The new pselect() system
    // call", LWN 2006) y la dejaba bloqueada fuera del pselect. El aviso
    // ahora es por self-pipe (uno por selector, ver selector_new), así que
    // no queda nada global que preparar.
    memcpy(&conf, c, sizeof(conf));
    return SELECTOR_SUCCESS;
}

selector_status
selector_close(void) {
    // Nada para liberar.
    return SELECTOR_SUCCESS;
}

// estructuras internas
struct item {
   int                 fd;
   fd_interest         interest;
   const fd_handler   *handler;
   void *              data;
   /**
    * posición de este fd en `pfds' en la vuelta actual del poll; -1 si no
    * entró (sin interés, o se registró después de armar el arreglo)
    */
   int                 pidx;
};

/* tarea bloqueante */
struct blocking_job {
    /** selector dueño de la resolucion */
    fd_selector  s;
    /** file descriptor dueño de la resolucion */
    int fd;

    /** datos del trabajo provisto por el usuario */
    void *data;

    /** el siguiente en la lista */
    struct blocking_job *next;
};

/** máximo si getrlimit falla (no debería): el viejo techo de select */
#define FD_FALLBACK_MAX 1024

/** marca para usar en item->fd para saber que no está en uso */
static const int FD_UNUSED = -1;

/** verifica si el item está usado */
#define ITEM_USED(i) ( ( FD_UNUSED != (i)->fd) )

struct fdselector {
    // almacenamos en una jump table donde la entrada es el file descriptor.
    // Asumimos que el espacio de file descriptors no va a ser esparso; pero
    // esto podría mejorarse utilizando otra estructura de datos
    struct item    *fds;
    size_t          fd_size;  // cantidad de elementos posibles de fds

    /** fd maximo para usar en poll() */
    int max_fd;  // max(.fds[].fd)

    /**
     * lo que se le pasa a poll(2), armado antes de cada llamada
     * (pollfd_build): pfds[0] es el self-pipe (wake[0]) y después van, en
     * orden de fd, los fds con interés; `npfds' entradas en uso, capacidad
     * fd_size + 1. Reemplaza a los fd_set de select: `events' hace de
     * master_r/master_w (POLLIN/POLLOUT según el interés) y `revents' de
     * slave_r/slave_w.
     *
     * Compacto y no indexado por fd: poll(2) rechaza con EINVAL un nfds
     * mayor que RLIMIT_NOFILE, y un arreglo indexado por fd más la entrada
     * del self-pipe llegaba a RLIMIT_NOFILE + 1 cuando el último fd posible
     * estaba en uso. Así hay a lo sumo una entrada por fd abierto. Un fd
     * sin interés no entra: con events = 0, POLLHUP/POLLERR lo despertarían
     * igual en cada vuelta.
     */
    struct pollfd  *pfds;
    nfds_t          npfds;

    /** timeout para usar en poll(), en milisegundos */
    int timeout_ms;

    /**
     * self-pipe para los avisos de trabajos bloqueantes: el thread que
     * termina escribe un byte en wake[1] y el poll del selector, que tiene
     * wake[0] registrado para lectura, vuelve. Reemplaza al pthread_kill de
     * una señal (ver selector_notify_block). Los dos extremos son no
     * bloqueantes.
     */
    int                     wake[2];
    /** protege el acceso a resolutions jobs */
    pthread_mutex_t         resolution_mutex;
    /**
     * lista de trabajos blockeantes que finalizaron y que pueden ser
     * notificados.
     */
    struct blocking_job    *resolution_jobs;
};

/**
 * cantidad máxima de file descriptors que el proceso puede tener abiertos
 * (RLIMIT_NOFILE, límite blando): ningún fd puede valer eso o más. Con
 * select(2) el techo era FD_SETSIZE (1024), y un fd >= 1024 en un fd_set
 * escribía fuera de él. poll(2) no tiene ese techo; el límite se lee cada
 * vez porque el proceso puede cambiarlo (setrlimit) mientras corre.
 */
static size_t
items_max_size(void) {
    struct rlimit rl;
    if(-1 == getrlimit(RLIMIT_NOFILE, &rl)) {
        return FD_FALLBACK_MAX;
    }
    // un fd es un int: RLIM_INFINITY (o un límite enorme) se recorta.
    if(rl.rlim_cur == RLIM_INFINITY || rl.rlim_cur > (rlim_t) INT_MAX) {
        return (size_t) INT_MAX;
    }
    return (size_t) rl.rlim_cur;
}

#define ITEMS_MAX_SIZE      items_max_size()

/**
 * determina el tamaño a crecer, generando algo de slack para no tener
 * que realocar constantemente.
 */
static
size_t next_capacity(const size_t n) {
    unsigned bits = 0;
    size_t tmp = n;
    while(tmp != 0) {
        tmp >>= 1;
        bits++;
    }
    tmp = 1UL << bits;

    assert(tmp >= n);
    const size_t max = ITEMS_MAX_SIZE;
    if(tmp > max) {
        tmp = max;
    }

    return tmp + 1;
}

static inline void
item_init(struct item *item) {
    item->fd   = FD_UNUSED;
    item->pidx = -1;
}

/**
 * inicializa los nuevos items. `last' es el indice anterior.
 * asume que ya está blanqueada la memoria.
 */
static void
items_init(fd_selector s, const size_t last) {
    assert(last <= s->fd_size);
    for(size_t i = last; i < s->fd_size; i++) {
        item_init(s->fds + i);
    }
}

/**
 * calcula el fd maximo para ser utilizado en select()
 */
static int
items_max_fd(fd_selector s) {
    int max = 0;
    for(int i = 0; i <= s->max_fd; i++) {
        struct item *item = s->fds + i;
        if(ITEM_USED(item)) {
            if(item->fd > max) {
                max = item->fd;
            }
        }
    }
    return max;
}

/**
 * arma `pfds' para el próximo poll: el self-pipe y cada fd con interés (lo
 * que con select eran los FD_SET sobre master_r/master_w y la copia a
 * slave_*). Deja en cada item su posición (`pidx').
 */
static void
pollfd_build(fd_selector s) {
    nfds_t n = 0;
    s->pfds[n].fd      = s->wake[0];
    s->pfds[n].events  = POLLIN;
    s->pfds[n].revents = 0;
    n++;
    for(int i = 0; i <= s->max_fd; i++) {
        struct item *item = s->fds + i;
        if(!ITEM_USED(item)) {
            continue;
        }
        short events = 0;
        if(item->interest & OP_READ) {
            events |= POLLIN;
        }
        if(item->interest & OP_WRITE) {
            events |= POLLOUT;
        }
        if(events == 0) {
            item->pidx = -1;
            continue;
        }
        item->pidx         = (int) n;
        s->pfds[n].fd      = i;
        s->pfds[n].events  = events;
        s->pfds[n].revents = 0;
        n++;
    }
    s->npfds = n;
}

/**
 * garantizar cierta cantidad de elemenos en `fds'.
 * Se asegura de que `n' sea un número que la plataforma donde corremos lo
 * soporta
 */
static selector_status
ensure_capacity(fd_selector s, const size_t n) {
    selector_status ret = SELECTOR_SUCCESS;

    const size_t element_size = sizeof(*s->fds);
    if(n < s->fd_size) {
        // nada para hacer, entra...
        ret = SELECTOR_SUCCESS;
    } else if(n > ITEMS_MAX_SIZE) {
        // me estás pidiendo más de lo que se puede.
        ret = SELECTOR_MAXFD;
    } else if(NULL == s->fds) {
        // primera vez.. alocamos
        const size_t new_size = next_capacity(n);

        s->fds  = calloc(new_size, element_size);
        s->pfds = calloc(new_size + 1, sizeof(*s->pfds)); // + self-pipe
        if(NULL == s->fds || NULL == s->pfds) {
            free(s->fds);
            free(s->pfds);
            s->fds  = NULL;
            s->pfds = NULL;
            ret = SELECTOR_ENOMEM;
        } else {
            s->fd_size = new_size;
            items_init(s, 0);
        }
    } else {
        // hay que agrandar...
        const size_t new_size = next_capacity(n);
        if (new_size > SIZE_MAX/element_size) { // ver MEM07-C
            ret = SELECTOR_ENOMEM;
        } else {
            // los dos arreglos crecen juntos; si el segundo realloc falla,
            // el primero ya creció pero fd_size sigue siendo el viejo, así
            // que queda consistente (solo sobra memoria).
            struct item *tmp = realloc(s->fds, new_size * element_size);
            if(NULL == tmp) {
                ret = SELECTOR_ENOMEM;
            } else {
                s->fds = tmp;
                struct pollfd *ptmp = realloc(s->pfds,
                                         (new_size + 1) * sizeof(*s->pfds));
                if(NULL == ptmp) {
                    ret = SELECTOR_ENOMEM;
                } else {
                    s->pfds    = ptmp;
                    const size_t old_size = s->fd_size;
                    s->fd_size = new_size;

                    items_init(s, old_size);
                }
            }
        }
    }

    return ret;
}

/**
 * vacía el self-pipe. Varios avisos seguidos pueden dejar varios bytes: se
 * lee hasta EAGAIN. Los avisos encolados se atienden después, en
 * handle_block_notifications.
 */
static void
wake_drain(fd_selector s) {
    char buf[64];
    ssize_t n;
    do {
        n = read(s->wake[0], buf, sizeof(buf));
    } while(n > 0 || (n == -1 && errno == EINTR));
}

static void
wake_close(fd_selector s) {
    for(unsigned i = 0; i < N(s->wake); i++) {
        if(s->wake[i] >= 0) {
            close(s->wake[i]);
            s->wake[i] = -1;
        }
    }
}

/** crea el self-pipe (pollfd_build lo pone primero en pfds) */
static int
wake_open(fd_selector s) {
    if(-1 == pipe(s->wake)) {
        s->wake[0] = s->wake[1] = -1;
        return -1;
    }
    if(-1 == selector_fd_set_nio(s->wake[0])
       || -1 == selector_fd_set_nio(s->wake[1])) {
        return -1; // selector_destroy cierra los dos
    }
    return 0;
}

/**
 * select_timeout en milisegundos para poll(2), redondeado para arriba (un
 * timeout de 1 ns no debe volverse 0, que no espera nada). Negativo (o
 * desbordado) => -1, sin timeout.
 */
static int
timespec_to_ms(const struct timespec *t) {
    if(t->tv_sec < 0 || t->tv_nsec < 0) {
        return -1;
    }
    if(t->tv_sec > (INT_MAX - 1000) / 1000) {
        return INT_MAX;
    }
    return (int) (t->tv_sec * 1000 + (t->tv_nsec + 999999) / 1000000);
}

fd_selector
selector_new(const size_t initial_elements) {
    size_t size = sizeof(struct fdselector);
    fd_selector ret = malloc(size);
    if(ret != NULL) {
        memset(ret, 0x00, size);
        ret->timeout_ms = timespec_to_ms(&conf.select_timeout);
        assert(ret->max_fd == 0);
        ret->resolution_jobs  = 0;
        ret->wake[0] = ret->wake[1] = -1;
        pthread_mutex_init(&ret->resolution_mutex, 0);
        // `initial_elements' es una sugerencia: con select nunca superaba
        // el techo (FD_SETSIZE, igual al 1024 que pide main.c), pero ahora
        // el techo es RLIMIT_NOFILE y puede ser menor (bajo valgrind con
        // `ulimit -n 1024' el programa ve 1012). Se recorta en vez de
        // fallar; el arreglo crece después si hace falta.
        size_t initial = initial_elements;
        const size_t max = ITEMS_MAX_SIZE;
        if(initial >= max) {
            initial = max - 1;
        }
        if(0 != ensure_capacity(ret, initial) || 0 != wake_open(ret)) {
            selector_destroy(ret);
            ret = NULL;
        }
    }
    return ret;
}

void
selector_destroy(fd_selector s) {
    // lean ya que se llama desde los casos fallidos de _new.
    if(s != NULL) {
        if(s->fds != NULL) {
            for(size_t i = 0; i < s->fd_size ; i++) {
                if(ITEM_USED(s->fds + i)) {
                    selector_unregister_fd(s, i);
                }
            }
            pthread_mutex_destroy(&s->resolution_mutex);
            struct blocking_job* j = s->resolution_jobs;
            while (j != NULL) {
                struct blocking_job* aux = j;
                j = j->next;
                free(aux);
            }
            free(s->fds);
            free(s->pfds);
            s->fds     = NULL;
            s->pfds    = NULL;
            s->fd_size = 0;
        }
        wake_close(s);
        free(s);
    }
}

/*
 * Con select, además, fd >= FD_SETSIZE era inválido. Ahora el techo lo pone
 * ensure_capacity (RLIMIT_NOFILE) al registrar, y las demás funciones
 * comparan contra la capacidad actual (`FD_OUT_OF_RANGE').
 */
#define INVALID_FD(fd)  ((fd) < 0)

/** fd que nunca se registró: está más allá de la capacidad actual */
#define FD_OUT_OF_RANGE(s, fd) ((size_t)(fd) >= (s)->fd_size)

selector_status
selector_register(fd_selector        s,
                     const int          fd,
                     const fd_handler  *handler,
                     const fd_interest  interest,
                     void *data) {
    selector_status ret = SELECTOR_SUCCESS;
    // 0. validación de argumentos
    if(s == NULL || INVALID_FD(fd) || handler == NULL) {
        ret = SELECTOR_IARGS;
        goto finally;
    }
    // 1. tenemos espacio? (`>=': con `>' un fd igual a fd_size pasaba de
    //    largo y se escribía un item fuera del arreglo; con select no se
    //    llegaba porque INVALID_FD cortaba antes, en FD_SETSIZE)
    size_t ufd = (size_t)fd;
    if(ufd >= ITEMS_MAX_SIZE) {
        // un fd así no puede existir con el RLIMIT_NOFILE actual
        ret = SELECTOR_MAXFD;
        goto finally;
    }
    if(ufd >= s->fd_size) {
        ret = ensure_capacity(s, ufd);
        if(SELECTOR_SUCCESS != ret) {
            goto finally;
        }
    }

    // 2. registración
    struct item * item = s->fds + ufd;
    if(ITEM_USED(item)) {
        ret = SELECTOR_FDINUSE;
        goto finally;
    } else {
        item->fd       = fd;
        item->handler  = handler;
        item->interest = interest;
        item->data     = data;
        item->pidx     = -1; // entra a poll recién en la próxima vuelta

        // actualizo colaterales
        if(fd > s->max_fd) {
            s->max_fd = fd;
        }
    }

finally:
    return ret;
}

selector_status
selector_unregister_fd(fd_selector       s,
                       const int         fd) {
    selector_status ret = SELECTOR_SUCCESS;

    if(NULL == s || INVALID_FD(fd) || FD_OUT_OF_RANGE(s, fd)) {
        ret = SELECTOR_IARGS;
        goto finally;
    }

    struct item *item = s->fds + fd;
    if(!ITEM_USED(item)) {
        ret = SELECTOR_IARGS;
        goto finally;
    }

    if(item->handler->handle_close != NULL) {
        struct selector_key key = {
            .s    = s,
            .fd   = item->fd,
            .data = item->data,
        };
        item->handler->handle_close(&key);
    }

    // Si esto ocurre durante handle_iteration, `revents' todavía tiene el
    // resultado del poll para este número de fd (con select eran los
    // slave_*, y aquí se hacía FD_CLR). Si el fd se reusa (socket/accept)
    // en la misma iteración, el nuevo dueño recibiría un aviso de
    // lectura/escritura que no es suyo. Ver AGENTS.md §7.
    if(item->pidx >= 0 && (nfds_t) item->pidx < s->npfds) {
        s->pfds[item->pidx].revents = 0;
    }
    memset(item, 0x00, sizeof(*item));
    item_init(item);
    s->max_fd = items_max_fd(s);

finally:
    return ret;
}

selector_status
selector_set_interest(fd_selector s, int fd, fd_interest i) {
    selector_status ret = SELECTOR_SUCCESS;

    if(NULL == s || INVALID_FD(fd) || FD_OUT_OF_RANGE(s, fd)) {
        ret = SELECTOR_IARGS;
        goto finally;
    }
    struct item *item = s->fds + fd;
    if(!ITEM_USED(item)) {
        ret = SELECTOR_IARGS;
        goto finally;
    }
    // el cambio vale desde el próximo poll (pollfd_build). Si esto pasa
    // durante handle_iteration, el aviso que ya trajo poll se filtra por el
    // interés actual del item al despachar, como con select.
    item->interest = i;
finally:
    return ret;
}

selector_status
selector_set_interest_key(struct selector_key *key, fd_interest i) {
    selector_status ret;

    if(NULL == key || NULL == key->s || INVALID_FD(key->fd)) {
        ret = SELECTOR_IARGS;
    } else {
        ret = selector_set_interest(key->s, key->fd, i);
    }

    return ret;
}

/*
 * Qué cuenta como "listo" para cada interés. Con select un socket con error
 * o cerrado por el otro lado figuraba como legible y escribible; poll lo
 * dice aparte (POLLERR, POLLHUP), así que se suman a los dos para que el
 * handler se entere (recv/send/getsockopt le dan el error).
 */
#define POLL_READY_READ  (POLLIN  | POLLERR | POLLHUP)
#define POLL_READY_WRITE (POLLOUT | POLLERR | POLLHUP)

/**
 * se encarga de manejar los resultados del poll.
 * se encuentra separado para facilitar el testing
 */
static void
handle_iteration(fd_selector s) {
    struct selector_key key = {
        .s = s,
    };

    // pfds[0] es el self-pipe; los demás, fds registrados en orden de fd
    for (nfds_t k = 1; k < s->npfds; k++) {
        const int    i    = s->pfds[k].fd;
        struct item *item = s->fds + i;
        if(ITEM_USED(item)) {
            key.fd   = item->fd;
            key.data = item->data;
            if(s->pfds[k].revents & POLL_READY_READ) {
                if(OP_READ & item->interest) {
                    if(0 == item->handler->handle_read) {
                        assert(("OP_READ arrived but no handler. bug!" == 0));
                    } else {
                        item->handler->handle_read(&key);
                    }
                }
            }
            // `revents' se relee: el handle_read de arriba pudo desregistrar
            // este fd (y entonces quedó en 0)
            if(s->pfds[k].revents & POLL_READY_WRITE) {
                if(OP_WRITE & item->interest) {
                    if(0 == item->handler->handle_write) {
                        assert(("OP_WRITE arrived but no handler. bug!" == 0));
                    } else {
                        item->handler->handle_write(&key);
                    }
                }
            }
        }
    }
}

static void
handle_block_notifications(fd_selector s) {
    struct selector_key key = {
        .s = s,
    };
    // se saca la lista entera con el mutex tomado y se despacha sin él. El
    // esqueleto llamaba a handle_block con resolution_mutex tomado, y un
    // handler que a su vez espera a un thread que llama a
    // selector_notify_block (que lo toma) se traba. En el proxy pasaba sin
    // esperar a nadie: el thread de resolución avisa con el mutex de
    // resolv.c tomado, y el handler (resolv_take) toma ese mismo mutex:
    // dos locks en orden cruzado, el proceso entero quedaba trabado con
    // varios FQDN a la vez (regresión en selector_test y etapa2.sh). Los
    // avisos que lleguen mientras se despacha se encolan en una lista nueva
    // y dejan su byte en el self-pipe: se atienden en la próxima vuelta.
    pthread_mutex_lock(&s->resolution_mutex);
    struct blocking_job* j = s->resolution_jobs;
    s->resolution_jobs = 0;
    pthread_mutex_unlock(&s->resolution_mutex);
    while (j != NULL) {

        // el fd pudo cerrarse y reusarse mientras corría el trabajo: solo se
        // avisa si sigue registrado con el mismo data que pidió el trabajo.
        struct item* item = (j->fd < 0 || FD_OUT_OF_RANGE(s, j->fd))
                            ? NULL : s->fds + j->fd;
        if (item != NULL && ITEM_USED(item) && item->data == j->data) {
            key.fd = item->fd;
            key.data = item->data;
            item->handler->handle_block(&key);
        }

        struct blocking_job* aux = j;
        j = j->next;
        free(aux);
    }
}


selector_status
selector_notify_block(fd_selector  s,
                 const int    fd,
                 void        *data) {
    selector_status ret = SELECTOR_SUCCESS;

    // TODO(juan): usar un pool
    struct blocking_job *job = malloc(sizeof(*job));
    if(job == NULL) {
        ret = SELECTOR_ENOMEM;
        goto finally;
    }
    job->s    = s;
    job->fd   = fd;
    job->data = data;

    // encolamos en el selector los resultados
    pthread_mutex_lock(&s->resolution_mutex);
    job->next = s->resolution_jobs;
    s->resolution_jobs = job;
    pthread_mutex_unlock(&s->resolution_mutex);

    // despertamos al hilo principal: un byte en el self-pipe hace volver
    // su poll (o el próximo, si todavía no entró: el byte queda en el pipe,
    // así que no hay ventana en la que el aviso se pierda). EAGAIN = pipe
    // lleno: ya hay bytes sin leer, o sea un despertar pendiente; alcanza.
    // El esqueleto usaba pthread_kill(selector_thread, señal) + pselect.
    ssize_t n;
    do {
        n = write(s->wake[1], "", 1);
    } while(n == -1 && errno == EINTR);

finally:
    return ret;
}

selector_status
selector_select(fd_selector s) {
    selector_status ret = SELECTOR_SUCCESS;

    // los avisos de los threads llegan por el self-pipe (wake[0] está
    // registrado): no hace falta la máscara de señales de pselect.
    pollfd_build(s);
    int fds = poll(s->pfds, s->npfds, s->timeout_ms);

    if(-1 == fds) {
        switch(errno) {
            case EAGAIN:
            case EINTR:
                // si una señal (SIGTERM) nos interrumpio. ok!
                break;
            default:
                ret = SELECTOR_IO;
                goto finally;

        }
    } else {
        // con select un fd cerrado sin desregistrar hacía fallar toda la
        // llamada con EBADF; poll lo marca con POLLNVAL en su entrada. Se
        // conserva el comportamiento: avisar cuál es y terminar con error.
        for(nfds_t k = 0 ; k < s->npfds; k++) {
            if(s->pfds[k].revents & POLLNVAL) {
                fprintf(stderr, "Bad descriptor detected: %d\n", s->pfds[k].fd);
                ret = SELECTOR_IO;
            }
        }
        if(ret != SELECTOR_SUCCESS) {
            errno = EBADF;
            goto finally;
        }
        if(s->pfds[0].revents & POLLIN) {
            wake_drain(s);
        }
        handle_iteration(s);
    }
    if(ret == SELECTOR_SUCCESS) {
        handle_block_notifications(s);
    }
finally:
    return ret;
}

int
selector_fd_set_nio(const int fd) {
    int ret = 0;
    int flags = fcntl(fd, F_GETFL, 0);
    if(flags == -1) {
        ret = -1;
    } else {
        if(fcntl(fd, F_SETFL, flags | O_NONBLOCK) == -1) {
            ret = -1;
        }
    }
    return ret;
}
