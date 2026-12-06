/**
 * users_test.c - tests de la tabla de usuarios (users.c)
 *
 * Cada caso arranca con `users_init' para no depender del orden ni del
 * aislamiento por fork de libcheck (tiene que pasar con CK_FORK=no).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <check.h>

#include "users.h"
#include "tests.h"

static void
setup(void) {
    users_init();
}

/** users_check con C strings, para los casos sin 0x00 adentro */
static bool
check(const char *name, const char *pass) {
    return users_check((const uint8_t *) name, strlen(name),
                       (const uint8_t *) pass, strlen(pass));
}

START_TEST (test_users_empty_count) {
    ck_assert_uint_eq(0, users_count());
}
END_TEST

START_TEST (test_users_empty_check_fails) {
    ck_assert(!check("juan", "1234"));
}
END_TEST

START_TEST (test_users_add_ok) {
    ck_assert_int_eq(ADMIN_USER_OK, users_add("juan", "1234"));
}
END_TEST

START_TEST (test_users_add_counts) {
    users_add("juan", "1234");
    ck_assert_uint_eq(1, users_count());
}
END_TEST

START_TEST (test_users_check_ok) {
    users_add("juan", "1234");
    ck_assert(check("juan", "1234"));
}
END_TEST

START_TEST (test_users_check_wrong_pass) {
    users_add("juan", "1234");
    ck_assert(!check("juan", "4321"));
}
END_TEST

START_TEST (test_users_check_unknown_user) {
    users_add("juan", "1234");
    ck_assert(!check("pepe", "1234"));
}
END_TEST

START_TEST (test_users_check_is_case_sensitive) {
    users_add("juan", "1234");
    ck_assert(!check("Juan", "1234"));
}
END_TEST

START_TEST (test_users_check_pass_is_not_prefix) {
    users_add("juan", "1234");
    ck_assert(!check("juan", "123"));
}
END_TEST

START_TEST (test_users_check_name_with_nul_suffix) {
    // regresión: "juan\0xxx" (8 octetos) no es "juan". Con strcmp pasaba.
    users_add("juan", "1234");
    ck_assert(!users_check((const uint8_t *) "juan\0xxx", 8,
                           (const uint8_t *) "1234", 4));
}
END_TEST

START_TEST (test_users_check_pass_with_nul_suffix) {
    // regresión: "1234\0yyy" (8 octetos) no es "1234". Con strcmp pasaba.
    users_add("juan", "1234");
    ck_assert(!users_check((const uint8_t *) "juan", 4,
                           (const uint8_t *) "1234\0yyy", 8));
}
END_TEST

START_TEST (test_users_check_octets_not_nul_terminated) {
    // el largo manda: los octetos no tienen por qué terminar en '\0'
    users_add("juan", "1234");
    const uint8_t name[] = { 'j', 'u', 'a', 'n', 'X' };
    const uint8_t pass[] = { '1', '2', '3', '4', 'Y' };
    ck_assert(users_check(name, 4, pass, 4));
}
END_TEST

START_TEST (test_users_add_duplicate) {
    users_add("juan", "1234");
    ck_assert_int_eq(ADMIN_USER_EXISTS, users_add("juan", "otra"));
}
END_TEST

START_TEST (test_users_add_duplicate_keeps_pass) {
    users_add("juan", "1234");
    users_add("juan", "otra");
    ck_assert(check("juan", "1234"));
}
END_TEST

START_TEST (test_users_add_empty_name) {
    ck_assert_int_eq(ADMIN_USER_FULL, users_add("", "1234"));
}
END_TEST

START_TEST (test_users_add_empty_pass) {
    ck_assert_int_eq(ADMIN_USER_FULL, users_add("juan", ""));
}
END_TEST

START_TEST (test_users_add_max_length_field) {
    char name[USERS_FIELD_MAX + 1];
    memset(name, 'a', USERS_FIELD_MAX);
    name[USERS_FIELD_MAX] = 0;
    ck_assert_int_eq(ADMIN_USER_OK, users_add(name, name));
    ck_assert(check(name, name));
}
END_TEST

START_TEST (test_users_add_too_long_field) {
    char name[USERS_FIELD_MAX + 2];
    memset(name, 'a', USERS_FIELD_MAX + 1);
    name[USERS_FIELD_MAX + 1] = 0;
    ck_assert_int_eq(ADMIN_USER_FULL, users_add(name, "1234"));
}
END_TEST

START_TEST (test_users_add_full) {
    char name[16];
    for(unsigned i = 0; i < USERS_MAX; i++) {
        snprintf(name, sizeof(name), "u%u", i);
        ck_assert_int_eq(ADMIN_USER_OK, users_add(name, "x"));
    }
    ck_assert_int_eq(ADMIN_USER_FULL, users_add("otro", "x"));
}
END_TEST

START_TEST (test_users_full_count) {
    char name[16];
    for(unsigned i = 0; i < USERS_MAX; i++) {
        snprintf(name, sizeof(name), "u%u", i);
        users_add(name, "x");
    }
    users_add("otro", "x");
    ck_assert_uint_eq(USERS_MAX, users_count());
}
END_TEST

START_TEST (test_users_del_ok) {
    users_add("juan", "1234");
    ck_assert_int_eq(ADMIN_USER_OK, users_del("juan"));
}
END_TEST

START_TEST (test_users_del_then_check_fails) {
    users_add("juan", "1234");
    users_del("juan");
    ck_assert(!check("juan", "1234"));
}
END_TEST

