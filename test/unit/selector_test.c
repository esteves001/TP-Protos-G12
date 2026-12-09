#include <stdlib.h>
#include <check.h>
#include <time.h>

#define INITIAL_SIZE ((size_t) 1024)

// para poder testear las funciones estaticas
#include "selector.c"

/**
 * límite de fds con el que corren los tests que dependen de él. El máximo
 * del selector sale de RLIMIT_NOFILE (con poll ya no es FD_SETSIZE), que
 * varía según la máquina: 1024 en una terminal, 524288 en la VM, a veces
 * RLIM_INFINITY en un contenedor. Los tests que registran el fd máximo
 * alocan un item por fd, así que lo fijan a un valor conocido (> 1024,
 * para ejercitar lo que select no podía). Bajar el límite blando siempre
 * se puede; si el duro es menor, se usa el duro.
 */
#define TEST_NOFILE ((rlim_t) 4096)

static void
fix_nofile(void) {
    struct rlimit rl;
    ck_assert_int_eq(0, getrlimit(RLIMIT_NOFILE, &rl));
    rl.rlim_cur = TEST_NOFILE;
    if(rl.rlim_max != RLIM_INFINITY && rl.rlim_max < rl.rlim_cur) {
        rl.rlim_cur = rl.rlim_max;
    }
    ck_assert_int_eq(0, setrlimit(RLIMIT_NOFILE, &rl));
}

START_TEST (test_selector_error) {
    const selector_status data[] = {
        SELECTOR_SUCCESS,
        SELECTOR_ENOMEM,
        SELECTOR_MAXFD,
        SELECTOR_IARGS,
        SELECTOR_IO,
    };
    // verifica que `selector_error' tiene mensajes especificos
    for(unsigned i = 0 ; i < N(data); i++) {
        ck_assert_str_ne(ERROR_DEFAULT_MSG, selector_error(data[i]));
    }
}
END_TEST

START_TEST (test_next_capacity) {
    fix_nofile();
    const size_t data[] = {
         0,  1,
         1,  2,
         2,  4,
         3,  4,
         4,  8,
         7,  8,
         8, 16,
        15, 16,
        31, 32,
        16, 32,
        ITEMS_MAX_SIZE, ITEMS_MAX_SIZE,
        ITEMS_MAX_SIZE + 1, ITEMS_MAX_SIZE,
    };
    for(unsigned i = 0; i < N(data) / 2; i++ ) {
        ck_assert_uint_eq(data[i * 2 + 1] + 1, next_capacity(data[i*2]));
    }
}
END_TEST

START_TEST (test_ensure_capacity) {
    fix_nofile();
    fd_selector s = selector_new(0);
    for(size_t i = 0; i < s->fd_size; i++) {
        ck_assert_int_eq(FD_UNUSED, s->fds[i].fd);
    }

    size_t n = 1;
    ck_assert_int_eq(SELECTOR_SUCCESS, ensure_capacity(s, n));
    ck_assert_uint_ge(s->fd_size, n);

    n = 10;
    ck_assert_int_eq(SELECTOR_SUCCESS, ensure_capacity(s, n));
    ck_assert_uint_ge(s->fd_size, n);

    const size_t last_size = s->fd_size;
    n = ITEMS_MAX_SIZE + 1;
    ck_assert_int_eq(SELECTOR_MAXFD, ensure_capacity(s, n));
    ck_assert_uint_eq(last_size, s->fd_size);

    for(size_t i = 0; i < s->fd_size; i++) {
        ck_assert_int_eq(FD_UNUSED, s->fds[i].fd);
    }

    selector_destroy(s);

    // con select pedir más que el máximo daba NULL; ahora el tamaño inicial
    // es una sugerencia que se recorta al máximo (RLIMIT_NOFILE).
    s = selector_new(ITEMS_MAX_SIZE + 1);
    ck_assert_ptr_nonnull(s);
    ck_assert_uint_le(s->fd_size, ITEMS_MAX_SIZE + 1);
    selector_destroy(s);
}
END_TEST

