#ifndef METRICS_H_Wq8Ld3Nz6Tv1Kp5Hs9Rc2Bm4Xf7Jy0Ga
#define METRICS_H_Wq8Ld3Nz6Tv1Kp5Hs9Rc2Bm4Xf7Jy0Ga

#include <stdbool.h>
#include <stddef.h>

#include "socks5.h"

/**
 * metrics.c - contadores de operación del proxy (consigna §1.6).
 *
 * Los incrementa `socks5nio.c' en los puntos donde pasan las cosas (una
 * conexión que entra o se libera, bytes que se envían en COPY, un reply del
 * request, una autenticación fallida) y los lee el protocolo de
 * administración con `metrics_at', que tiene la firma de `metric_at' en
 * `struct admin_ops' (`STATS').
 *
 * Son volátiles (se pierden al reiniciar, la consigna lo permite) y viven
 * en variables estáticas sin sincronización: solo se tocan desde el thread
 * del selector. El thread de DNS no las ve.
 */

/** cada contador. El orden es el de `STATS' */
enum metric {
    /** conexiones SOCKS aceptadas desde el arranque */
    METRIC_HISTORIC_CONNECTIONS,
    /** conexiones SOCKS vivas en este momento */
    METRIC_CURRENT_CONNECTIONS,
    /** máximo que alcanzó `current_connections' */
    METRIC_MAX_CONCURRENT_CONNECTIONS,
    /** bytes enviados en COPY, en ambos sentidos */
    METRIC_BYTES_TRANSFERRED,
    /** bytes enviados al origin (venían del cliente) */
    METRIC_BYTES_CLIENT_TO_ORIGIN,
    /** bytes enviados al cliente (venían del origin) */
    METRIC_BYTES_ORIGIN_TO_CLIENT,
    /** requests respondidos con REP 00 */
    METRIC_REQUESTS_SUCCEEDED,
    /** requests respondidos con REP distinto de 00 */
    METRIC_REQUESTS_FAILED,
    /** autenticaciones usuario/contraseña rechazadas (RFC 1929) */
    METRIC_AUTH_FAILURES,

    /** cantidad de contadores, no es uno */
    METRIC_COUNT,
};

/** pone todos los contadores en cero */
void metrics_init(void);

/** entró una conexión SOCKS: historic + 1, current + 1 (y el máximo si corresponde) */
void metrics_connection_opened(void);

/** se liberó una conexión SOCKS: current - 1 */
void metrics_connection_closed(void);

/** se enviaron `n' bytes al origin */
void metrics_bytes_client_to_origin(size_t n);

/** se enviaron `n' bytes al cliente */
void metrics_bytes_origin_to_client(size_t n);

/** se respondió el request con `rep' */
void metrics_request_replied(enum socks5_rep rep);

/** una autenticación usuario/contraseña falló */
void metrics_auth_failed(void);

/** valor actual del contador */
unsigned long long metrics_get(enum metric m);

/**
 * i-ésimo contador con su nombre (el que muestra `STATS') y su valor.
 * Retorna false cuando no hay más. Firma de `metric_at' en `struct admin_ops'.
 */
bool metrics_at(size_t i, const char **name, unsigned long long *value);

#endif
