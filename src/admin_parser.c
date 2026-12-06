#include <string.h>
#include <strings.h>

#include "admin_parser.h"

#define N(x) (sizeof(x)/sizeof((x)[0]))

static const struct {
    const char         *keyword;
    enum admin_command  command;
    uint8_t             arity;
} commands[] = {
    { "AUTH",    ADMIN_CMD_AUTH,    2 },
    { "QUIT",    ADMIN_CMD_QUIT,    0 },
    { "STATS",   ADMIN_CMD_STATS,   0 },
    { "USERS",   ADMIN_CMD_USERS,   0 },
    { "ADDUSER", ADMIN_CMD_ADDUSER, 2 },
    { "DELUSER", ADMIN_CMD_DELUSER, 1 },
    { "PASSWD",  ADMIN_CMD_PASSWD,  2 },
    { "CONFIG",  ADMIN_CMD_CONFIG,  0 },
    { "SET",     ADMIN_CMD_SET,     2 },
};

void
admin_parser_init(struct admin_parser *p) {
    memset(p, 0, sizeof(*p));
    p->state = admin_line;
    p->error = admin_line;
}

static void
set_error(struct admin_parser *p, const enum admin_state e) {
    if(admin_line == p->error) {
        p->error = e;
    }
}

static void
token_start(struct admin_parser *p) {
    p->in_token  = true;
    p->token_len = 0;
    p->tokens++;
}

static void
token_byte(struct admin_parser *p, const uint8_t b) {
    if(1 == p->tokens) {
        if(p->token_len < ADMIN_KEYWORD_MAX) {
            p->keyword[p->token_len] = (char) b;
        }
    } else if(p->tokens - 2 < ADMIN_ARGS_MAX) {
        if(p->token_len < ADMIN_ARG_MAX) {
            p->args[p->tokens - 2][p->token_len] = (char) b;
        } else {
            set_error(p, admin_error_invalid);
        }
    }
    p->token_len++;
}

static void
token_end(struct admin_parser *p) {
    if(!p->in_token) {
        return;
    }
    p->in_token = false;
    if(1 == p->tokens) {
        if(p->token_len > ADMIN_KEYWORD_MAX) {
            p->keyword[0] = '\0';
        } else {
            p->keyword[p->token_len] = '\0';
        }
    } else if(p->tokens - 2 < ADMIN_ARGS_MAX && p->token_len <= ADMIN_ARG_MAX) {
        p->args[p->tokens - 2][p->token_len] = '\0';
    }
}

static enum admin_state
line_end(struct admin_parser *p) {
    token_end(p);
    if(p->line_len > ADMIN_LINE_MAX) {
        return admin_error_too_long;
    }
    if(admin_line != p->error) {
        return p->error;
    }
    if(0 == p->tokens) {
        return admin_error_unknown_command;
    }
    for(size_t i = 0; i < N(commands); i++) {
        if(0 == strcasecmp(commands[i].keyword, p->keyword)) {
            if(p->tokens - 1 != commands[i].arity) {
                return admin_error_arguments;
            }
            p->command = commands[i].command;
            p->argc    = commands[i].arity;
            return admin_done;
        }
    }
    return admin_error_unknown_command;
}

enum admin_state
admin_parser_feed(struct admin_parser *p, const uint8_t b) {
    if(admin_line != p->state) {
        return p->state;
    }
    if(p->line_len <= ADMIN_LINE_MAX) {
        p->line_len++;
    }
    if('\n' == b) {
        p->state = line_end(p);
        return p->state;
    }
    if(p->cr) {
        p->cr = false;
        set_error(p, admin_error_invalid);
    }
    if('\r' == b) {
        p->cr = true;
        token_end(p);
    } else if(' ' == b) {
        token_end(p);
    } else if(b >= 0x21 && b <= 0x7E) {
        if(!p->in_token) {
            token_start(p);
        }
        token_byte(p, b);
    } else {
        token_end(p);
        set_error(p, admin_error_invalid);
    }
    return p->state;
}

bool
admin_is_done(const enum admin_state state, bool *errored) {
    switch(state) {
        case admin_line:
            return false;
        case admin_done:
            return true;
        default:
            if(NULL != errored) {
                *errored = true;
            }
            return true;
    }
}

enum admin_state
admin_consume(buffer *b, struct admin_parser *p, bool *errored) {
    enum admin_state st = p->state;

    while(buffer_can_read(b)) {
        st = admin_parser_feed(p, buffer_read(b));
        if(admin_is_done(st, errored)) {
            break;
        }
    }
    return st;
}
