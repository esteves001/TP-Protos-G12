/**
 * log_test.c - formato de la línea del registro de acceso (log.c)
 */
#include <arpa/inet.h>
#include <check.h>
#include <stdlib.h>
#include <string.h>

#include "log.h"

/** 2026-12-06T18:00:00Z */
#define WHEN ((time_t)1796580000)

static struct sockaddr_in client4(const char *ip, const unsigned short port) {
    struct sockaddr_in in;
    memset(&in, 0, sizeof(in));
    in.sin_family = AF_INET;
    in.sin_port   = htons(port);
    ck_assert_int_eq(1, inet_pton(AF_INET, ip, &in.sin_addr));
    return in;
}

static struct sockaddr_in6 client6(const char *ip, const unsigned short port) {
    struct sockaddr_in6 in6;
    memset(&in6, 0, sizeof(in6));
    in6.sin6_family = AF_INET6;
    in6.sin6_port   = htons(port);
    ck_assert_int_eq(1, inet_pton(AF_INET6, ip, &in6.sin6_addr));
    return in6;
}

static struct request req_fqdn(const char *name, const unsigned short port) {
    struct request r;
    memset(&r, 0, sizeof(r));
    r.cmd       = SOCKS5_CMD_CONNECT;
    r.atyp      = SOCKS5_ATYP_DOMAINNAME;
    r.dest_port = htons(port);
    strcpy(r.dest_addr.fqdn, name);
    return r;
}

static struct request req_ipv4(const char *ip, const unsigned short port) {
    struct request r;
    memset(&r, 0, sizeof(r));
    r.cmd            = SOCKS5_CMD_CONNECT;
    r.atyp           = SOCKS5_ATYP_IPV4;
    r.dest_port      = htons(port);
    r.dest_addr.ipv4 = client4(ip, port);
    return r;
}

static struct request req_ipv6(const char *ip, const unsigned short port) {
    struct request r;
    memset(&r, 0, sizeof(r));
    r.cmd            = SOCKS5_CMD_CONNECT;
    r.atyp           = SOCKS5_ATYP_IPV6;
    r.dest_port      = htons(port);
    r.dest_addr.ipv6 = client6(ip, port);
    return r;
}

static char line[LOG_ACCESS_LINE_MAX + 1];

static int format(const struct sockaddr *client, const char *user, const struct request *req,
                  const enum socks5_rep rep) {
    return log_access_format(line, sizeof(line), WHEN, client, user, req, rep);
}

/** el caso típico: curl --socks5-hostname juan:1234@ a example.com */
START_TEST(test_log_fqdn_ipv4_client) {
    const struct sockaddr_in c = client4("127.0.0.1", 54321);
    const struct request     r = req_fqdn("example.com", 80);
    const int n = format((const struct sockaddr *)&c, "juan", &r, SOCKS5_REP_SUCCEEDED);
    ck_assert_str_eq("2026-12-06T18:00:00Z\tjuan\tA\t127.0.0.1\t54321\texample.com\t80\t0", line);
    ck_assert_int_eq((int)strlen(line), n);
}
END_TEST

/** sin autenticación (método 00) el usuario es `-' */
START_TEST(test_log_no_user) {
    const struct sockaddr_in c = client4("10.0.0.7", 40000);
    const struct request     r = req_fqdn("example.com", 443);
    format((const struct sockaddr *)&c, "", &r, SOCKS5_REP_SUCCEEDED);
    ck_assert_str_eq("2026-12-06T18:00:00Z\t-\tA\t10.0.0.7\t40000\texample.com\t443\t0", line);
    format((const struct sockaddr *)&c, NULL, &r, SOCKS5_REP_SUCCEEDED);
    ck_assert_str_eq("2026-12-06T18:00:00Z\t-\tA\t10.0.0.7\t40000\texample.com\t443\t0", line);
}
END_TEST

START_TEST(test_log_ipv6_client) {
    const struct sockaddr_in6 c = client6("::1", 5000);
    const struct request      r = req_fqdn("example.com", 80);
    format((const struct sockaddr *)&c, "juan", &r, SOCKS5_REP_SUCCEEDED);
    ck_assert_str_eq("2026-12-06T18:00:00Z\tjuan\tA\t::1\t5000\texample.com\t80\t0", line);
}
END_TEST

/** ATYP 01: el destino es la IP literal que mandó el cliente */
START_TEST(test_log_ipv4_dest) {
    const struct sockaddr_in c = client4("127.0.0.1", 1);
    const struct request     r = req_ipv4("1.1.1.1", 80);
    format((const struct sockaddr *)&c, "juan", &r, SOCKS5_REP_SUCCEEDED);
    ck_assert_str_eq("2026-12-06T18:00:00Z\tjuan\tA\t127.0.0.1\t1\t1.1.1.1\t80\t0", line);
}
END_TEST

/** ATYP 04 */
START_TEST(test_log_ipv6_dest) {
    const struct sockaddr_in c = client4("127.0.0.1", 1);
    const struct request     r = req_ipv6("2001:db8::1", 8080);
    format((const struct sockaddr *)&c, "juan", &r, SOCKS5_REP_SUCCEEDED);
    ck_assert_str_eq("2026-12-06T18:00:00Z\tjuan\tA\t127.0.0.1\t1\t2001:db8::1\t8080\t0", line);
}
END_TEST

