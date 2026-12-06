/**
 * auth_test.c - tests del parser de usuario/contraseña (RFC 1929 §2)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <check.h>

#include "auth.h"
#include "socks5.h"
#include "tests.h"

/** 01 04 "juan" 04 "1234" */
static const uint8_t JUAN[] = {
    0x01, 0x04, 'j', 'u', 'a', 'n', 0x04, '1', '2', '3', '4',
};

static void
fill(buffer *b, uint8_t *raw, const size_t size,
     const uint8_t *data, const size_t n) {
    buffer_init(b, size, raw);
    memcpy(buffer_write_ptr(b, &(size_t){0}), data, n);
    buffer_write_adv(b, n);
}

START_TEST (test_auth_valid_whole_done) {
    uint8_t raw[32]; buffer b;
    fill(&b, raw, N(raw), JUAN, N(JUAN));
    struct auth_parser p;
    auth_parser_init(&p);
    bool errored = false;
    ck_assert_uint_eq(auth_done, auth_consume(&b, &p, &errored));
}
END_TEST

START_TEST (test_auth_valid_whole_not_errored) {
    uint8_t raw[32]; buffer b;
    fill(&b, raw, N(raw), JUAN, N(JUAN));
    struct auth_parser p;
    auth_parser_init(&p);
    bool errored = false;
    const enum auth_state st = auth_consume(&b, &p, &errored);
    ck_assert(auth_is_done(st, &errored));
    ck_assert(!errored);
}
END_TEST

START_TEST (test_auth_valid_whole_uname) {
    uint8_t raw[32]; buffer b;
    fill(&b, raw, N(raw), JUAN, N(JUAN));
    struct auth_parser p;
    auth_parser_init(&p);
    auth_consume(&b, &p, NULL);
    ck_assert_str_eq("juan", (const char *) p.uname);
}
END_TEST

START_TEST (test_auth_valid_whole_passwd) {
    uint8_t raw[32]; buffer b;
    fill(&b, raw, N(raw), JUAN, N(JUAN));
    struct auth_parser p;
    auth_parser_init(&p);
    auth_consume(&b, &p, NULL);
    ck_assert_str_eq("1234", (const char *) p.passwd);
}
END_TEST

START_TEST (test_auth_valid_whole_lengths) {
    uint8_t raw[32]; buffer b;
    fill(&b, raw, N(raw), JUAN, N(JUAN));
    struct auth_parser p;
    auth_parser_init(&p);
    auth_consume(&b, &p, NULL);
    ck_assert_uint_eq(4, p.ulen);
    ck_assert_uint_eq(4, p.plen);
}
END_TEST

START_TEST (test_auth_nul_inside_uname_is_kept) {
    // regresión: UNAME = "juan\0xxx" (ULEN 8). El parser guarda los 8
    // octetos y el largo; quien compara no debe cortar en el 0x00.
    const uint8_t data[] = {
        0x01, 0x08, 'j', 'u', 'a', 'n', 0x00, 'x', 'x', 'x', 0x04, '1', '2', '3', '4',
    };
    uint8_t raw[32]; buffer b;
    fill(&b, raw, N(raw), data, N(data));
    struct auth_parser p;
    auth_parser_init(&p);
    ck_assert_uint_eq(auth_done, auth_consume(&b, &p, NULL));
    ck_assert_uint_eq(8, p.ulen);
    ck_assert_uint_eq(0,   p.uname[4]);
    ck_assert_uint_eq('x', p.uname[7]);
}
END_TEST

START_TEST (test_auth_valid_whole_consumes_all) {
    uint8_t raw[32]; buffer b;
    fill(&b, raw, N(raw), JUAN, N(JUAN));
    struct auth_parser p;
    auth_parser_init(&p);
    auth_consume(&b, &p, NULL);
    ck_assert(!buffer_can_read(&b));
}
END_TEST

START_TEST (test_auth_leaves_following_bytes) {
    // credenciales seguidas del principio de un request SOCKS (pipelining):
    // el parser para en auth_done y deja el resto en el buffer.
    uint8_t data[N(JUAN) + 3];
    memcpy(data, JUAN, N(JUAN));
    data[N(JUAN) + 0] = 0x05;
    data[N(JUAN) + 1] = 0x01;
    data[N(JUAN) + 2] = 0x00;
    uint8_t raw[32]; buffer b;
    fill(&b, raw, N(raw), data, N(data));
    struct auth_parser p;
    auth_parser_init(&p);
    ck_assert_uint_eq(auth_done, auth_consume(&b, &p, NULL));
    size_t left;
    const uint8_t *ptr = buffer_read_ptr(&b, &left);
    ck_assert_uint_eq(3, left);
    ck_assert_uint_eq(0x05, ptr[0]);
}
END_TEST

