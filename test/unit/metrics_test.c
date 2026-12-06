/**
 * metrics_test.c - contadores de operación (metrics.c)
 */
#include <check.h>
#include <stdlib.h>
#include <string.h>

#include "metrics.h"

#define N(x) (sizeof(x) / sizeof((x)[0]))

/** cada caso arranca de cero: no depende del orden ni del fork de libcheck */
static void setup(void) {
    metrics_init();
}

START_TEST(test_metrics_init_zero) {
    for (size_t i = 0; i < METRIC_COUNT; i++) {
        ck_assert_uint_eq(0, metrics_get((enum metric)i));
    }
}
END_TEST

START_TEST(test_metrics_opened_counts_historic) {
    metrics_connection_opened();
    metrics_connection_opened();
    ck_assert_uint_eq(2, metrics_get(METRIC_HISTORIC_CONNECTIONS));
}
END_TEST

START_TEST(test_metrics_opened_counts_current) {
    metrics_connection_opened();
    metrics_connection_opened();
    ck_assert_uint_eq(2, metrics_get(METRIC_CURRENT_CONNECTIONS));
}
END_TEST

START_TEST(test_metrics_closed_decrements_current_only) {
    metrics_connection_opened();
    metrics_connection_opened();
    metrics_connection_closed();
    ck_assert_uint_eq(1, metrics_get(METRIC_CURRENT_CONNECTIONS));
    ck_assert_uint_eq(2, metrics_get(METRIC_HISTORIC_CONNECTIONS));
}
END_TEST

START_TEST(test_metrics_closed_at_zero_stays_zero) {
    metrics_connection_closed();
    ck_assert_uint_eq(0, metrics_get(METRIC_CURRENT_CONNECTIONS));
}
END_TEST

START_TEST(test_metrics_max_concurrent_is_peak) {
    metrics_connection_opened();
    metrics_connection_opened();
    metrics_connection_opened();
    metrics_connection_closed();
    metrics_connection_closed();
    metrics_connection_opened();
    ck_assert_uint_eq(2, metrics_get(METRIC_CURRENT_CONNECTIONS));
    ck_assert_uint_eq(3, metrics_get(METRIC_MAX_CONCURRENT_CONNECTIONS));
}
END_TEST

START_TEST(test_metrics_bytes_client_to_origin) {
    metrics_bytes_client_to_origin(100);
    metrics_bytes_client_to_origin(23);
    ck_assert_uint_eq(123, metrics_get(METRIC_BYTES_CLIENT_TO_ORIGIN));
    ck_assert_uint_eq(0, metrics_get(METRIC_BYTES_ORIGIN_TO_CLIENT));
}
END_TEST

START_TEST(test_metrics_bytes_origin_to_client) {
    metrics_bytes_origin_to_client(4096);
    ck_assert_uint_eq(4096, metrics_get(METRIC_BYTES_ORIGIN_TO_CLIENT));
    ck_assert_uint_eq(0, metrics_get(METRIC_BYTES_CLIENT_TO_ORIGIN));
}
END_TEST

START_TEST(test_metrics_bytes_transferred_is_sum) {
    metrics_bytes_client_to_origin(100);
    metrics_bytes_origin_to_client(4096);
    ck_assert_uint_eq(4196, metrics_get(METRIC_BYTES_TRANSFERRED));
}
END_TEST

START_TEST(test_metrics_bytes_large) {
    // 5 GB: no entra en 32 bits
    for (int i = 0; i < 5; i++) {
        metrics_bytes_origin_to_client(1024UL * 1024 * 1024);
    }
    ck_assert_uint_eq(5ULL * 1024 * 1024 * 1024, metrics_get(METRIC_BYTES_TRANSFERRED));
}
END_TEST

START_TEST(test_metrics_request_succeeded) {
    metrics_request_replied(SOCKS5_REP_SUCCEEDED);
    ck_assert_uint_eq(1, metrics_get(METRIC_REQUESTS_SUCCEEDED));
    ck_assert_uint_eq(0, metrics_get(METRIC_REQUESTS_FAILED));
}
END_TEST

START_TEST(test_metrics_request_failed) {
    metrics_request_replied(SOCKS5_REP_CONNECTION_REFUSED);
    metrics_request_replied(SOCKS5_REP_COMMAND_NOT_SUPPORTED);
    ck_assert_uint_eq(2, metrics_get(METRIC_REQUESTS_FAILED));
    ck_assert_uint_eq(0, metrics_get(METRIC_REQUESTS_SUCCEEDED));
}
END_TEST