START_TEST (test_users_del_counts) {
    users_add("juan", "1234");
    users_add("ana", "abcd");
    users_del("juan");
    ck_assert_uint_eq(1, users_count());
}
END_TEST

START_TEST (test_users_del_keeps_others) {
    users_add("juan", "1234");
    users_add("ana", "abcd");
    users_add("pepe", "zzzz");
    users_del("ana");               // del medio: la última pasa al hueco
    ck_assert(check("juan", "1234"));
    ck_assert(check("pepe", "zzzz"));
}
END_TEST

START_TEST (test_users_del_not_found) {
    users_add("juan", "1234");
    ck_assert_int_eq(ADMIN_USER_NOT_FOUND, users_del("pepe"));
}
END_TEST

START_TEST (test_users_del_frees_slot) {
    char name[16];
    for(unsigned i = 0; i < USERS_MAX; i++) {
        snprintf(name, sizeof(name), "u%u", i);
        users_add(name, "x");
    }
    users_del("u3");
    ck_assert_int_eq(ADMIN_USER_OK, users_add("otro", "x"));
}
END_TEST

START_TEST (test_users_passwd_ok) {
    users_add("juan", "1234");
    ck_assert_int_eq(ADMIN_USER_OK, users_passwd("juan", "5678"));
}
END_TEST

START_TEST (test_users_passwd_applies) {
    users_add("juan", "1234");
    users_passwd("juan", "5678");
    ck_assert(check("juan", "5678"));
    ck_assert(!check("juan", "1234"));
}
END_TEST

START_TEST (test_users_passwd_not_found) {
    ck_assert_int_eq(ADMIN_USER_NOT_FOUND, users_passwd("juan", "5678"));
}
END_TEST

START_TEST (test_users_passwd_empty) {
    users_add("juan", "1234");
    ck_assert_int_eq(ADMIN_USER_FULL, users_passwd("juan", ""));
    ck_assert(check("juan", "1234"));
}
END_TEST

START_TEST (test_users_at_empty) {
    const char *name = NULL;
    ck_assert(!users_at(0, &name));
}
END_TEST

START_TEST (test_users_at_lists_all) {
    users_add("juan", "1234");
    users_add("ana", "abcd");
    const char *name = NULL;
    ck_assert(users_at(0, &name));
    ck_assert_str_eq("juan", name);
    ck_assert(users_at(1, &name));
    ck_assert_str_eq("ana", name);
    ck_assert(!users_at(2, &name));
}
END_TEST

START_TEST (test_users_at_after_del_has_no_holes) {
    users_add("juan", "1234");
    users_add("ana", "abcd");
    users_add("pepe", "zzzz");
    users_del("juan");
    const char *name = NULL;
    unsigned n = 0;
    for(size_t i = 0; users_at(i, &name); i++) {
        ck_assert(0 != strcmp("juan", name));
        n++;
    }
    ck_assert_uint_eq(2, n);
}
END_TEST

START_TEST (test_users_init_clears) {
    users_add("juan", "1234");
    users_init();
    ck_assert_uint_eq(0, users_count());
    ck_assert(!check("juan", "1234"));
}
END_TEST

Suite *
suite(void) {
    Suite *s   = suite_create("users");
    TCase *tc  = tcase_create("users");
    tcase_add_checked_fixture(tc, setup, NULL);

    tcase_add_test(tc, test_users_empty_count);
    tcase_add_test(tc, test_users_empty_check_fails);
    tcase_add_test(tc, test_users_add_ok);
    tcase_add_test(tc, test_users_add_counts);
    tcase_add_test(tc, test_users_check_ok);
    tcase_add_test(tc, test_users_check_wrong_pass);
    tcase_add_test(tc, test_users_check_unknown_user);
    tcase_add_test(tc, test_users_check_is_case_sensitive);
    tcase_add_test(tc, test_users_check_pass_is_not_prefix);
    tcase_add_test(tc, test_users_check_name_with_nul_suffix);
    tcase_add_test(tc, test_users_check_pass_with_nul_suffix);
    tcase_add_test(tc, test_users_check_octets_not_nul_terminated);
    tcase_add_test(tc, test_users_add_duplicate);
    tcase_add_test(tc, test_users_add_duplicate_keeps_pass);
    tcase_add_test(tc, test_users_add_empty_name);
    tcase_add_test(tc, test_users_add_empty_pass);
    tcase_add_test(tc, test_users_add_max_length_field);
    tcase_add_test(tc, test_users_add_too_long_field);
    tcase_add_test(tc, test_users_add_full);
    tcase_add_test(tc, test_users_full_count);
    tcase_add_test(tc, test_users_del_ok);
    tcase_add_test(tc, test_users_del_then_check_fails);
    tcase_add_test(tc, test_users_del_counts);
    tcase_add_test(tc, test_users_del_keeps_others);
    tcase_add_test(tc, test_users_del_not_found);
    tcase_add_test(tc, test_users_del_frees_slot);
    tcase_add_test(tc, test_users_passwd_ok);
    tcase_add_test(tc, test_users_passwd_applies);
    tcase_add_test(tc, test_users_passwd_not_found);
    tcase_add_test(tc, test_users_passwd_empty);
    tcase_add_test(tc, test_users_at_empty);
    tcase_add_test(tc, test_users_at_lists_all);
    tcase_add_test(tc, test_users_at_after_del_has_no_holes);
    tcase_add_test(tc, test_users_init_clears);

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
