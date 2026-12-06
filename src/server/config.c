#include <string.h>

#include "config.h"

#define N(x) (sizeof(x)/sizeof((x)[0]))

struct config_def {
    const enum config_key  key;
    const char            *name;
    const unsigned long    min;
    const unsigned long    max;
    unsigned long          value;
};

static struct config_def defs[] = {
    {
        .key   = CONFIG_BUFFER_SIZE,
        .name  = "buffer_size",
        .min   = 1024,
        .max   = 65536,
        .value = 4096,
    },
    {
        .key   = CONFIG_LINGER_TIMEOUT,
        .name  = "linger_timeout",
        .min   = 1,
        .max   = 9,
        .value = 5,
    },
    {
        .key   = CONFIG_CONNECT_TIMEOUT,
        .name  = "connect_timeout",
        .min   = 1,
        .max   = 60,
        .value = 10,
    },
    {
        // 120 s: más que el keep-alive de los servidores HTTP comunes (nginx
        // 75 s, Apache 5 s) y que el de Firefox (115 s), así casi siempre
        // cierra primero un extremo y no el proxy; y acota cuánto ocupa sus
        // fds un cliente que se queda callado en el handshake. Hasta 1 h:
        // para sesiones largas sin tráfico (SSH) conviene el keep-alive de
        // la aplicación. Ver docs/etapa6.md.
        .key   = CONFIG_IDLE_TIMEOUT,
        .name  = "idle_timeout",
        .min   = 1,
        .max   = 3600,
        .value = 120,
    },
};

static struct config_def *
find_by_key(const enum config_key key) {
    for(size_t i = 0; i < N(defs); i++) {
        if(defs[i].key == key) {
            return defs + i;
        }
    }
    return NULL;
}

static struct config_def *
find_by_name(const char *name) {
    for(size_t i = 0; i < N(defs); i++) {
        if(0 == strcmp(defs[i].name, name)) {
            return defs + i;
        }
    }
    return NULL;
}

static bool
parse_value(const char *s, const unsigned long max, unsigned long *out) {
    unsigned long v = 0;

    if('\0' == *s) {
        return false;
    }
    for(; '\0' != *s; s++) {
        if(*s < '0' || *s > '9') {
            return false;
        }
        v = v * 10 + (unsigned long) (*s - '0');
        if(v > max) {
            return false;
        }
    }
    *out = v;
    return true;
}

unsigned long
config_get(const enum config_key key) {
    const struct config_def *d = find_by_key(key);
    return NULL == d ? 0 : d->value;
}

enum config_status
config_set(const char *name, const char *value) {
    struct config_def *d = find_by_name(name);
    unsigned long      v;

    if(NULL == d) {
        return CONFIG_UNKNOWN_KEY;
    }
    if(!parse_value(value, d->max, &v) || v < d->min) {
        return CONFIG_OUT_OF_RANGE;
    }
    d->value = v;
    return CONFIG_OK;
}

bool
config_entry(const size_t i, const char **name, unsigned long *value) {
    if(i >= N(defs)) {
        return false;
    }
    *name  = defs[i].name;
    *value = defs[i].value;
    return true;
}
