/**
 * resolv.c - resolución de nombres en un thread aparte (ver resolv.h)
 */
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>

#include "request.h" // gai_error_to_rep
#include "resolv.h"

/** "65535" + NUL */
#define PORT_STR_LEN 6

struct resolv_job {
    /** a quién avisar al terminar */
    fd_selector selector;
    int         fd;
    void       *data;

    /** qué resolver */
    char host[UINT8_MAX + 1];
    char port[PORT_STR_LEN];

    /** resultado: los escribe el thread antes de `finished' */
    struct addrinfo *result;
    int              gai_error;
    int              saved_errno;

    /** protegidos por `mutex' */
    bool finished;
    bool abandoned;

    /** el thread que lo resuelve (para marcarlo terminado) */
    struct thread_node *thread;
};

/**
 * un thread de resolución, desde que se crea hasta que se lo recoge con
 * pthread_join (ver reap_done). Lista protegida por `mutex'.
 */
struct thread_node {
    pthread_t           tid;
    /** pasó thread_done: ya no toca nada nuestro, pthread_join vuelve enseguida */
    bool                done;
    struct thread_node *next;
};

/**
 * decide quién libera cada job (ver resolv.h). Uno solo para todos: se
 * toma un instante al terminar cada resolución, no durante getaddrinfo.
 */
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;

/**
 * threads de resolución que todavía no pasaron thread_done (protegido por
 * `mutex'). resolv_shutdown espera, con `idle', a que llegue a 0.
 */
static unsigned       live = 0;
static pthread_cond_t idle;
static pthread_once_t idle_once = PTHREAD_ONCE_INIT;

/**
 * threads creados y no recogidos todavía, terminados o no (protegido por
 * `mutex'). Son joinables: un thread detached libera su TLS y el estado del
 * resolver de glibc *después* de retornar, y si el proceso salía en ese
 * instante valgrind lo marcaba como "possibly lost" (pasaba 1 de cada N en
 * resolv_test en la VM). pthread_join vuelve recién cuando el thread
 * terminó del todo, así que cierra esa ventana.
 */
static struct thread_node *threads = NULL;

/** `idle' mide el tope con CLOCK_MONOTONIC: no salta con cambios de hora */
static void idle_init(void) {
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&idle, &attr);
    pthread_condattr_destroy(&attr);
}

/** el thread ya no toca nada compartido. Con `mutex' tomado. */
static void thread_done(struct thread_node *t) {
    t->done = true;
    if (--live == 0) {
        pthread_cond_broadcast(&idle);
    }
}

/**
 * recoge (pthread_join) los threads que ya pasaron thread_done y libera
 * sus nodos. Solo desde el thread del selector. El join no espera a nada
 * externo: lo que le queda al thread es el epílogo de glibc (liberar su
 * TLS), sin I/O ni locks nuestros. Los que siguen en getaddrinfo quedan en
 * la lista para la próxima.
 */
static void reap_done(void) {
    struct thread_node *done = NULL;

    // se sacan de la lista con el mutex y se joinean sin él: un thread que
    // termina mientras tanto no tiene que esperar a los join
    pthread_mutex_lock(&mutex);
    struct thread_node **p = &threads;
    while (*p != NULL) {
        struct thread_node *t = *p;
        if (t->done) {
            *p      = t->next;
            t->next = done;
            done    = t;
        } else {
            p = &t->next;
        }
    }
    pthread_mutex_unlock(&mutex);

    while (done != NULL) {
        struct thread_node *t = done;
        done                  = t->next;
        pthread_join(t->tid, NULL);
        free(t);
    }
}

static void job_free(struct resolv_job *job) {
    if (job->result != NULL) {
        freeaddrinfo(job->result);
    }
    free(job);
}

