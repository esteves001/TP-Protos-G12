#include <stdlib.h>
#include <string.h>
#include <check.h>

#include "config.h"

START_TEST (test_config_default_buffer_size) {
    ck_assert_uint_eq(4096, config_get(CONFIG_BUFFER_SIZE));
}
END_TEST

START_TEST (test_config_default_linger_timeout) {
    ck_assert_uint_eq(5, config_get(CONFIG_LINGER_TIMEOUT));
}
END_TEST

START_TEST(test_config_default_connect_timeout) {
    ck_assert_uint_eq(10, config_get(CONFIG_CONNECT_TIMEOUT));
}
END_TEST

START_TEST(test_config_connect_timeout_range) {
    ck_assert_int_eq(CONFIG_OUT_OF_RANGE, config_set("connect_timeout", "0"));
    ck_assert_int_eq(CONFIG_OUT_OF_RANGE, config_set("connect_timeout", "61"));
    ck_assert_int_eq(CONFIG_OK, config_set("connect_timeout", "60"));
    ck_assert_uint_eq(60, config_get(CONFIG_CONNECT_TIMEOUT));
    ck_assert_int_eq(CONFIG_OK, config_set("connect_timeout", "10"));
}
END_TEST

START_TEST(test_config_default_idle_timeout) {
    ck_assert_uint_eq(120, config_get(CONFIG_IDLE_TIMEOUT));
}
END_TEST

START_TEST(test_config_idle_timeout_range) {
    ck_assert_int_eq(CONFIG_OUT_OF_RANGE, config_set("idle_timeout", "0"));
    ck_assert_int_eq(CONFIG_OUT_OF_RANGE, config_set("idle_timeout", "3601"));
    ck_assert_int_eq(CONFIG_OK, config_set("idle_timeout", "3600"));
    ck_assert_uint_eq(3600, config_get(CONFIG_IDLE_TIMEOUT));
    ck_assert_int_eq(CONFIG_OK, config_set("idle_timeout", "120"));
}
END_TEST

START_TEST (test_config_set_ok) {
    ck_assert_int_eq(CONFIG_OK, config_set("buffer_size", "8192"));
}
END_TEST

START_TEST (test_config_set_applies) {
    config_set("buffer_size", "8192");
    ck_assert_uint_eq(8192, config_get(CONFIG_BUFFER_SIZE));
}
END_TEST

START_TEST (test_config_set_min) {
    ck_assert_int_eq(CONFIG_OK, config_set("linger_timeout", "1"));
}
END_TEST

START_TEST (test_config_set_max) {
    ck_assert_int_eq(CONFIG_OK, config_set("linger_timeout", "9"));
}
END_TEST

START_TEST (test_config_set_below_min) {
    ck_assert_int_eq(CONFIG_OUT_OF_RANGE, config_set("buffer_size", "1023"));
}
END_TEST

START_TEST (test_config_set_above_max) {
    ck_assert_int_eq(CONFIG_OUT_OF_RANGE, config_set("buffer_size", "65537"));
}
END_TEST

START_TEST (test_config_set_not_a_number) {
    ck_assert_int_eq(CONFIG_OUT_OF_RANGE, config_set("linger_timeout", "3s"));
}
END_TEST

START_TEST (test_config_set_negative) {
    ck_assert_int_eq(CONFIG_OUT_OF_RANGE, config_set("linger_timeout", "-3"));
}
END_TEST

START_TEST (test_config_set_empty) {
    ck_assert_int_eq(CONFIG_OUT_OF_RANGE, config_set("linger_timeout", ""));
}
END_TEST

START_TEST (test_config_set_huge_number) {
    ck_assert_int_eq(CONFIG_OUT_OF_RANGE,
                     config_set("buffer_size", "99999999999999999999999999"));
}
END_TEST

START_TEST (test_config_rejected_set_keeps_value) {
    const unsigned long before = config_get(CONFIG_BUFFER_SIZE);
    config_set("buffer_size", "65537");
    ck_assert_uint_eq(before, config_get(CONFIG_BUFFER_SIZE));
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

START_TEST (test_config_entries_names) {
    const char   *names[4];
    unsigned long value;

    config_entry(0, &names[0], &value);
    config_entry(1, &names[1], &value);
    config_entry(2, &names[2], &value);
    config_entry(3, &names[3], &value);
    ck_assert_str_eq("buffer_size", names[0]);
    ck_assert_str_eq("linger_timeout", names[1]);
    ck_assert_str_eq("connect_timeout", names[2]);
    ck_assert_str_eq("idle_timeout", names[3]);
}
END_TEST

START_TEST (test_config_entries_end) {
    const char   *name;
    unsigned long value;

    ck_assert(!config_entry(4, &name, &value));
}
END_TEST

START_TEST (test_config_entry_value) {
    const char   *name;
    unsigned long value;

    config_set("buffer_size", "8192");
    config_entry(0, &name, &value);
    ck_assert_uint_eq(8192, value);
}
END_TEST

Suite *
suite(void) {
    Suite *s  = suite_create("config");
    TCase *tc = tcase_create("config");

    tcase_add_test(tc, test_config_default_buffer_size);
    tcase_add_test(tc, test_config_default_linger_timeout);
    tcase_add_test(tc, test_config_default_connect_timeout);
    tcase_add_test(tc, test_config_connect_timeout_range);
    tcase_add_test(tc, test_config_default_idle_timeout);
    tcase_add_test(tc, test_config_idle_timeout_range);
    tcase_add_test(tc, test_config_set_ok);
    tcase_add_test(tc, test_config_set_applies);
    tcase_add_test(tc, test_config_set_min);
    tcase_add_test(tc, test_config_set_max);
    tcase_add_test(tc, test_config_set_below_min);
    tcase_add_test(tc, test_config_set_above_max);
    tcase_add_test(tc, test_config_set_not_a_number);
    tcase_add_test(tc, test_config_set_negative);
    tcase_add_test(tc, test_config_set_empty);
    tcase_add_test(tc, test_config_set_huge_number);
    tcase_add_test(tc, test_config_rejected_set_keeps_value);
    tcase_add_test(tc, test_config_set_unknown_key);
    tcase_add_test(tc, test_config_key_case_sensitive);
    tcase_add_test(tc, test_config_entries_names);
    tcase_add_test(tc, test_config_entries_end);
    tcase_add_test(tc, test_config_entry_value);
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
