/**
 * passive_test.c - sockets pasivos del servidor (IPv4, IPv6, ambos juntos)
 */
#include <arpa/inet.h>
#include <check.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

#include "passive.h"

/** puerto en el que quedó escuchando `fd' */
static unsigned short port_of(const int fd) {
    struct sockaddr_storage ss;
    socklen_t               len = sizeof(ss);
    ck_assert_int_eq(0, getsockname(fd, (struct sockaddr *)&ss, &len));
    return ss.ss_family == AF_INET6 ? ntohs(((struct sockaddr_in6 *)&ss)->sin6_port)
                                    : ntohs(((struct sockaddr_in *)&ss)->sin_port);
}

static int family_of(const int fd) {
    struct sockaddr_storage ss;
    socklen_t               len = sizeof(ss);
    ck_assert_int_eq(0, getsockname(fd, (struct sockaddr *)&ss, &len));
    return ss.ss_family;
}

/** un literal IPv4: escucha en IPv4, no bloqueante */
START_TEST(test_passive_ipv4) {
    const int fd = passive_socket("127.0.0.1", 0);
    ck_assert_int_ge(fd, 0);
    ck_assert_int_eq(AF_INET, family_of(fd));
    ck_assert_int_eq(O_NONBLOCK, fcntl(fd, F_GETFL, 0) & O_NONBLOCK);
    close(fd);
}
END_TEST

/** un literal IPv6: escucha en IPv6, solo IPv6 */
START_TEST(test_passive_ipv6) {
    const int fd = passive_socket("::1", 0);
    ck_assert_int_ge(fd, 0);
    ck_assert_int_eq(AF_INET6, family_of(fd));
    int       v6only = 0;
    socklen_t len    = sizeof(v6only);
    ck_assert_int_eq(0, getsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, &len));
    ck_assert_int_eq(1, v6only);
    close(fd);
}
END_TEST

/** "0.0.0.0" y "::" en el mismo puerto conviven (el default de -l) */
START_TEST(test_passive_both_same_port) {
    const int v4 = passive_socket("0.0.0.0", 0);
    ck_assert_int_ge(v4, 0);
    const int v6 = passive_socket("::", port_of(v4));
    ck_assert_int_ge(v6, 0);
    ck_assert_uint_eq(port_of(v4), port_of(v6));
    close(v4);
    close(v6);
}
END_TEST

/** algo que no es un literal: -1 con EINVAL */
START_TEST(test_passive_invalid) {
    errno = 0;
    ck_assert_int_eq(-1, passive_socket("localhost", 0));
    ck_assert_int_eq(EINVAL, errno);
}
END_TEST

Suite *suite(void) {
    Suite *s  = suite_create("passive");
    TCase *tc = tcase_create("passive");

    tcase_add_test(tc, test_passive_ipv4);
    tcase_add_test(tc, test_passive_ipv6);
    tcase_add_test(tc, test_passive_both_same_port);
    tcase_add_test(tc, test_passive_invalid);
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
