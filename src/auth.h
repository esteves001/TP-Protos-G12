#ifndef AUTH_H_Wq2Nf8Jk5Rt1Zx7Cv4Bm9Hd3Lp6Ys0Ta
#define AUTH_H_Wq2Nf8Jk5Rt1Zx7Cv4Bm9Hd3Lp6Ys0Ta

#include <stdint.h>
#include <stdbool.h>

#include "buffer.h"

/**
 * auth.c - parser incremental de la subnegociación usuario/contraseña
 *          (RFC 1929 §2) y marshall de la respuesta del servidor.
 *
 *   +----+------+----------+------+----------+
 *   |VER | ULEN |  UNAME   | PLEN |  PASSWD  |
 *   +----+------+----------+------+----------+
 *   | 1  |  1   | 1 to 255 |  1   | 1 to 255 |
 *   +----+------+----------+------+----------+
 *
 * VER es la versión del subprotocolo (0x01), no la de SOCKS (0x05).
 *
 * El parser se alimenta de a un byte y guarda estado entre llamadas, así
 * que tolera que el mensaje llegue fragmentado o pegado a otros. Solo
 * valida la forma del mensaje (capa sintáctica); decidir si las
 * credenciales son válidas es de quien lo usa (users_check).
 *
 * Respuesta del servidor:
 *
 *   +----+--------+
 *   |VER | STATUS |
 *   +----+--------+
 *   | 1  |   1    |
 *   +----+--------+
 *
 * STATUS 0x00 = éxito; cualquier otro valor = falla y el servidor cierra.
 */

/** estados del parser */
enum auth_state {
    /** esperando el byte VER */
    auth_version,
    /** esperando el byte ULEN */
    auth_ulen,
    /** leyendo los ULEN bytes de UNAME */
    auth_uname,
    /** esperando el byte PLEN */
    auth_plen,
    /** leyendo los PLEN bytes de PASSWD */
    auth_passwd,

    // estados terminales
    /** mensaje completo y válido */
    auth_done,
    /** VER distinto de 0x01 */
    auth_error_unsupported_version,
    /** ULEN o PLEN igual a 0 (RFC 1929: mínimo 1) */
    auth_error_empty_field,
};

/** largo máximo de UNAME y PASSWD: un byte de largo */
#define AUTH_FIELD_MAX 255

struct auth_parser {
    /**
     * nombre y clave recibidos, con sus largos (ULEN y PLEN). Válidos en
     * auth_done. Son secuencias de octetos: pueden contener 0x00, así que
     * compararlos con strcmp sería incorrecto. Se agrega un '\0' al final
     * solo por comodidad para imprimir.
     */
    uint8_t          uname[AUTH_FIELD_MAX + 1];
    uint8_t          ulen;
    uint8_t          passwd[AUTH_FIELD_MAX + 1];
    uint8_t          plen;

    /******** zona privada ********/
    enum auth_state  state;
    /** bytes que faltan del campo en curso */
    uint8_t          remaining;
    /** posición de escritura en el campo en curso */
    uint8_t          i;
};

/** inicializa el parser */
void
auth_parser_init(struct auth_parser *p);

/** entrega un byte al parser. retorna el nuevo estado */
enum auth_state
auth_parser_feed(struct auth_parser *p, const uint8_t b);

/**
 * por cada elemento del buffer llama a `auth_parser_feed' hasta que
 * el parsing se encuentra completo o se requieren mas bytes. Lo que
 * sigue al mensaje queda en el buffer sin consumir.
 *
 * @param errored parametro de salida. si es diferente de NULL se deja dicho
 *   si el parsing se debió a una condición de error.
 */
enum auth_state
auth_consume(buffer *b, struct auth_parser *p, bool *errored);

/**
 * Permite distinguir a quien usa auth_parser_feed si debe seguir
 * enviando caracters o no.
 *
 * En caso de haber terminado permite tambien saber si se debe a un error.
 */
bool
auth_is_done(const enum auth_state state, bool *errored);

/**
 * serializa en b la respuesta: VER STATUS.
 *
 * Retorna la cantidad de bytes escritos (2), o -1 si no hay espacio
 * suficiente en el buffer.
 */
int
auth_marshall(buffer *b, const uint8_t status);

#endif