START_TEST (test_auth_byte_by_byte_not_done_early) {
    struct auth_parser p;
    auth_parser_init(&p);
    for(size_t i = 0; i < N(JUAN) - 1; i++) {
        const enum auth_state st = auth_parser_feed(&p, JUAN[i]);
        ck_assert(!auth_is_done(st, NULL));
    }
}
END_TEST

START_TEST (test_auth_byte_by_byte_done_on_last) {
    struct auth_parser p;
    auth_parser_init(&p);
    enum auth_state st = auth_version;
    for(size_t i = 0; i < N(JUAN); i++) {
        st = auth_parser_feed(&p, JUAN[i]);
    }
    ck_assert_uint_eq(auth_done, st);
}
END_TEST

START_TEST (test_auth_byte_by_byte_fields) {
    struct auth_parser p;
    auth_parser_init(&p);
    for(size_t i = 0; i < N(JUAN); i++) {
        auth_parser_feed(&p, JUAN[i]);
    }
    ck_assert_str_eq("juan", (const char *) p.uname);
    ck_assert_str_eq("1234", (const char *) p.passwd);
}
END_TEST

START_TEST (test_auth_fragmented_two_recv) {
    // llega partido en medio del nombre: dos llamadas a auth_consume con
    // el mismo parser.
    uint8_t raw[32]; buffer b;
    struct auth_parser p;
    auth_parser_init(&p);

    fill(&b, raw, N(raw), JUAN, 4);                   // 01 04 'j' 'u'
    ck_assert_uint_eq(auth_uname, auth_consume(&b, &p, NULL));

    fill(&b, raw, N(raw), JUAN + 4, N(JUAN) - 4);     // 'a' 'n' 04 "1234"
    ck_assert_uint_eq(auth_done, auth_consume(&b, &p, NULL));
    ck_assert_str_eq("juan", (const char *) p.uname);
    ck_assert_str_eq("1234", (const char *) p.passwd);
}
END_TEST

START_TEST (test_auth_wrong_version) {
    // VER=05 (la de SOCKS) no es la del subprotocolo
    struct auth_parser p;
    auth_parser_init(&p);
    ck_assert_uint_eq(auth_error_unsupported_version,
                      auth_parser_feed(&p, SOCKS5_VERSION));
}
END_TEST

START_TEST (test_auth_wrong_version_is_errored) {
    struct auth_parser p;
    auth_parser_init(&p);
    const enum auth_state st = auth_parser_feed(&p, 0x05);
    bool errored = false;
    ck_assert(auth_is_done(st, &errored));
    ck_assert(errored);
}
END_TEST

START_TEST (test_auth_empty_uname) {
    const uint8_t data[] = { 0x01, 0x00 };
    uint8_t raw[32]; buffer b;
    fill(&b, raw, N(raw), data, N(data));
    struct auth_parser p;
    auth_parser_init(&p);
    bool errored = false;
    ck_assert_uint_eq(auth_error_empty_field, auth_consume(&b, &p, &errored));
    ck_assert(errored);
}
END_TEST

START_TEST (test_auth_empty_passwd) {
    const uint8_t data[] = { 0x01, 0x04, 'j', 'u', 'a', 'n', 0x00 };
    uint8_t raw[32]; buffer b;
    fill(&b, raw, N(raw), data, N(data));
    struct auth_parser p;
    auth_parser_init(&p);
    bool errored = false;
    ck_assert_uint_eq(auth_error_empty_field, auth_consume(&b, &p, &errored));
    ck_assert(errored);
}
END_TEST

