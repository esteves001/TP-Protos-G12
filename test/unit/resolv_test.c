/**
 * resolv_test.c - resolución en un thread aparte, con aviso al selector
 *
 * Usa un selector real (pselect + SIGALRM) y un pipe registrado como el fd
 * dueño del aviso. Se resuelven solo literales y `localhost' (no hace
 * falta red), salvo el nombre inexistente bajo `.invalid' (RFC 6761), que
 * sin red igual falla.
 */
#include <arpa/inet.h>
#include <check.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "resolv.h"
#include "selector.h"

/** cuánto se espera un aviso antes de dar el test por fallado */
#define WAIT_SECONDS 20

static unsigned block_calls;
static void    *block_data;

static void on_block(struct selector_key *key) {
    block_calls++;
    block_data = key->data;
}

static const struct fd_handler handler = {
    .handle_block = on_block,
};

/** dueño de prueba: un pipe registrado sin intereses */
struct owner {
    fd_selector s;
    int         fds[2];
};

static void owner_init(struct owner *o) {
    const struct selector_init conf = {
        .signal         = SIGALRM,
        .select_timeout = {.tv_sec = 0, .tv_nsec = 50 * 1000 * 1000},
    };
    ck_assert_int_eq(SELECTOR_SUCCESS, selector_init(&conf));
    o->s = selector_new(16);
    ck_assert_ptr_nonnull(o->s);
    ck_assert_int_eq(0, pipe(o->fds));
    ck_assert_int_eq(SELECTOR_SUCCESS, selector_register(o->s, o->fds[0], &handler, OP_NOOP, o));
    block_calls = 0;
    block_data  = NULL;
}

/**
 * mismo orden que el apagado de main.c: primero el selector, después esperar
 * a los threads. Sin el resolv_shutdown el proceso del test (hijo de
 * libcheck) salía apenas llegaba el aviso, con el thread todavía en su
 * epílogo, y valgrind marcaba su TLS como "possibly lost" de forma
 * intermitente.
 */
static void owner_destroy(struct owner *o) {
    selector_destroy(o->s); // desregistra el pipe
    close(o->fds[0]);
    close(o->fds[1]);
    ck_assert(resolv_shutdown(WAIT_SECONDS));
}

/** corre el selector hasta que llegue un aviso (o WAIT_SECONDS) */
static void wait_block(struct owner *o) {
    const time_t end = time(NULL) + WAIT_SECONDS;
    while (block_calls == 0 && time(NULL) < end) {
        ck_assert_int_eq(SELECTOR_SUCCESS, selector_select(o->s));
    }
    ck_assert_uint_eq(1, block_calls);
    ck_assert_ptr_eq(o, block_data);
}

/** un literal IPv4 resuelve a esa dirección y puerto */
START_TEST(test_resolv_ipv4_literal) {
    struct owner o;
    owner_init(&o);

    struct resolv_job *job = resolv_start(o.s, o.fds[0], &o, "127.0.0.1", htons(8080));
    ck_assert_ptr_nonnull(job);
    wait_block(&o);

    struct addrinfo *res = NULL;
    enum socks5_rep  rep = SOCKS5_REP_GENERAL_FAILURE;
    ck_assert(resolv_take(job, &res, &rep));
    ck_assert_uint_eq(SOCKS5_REP_SUCCEEDED, rep);
    ck_assert_ptr_nonnull(res);
    ck_assert_int_eq(AF_INET, res->ai_family);
    const struct sockaddr_in *in = (const struct sockaddr_in *)res->ai_addr;
    ck_assert_uint_eq(htonl(INADDR_LOOPBACK), in->sin_addr.s_addr);
    ck_assert_uint_eq(htons(8080), in->sin_port);

    freeaddrinfo(res);
    owner_destroy(&o);
}
END_TEST