/** REP distinto de 00 va en decimal */
START_TEST(test_log_rep_failed) {
    const struct sockaddr_in c = client4("127.0.0.1", 1);
    const struct request     r = req_fqdn("no-existe.invalid", 80);
    format((const struct sockaddr *)&c, "juan", &r, SOCKS5_REP_HOST_UNREACHABLE);
    ck_assert_str_eq("2026-12-06T18:00:00Z\tjuan\tA\t127.0.0.1\t1\tno-existe.invalid\t80\t4", line);
}
END_TEST

/** ATYP desconocido (REP 08): el parser no leyó DST.ADDR ni DST.PORT */
START_TEST(test_log_unknown_atyp) {
    const struct sockaddr_in c = client4("127.0.0.1", 1);
    struct request           r;
    memset(&r, 0, sizeof(r));
    r.cmd  = SOCKS5_CMD_CONNECT;
    r.atyp = 0x05;
    format((const struct sockaddr *)&c, "juan", &r, SOCKS5_REP_ATYP_NOT_SUPPORTED);
    ck_assert_str_eq("2026-12-06T18:00:00Z\tjuan\tA\t127.0.0.1\t1\t-\t0\t8", line);
}
END_TEST

/** un FQDN con `\n' o tabs no puede inventar líneas ni campos */
START_TEST(test_log_fqdn_control_chars_escaped) {
    const struct sockaddr_in c = client4("127.0.0.1", 1);
    const struct request     r = req_fqdn("a\nb\tc d\x7f", 80);
    format((const struct sockaddr *)&c, "juan", &r, SOCKS5_REP_HOST_UNREACHABLE);
    ck_assert_str_eq("2026-12-06T18:00:00Z\tjuan\tA\t127.0.0.1\t1\ta?b?c?d?\t80\t4", line);
}
END_TEST

/** la fecha es UTC: la época es 1970-01-01T00:00:00Z */
START_TEST(test_log_date_is_utc) {
    const struct sockaddr_in c = client4("127.0.0.1", 1);
    const struct request     r = req_fqdn("example.com", 80);
    log_access_format(line, sizeof(line), 0, (const struct sockaddr *)&c, "juan", &r,
                      SOCKS5_REP_SUCCEEDED);
    ck_assert_str_eq("1970-01-01T00:00:00Z\tjuan\tA\t127.0.0.1\t1\texample.com\t80\t0", line);
}
END_TEST

/** el FQDN más largo (255) con el usuario más largo (255) entra en LOG_ACCESS_LINE_MAX */
START_TEST(test_log_max_fields_fit) {
    const struct sockaddr_in6 c = client6("ffff:ffff:ffff:ffff:ffff:ffff:255.255.255.255", 65535);
    char                      user[256], name[256];
    memset(user, 'u', 255);
    user[255] = '\0';
    memset(name, 'n', 255);
    name[255] = '\0';
    const struct request r = req_fqdn(name, 65535);
    const int n = format((const struct sockaddr *)&c, user, &r, SOCKS5_REP_ATYP_NOT_SUPPORTED);
    ck_assert_int_gt(n, 0);
    ck_assert_int_le(n, LOG_ACCESS_LINE_MAX);
}
END_TEST

/** un buffer chico da -1 y no se escribe de más */
START_TEST(test_log_small_buffer) {
    const struct sockaddr_in c = client4("127.0.0.1", 1);
    const struct request     r = req_fqdn("example.com", 80);
    char                     small[16];
    memset(small, 'x', sizeof(small));
    const int n = log_access_format(small, 8, WHEN, (const struct sockaddr *)&c, "juan", &r,
                                    SOCKS5_REP_SUCCEEDED);
    ck_assert_int_eq(-1, n);
    ck_assert_int_eq('x', small[8]);
}
END_TEST

Suite *suite(void) {
    Suite *s  = suite_create("log");
    TCase *tc = tcase_create("log");

    tcase_add_test(tc, test_log_fqdn_ipv4_client);
    tcase_add_test(tc, test_log_no_user);
    tcase_add_test(tc, test_log_ipv6_client);
    tcase_add_test(tc, test_log_ipv4_dest);
    tcase_add_test(tc, test_log_ipv6_dest);
    tcase_add_test(tc, test_log_rep_failed);
    tcase_add_test(tc, test_log_unknown_atyp);
    tcase_add_test(tc, test_log_fqdn_control_chars_escaped);
    tcase_add_test(tc, test_log_date_is_utc);
    tcase_add_test(tc, test_log_max_fields_fit);
    tcase_add_test(tc, test_log_small_buffer);
    suite_add_tcase(s, tc);

    return s;
}

int main(void) {
    int      number_failed;
    SRunner *sr = srunner_create(suite());

    srunner_run_all(sr, CK_NORMAL);
    number_failed = srunner_ntests_failed(sr);
    srunner_free(sr);
    return (number_failed == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
