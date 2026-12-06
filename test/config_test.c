#include <stdlib.h>
#include <string.h>
#include <check.h>

#include "config.h"

START_TEST (test_config_defaults) {
    ck_assert_uint_eq(4096, config_get(CONFIG_BUFFER_SIZE));
    ck_assert_uint_eq(5,    config_get(CONFIG_LINGER_TIMEOUT));
}
END_TEST

START_TEST (test_config_set_valid) {
    ck_assert_int_eq(CONFIG_OK, config_set("buffer_size", "8192"));
    ck_assert_uint_eq(8192, config_get(CONFIG_BUFFER_SIZE));
}
END_TEST

START_TEST (test_config_set_bounds) {
    ck_assert_int_eq(CONFIG_OK, config_set("linger_timeout", "1"));
    ck_assert_uint_eq(1, config_get(CONFIG_LINGER_TIMEOUT));
    ck_assert_int_eq(CONFIG_OK, config_set("linger_timeout", "9"));
    ck_assert_uint_eq(9, config_get(CONFIG_LINGER_TIMEOUT));
}
END_TEST

START_TEST (test_config_set_below_min) {
    ck_assert_int_eq(CONFIG_OUT_OF_RANGE, config_set("buffer_size", "1023"));
    ck_assert_uint_eq(4096, config_get(CONFIG_BUFFER_SIZE));
}
END_TEST

START_TEST (test_config_set_above_max) {
    ck_assert_int_eq(CONFIG_OUT_OF_RANGE, config_set("buffer_size", "65537"));
    ck_assert_uint_eq(4096, config_get(CONFIG_BUFFER_SIZE));
}
END_TEST

START_TEST (test_config_set_not_a_number) {
    ck_assert_int_eq(CONFIG_OUT_OF_RANGE, config_set("linger_timeout", "3s"));
    ck_assert_int_eq(CONFIG_OUT_OF_RANGE, config_set("linger_timeout", "-3"));
    ck_assert_int_eq(CONFIG_OUT_OF_RANGE, config_set("linger_timeout", ""));
    ck_assert_uint_eq(5, config_get(CONFIG_LINGER_TIMEOUT));
}
END_TEST

START_TEST (test_config_set_huge_number) {
    ck_assert_int_eq(CONFIG_OUT_OF_RANGE,
                     config_set("buffer_size", "99999999999999999999999999"));
    ck_assert_uint_eq(4096, config_get(CONFIG_BUFFER_SIZE));
}
END_TEST

START_TEST (test_config_set_unknown_key) {
    ck_assert_int_eq(CONFIG_UNKNOWN_KEY, config_set("timeout", "3"));
}
END_TEST

START_TEST (test_config_key_case_sensitive) {
    ck_assert_int_eq(CONFIG_UNKNOWN_KEY, config_set("BUFFER_SIZE", "8192"));
}
END_TEST

START_TEST (test_config_entries) {
    const char   *name;
    unsigned long value;

    ck_assert(config_entry(0, &name, &value));
    ck_assert_str_eq("buffer_size", name);
    ck_assert_uint_eq(4096, value);
    ck_assert(config_entry(1, &name, &value));
    ck_assert_str_eq("linger_timeout", name);
    ck_assert_uint_eq(5, value);
    ck_assert(!config_entry(2, &name, &value));
}
END_TEST

Suite *
suite(void) {
    Suite *s  = suite_create("config");
    TCase *tc = tcase_create("config");

    tcase_add_test(tc, test_config_defaults);
    tcase_add_test(tc, test_config_set_valid);
    tcase_add_test(tc, test_config_set_bounds);
    tcase_add_test(tc, test_config_set_below_min);
    tcase_add_test(tc, test_config_set_above_max);
    tcase_add_test(tc, test_config_set_not_a_number);
    tcase_add_test(tc, test_config_set_huge_number);
    tcase_add_test(tc, test_config_set_unknown_key);
    tcase_add_test(tc, test_config_key_case_sensitive);
    tcase_add_test(tc, test_config_entries);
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
