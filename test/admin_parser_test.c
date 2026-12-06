#include <stdlib.h>
#include <string.h>
#include <check.h>

#include "admin_parser.h"
#include "tests.h"

static enum admin_state
feed_bytes(struct admin_parser *p, const char *s, const size_t len) {
    enum admin_state st = p->state;
    for(size_t i = 0; i < len; i++) {
        st = admin_parser_feed(p, (uint8_t) s[i]);
        if(i + 1 < len) {
            ck_assert_uint_eq(admin_line, st);
        }
    }
    return st;
}

static enum admin_state
parse(struct admin_parser *p, const char *s) {
    admin_parser_init(p);
    return feed_bytes(p, s, strlen(s));
}

START_TEST (test_admin_byte_by_byte) {
    struct admin_parser p;
    const char *line = "AUTH admin secreto\r\n";

    ck_assert_uint_eq(admin_done, parse(&p, line));
    ck_assert_uint_eq(ADMIN_CMD_AUTH, p.command);
    ck_assert_uint_eq(2, p.argc);
    ck_assert_str_eq("admin",   p.args[0]);
    ck_assert_str_eq("secreto", p.args[1]);
}
END_TEST

START_TEST (test_admin_consume_whole) {
    const char line[] = "SET buffer_size 8192\r\n";
    uint8_t raw[64];
    buffer b;
    buffer_init(&b, N(raw), raw);
    memcpy(raw, line, strlen(line));
    buffer_write_adv(&b, strlen(line));

    struct admin_parser p;
    admin_parser_init(&p);
    bool errored = false;
    const enum admin_state st = admin_consume(&b, &p, &errored);

    ck_assert_uint_eq(admin_done, st);
    ck_assert(!errored);
    ck_assert(!buffer_can_read(&b));
    ck_assert_uint_eq(ADMIN_CMD_SET, p.command);
    ck_assert_str_eq("buffer_size", p.args[0]);
    ck_assert_str_eq("8192",        p.args[1]);
}
END_TEST

START_TEST (test_admin_consume_stops_at_line_end) {
    const char lines[] = "STATS\r\nQUIT\r\n";
    uint8_t raw[64];
    buffer b;
    buffer_init(&b, N(raw), raw);
    memcpy(raw, lines, strlen(lines));
    buffer_write_adv(&b, strlen(lines));

    struct admin_parser p;
    admin_parser_init(&p);
    ck_assert_uint_eq(admin_done, admin_consume(&b, &p, NULL));
    ck_assert_uint_eq(ADMIN_CMD_STATS, p.command);

    size_t n;
    buffer_read_ptr(&b, &n);
    ck_assert_uint_eq(strlen("QUIT\r\n"), n);
}
END_TEST

START_TEST (test_admin_lf_only) {
    struct admin_parser p;
    ck_assert_uint_eq(admin_done, parse(&p, "QUIT\n"));
    ck_assert_uint_eq(ADMIN_CMD_QUIT, p.command);
}
END_TEST

START_TEST (test_admin_keyword_case_insensitive) {
    struct admin_parser p;
    ck_assert_uint_eq(admin_done, parse(&p, "users\r\n"));
    ck_assert_uint_eq(ADMIN_CMD_USERS, p.command);
    ck_assert_uint_eq(admin_done, parse(&p, "Users\r\n"));
    ck_assert_uint_eq(ADMIN_CMD_USERS, p.command);
}
END_TEST

START_TEST (test_admin_args_case_preserved) {
    struct admin_parser p;
    ck_assert_uint_eq(admin_done, parse(&p, "deluser Juan\r\n"));
    ck_assert_str_eq("Juan", p.args[0]);
}
END_TEST

START_TEST (test_admin_multiple_spaces) {
    struct admin_parser p;
    ck_assert_uint_eq(admin_done, parse(&p, "  PASSWD   juan    5678  \r\n"));
    ck_assert_uint_eq(ADMIN_CMD_PASSWD, p.command);
    ck_assert_str_eq("juan", p.args[0]);
    ck_assert_str_eq("5678", p.args[1]);
}
END_TEST

START_TEST (test_admin_line_at_max) {
    char line[ADMIN_LINE_MAX + 1];
    memset(line, 'x', sizeof(line));
    memcpy(line, "AUTH ", 5);
    line[5 + ADMIN_ARG_MAX] = ' ';
    line[ADMIN_LINE_MAX - 2] = '\r';
    line[ADMIN_LINE_MAX - 1] = '\n';
    line[ADMIN_LINE_MAX]     = '\0';

    struct admin_parser p;
    ck_assert_uint_eq(admin_done, parse(&p, line));
    ck_assert_uint_eq(ADMIN_ARG_MAX, strlen(p.args[0]));
}
END_TEST

START_TEST (test_admin_line_too_long) {
    char line[ADMIN_LINE_MAX + 2];
    memset(line, 'x', sizeof(line));
    memcpy(line, "AUTH ", 5);
    line[5 + ADMIN_ARG_MAX] = ' ';
    line[ADMIN_LINE_MAX - 1] = '\r';
    line[ADMIN_LINE_MAX]     = '\n';
    line[ADMIN_LINE_MAX + 1] = '\0';

    struct admin_parser p;
    bool errored = false;
    const enum admin_state st = parse(&p, line);
    ck_assert_uint_eq(admin_error_too_long, st);
    ck_assert(admin_is_done(st, &errored));
    ck_assert(errored);
}
END_TEST

