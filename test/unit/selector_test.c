#include <stdlib.h>
#include <check.h>

#define INITIAL_SIZE ((size_t) 1024)

// para poder testear las funciones estaticas
#include "selector.c"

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

    ck_assert_ptr_null(selector_new(ITEMS_MAX_SIZE + 1));
}
END_TEST

// callbacks de prueba
static void *data_mark = (void *)0x0FF1CE;
static unsigned destroy_count = 0;
static void
destroy_callback(struct selector_key *key) {
    ck_assert_ptr_nonnull(key->s);
    ck_assert_int_ge(key->fd, 0);
    ck_assert_int_lt(key->fd, ITEMS_MAX_SIZE);

    ck_assert_ptr_eq(data_mark, key->data);
    destroy_count++;
}

START_TEST (test_selector_register_fd) {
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

    // lo que habría devuelto pselect: ambos listos
    FD_ZERO(&s->slave_r);
    FD_ZERO(&s->slave_w);
    FD_SET(closer,       &s->slave_r);
    FD_SET(reuse_victim, &s->slave_r);
    FD_SET(reuse_victim, &s->slave_w);

    handle_iteration(s);
    ck_assert_uint_eq(0, reuse_new_owner_calls);

    selector_destroy(s);
}
END_TEST

/*
 * Avisos de trabajos bloqueantes (selector_notify_block). El test llama a
 * notify desde el mismo thread: con conf.signal == 0 (no se llamó a
 * selector_init) el pthread_kill solo verifica que el thread exista.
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
    s->selector_thread = pthread_self();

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
    s->selector_thread = pthread_self();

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
    s->selector_thread = pthread_self();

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

