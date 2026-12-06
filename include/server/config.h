#ifndef CONFIG_H_Qm7Rt2Lx9Vb4Nc8Hs1Kd6Wp3Fz0Jy5Ga
#define CONFIG_H_Qm7Rt2Lx9Vb4Nc8Hs1Kd6Wp3Fz0Jy5Ga

#include <stdbool.h>
#include <stddef.h>

/**
 * config.c - configuración modificable en runtime desde el protocolo de
 *            administración. Cada clave tiene nombre, rango y valor por
 *            defecto. Solo se accede desde el thread del selector.
 */

enum config_key {
    /** tamaño de cada uno de los dos buffers de una conexión nueva (bytes) */
    CONFIG_BUFFER_SIZE,
    /** plazo para que el peer cierre tras un reply de error (segundos) */
    CONFIG_LINGER_TIMEOUT,
    /**
     * plazo para resolver el FQDN y para cada intento de connect al origin
     * (segundos)
     */
    CONFIG_CONNECT_TIMEOUT,
    /**
     * inactividad (segundos): plazo para terminar el handshake SOCKS (HELLO,
     * AUTH y REQUEST, desde el accept) y, en COPY, tiempo máximo sin que
     * pase un byte en ninguna dirección. También la sesión de admin.
     */
    CONFIG_IDLE_TIMEOUT,
};

enum config_status {
    CONFIG_OK,
    CONFIG_UNKNOWN_KEY,
    CONFIG_OUT_OF_RANGE,
};

/** valor actual de la clave */
unsigned long
config_get(const enum config_key key);

/**
 * cambia la clave `name' al valor decimal `value'. Si no es un número dentro
 * del rango de la clave retorna CONFIG_OUT_OF_RANGE y no cambia nada.
 */
enum config_status
config_set(const char *name, const char *value);

/** i-ésima clave con su valor actual. Retorna false si no hay más claves */
bool
config_entry(const size_t i, const char **name, unsigned long *value);

#endif