// callbacks de prueba
static void *data_mark = (void *)0x0FF1CE;
static unsigned destroy_count = 0;
static void
destroy_callback(struct selector_key *key) {
    ck_assert_ptr_nonnull(key->s);
    ck_assert_int_ge(key->fd, 0);
    ck_assert_int_lt(key->fd, (int) ITEMS_MAX_SIZE);

    ck_assert_ptr_eq(data_mark, key->data);
    destroy_count++;
}

START_TEST (test_selector_register_fd) {
    fix_nofile();
    destroy_count = 0;
    fd_selector s = selector_new(INITIAL_SIZE);
    ck_assert_ptr_nonnull(s);

    ck_assert_uint_eq(SELECTOR_IARGS,   selector_register(0, -1, 0, 0, data_mark));

    const struct fd_handler h = {
        .handle_read   = NULL,
        .handle_write  = NULL,
        .handle_close  = destroy_callback,
    };
    int fd = ITEMS_MAX_SIZE - 1;
    ck_assert_uint_eq(SELECTOR_SUCCESS,
                      selector_register(s, fd, &h, 0, data_mark));
    const struct item *item = s->fds + fd;
    ck_assert_int_eq (fd,         s->max_fd);
    ck_assert_int_eq (fd,         item->fd);
    ck_assert_ptr_eq (&h,         item->handler);
    ck_assert_uint_eq(0,          item->interest);
    ck_assert_ptr_eq (data_mark,  item->data);

    selector_destroy(s);
    // destroy desregistró?
    ck_assert_uint_eq(1,          destroy_count);

}
END_TEST

START_TEST (test_selector_register_unregister_register) {
    fix_nofile();
    destroy_count = 0;
    fd_selector s = selector_new(INITIAL_SIZE);
    ck_assert_ptr_nonnull(s);

    const struct fd_handler h = {
        .handle_read   = NULL,
        .handle_write  = NULL,
        .handle_close  = destroy_callback,
    };
    int fd = ITEMS_MAX_SIZE - 1;
    ck_assert_uint_eq(SELECTOR_SUCCESS,
                      selector_register(s, fd, &h, 0, data_mark));
    ck_assert_uint_eq(SELECTOR_SUCCESS,
                      selector_unregister_fd(s, fd));

    const struct item *item = s->fds + fd;
    ck_assert_int_eq (0,          s->max_fd);
    ck_assert_int_eq (FD_UNUSED,  item->fd);
    ck_assert_ptr_eq (0x00,       item->handler);
    ck_assert_uint_eq(0,          item->interest);
    ck_assert_ptr_eq (0x00,       item->data);

    ck_assert_uint_eq(SELECTOR_SUCCESS,
                      selector_register(s, fd, &h, 0, data_mark));
    item = s->fds + fd;
    ck_assert_int_eq (fd,         s->max_fd);
    ck_assert_int_eq (fd,         item->fd);
    ck_assert_ptr_eq (&h,         item->handler);
    ck_assert_uint_eq(0,          item->interest);
    ck_assert_ptr_eq (data_mark,  item->data);

    selector_destroy(s);
    ck_assert_uint_eq(2,          destroy_count);

}
END_TEST

/*
 * Regresión: un fd que se desregistra y se vuelve a registrar (número
 * reusado) durante handle_iteration no debe recibir los avisos que el
 * pselect había dado para el dueño anterior.
 */
static const int reuse_victim = 10;
static unsigned  reuse_new_owner_calls = 0;

static void
reuse_new_owner(struct selector_key *key) {
    (void) key;
    reuse_new_owner_calls++;
}

static void
reuse_noop(struct selector_key *key) {
    (void) key;
}

static const struct fd_handler reuse_new_h = {
    .handle_read   = reuse_new_owner,
    .handle_write  = reuse_new_owner,
};