/** un literal IPv6 resuelve a AF_INET6 */
START_TEST(test_resolv_ipv6_literal) {
    struct owner o;
    owner_init(&o);

    struct resolv_job *job = resolv_start(o.s, o.fds[0], &o, "::1", htons(443));
    ck_assert_ptr_nonnull(job);
    wait_block(&o);

    struct addrinfo *res = NULL;
    enum socks5_rep  rep = SOCKS5_REP_GENERAL_FAILURE;
    ck_assert(resolv_take(job, &res, &rep));
    ck_assert_uint_eq(SOCKS5_REP_SUCCEEDED, rep);
    ck_assert_ptr_nonnull(res);
    ck_assert_int_eq(AF_INET6, res->ai_family);
    const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *)res->ai_addr;
    ck_assert(IN6_IS_ADDR_LOOPBACK(&in6->sin6_addr));
    ck_assert_uint_eq(htons(443), in6->sin6_port);

    freeaddrinfo(res);
    owner_destroy(&o);
}
END_TEST

/** un nombre que no existe: sin direcciones y REP 04 */
START_TEST(test_resolv_unknown_name) {
    struct owner o;
    owner_init(&o);

    struct resolv_job *job = resolv_start(o.s, o.fds[0], &o, "no-existe.invalid", htons(80));
    ck_assert_ptr_nonnull(job);
    wait_block(&o);

    struct addrinfo *res = (struct addrinfo *)&res; // basura: tiene que quedar NULL
    enum socks5_rep  rep = SOCKS5_REP_SUCCEEDED;
    ck_assert(resolv_take(job, &res, &rep));
    ck_assert_ptr_null(res);
    ck_assert_uint_eq(SOCKS5_REP_HOST_UNREACHABLE, rep);

    owner_destroy(&o);
}
END_TEST

/**
 * abandonar el job antes de retirarlo no deja memoria colgada (lo verifica
 * valgrind) ni le avisa al dueño después de abandonado: el dueño ya no
 * existe y el aviso iría al vacío.
 */
START_TEST(test_resolv_abandon) {
    struct owner o;
    owner_init(&o);

    struct resolv_job *job = resolv_start(o.s, o.fds[0], &o, "localhost", htons(80));
    ck_assert_ptr_nonnull(job);
    resolv_abandon(job);
    // el dueño se va: cualquier aviso posterior se descarta
    ck_assert_int_eq(SELECTOR_SUCCESS, selector_unregister_fd(o.s, o.fds[0]));
    for (int i = 0; i < 10; i++) { // ~0,5 s para que el thread termine
        ck_assert_int_eq(SELECTOR_SUCCESS, selector_select(o.s));
    }
    ck_assert_uint_eq(0, block_calls);

    owner_destroy(&o);
}
END_TEST

/** segundos de CLOCK_MONOTONIC, con fracción */
static double now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/**
 * apagado con una resolución abandonada en curso: resolv_shutdown espera a
 * que su thread termine (antes el proceso salía con el thread a mitad de
 * getaddrinfo y valgrind marcaba su TLS como "possibly lost").
 */
START_TEST(test_resolv_shutdown_waits_abandoned) {
    struct owner o;
    owner_init(&o);

    struct resolv_job *job = resolv_start(o.s, o.fds[0], &o, "localhost", htons(80));
    ck_assert_ptr_nonnull(job);
    resolv_abandon(job); // como socks5_destroy al apagar
    ck_assert(resolv_shutdown(WAIT_SECONDS));

    owner_destroy(&o);
}
END_TEST

/** sin threads vivos, resolv_shutdown vuelve enseguida */
START_TEST(test_resolv_shutdown_idle) {
    const double t0 = now();
    ck_assert(resolv_shutdown(5));
    ck_assert(now() - t0 < 1.0);
}
END_TEST

Suite *suite(void) {
    Suite *s  = suite_create("resolv");
    TCase *tc = tcase_create("resolv");
    tcase_set_timeout(tc, 3 * WAIT_SECONDS);

    tcase_add_test(tc, test_resolv_ipv4_literal);
    tcase_add_test(tc, test_resolv_ipv6_literal);
    tcase_add_test(tc, test_resolv_unknown_name);
    tcase_add_test(tc, test_resolv_abandon);
    tcase_add_test(tc, test_resolv_shutdown_waits_abandoned);
    tcase_add_test(tc, test_resolv_shutdown_idle);
    suite_add_tcase(s, tc);

    return s;
}

int main(void) {
    SRunner *sr = srunner_create(suite());
    srunner_run_all(sr, CK_NORMAL);
    const int failed = srunner_ntests_failed(sr);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
