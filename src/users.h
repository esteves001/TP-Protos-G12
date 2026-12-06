#ifndef USERS_H_Hx3Kp9Rt2Vn7Lm4Qw8Zc1Bd6Fy0Js5Ga
#define USERS_H_Hx3Kp9Rt2Vn7Lm4Qw8Zc1Bd6Fy0Js5Ga

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>   // buffer.h (vía admin.h) usa uint8_t sin incluirlo

#include "admin.h"

/**
 * users.c - tabla de usuarios del proxy, mutable en runtime.
 *
 * Es la fuente de verdad para la autenticación usuario/contraseña
 * (RFC 1929): `users_check' la consulta en cada conexión SOCKS. La llenan
 * `main.c' (opción `-u') y el protocolo de administración (ADDUSER, DELUSER,
 * PASSWD, USERS) a través de `struct admin_ops'; por eso las operaciones de
 * alta/baja/cambio tienen exactamente esas firmas y devuelven
 * `enum admin_user_result'.
 *
 * Tabla fija de USERS_MAX entradas, sin memoria dinámica. Nombre y clave
 * tienen entre 1 y USERS_FIELD_MAX bytes (RFC 1929 §2: ULEN y PLEN son un
 * byte, 1..255) y se guardan en texto plano.
 *
 * Solo se accede desde el thread del selector: no hace falta sincronizar.
 * Los cambios aplican a las conexiones que lleguen después; las que ya
 * pasaron la autenticación no se ven afectadas.
 */

/** cantidad máxima de usuarios simultáneos en la tabla */
#define USERS_MAX        64
/** largo máximo de un nombre o una clave, sin el '\0' */
#define USERS_FIELD_MAX  255

/** vacía la tabla */
void
users_init(void);

/**
 * true si existe un usuario cuyo nombre es exactamente los `name_len'
 * octetos de `name' y cuya clave es exactamente los `pass_len' octetos de
 * `pass'. Es la validación de RFC 1929 §2: UNAME y PASSWD son secuencias de
 * octetos con largo explícito, no C strings, así que un 0x00 en el medio
 * no corta la comparación (`juan\0xxx' no es `juan').
 */
bool
users_check(const uint8_t *name, size_t name_len,
            const uint8_t *pass, size_t pass_len);

/** cantidad de usuarios cargados. Con 0 el hello no ofrece usuario/clave */
size_t
users_count(void);

/**
 * true si `s' sirve como nombre o clave: entre 1 y USERS_FIELD_MAX bytes.
 * `users_add' y `users_passwd' lo exigen; sirve para validar `-u' antes.
 */
bool
users_valid_field(const char *s);

/**
 * agrega un usuario. ADMIN_USER_EXISTS si ya hay uno con ese nombre,
 * ADMIN_USER_FULL si la tabla está llena o si `name'/`pass' no cumplen
 * `users_valid_field'.
 */
enum admin_user_result
users_add(const char *name, const char *pass);

/** borra un usuario. ADMIN_USER_NOT_FOUND si no existe */
enum admin_user_result
users_del(const char *name);

/**
 * cambia la clave de un usuario. ADMIN_USER_NOT_FOUND si no existe,
 * ADMIN_USER_FULL si `pass' no cumple `users_valid_field'.
 */
enum admin_user_result
users_passwd(const char *name, const char *pass);

/**
 * i-ésimo usuario (en orden de la tabla, sin huecos). Retorna false si no
 * hay más. Deja en `*name' un puntero interno, válido hasta la próxima
 * modificación de la tabla.
 */
bool
users_at(size_t i, const char **name);

#endif