/** dueño de un fd menor: cierra la víctima y su número se reusa */
static void
reuse_closer(struct selector_key *key) {
    ck_assert_uint_eq(SELECTOR_SUCCESS,
                      selector_unregister_fd(key->s, reuse_victim));
    ck_assert_uint_eq(SELECTOR_SUCCESS,
                      selector_register(key->s, reuse_victim, &reuse_new_h,
                                        OP_READ | OP_WRITE, NULL));
}

START_TEST (test_selector_unregister_clears_pending) {
    reuse_new_owner_calls = 0;
    fd_selector s = selector_new(INITIAL_SIZE);
    ck_assert_ptr_nonnull(s);

    const struct fd_handler closer_h = { .handle_read = reuse_closer };
    const struct fd_handler victim_h = {
        .handle_read   = reuse_noop,
        .handle_write  = reuse_noop,
    };
    const int closer = 5;
    ck_assert_uint_eq(SELECTOR_SUCCESS,
                      selector_register(s, closer, &closer_h, OP_READ, NULL));
    ck_assert_uint_eq(SELECTOR_SUCCESS,
                      selector_register(s, reuse_victim, &victim_h,
                                        OP_READ | OP_WRITE, NULL));

    // lo que habría devuelto poll: ambos listos (con select eran
    // FD_SET sobre slave_r/slave_w)
    pollfd_build(s);
    s->pfds[s->fds[closer].pidx].revents       = POLLIN;
    s->pfds[s->fds[reuse_victim].pidx].revents = POLLIN | POLLOUT;

    handle_iteration(s);
    ck_assert_uint_eq(0, reuse_new_owner_calls);

    selector_destroy(s);
}
END_TEST

/*
 * Avisos de trabajos bloqueantes (selector_notify_block). El test llama a
 * notify desde el mismo thread: el byte queda en el self-pipe.
 */
static unsigned block_calls = 0;
static void    *block_data  = NULL;

static void block_callback(struct selector_key *key) {
    block_calls++;
    block_data = key->data;
}

static const struct fd_handler block_h = {
    .handle_block = block_callback,
};

static void *const block_owner     = (void *)0xA1;
static void *const block_new_owner = (void *)0xB2;

/** el aviso llega al fd que lanzó el trabajo, con su data */
START_TEST(test_selector_notify_block) {
    block_calls   = 0;
    block_data    = NULL;
    fd_selector s = selector_new(INITIAL_SIZE);
    ck_assert_ptr_nonnull(s);

    const int fd = 10;
    ck_assert_uint_eq(SELECTOR_SUCCESS, selector_register(s, fd, &block_h, OP_NOOP, block_owner));
    ck_assert_uint_eq(SELECTOR_SUCCESS, selector_notify_block(s, fd, block_owner));

    handle_block_notifications(s);
    ck_assert_uint_eq(1, block_calls);
    ck_assert_ptr_eq(block_owner, block_data);

    selector_destroy(s);
}
END_TEST

/*
 * Regresión: handle_block_notifications buscaba al destinatario solo por
 * número de fd. Si la conexión que lanzó el trabajo se cerraba y su fd se
 * reusaba antes del aviso, el resultado le llegaba al dueño nuevo.
 */
START_TEST(test_selector_notify_block_reused_fd) {
    block_calls   = 0;
    fd_selector s = selector_new(INITIAL_SIZE);
    ck_assert_ptr_nonnull(s);

    const int fd = 10;
    ck_assert_uint_eq(SELECTOR_SUCCESS, selector_register(s, fd, &block_h, OP_NOOP, block_owner));
    ck_assert_uint_eq(SELECTOR_SUCCESS, selector_notify_block(s, fd, block_owner));
    // el dueño se va y el número de fd se reusa antes del aviso
    ck_assert_uint_eq(SELECTOR_SUCCESS, selector_unregister_fd(s, fd));
    ck_assert_uint_eq(SELECTOR_SUCCESS,
                      selector_register(s, fd, &block_h, OP_NOOP, block_new_owner));

    handle_block_notifications(s);
    ck_assert_uint_eq(0, block_calls);

    selector_destroy(s);
}
END_TEST