static void *resolv_thread(void *arg) {
    struct resolv_job *job = arg;

    const struct addrinfo hints = {
        .ai_family   = AF_UNSPEC, // IPv4 e IPv6
        .ai_socktype = SOCK_STREAM,
        .ai_protocol = IPPROTO_TCP,
        .ai_flags    = AI_NUMERICSERV, // el puerto ya es un número
    };
    struct addrinfo *res   = NULL;
    const int        gai   = getaddrinfo(job->host, job->port, &hints, &res);
    const int        saved = errno; // solo vale con EAI_SYSTEM
    if (gai != 0) {
        res = NULL; // getaddrinfo no lo define ante error
    }

    pthread_mutex_lock(&mutex);
    if (job->abandoned) {
        // la conexión se fue: nadie va a retirar el resultado
        job->result = res;
        struct thread_node *t = job->thread;
        job_free(job);
        thread_done(t);
        pthread_mutex_unlock(&mutex);
        return NULL;
    }
    job->result      = res;
    job->gai_error   = gai;
    job->saved_errno = saved;
    job->finished    = true;
    // con el mutex tomado: resolv_abandon no puede correr en el medio, así
    // que si se llega acá el selector todavía existe. Si falla (sin memoria
    // para el aviso) la conexión queda en RESOLV hasta su plazo.
    if (SELECTOR_SUCCESS != selector_notify_block(job->selector, job->fd, job->data)) {
        fprintf(stderr, "resolv: no se pudo avisar al selector\n");
    }
    thread_done(job->thread);
    pthread_mutex_unlock(&mutex);
    // desde acá el job es del thread del selector: no tocarlo más
    return NULL;
}

struct resolv_job *resolv_start(fd_selector s, int fd, void *data, const char *host,
                                in_port_t port) {
    pthread_once(&idle_once, idle_init);
    // los threads de resoluciones anteriores que ya terminaron se recogen
    // acá, así no se acumulan zombies entre apagados
    reap_done();

    struct resolv_job *job = calloc(1, sizeof(*job));
    if (job == NULL) {
        return NULL;
    }
    struct thread_node *t = calloc(1, sizeof(*t));
    if (t == NULL) {
        free(job);
        return NULL;
    }
    job->selector = s;
    job->fd       = fd;
    job->data     = data;
    job->thread   = t;
    strncpy(job->host, host, sizeof(job->host) - 1);
    snprintf(job->port, sizeof(job->port), "%u", (unsigned)ntohs(port));

    // el thread nace con todas las señales bloqueadas: SIGTERM/SIGINT y el
    // aviso del selector tienen que llegarle al thread del selector, que es
    // el que está en pselect.
    sigset_t all, old;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &old);

    // antes de crearlo: el thread puede terminar enseguida y marcar el nodo
    pthread_mutex_lock(&mutex);
    live++;
    t->next = threads;
    threads = t;
    pthread_mutex_unlock(&mutex);

    // joinable (attr NULL): lo recoge reap_done. El tid lo escribe
    // pthread_create y solo lo lee el thread del selector, al joinear.
    const int err = pthread_create(&t->tid, NULL, resolv_thread, job);

    pthread_sigmask(SIG_SETMASK, &old, NULL);
    if (err != 0) {
        pthread_mutex_lock(&mutex);
        live--;
        threads = t->next; // es el primero: se acaba de encolar
        pthread_mutex_unlock(&mutex);
        free(t);
        free(job);
        return NULL;
    }
    return job;
}

bool resolv_take(struct resolv_job *job, struct addrinfo **res, enum socks5_rep *rep) {
    pthread_mutex_lock(&mutex);
    const bool finished = job->finished;
    pthread_mutex_unlock(&mutex);
    if (!finished) {
        return false;
    }
    // terminado: el thread ya no lo toca
    *res        = job->result;
    *rep        = (*res == NULL && job->gai_error == 0)
                      ? SOCKS5_REP_HOST_UNREACHABLE // resolvió a una lista vacía
                      : gai_error_to_rep(job->gai_error, job->saved_errno);
    job->result = NULL;
    job_free(job);
    return true;
}

void resolv_abandon(struct resolv_job *job) {
    pthread_mutex_lock(&mutex);
    const bool finished = job->finished;
    if (!finished) {
        job->abandoned = true; // lo libera el thread
    }
    pthread_mutex_unlock(&mutex);
    if (finished) {
        job_free(job);
    }
}

bool resolv_shutdown(const unsigned seconds) {
    pthread_once(&idle_once, idle_init);

    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    deadline.tv_sec += (time_t)seconds;

    pthread_mutex_lock(&mutex);
    int err = 0;
    while (live > 0 && err != ETIMEDOUT) {
        err = pthread_cond_timedwait(&idle, &mutex, &deadline);
    }
    const bool all_done = (live == 0);
    pthread_mutex_unlock(&mutex);

    // los que pasaron thread_done se joinean: cuando vuelve, terminaron del
    // todo (TLS liberado). Si venció el tope, los que siguen en getaddrinfo
    // quedan en la lista y el proceso sale igual.
    reap_done();
    return all_done;
}
