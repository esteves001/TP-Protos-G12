#ifndef ADMIN_H_Rb6Yn2Kq8Wf3Xs9Lt1Hd5Mc7Vp0Gj4Za
#define ADMIN_H_Rb6Yn2Kq8Wf3Xs9Lt1Hd5Mc7Vp0Gj4Za

#include <stdbool.h>
#include <stddef.h>

#include "buffer.h"
#include "selector.h"
#include "admin_parser.h"

#define ADMIN_AUTH_ATTEMPTS 3

enum admin_user_result {
    ADMIN_USER_OK,
    ADMIN_USER_EXISTS,
    ADMIN_USER_NOT_FOUND,
    ADMIN_USER_FULL,
};

struct admin_ops {
    enum admin_user_result (*user_add)   (const char *name, const char *pass);
    enum admin_user_result (*user_del)   (const char *name);
    enum admin_user_result (*user_passwd)(const char *name, const char *pass);
    bool                   (*user_at)    (size_t i, const char **name);
    bool                   (*metric_at)  (size_t i, const char **name,
                                          unsigned long long *value);
};

struct admin_server {
    const struct admin_ops *ops;
    const char             *user;
    const char             *pass;
};

enum admin_listing {
    ADMIN_LIST_NONE,
    ADMIN_LIST_STATS,
    ADMIN_LIST_USERS,
    ADMIN_LIST_CONFIG,
};

struct admin_session {
    const struct admin_server *server;
    bool                       authenticated;
    unsigned                   failures;
    bool                       closing;
    enum admin_listing         listing;
    size_t                     cursor;
};

void
admin_session_init(struct admin_session *s, const struct admin_server *server);

void
admin_session_greet(struct admin_session *s, buffer *wb);

void
admin_session_execute(struct admin_session *s, const struct admin_parser *p,
                      buffer *wb);

bool
admin_session_pending(const struct admin_session *s);

void
admin_session_continue(struct admin_session *s, buffer *wb);

int
admin_passive_socket(const char *addr, const unsigned short port);

void
admin_passive_accept(struct selector_key *key);

#endif
