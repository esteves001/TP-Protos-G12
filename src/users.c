/**
 * users.c - tabla de usuarios del proxy, mutable en runtime
 */
#include <string.h>

#include "users.h"

struct user {
    char name[USERS_FIELD_MAX + 1];
    char pass[USERS_FIELD_MAX + 1];
};

/**
 * Tabla compacta: las entradas válidas son table[0..count). Al borrar se
 * mueve la última al hueco, así `users_at' recorre sin saltos y sin
 * flag de ocupado.
 */
static struct user table[USERS_MAX];
static size_t      count = 0;

void
users_init(void) {
    memset(table, 0, sizeof(table));
    count = 0;
}

size_t
users_count(void) {
    return count;
}

bool
users_valid_field(const char *s) {
    if(NULL == s) {
        return false;
    }
    const size_t len = strlen(s);
    return len >= 1 && len <= USERS_FIELD_MAX;
}

/** índice del usuario `name', o -1 si no está */
static int
find(const char *name) {
    for(size_t i = 0; i < count; i++) {
        if(0 == strcmp(table[i].name, name)) {
            return (int) i;
        }
    }
    return -1;
}

bool
users_check(const char *name, const char *pass) {
    if(NULL == name || NULL == pass) {
        return false;
    }
    const int i = find(name);
    return i >= 0 && 0 == strcmp(table[i].pass, pass);
}

enum admin_user_result
users_add(const char *name, const char *pass) {
    if(!users_valid_field(name) || !users_valid_field(pass)) {
        return ADMIN_USER_FULL;
    }
    if(find(name) >= 0) {
        return ADMIN_USER_EXISTS;
    }
    if(count >= USERS_MAX) {
        return ADMIN_USER_FULL;
    }
    // los largos ya están acotados a USERS_FIELD_MAX: strcpy no desborda
    strcpy(table[count].name, name);
    strcpy(table[count].pass, pass);
    count++;
    return ADMIN_USER_OK;
}

enum admin_user_result
users_del(const char *name) {
    if(NULL == name) {
        return ADMIN_USER_NOT_FOUND;
    }
    const int i = find(name);
    if(i < 0) {
        return ADMIN_USER_NOT_FOUND;
    }
    count--;
    if((size_t) i != count) {
        table[i] = table[count];
    }
    memset(&table[count], 0, sizeof(table[count]));
    return ADMIN_USER_OK;
}

enum admin_user_result
users_passwd(const char *name, const char *pass) {
    if(NULL == name) {
        return ADMIN_USER_NOT_FOUND;
    }
    if(!users_valid_field(pass)) {
        return ADMIN_USER_FULL;
    }
    const int i = find(name);
    if(i < 0) {
        return ADMIN_USER_NOT_FOUND;
    }
    strcpy(table[i].pass, pass);
    return ADMIN_USER_OK;
}

bool
users_at(size_t i, const char **name) {
    if(i >= count) {
        return false;
    }
    if(NULL != name) {
        *name = table[i].name;
    }
    return true;
}