/** aviso para un fd que ya no está registrado: se descarta sin leak */
START_TEST(test_selector_notify_block_unregistered_fd) {
    block_calls   = 0;
    fd_selector s = selector_new(INITIAL_SIZE);
    ck_assert_ptr_nonnull(s);

    const int fd = 10;
    ck_assert_uint_eq(SELECTOR_SUCCESS, selector_register(s, fd, &block_h, OP_NOOP, block_owner));
    ck_assert_uint_eq(SELECTOR_SUCCESS, selector_notify_block(s, fd, block_owner));
    ck_assert_uint_eq(SELECTOR_SUCCESS, selector_unregister_fd(s, fd));

    handle_block_notifications(s);
    ck_assert_uint_eq(0, block_calls);
    ck_assert_ptr_null(s->resolution_jobs);

    selector_destroy(s);
}
END_TEST

/*
 * Regresión: selector_new dejaba `selector_thread' en 0 (memset) y recién
 * selector_select lo asignaba. Un aviso que llegaba antes del primer select
 * hacía pthread_kill(0, ...), que en glibc >= 2.34 desreferencia el
 * pthread_t y mata el proceso con SIGSEGV (en glibc anteriores daba ESRCH
 * y el aviso quedaba encolado sin señal). Pasaba en resolv_test cuando el
 * thread de getaddrinfo terminaba antes de que el test llamara a
 * selector_select por primera vez. En el servidor no se da (los threads
 * nacen desde un handler, o sea dentro de un select), pero el selector no
 * tiene por qué depender de eso.
 *
 * A diferencia de los tests anteriores, este NO asigna selector_thread a
 * mano: con el código viejo muere por la señal.
 *
 * Etapa 6: el aviso ya no es por señal sino por self-pipe y el campo
 * selector_thread no existe más; el check queda como prueba de que un aviso
 * anterior al primer select se entrega (el byte espera en el pipe).
 */
START_TEST(test_selector_notify_block_before_first_select) {
    block_calls   = 0;
    block_data    = NULL;
    fd_selector s = selector_new(INITIAL_SIZE);
    ck_assert_ptr_nonnull(s);

    const int fd = 10;
    ck_assert_uint_eq(SELECTOR_SUCCESS, selector_register(s, fd, &block_h, OP_NOOP, block_owner));
    ck_assert_uint_eq(SELECTOR_SUCCESS, selector_notify_block(s, fd, block_owner));

    handle_block_notifications(s);
    ck_assert_uint_eq(1, block_calls);
    ck_assert_ptr_eq(block_owner, block_data);

    selector_destroy(s);
}
END_TEST

/*
 * fd > 1024 (FD_SETSIZE). Con select no se podía registrar (INVALID_FD lo
 * rechazaba) y, si se hubiera podido, FD_SET escribía fuera del fd_set.
 * Con 500 clientes el servidor usa ~1006 fds: un poco más y se llega.
 * Este check pasa un pipe real a un número > 1024 y verifica que poll lo
 * despacha.
 */
static unsigned high_reads = 0;
static int      high_fd_seen = -1;

static void
high_read(struct selector_key *key) {
    high_reads++;
    high_fd_seen = key->fd;
    char c;
    ck_assert_int_eq(1, read(key->fd, &c, 1));
}

