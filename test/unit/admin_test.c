#include <stdlib.h>
#include <string.h>
#include <check.h>

#include "admin.h"
#include "config.h"
#include "tests.h"

#define FAKE_USERS_MAX 3

static char   fake_names[FAKE_USERS_MAX][ADMIN_ARG_MAX + 1];
static char   fake_passes[FAKE_USERS_MAX][ADMIN_ARG_MAX + 1];
static size_t fake_count;

static int
fake_find(const char *name) {
    for(size_t i = 0; i < fake_count; i++) {
        if(0 == strcmp(fake_names[i], name)) {
            return (int) i;
        }
    }
    return -1;
}

static enum admin_user_result
fake_add(const char *name, const char *pass) {
    if(fake_find(name) >= 0) {
        return ADMIN_USER_EXISTS;
    }
    if(fake_count == FAKE_USERS_MAX) {
        return ADMIN_USER_FULL;
    }
    strcpy(fake_names[fake_count], name);
    strcpy(fake_passes[fake_count], pass);
    fake_count++;
    return ADMIN_USER_OK;
}

static enum admin_user_result
fake_del(const char *name) {
    const int i = fake_find(name);
    if(i < 0) {
        return ADMIN_USER_NOT_FOUND;
    }
    fake_count--;
    memmove(fake_names[i], fake_names[fake_count], sizeof(fake_names[i]));
    memmove(fake_passes[i], fake_passes[fake_count], sizeof(fake_passes[i]));
    return ADMIN_USER_OK;
}

static enum admin_user_result
fake_passwd(const char *name, const char *pass) {
    const int i = fake_find(name);
    if(i < 0) {
        return ADMIN_USER_NOT_FOUND;
    }
    strcpy(fake_passes[i], pass);
    return ADMIN_USER_OK;
}

static bool
fake_user_at(const size_t i, const char **name) {
    if(i >= fake_count) {
        return false;
    }
    *name = fake_names[i];
    return true;
}

static bool
fake_metric_at(const size_t i, const char **name, unsigned long long *value) {
    static const char *const names[] = {
        "historic_connections", "current_connections", "bytes_transferred",
    };
    static const unsigned long long values[] = { 10, 2, 123456789012ULL };
    if(i >= N(names)) {
        return false;
    }
    *name  = names[i];
    *value = values[i];
    return true;
}

static const struct admin_ops fake_ops = {
    .user_add    = fake_add,
    .user_del    = fake_del,
    .user_passwd = fake_passwd,
    .user_at     = fake_user_at,
    .metric_at   = fake_metric_at,
};

static const struct admin_ops no_ops = { 0 };

static const struct admin_server server = {
    .ops  = &fake_ops,
    .user = "admin",
    .pass = "secreto",
};

static const struct admin_server server_without_ops = {
    .ops  = &no_ops,
    .user = "admin",
    .pass = "secreto",
};

static const struct admin_server server_without_credential = {
    .ops  = &fake_ops,
    .user = NULL,
    .pass = NULL,
};

static char out[4096];

static const char *
drain(struct admin_session *s, buffer *wb) {
    size_t len = 0;
    size_t n;

    for(;;) {
        const uint8_t *ptr = buffer_read_ptr(wb, &n);
        ck_assert_uint_lt(len + n, sizeof(out));
        memcpy(out + len, ptr, n);
        len += n;
        buffer_read_adv(wb, (ssize_t) n);
        if(!admin_session_pending(s)) {
            break;
        }
        admin_session_continue(s, wb);
    }
    out[len] = '\0';
    return out;
}

static const char *
run_on(struct admin_session *s, buffer *wb, const char *line) {
    struct admin_parser p;
    admin_parser_init(&p);
    for(size_t i = 0; line[i] != '\0'; i++) {
        admin_parser_feed(&p, (uint8_t) line[i]);
    }
    ck_assert(admin_is_done(p.state, NULL));
    admin_session_execute(s, &p, wb);
    return drain(s, wb);
}