START_TEST (test_admin_very_long_line_waits_for_lf) {
    struct admin_parser p;
    admin_parser_init(&p);
    for(unsigned i = 0; i < 10 * ADMIN_LINE_MAX; i++) {
        ck_assert_uint_eq(admin_line, admin_parser_feed(&p, 'x'));
    }
    ck_assert_uint_eq(admin_error_too_long, admin_parser_feed(&p, '\n'));
}
END_TEST

START_TEST (test_admin_arg_too_long) {
    char line[8 + ADMIN_ARG_MAX + 1 + 3];
    memcpy(line, "DELUSER ", 8);
    memset(line + 8, 'x', ADMIN_ARG_MAX + 1);
    strcpy(line + 8 + ADMIN_ARG_MAX + 1, "\r\n");

    struct admin_parser p;
    ck_assert_uint_eq(admin_error_invalid, parse(&p, line));
}
END_TEST

START_TEST (test_admin_too_few_args) {
    struct admin_parser p;
    ck_assert_uint_eq(admin_error_arguments, parse(&p, "SET buffer_size\r\n"));
}
END_TEST

START_TEST (test_admin_too_many_args) {
    struct admin_parser p;
    ck_assert_uint_eq(admin_error_arguments, parse(&p, "STATS now please\r\n"));
}
END_TEST

START_TEST (test_admin_unknown_command) {
    struct admin_parser p;
    ck_assert_uint_eq(admin_error_unknown_command, parse(&p, "FOO bar\r\n"));
}
END_TEST

START_TEST (test_admin_keyword_longer_than_any_command) {
    struct admin_parser p;
    ck_assert_uint_eq(admin_error_unknown_command,
                      parse(&p, "AUTHAUTHAUTHAUTHAUTH a b\r\n"));
}
END_TEST

START_TEST (test_admin_empty_line) {
    struct admin_parser p;
    ck_assert_uint_eq(admin_error_unknown_command, parse(&p, "   \r\n"));
}
END_TEST

START_TEST (test_admin_non_printable) {
    struct admin_parser p;
    ck_assert_uint_eq(admin_error_invalid, parse(&p, "STATS\x01\r\n"));
}
END_TEST

START_TEST (test_admin_tab_is_invalid) {
    struct admin_parser p;
    ck_assert_uint_eq(admin_error_invalid, parse(&p, "DELUSER\tjuan\r\n"));
}
END_TEST

START_TEST (test_admin_cr_not_before_lf) {
    struct admin_parser p;
    ck_assert_uint_eq(admin_error_invalid, parse(&p, "STATS\rx\n"));
}
END_TEST

START_TEST (test_admin_done_ignores_more_bytes) {
    struct admin_parser p;
    ck_assert_uint_eq(admin_done, parse(&p, "QUIT\n"));
    ck_assert_uint_eq(admin_done, admin_parser_feed(&p, 'x'));
}
END_TEST

START_TEST (test_admin_init_resets) {
    struct admin_parser p;
    ck_assert_uint_eq(admin_error_unknown_command, parse(&p, "FOO\n"));
    ck_assert_uint_eq(admin_done, parse(&p, "CONFIG\n"));
    ck_assert_uint_eq(ADMIN_CMD_CONFIG, p.command);
}
END_TEST

Suite *
suite(void) {
    Suite *s  = suite_create("admin_parser");
    TCase *tc = tcase_create("admin_parser");

    tcase_add_test(tc, test_admin_byte_by_byte);
    tcase_add_test(tc, test_admin_consume_whole);
    tcase_add_test(tc, test_admin_consume_stops_at_line_end);
    tcase_add_test(tc, test_admin_lf_only);
    tcase_add_test(tc, test_admin_keyword_case_insensitive);
    tcase_add_test(tc, test_admin_args_case_preserved);
    tcase_add_test(tc, test_admin_multiple_spaces);
    tcase_add_test(tc, test_admin_line_at_max);
    tcase_add_test(tc, test_admin_line_too_long);
    tcase_add_test(tc, test_admin_very_long_line_waits_for_lf);
    tcase_add_test(tc, test_admin_arg_too_long);
    tcase_add_test(tc, test_admin_too_few_args);
    tcase_add_test(tc, test_admin_too_many_args);
    tcase_add_test(tc, test_admin_unknown_command);
    tcase_add_test(tc, test_admin_keyword_longer_than_any_command);
    tcase_add_test(tc, test_admin_empty_line);
    tcase_add_test(tc, test_admin_non_printable);
    tcase_add_test(tc, test_admin_tab_is_invalid);
    tcase_add_test(tc, test_admin_cr_not_before_lf);
    tcase_add_test(tc, test_admin_done_ignores_more_bytes);
    tcase_add_test(tc, test_admin_init_resets);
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