START_TEST (test_selector_fd_above_fd_setsize) {
    fix_nofile();
    high_reads   = 0;
    high_fd_seen = -1;
    const struct selector_init conf = {
        .select_timeout = { .tv_sec = 1 },
    };
    ck_assert_int_eq(SELECTOR_SUCCESS, selector_init(&conf));
    fd_selector s = selector_new(INITIAL_SIZE);
    ck_assert_ptr_nonnull(s);

    int p[2];
    ck_assert_int_eq(0, pipe(p));
    // hace falta un límite de fds > 1500. fix_nofile lo sube a 4096 si el
    // límite duro lo permite; valgrind, en cambio, fija al arrancar cuántos
    // fds ve el programa y no deja subirlo después: correrlo con
    // `ulimit -Sn 4096' (AGENTS.md §4, paso 9).
    const int high = 1500;
    ck_assert_msg(high == dup2(p[0], high),
                  "dup2 a %d: %s (¿límite de fds < %d? ulimit -Sn 4096)",
                  high, strerror(errno), high + 1);
    close(p[0]);

    const struct fd_handler h = { .handle_read = high_read };
    ck_assert_uint_eq(SELECTOR_SUCCESS,
                      selector_register(s, high, &h, OP_READ, NULL));
    ck_assert_uint_gt(s->fd_size, (size_t) high);
    ck_assert_int_eq(high, s->max_fd);

    ck_assert_int_eq(1, write(p[1], "x", 1));
    ck_assert_uint_eq(SELECTOR_SUCCESS, selector_select(s));
    ck_assert_uint_eq(1, high_reads);
    ck_assert_int_eq(high, high_fd_seen);

    // sin interés no despacha (y no queda en un loop por POLLHUP)
    ck_assert_uint_eq(SELECTOR_SUCCESS, selector_set_interest(s, high, OP_NOOP));
    close(p[1]);
    ck_assert_uint_eq(SELECTOR_SUCCESS, selector_select(s));
    ck_assert_uint_eq(1, high_reads);

    ck_assert_uint_eq(SELECTOR_SUCCESS, selector_unregister_fd(s, high));
    close(high);
    selector_destroy(s);
}
END_TEST

/*
 * Regresión (de este mismo cambio, no del esqueleto): con el self-pipe en
 * una entrada extra de un arreglo indexado por fd, poll recibía
 * nfds = max_fd + 2, y si el último fd posible (RLIMIT_NOFILE - 1) estaba
 * registrado eso superaba RLIMIT_NOFILE: poll fallaba con EINVAL y el
 * servidor terminaba ("serving: Invalid argument") justo al quedarse sin
 * fds. Se usa el límite que ve el proceso (bajo valgrind es menor).
 */
START_TEST (test_selector_select_with_last_fd) {
    fix_nofile();
    high_reads   = 0;
    const struct selector_init conf = {
        .select_timeout = { .tv_sec = 1 },
    };
    ck_assert_int_eq(SELECTOR_SUCCESS, selector_init(&conf));
    fd_selector s = selector_new(INITIAL_SIZE);
    ck_assert_ptr_nonnull(s);

    struct rlimit rl;
    ck_assert_int_eq(0, getrlimit(RLIMIT_NOFILE, &rl));
    const int last = (int) rl.rlim_cur - 1;
    int p[2];
    ck_assert_int_eq(0, pipe(p));
    ck_assert_int_eq(last, dup2(p[0], last));
    close(p[0]);

    const struct fd_handler h = { .handle_read = high_read };
    ck_assert_uint_eq(SELECTOR_SUCCESS,
                      selector_register(s, last, &h, OP_READ, NULL));
    ck_assert_int_eq(1, write(p[1], "x", 1));
    ck_assert_uint_eq(SELECTOR_SUCCESS, selector_select(s));
    ck_assert_uint_eq(1, high_reads);

    ck_assert_uint_eq(SELECTOR_SUCCESS, selector_unregister_fd(s, last));
    close(last);
    close(p[1]);
    selector_destroy(s);
}
END_TEST

/*
 * Regresión: selector_register solo agrandaba el arreglo si fd > fd_size,
 * así que un fd igual a fd_size escribía un item fuera del arreglo. Con
 * select no se llegaba (fd_size = FD_SETSIZE + 1 y INVALID_FD cortaba en
 * FD_SETSIZE); sin ese techo, sí.
 */