static uint8_t             raw[ADMIN_LINE_MAX];
static buffer              wb;
static struct admin_session session;

static void
setup_with(const struct admin_server *srv) {
    fake_count = 0;
    buffer_init(&wb, N(raw), raw);
    admin_session_init(&session, srv);
}

static const char *
run(const char *line) {
    return run_on(&session, &wb, line);
}

static void
login(void) {
    ck_assert_str_eq("+OK autenticado\r\n", run("AUTH admin secreto\r\n"));
}

START_TEST (test_admin_greeting) {
    setup_with(&server);
    admin_session_greet(&session, &wb);
    ck_assert_str_eq("+OK socks5d admin v1\r\n", drain(&session, &wb));
}
END_TEST

START_TEST (test_admin_command_before_auth) {
    setup_with(&server);
    ck_assert_str_eq("-ERR 401 no autenticado\r\n", run("CONFIG\r\n"));
}
END_TEST

START_TEST (test_admin_auth_ok) {
    setup_with(&server);
    login();
    ck_assert(session.authenticated);
}
END_TEST

START_TEST (test_admin_auth_wrong_password) {
    setup_with(&server);
    ck_assert_str_eq("-ERR 403 credenciales invalidas\r\n",
                     run("AUTH admin otra\r\n"));
}
END_TEST

START_TEST (test_admin_auth_first_failure_keeps_open) {
    setup_with(&server);
    run("AUTH admin otra\r\n");
    ck_assert(!session.closing);
}
END_TEST

START_TEST (test_admin_auth_closes_after_attempts) {
    setup_with(&server);
    for(unsigned i = 0; i < ADMIN_AUTH_ATTEMPTS; i++) {
        run("AUTH admin otra\r\n");
    }
    ck_assert(session.closing);
}
END_TEST

START_TEST (test_admin_auth_attempts_count_after_success) {
    setup_with(&server);
    for(unsigned i = 1; i < ADMIN_AUTH_ATTEMPTS; i++) {
        run("AUTH admin otra\r\n");
    }
    login();
    run("AUTH admin otra\r\n");
    ck_assert(session.closing);
}
END_TEST

START_TEST (test_admin_failed_auth_logs_out) {
    setup_with(&server);
    login();
    run("AUTH admin otra\r\n");
    ck_assert_str_eq("-ERR 401 no autenticado\r\n", run("CONFIG\r\n"));
}
END_TEST

START_TEST (test_admin_auth_without_credential) {
    setup_with(&server_without_credential);
    ck_assert_str_eq("-ERR 403 credenciales invalidas\r\n",
                     run("AUTH admin secreto\r\n"));
}
END_TEST

START_TEST (test_admin_quit) {
    setup_with(&server);
    ck_assert_str_eq("+OK chau\r\n", run("QUIT\r\n"));
}
END_TEST

START_TEST (test_admin_quit_closes) {
    setup_with(&server);
    run("QUIT\r\n");
    ck_assert(session.closing);
}
END_TEST

START_TEST (test_admin_adduser_ok) {
    setup_with(&server);
    login();
    ck_assert_str_eq("+OK\r\n", run("ADDUSER juan 1234\r\n"));
}
END_TEST

START_TEST (test_admin_adduser_adds) {
    setup_with(&server);
    login();
    run("ADDUSER juan 1234\r\n");
    ck_assert_uint_eq(1, fake_count);
}
END_TEST

START_TEST (test_admin_adduser_exists) {
    setup_with(&server);
    login();
    run("ADDUSER juan 1234\r\n");
    ck_assert_str_eq("-ERR 409 el usuario ya existe\r\n",
                     run("ADDUSER juan 5678\r\n"));
}
END_TEST

START_TEST (test_admin_adduser_full) {
    setup_with(&server);
    login();
    run("ADDUSER a 1\r\n");
    run("ADDUSER b 1\r\n");
    run("ADDUSER c 1\r\n");
    ck_assert_str_eq("-ERR 507 tabla de usuarios llena\r\n",
                     run("ADDUSER d 1\r\n"));
}
END_TEST