START_TEST (test_auth_max_length_fields) {
    // ULEN = PLEN = 255: el máximo que entra en un byte
    uint8_t data[3 + 255 + 255];
    size_t  i = 0;
    data[i++] = 0x01;
    data[i++] = 0xFF;
    memset(data + i, 'u', 255); i += 255;
    data[i++] = 0xFF;
    memset(data + i, 'p', 255); i += 255;

    struct auth_parser p;
    auth_parser_init(&p);
    enum auth_state st = auth_version;
    for(size_t k = 0; k < N(data); k++) {
        st = auth_parser_feed(&p, data[k]);
    }
    ck_assert_uint_eq(auth_done, st);
    ck_assert_uint_eq(255, strlen((const char *) p.uname));
    ck_assert_uint_eq(255, strlen((const char *) p.passwd));
    ck_assert_int_eq('u', p.uname[254]);
    ck_assert_int_eq('p', p.passwd[254]);
}
END_TEST

START_TEST (test_auth_done_ignores_more_bytes) {
    struct auth_parser p;
    auth_parser_init(&p);
    for(size_t i = 0; i < N(JUAN); i++) {
        auth_parser_feed(&p, JUAN[i]);
    }
    ck_assert_uint_eq(auth_done, auth_parser_feed(&p, 0x05));
    ck_assert_str_eq("juan", (const char *) p.uname);
}
END_TEST

START_TEST (test_auth_init_resets) {
    struct auth_parser p;
    auth_parser_init(&p);
    for(size_t i = 0; i < N(JUAN); i++) {
        auth_parser_feed(&p, JUAN[i]);
    }
    auth_parser_init(&p);
    ck_assert_uint_eq(auth_ulen, auth_parser_feed(&p, 0x01));
}
END_TEST

START_TEST (test_auth_marshall_success) {
    uint8_t raw[8]; buffer b;
    buffer_init(&b, N(raw), raw);
    ck_assert_int_eq(2, auth_marshall(&b, SOCKS5_USERPASS_SUCCESS));
    size_t n;
    const uint8_t *ptr = buffer_read_ptr(&b, &n);
    ck_assert_uint_eq(2, n);
    ck_assert_uint_eq(0x01, ptr[0]);
    ck_assert_uint_eq(0x00, ptr[1]);
}
END_TEST

START_TEST (test_auth_marshall_failure) {
    uint8_t raw[8]; buffer b;
    buffer_init(&b, N(raw), raw);
    auth_marshall(&b, SOCKS5_USERPASS_FAILURE);
    size_t n;
    const uint8_t *ptr = buffer_read_ptr(&b, &n);
    ck_assert_uint_eq(0x01, ptr[0]);
    ck_assert_uint_eq(0x01, ptr[1]);
}
END_TEST

START_TEST (test_auth_marshall_no_space) {
    uint8_t raw[1]; buffer b;
    buffer_init(&b, N(raw), raw);
    ck_assert_int_eq(-1, auth_marshall(&b, SOCKS5_USERPASS_SUCCESS));
    ck_assert(!buffer_can_read(&b));
}
END_TEST

Suite *
suite(void) {
    Suite *s  = suite_create("auth");
    TCase *tc = tcase_create("auth");

    tcase_add_test(tc, test_auth_valid_whole_done);
    tcase_add_test(tc, test_auth_valid_whole_not_errored);
    tcase_add_test(tc, test_auth_valid_whole_uname);
    tcase_add_test(tc, test_auth_valid_whole_passwd);
    tcase_add_test(tc, test_auth_valid_whole_lengths);
    tcase_add_test(tc, test_auth_nul_inside_uname_is_kept);
    tcase_add_test(tc, test_auth_valid_whole_consumes_all);
    tcase_add_test(tc, test_auth_leaves_following_bytes);
    tcase_add_test(tc, test_auth_byte_by_byte_not_done_early);
    tcase_add_test(tc, test_auth_byte_by_byte_done_on_last);
    tcase_add_test(tc, test_auth_byte_by_byte_fields);
    tcase_add_test(tc, test_auth_fragmented_two_recv);
    tcase_add_test(tc, test_auth_wrong_version);
    tcase_add_test(tc, test_auth_wrong_version_is_errored);
    tcase_add_test(tc, test_auth_empty_uname);
    tcase_add_test(tc, test_auth_empty_passwd);
    tcase_add_test(tc, test_auth_max_length_fields);
    tcase_add_test(tc, test_auth_done_ignores_more_bytes);
    tcase_add_test(tc, test_auth_init_resets);
    tcase_add_test(tc, test_auth_marshall_success);
    tcase_add_test(tc, test_auth_marshall_failure);
    tcase_add_test(tc, test_auth_marshall_no_space);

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
