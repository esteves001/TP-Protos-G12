#ifndef ADMIN_PARSER_H_Hk3Wq8Zr5Tn1Vm7Lc2Px9Bd4Js6Fy0Ge
#define ADMIN_PARSER_H_Hk3Wq8Zr5Tn1Vm7Lc2Px9Bd4Js6Fy0Ge

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "buffer.h"

#define ADMIN_LINE_MAX     512
#define ADMIN_KEYWORD_MAX  16
#define ADMIN_ARG_MAX      255
#define ADMIN_ARGS_MAX     2

enum admin_command {
    ADMIN_CMD_AUTH,
    ADMIN_CMD_QUIT,
    ADMIN_CMD_STATS,
    ADMIN_CMD_USERS,
    ADMIN_CMD_ADDUSER,
    ADMIN_CMD_DELUSER,
    ADMIN_CMD_PASSWD,
    ADMIN_CMD_CONFIG,
    ADMIN_CMD_SET,
};

enum admin_state {
    admin_line,

    admin_done,
    admin_error_unknown_command,
    admin_error_arguments,
    admin_error_invalid,
    admin_error_too_long,
};

struct admin_parser {
    enum admin_state   state;
    enum admin_command command;
    uint8_t            argc;
    char               keyword[ADMIN_KEYWORD_MAX + 1];
    char               args[ADMIN_ARGS_MAX][ADMIN_ARG_MAX + 1];

    size_t             line_len;
    size_t             token_len;
    unsigned           tokens;
    bool               in_token;
    bool               cr;
    enum admin_state   error;
};

void
admin_parser_init(struct admin_parser *p);

enum admin_state
admin_parser_feed(struct admin_parser *p, const uint8_t b);

enum admin_state
admin_consume(buffer *b, struct admin_parser *p, bool *errored);

bool
admin_is_done(const enum admin_state state, bool *errored);

#endif