START_TEST (test_admin_deluser_missing) {
    setup_with(&server);
    login();
    ck_assert_str_eq("-ERR 404 usuario inexistente\r\n",
                     run("DELUSER juan\r\n"));
}
END_TEST

START_TEST (test_admin_passwd_ok) {
    setup_with(&server);
    login();
    run("ADDUSER juan 1234\r\n");
    ck_assert_str_eq("+OK\r\n", run("PASSWD juan 5678\r\n"));
}
END_TEST

START_TEST (test_admin_passwd_changes) {
    setup_with(&server);
    login();
    run("ADDUSER juan 1234\r\n");
    run("PASSWD juan 5678\r\n");
    ck_assert_str_eq("5678", fake_passes[0]);
}
END_TEST

START_TEST (test_admin_users_unavailable) {
    setup_with(&server_without_ops);
    login();
    ck_assert_str_eq("-ERR 503 operacion no disponible\r\n", run("USERS\r\n"));
}
END_TEST

START_TEST (test_admin_stats_unavailable) {
    setup_with(&server_without_ops);
    login();
    ck_assert_str_eq("-ERR 503 operacion no disponible\r\n", run("STATS\r\n"));
}
END_TEST

START_TEST (test_admin_adduser_unavailable) {
    setup_with(&server_without_ops);
    login();
    ck_assert_str_eq("-ERR 503 operacion no disponible\r\n",
                     run("ADDUSER juan 1234\r\n"));
}
END_TEST

START_TEST (test_admin_users_multiline) {
    setup_with(&server);
    login();
    run("ADDUSER juan 1234\r\n");
    run("ADDUSER ana 5678\r\n");
    ck_assert_str_eq("+OK\r\njuan\r\nana\r\n.\r\n", run("USERS\r\n"));
}
END_TEST

START_TEST (test_admin_users_empty) {
    setup_with(&server);
    login();
    ck_assert_str_eq("+OK\r\n.\r\n", run("USERS\r\n"));
}
END_TEST

START_TEST (test_admin_dot_stuffing) {
    setup_with(&server);
    login();
    run("ADDUSER .oculto 1234\r\n");
    ck_assert_str_eq("+OK\r\n..oculto\r\n.\r\n", run("USERS\r\n"));
}
END_TEST

START_TEST (test_admin_stats_multiline) {
    setup_with(&server);
    login();
    ck_assert_str_eq("+OK\r\n"
                     "historic_connections 10\r\n"
                     "current_connections 2\r\n"
                     "bytes_transferred 123456789012\r\n"
                     ".\r\n", run("STATS\r\n"));
}
END_TEST

START_TEST (test_admin_config_multiline) {
    setup_with(&server);
    login();
    run("SET buffer_size 8192\r\n");
    run("SET linger_timeout 3\r\n");
    run("SET connect_timeout 7\r\n");
    run("SET idle_timeout 30\r\n");
    ck_assert_str_eq("+OK\r\nbuffer_size 8192\r\nlinger_timeout 3\r\nconnect_timeout 7\r\n"
                     "idle_timeout 30\r\n.\r\n",
                     run("CONFIG\r\n"));
}
END_TEST

START_TEST (test_admin_set_ok) {
    setup_with(&server);
    login();
    ck_assert_str_eq("+OK\r\n", run("SET buffer_size 8192\r\n"));
}
END_TEST

START_TEST (test_admin_set_applies) {
    setup_with(&server);
    login();
    run("SET buffer_size 8192\r\n");
    ck_assert_uint_eq(8192, config_get(CONFIG_BUFFER_SIZE));
}
END_TEST

START_TEST (test_admin_set_out_of_range) {
    setup_with(&server);
    login();
    ck_assert_str_eq("-ERR 422 valor invalido o fuera de rango\r\n",
                     run("SET linger_timeout 10\r\n"));
}
END_TEST