START_TEST (test_selector_register_fd_equal_to_capacity) {
    fix_nofile();
    fd_selector s = selector_new(0);
    ck_assert_ptr_nonnull(s);
    const int fd = (int) s->fd_size;
    const struct fd_handler h = { .handle_read = NULL };

    ck_assert_uint_eq(SELECTOR_SUCCESS, selector_register(s, fd, &h, OP_NOOP, NULL));
    ck_assert_uint_gt(s->fd_size, (size_t) fd);
    ck_assert_int_eq(fd, s->fds[fd].fd);

    selector_destroy(s);
}
END_TEST

/** fds más allá de la capacidad o del límite: error, sin tocar memoria */
START_TEST (test_selector_fd_out_of_range) {
    fix_nofile();
    fd_selector s = selector_new(0);
    ck_assert_ptr_nonnull(s);
    const struct fd_handler h = { .handle_read = NULL };
    const int beyond = (int) s->fd_size + 100;

    ck_assert_uint_eq(SELECTOR_IARGS, selector_unregister_fd(s, beyond));
    ck_assert_uint_eq(SELECTOR_IARGS, selector_set_interest(s, beyond, OP_READ));
    ck_assert_uint_eq(SELECTOR_MAXFD,
                      selector_register(s, (int) TEST_NOFILE, &h, OP_NOOP, NULL));

    selector_destroy(s);
}
END_TEST

/*
 * Self-pipe: un aviso desde otro thread despierta la espera del selector
 * enseguida, aunque el timeout sea largo (10 s). Con la señal + poll del
 * paso intermedio, un aviso que caía justo antes de entrar a la espera se
 * atendía recién al vencer el timeout.
 */
struct notifier_args {
    fd_selector s;
    int         fd;
};

static void *
notifier(void *arg) {
    struct notifier_args *a = arg;
    struct timespec ms50 = { .tv_nsec = 50 * 1000 * 1000 };
    nanosleep(&ms50, NULL); // que el selector ya esté esperando
    selector_notify_block(a->s, a->fd, block_owner);
    return NULL;
}

START_TEST(test_selector_notify_block_wakes_select) {
    block_calls   = 0;
    block_data    = NULL;
    const struct selector_init conf = {
        .select_timeout = { .tv_sec = 10 },
    };
    ck_assert_int_eq(SELECTOR_SUCCESS, selector_init(&conf));
    fd_selector s = selector_new(INITIAL_SIZE);
    ck_assert_ptr_nonnull(s);

    const int fd = 10;
    ck_assert_uint_eq(SELECTOR_SUCCESS, selector_register(s, fd, &block_h, OP_NOOP, block_owner));
    struct notifier_args args = { .s = s, .fd = fd };
    pthread_t t;
    ck_assert_int_eq(0, pthread_create(&t, NULL, notifier, &args));

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    ck_assert_uint_eq(SELECTOR_SUCCESS, selector_select(s));
    clock_gettime(CLOCK_MONOTONIC, &t1);
    ck_assert_int_eq(0, pthread_join(t, NULL));

    ck_assert_uint_eq(1, block_calls);
    ck_assert_ptr_eq(block_owner, block_data);
    ck_assert_int_lt(t1.tv_sec - t0.tv_sec, 5); // no esperó el timeout

    ck_assert_uint_eq(SELECTOR_SUCCESS, selector_unregister_fd(s, fd));
    selector_destroy(s);
}
END_TEST

/*
 * Regresión: handle_block_notifications despachaba handle_block con
 * resolution_mutex tomado. Un handler que espera a un thread que avisa con
 * selector_notify_block (que toma ese mutex) no termina nunca. En el proxy
 * pasaba sin esperar a nadie: el thread de resolv.c avisa con su propio mutex
 * tomado y el handler (resolv_take) toma ese mismo mutex, o sea dos locks en
 * orden cruzado; con varios FQDN a la vez el proceso entero quedaba trabado
 * (ni SIGTERM lo sacaba). Con el código viejo este test no termina: libcheck
 * lo corta por timeout.
 */
static fd_selector nested_s;
static int         nested_fd;

static void *
nested_notifier(void *arg) {
    (void) arg;
    selector_notify_block(nested_s, nested_fd, block_owner);
    return NULL;
}