START_TEST(test_metrics_auth_failed) {
    metrics_auth_failed();
    ck_assert_uint_eq(1, metrics_get(METRIC_AUTH_FAILURES));
}
END_TEST

/** las tres métricas que exige docs/protocolo-admin.txt §6.3.1 están y con ese nombre */
START_TEST(test_metrics_at_required_names) {
    static const char *const required[] = {
        "historic_connections",
        "current_connections",
        "bytes_transferred",
    };
    for (size_t r = 0; r < N(required); r++) {
        bool found = false;
        const char        *name;
        unsigned long long value;
        for (size_t i = 0; metrics_at(i, &name, &value); i++) {
            if (0 == strcmp(name, required[r])) {
                found = true;
            }
        }
        ck_assert_msg(found, "falta la métrica %s", required[r]);
    }
}
END_TEST

START_TEST(test_metrics_at_count) {
    const char        *name;
    unsigned long long value;
    size_t             i = 0;
    while (metrics_at(i, &name, &value)) {
        i++;
    }
    ck_assert_uint_eq(METRIC_COUNT, i);
}
END_TEST

START_TEST(test_metrics_at_end) {
    const char        *name;
    unsigned long long value;
    ck_assert(!metrics_at(METRIC_COUNT, &name, &value));
    ck_assert(!metrics_at(METRIC_COUNT + 100, &name, &value));
}
END_TEST

START_TEST(test_metrics_at_values) {
    metrics_connection_opened();
    metrics_bytes_origin_to_client(77);
    const char        *name;
    unsigned long long value;
    ck_assert(metrics_at(METRIC_HISTORIC_CONNECTIONS, &name, &value));
    ck_assert_str_eq("historic_connections", name);
    ck_assert_uint_eq(1, value);
    ck_assert(metrics_at(METRIC_BYTES_TRANSFERRED, &name, &value));
    ck_assert_str_eq("bytes_transferred", name);
    ck_assert_uint_eq(77, value);
}
END_TEST

/** los nombres sirven como argumento del protocolo: sin espacios ni control */
START_TEST(test_metrics_at_names_are_arguments) {
    const char        *name;
    unsigned long long value;
    for (size_t i = 0; metrics_at(i, &name, &value); i++) {
        ck_assert_uint_ge(strlen(name), 1);
        ck_assert_uint_le(strlen(name), 255);
        for (const char *c = name; *c != '\0'; c++) {
            ck_assert_msg(*c > ' ' && *c < 0x7f, "byte raro en %s", name);
        }
    }
}
END_TEST

START_TEST(test_metrics_init_resets) {
    metrics_connection_opened();
    metrics_bytes_origin_to_client(10);
    metrics_auth_failed();
    metrics_init();
    for (size_t i = 0; i < METRIC_COUNT; i++) {
        ck_assert_uint_eq(0, metrics_get((enum metric)i));
    }
}
END_TEST

Suite *suite(void) {
    Suite *s  = suite_create("metrics");
    TCase *tc = tcase_create("metrics");

    tcase_add_checked_fixture(tc, setup, NULL);
    tcase_add_test(tc, test_metrics_init_zero);
    tcase_add_test(tc, test_metrics_opened_counts_historic);
    tcase_add_test(tc, test_metrics_opened_counts_current);
    tcase_add_test(tc, test_metrics_closed_decrements_current_only);
    tcase_add_test(tc, test_metrics_closed_at_zero_stays_zero);
    tcase_add_test(tc, test_metrics_max_concurrent_is_peak);
    tcase_add_test(tc, test_metrics_bytes_client_to_origin);
    tcase_add_test(tc, test_metrics_bytes_origin_to_client);
    tcase_add_test(tc, test_metrics_bytes_transferred_is_sum);
    tcase_add_test(tc, test_metrics_bytes_large);
    tcase_add_test(tc, test_metrics_request_succeeded);
    tcase_add_test(tc, test_metrics_request_failed);
    tcase_add_test(tc, test_metrics_auth_failed);
    tcase_add_test(tc, test_metrics_at_required_names);
    tcase_add_test(tc, test_metrics_at_count);
    tcase_add_test(tc, test_metrics_at_end);
    tcase_add_test(tc, test_metrics_at_values);
    tcase_add_test(tc, test_metrics_at_names_are_arguments);
    tcase_add_test(tc, test_metrics_init_resets);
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