START_TEST (test_admin_set_unknown_key) {
    setup_with(&server);
    login();
    ck_assert_str_eq("-ERR 404 clave de configuracion inexistente\r\n",
                     run("SET timeout 3\r\n"));
}
END_TEST

START_TEST (test_admin_unknown_command) {
    setup_with(&server);
    ck_assert_str_eq("-ERR 400 comando desconocido\r\n", run("FOO\r\n"));
}
END_TEST

START_TEST (test_admin_wrong_arguments) {
    setup_with(&server);
    ck_assert_str_eq("-ERR 400 cantidad de argumentos incorrecta\r\n",
                     run("AUTH admin\r\n"));
}
END_TEST

START_TEST (test_admin_line_too_long) {
    char line[ADMIN_LINE_MAX + 10];
    memset(line, 'x', sizeof(line));
    line[sizeof(line) - 2] = '\n';
    line[sizeof(line) - 1] = '\0';

    setup_with(&server);
    ck_assert_str_eq("-ERR 413 linea demasiado larga\r\n", run(line));
}
END_TEST

START_TEST (test_admin_listing_by_parts) {
    uint8_t              small_raw[32];
    buffer               small;
    struct admin_session s;
    static const char   *names[] = { "usuario_uno", "usuario_dos", "usuario_tres" };

    setup_with(&server);
    for(size_t i = 0; i < N(names); i++) {
        fake_add(names[i], "x");
    }
    buffer_init(&small, N(small_raw), small_raw);
    admin_session_init(&s, &server);
    run_on(&s, &small, "AUTH admin secreto\r\n");
    ck_assert_str_eq("+OK\r\nusuario_uno\r\nusuario_dos\r\nusuario_tres\r\n.\r\n",
                     run_on(&s, &small, "USERS\r\n"));
}
END_TEST

Suite *
suite(void) {
    Suite *s  = suite_create("admin");
    TCase *tc = tcase_create("admin");

    tcase_add_test(tc, test_admin_greeting);
    tcase_add_test(tc, test_admin_command_before_auth);
    tcase_add_test(tc, test_admin_auth_ok);
    tcase_add_test(tc, test_admin_auth_wrong_password);
    tcase_add_test(tc, test_admin_auth_first_failure_keeps_open);
    tcase_add_test(tc, test_admin_auth_closes_after_attempts);
    tcase_add_test(tc, test_admin_auth_attempts_count_after_success);
    tcase_add_test(tc, test_admin_failed_auth_logs_out);
    tcase_add_test(tc, test_admin_auth_without_credential);
    tcase_add_test(tc, test_admin_quit);
    tcase_add_test(tc, test_admin_quit_closes);
    tcase_add_test(tc, test_admin_adduser_ok);
    tcase_add_test(tc, test_admin_adduser_adds);
    tcase_add_test(tc, test_admin_adduser_exists);
    tcase_add_test(tc, test_admin_adduser_full);
    tcase_add_test(tc, test_admin_deluser_missing);
    tcase_add_test(tc, test_admin_passwd_ok);
    tcase_add_test(tc, test_admin_passwd_changes);
    tcase_add_test(tc, test_admin_users_unavailable);
    tcase_add_test(tc, test_admin_stats_unavailable);
    tcase_add_test(tc, test_admin_adduser_unavailable);
    tcase_add_test(tc, test_admin_users_multiline);
    tcase_add_test(tc, test_admin_users_empty);
    tcase_add_test(tc, test_admin_dot_stuffing);
    tcase_add_test(tc, test_admin_stats_multiline);
    tcase_add_test(tc, test_admin_config_multiline);
    tcase_add_test(tc, test_admin_set_ok);
    tcase_add_test(tc, test_admin_set_applies);
    tcase_add_test(tc, test_admin_set_out_of_range);
    tcase_add_test(tc, test_admin_set_unknown_key);
    tcase_add_test(tc, test_admin_unknown_command);
    tcase_add_test(tc, test_admin_wrong_arguments);
    tcase_add_test(tc, test_admin_line_too_long);
    tcase_add_test(tc, test_admin_listing_by_parts);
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
