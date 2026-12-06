/**
 * metrics.c - contadores de operación del proxy
 */
#include "metrics.h"

#define N(x) (sizeof(x) / sizeof((x)[0]))

/** nombres tal como los lista STATS, en el orden de `enum metric' */
static const char *const names[METRIC_COUNT] = {
    [METRIC_HISTORIC_CONNECTIONS]       = "historic_connections",
    [METRIC_CURRENT_CONNECTIONS]        = "current_connections",
    [METRIC_MAX_CONCURRENT_CONNECTIONS] = "max_concurrent_connections",
    [METRIC_BYTES_TRANSFERRED]          = "bytes_transferred",
    [METRIC_BYTES_CLIENT_TO_ORIGIN]     = "bytes_client_to_origin",
    [METRIC_BYTES_ORIGIN_TO_CLIENT]     = "bytes_origin_to_client",
    [METRIC_REQUESTS_SUCCEEDED]         = "requests_succeeded",
    [METRIC_REQUESTS_FAILED]            = "requests_failed",
    [METRIC_AUTH_FAILURES]              = "auth_failures",
};

static unsigned long long values[METRIC_COUNT];

void metrics_init(void) {
    for (size_t i = 0; i < N(values); i++) {
        values[i] = 0;
    }
}

void metrics_connection_opened(void) {
    values[METRIC_HISTORIC_CONNECTIONS]++;
    values[METRIC_CURRENT_CONNECTIONS]++;
    if (values[METRIC_CURRENT_CONNECTIONS] > values[METRIC_MAX_CONCURRENT_CONNECTIONS]) {
        values[METRIC_MAX_CONCURRENT_CONNECTIONS] = values[METRIC_CURRENT_CONNECTIONS];
    }
}

void metrics_connection_closed(void) {
    // no debería pasar (cada closed tiene su opened), pero un contador que
    // da la vuelta sería peor que uno que se queda en 0
    if (values[METRIC_CURRENT_CONNECTIONS] > 0) {
        values[METRIC_CURRENT_CONNECTIONS]--;
    }
}

void metrics_bytes_client_to_origin(const size_t n) {
    values[METRIC_BYTES_CLIENT_TO_ORIGIN] += n;
    values[METRIC_BYTES_TRANSFERRED] += n;
}

void metrics_bytes_origin_to_client(const size_t n) {
    values[METRIC_BYTES_ORIGIN_TO_CLIENT] += n;
    values[METRIC_BYTES_TRANSFERRED] += n;
}

void metrics_request_replied(const enum socks5_rep rep) {
    if (SOCKS5_REP_SUCCEEDED == rep) {
        values[METRIC_REQUESTS_SUCCEEDED]++;
    } else {
        values[METRIC_REQUESTS_FAILED]++;
    }
}

void metrics_auth_failed(void) {
    values[METRIC_AUTH_FAILURES]++;
}

unsigned long long metrics_get(const enum metric m) {
    return values[m];
}

bool metrics_at(const size_t i, const char **name, unsigned long long *value) {
    if (i >= METRIC_COUNT) {
        return false;
    }
    *name  = names[i];
    *value = values[i];
    return true;
}