static void
nested_block_callback(struct selector_key *key) {
    block_calls++;
    block_data = key->data;
    if(block_calls == 1) {
        // como resolv.c: desde el handler se espera a un thread que avisa
        pthread_t t;
        ck_assert_int_eq(0, pthread_create(&t, NULL, nested_notifier, NULL));
        ck_assert_int_eq(0, pthread_join(t, NULL));
    }
}

static const struct fd_handler nested_block_h = {
    .handle_block = nested_block_callback,
};

START_TEST(test_selector_handle_block_waits_notifier) {
    block_calls   = 0;
    block_data    = NULL;
    fd_selector s = selector_new(INITIAL_SIZE);
    ck_assert_ptr_nonnull(s);

    nested_s  = s;
    nested_fd = 10;
    ck_assert_uint_eq(SELECTOR_SUCCESS,
                      selector_register(s, nested_fd, &nested_block_h, OP_NOOP, block_owner));
    ck_assert_uint_eq(SELECTOR_SUCCESS, selector_notify_block(s, nested_fd, block_owner));

    handle_block_notifications(s);
    ck_assert_uint_eq(1, block_calls);

    // el aviso que encoló el handler quedó para la próxima vuelta
    handle_block_notifications(s);
    ck_assert_uint_eq(2, block_calls);
    ck_assert_ptr_eq(block_owner, block_data);

    selector_destroy(s);
}
END_TEST

/**
 * regresión: selector_fd_set_nio leía los flags con F_GETFD (flags del
 * descriptor, p. ej. FD_CLOEXEC) en vez de F_GETFL (flags de estado), y al
 * hacer F_SETFL pisaba los que ya tenía el fd, como O_APPEND.
 */
START_TEST (test_selector_fd_set_nio_keeps_flags) {
    int fds[2];
    ck_assert_int_eq(0, pipe(fds));
    ck_assert_int_ne(-1, fcntl(fds[1], F_SETFL, O_APPEND));

    ck_assert_int_eq(0, selector_fd_set_nio(fds[1]));

    const int flags = fcntl(fds[1], F_GETFL, 0);
    ck_assert_int_ne(-1, flags);
    ck_assert_int_eq(O_NONBLOCK, flags & O_NONBLOCK);
    ck_assert_int_eq(O_APPEND,   flags & O_APPEND);

    close(fds[0]);
    close(fds[1]);
}
END_TEST

Suite *
suite(void) {
    Suite *s  = suite_create("nio");
    TCase *tc = tcase_create("nio");

    tcase_add_test(tc, test_next_capacity);
    tcase_add_test(tc, test_selector_error);
    tcase_add_test(tc, test_ensure_capacity);
    tcase_add_test(tc, test_selector_register_fd);
    tcase_add_test(tc, test_selector_register_unregister_register);
    tcase_add_test(tc, test_selector_unregister_clears_pending);
    tcase_add_test(tc, test_selector_fd_set_nio_keeps_flags);
    tcase_add_test(tc, test_selector_notify_block);
    tcase_add_test(tc, test_selector_notify_block_reused_fd);
    tcase_add_test(tc, test_selector_notify_block_unregistered_fd);
    tcase_add_test(tc, test_selector_notify_block_before_first_select);
    tcase_add_test(tc, test_selector_notify_block_wakes_select);
    tcase_add_test(tc, test_selector_handle_block_waits_notifier);
    tcase_add_test(tc, test_selector_fd_above_fd_setsize);
    tcase_add_test(tc, test_selector_register_fd_equal_to_capacity);
    tcase_add_test(tc, test_selector_select_with_last_fd);
    tcase_add_test(tc, test_selector_fd_out_of_range);
    suite_add_tcase(s, tc);

    return s;
}

int 
main(void) {
    int number_failed;
    SRunner *sr = srunner_create(suite());

    srunner_run_all(sr, CK_NORMAL);
    number_failed = srunner_ntests_failed(sr);
    srunner_free(sr);
    return (number_failed == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}

