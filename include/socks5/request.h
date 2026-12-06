#ifndef REQUEST_H_7kD2mQ9vX4nB8rT1wL6cY3hJ0sF5gZa
#define REQUEST_H_7kD2mQ9vX4nB8rT1wL6cY3hJ0sF5gZa

#include <stdint.h>
#include <stdbool.h>
#include <sys/socket.h>
#include <netinet/in.h>

#include "buffer.h"
#include "socks5.h"

/**
 * request.c - parser incremental del request del cliente (RFC 1928 §4)
 *             y marshall de la respuesta del servidor (RFC 1928 §6).
 *
 *   +----+-----+-------+------+----------+----------+
 *   |VER | CMD |  RSV  | ATYP | DST.ADDR | DST.PORT |
 *   +----+-----+-------+------+----------+----------+
 *   | 1  |  1  | X'00' |  1   | Variable |    2     |
 *   +----+-----+-------+------+----------+----------+
 *
 * DST.ADDR según ATYP:
 *   - X'01' IPv4: 4 bytes
 *   - X'03' FQDN: 1 byte de largo (1..255) seguido del nombre, sin NUL
 *   - X'04' IPv6: 16 bytes
 *
 * El parser se alimenta de a un byte y guarda estado entre llamadas, así
 * que tolera que el mensaje llegue fragmentado. Deja el destino en el
 * `struct request' apuntado por el parser.
 *
 * Respuesta del servidor:
 *
 *   +----+-----+-------+------+----------+----------+
 *   |VER | REP |  RSV  | ATYP | BND.ADDR | BND.PORT |
 *   +----+-----+-------+------+----------+----------+
 *   | 1  |  1  | X'00' |  1   | Variable |    2     |
 *   +----+-----+-------+------+----------+----------+
 */

/** dirección destino, interpretada según `atyp' */
union socks_addr {
    /** ATYP=03: nombre terminado en NUL (máximo 255 caracteres + NUL) */
    char                fqdn[UINT8_MAX + 1];
    /** ATYP=01: familia, dirección y puerto en network order */
    struct sockaddr_in  ipv4;
    /** ATYP=04: familia, dirección y puerto en network order */
    struct sockaddr_in6 ipv6;
};

/** destino pedido por el cliente */
struct request {
    /** CMD tal como llegó (puede no ser un `enum socks5_cmd' válido) */
    uint8_t           cmd;
    /** ATYP tal como llegó */
    uint8_t           atyp;
    union socks_addr  dest_addr;
    /** DST.PORT en network order */
    in_port_t         dest_port;
};

/** estados del parser */
enum request_state {
    /** esperando el byte VER */
    request_version,
    /** esperando el byte CMD */
    request_cmd,
    /** esperando el byte RSV */
    request_rsv,
    /** esperando el byte ATYP */
    request_atyp,
    /** ATYP=03: esperando el byte de largo del FQDN */
    request_dstaddr_fqdn_len,
    /** leyendo los bytes de DST.ADDR */
    request_dstaddr,
    /** leyendo los 2 bytes de DST.PORT */
    request_dstport,

    // estados terminales
    /** mensaje completo y válido, con CMD=CONNECT */
    request_done,
    /** mensaje completo pero CMD != CONNECT: responder REP 07 */
    request_error_unsupported_cmd,
    /** ATYP desconocido: responder REP 08. No se consumió DST.ADDR */
    request_error_unsupported_atyp,
    /** VER distinto de 0x05 */
    request_error_unsupported_version,
    /** RSV distinto de 0x00 */
    request_error_invalid_rsv,
    /** ATYP=03 con largo 0 */
    request_error_invalid_fqdn_len,
};

struct request_parser {
    /** dónde se deja el destino parseado. debe setearse antes de init */
    struct request    *request;

    /******** zona privada ********/
    enum request_state state;
    /** bytes que tiene el campo que se está leyendo (DST.ADDR o DST.PORT) */
    uint16_t           n;
    /** bytes ya leídos de ese campo */
    uint16_t           i;
};

/**
 * inicializa el parser y pone en cero `p->request'. `request' ya debe
 * estar seteado.
 */
void
request_parser_init(struct request_parser *p);

/** entrega un byte al parser. retorna el nuevo estado */
enum request_state
request_parser_feed(struct request_parser *p, const uint8_t b);

/**
 * por cada elemento del buffer llama a `request_parser_feed' hasta que
 * el parsing se encuentra completo o se requieren mas bytes. Los bytes
 * posteriores al request quedan sin consumir en el buffer.
 *
 * @param errored parametro de salida. si es diferente de NULL se deja dicho
 *   si el parsing se debió a una condición de error.
 */
enum request_state
request_consume(buffer *b, struct request_parser *p, bool *errored);

/**
 * Permite distinguir a quien usa request_parser_feed si debe seguir
 * enviando caracters o no.
 *
 * En caso de haber terminado permite tambien saber si se debe a un error.
 * `request_error_unsupported_cmd' y `request_error_unsupported_atyp' son
 * errores: el request no se puede atender, pero sí se puede responder.
 */
bool
request_is_done(const enum request_state state, bool *errored);

/**
 * REP con el que hay que responder a un request que terminó en `state'.
 * Para `request_done' retorna SOCKS5_REP_SUCCEEDED (el resultado real
 * depende de la conexión con el origin, ver `errno_to_rep').
 */
enum socks5_rep
request_state_to_rep(const enum request_state state);

/**
 * REP correspondiente al errno de un connect (o de SO_ERROR).
 * 0 significa que conectó. Errores sin mapeo específico dan
 * SOCKS5_REP_GENERAL_FAILURE.
 */
enum socks5_rep
errno_to_rep(const int e);

/**
 * REP correspondiente al resultado de getaddrinfo(3) para un FQDN.
 *
 *   - 0                                   -> SOCKS5_REP_SUCCEEDED
 *   - EAI_NONAME, EAI_FAIL, EAI_AGAIN
 *     (y EAI_NODATA / EAI_ADDRFAMILY si
 *     la plataforma los define)           -> SOCKS5_REP_HOST_UNREACHABLE
 *   - EAI_SYSTEM                          -> errno_to_rep(`saved_errno')
 *   - cualquier otro (EAI_MEMORY, hints
 *     inválidos, ...)                     -> SOCKS5_REP_GENERAL_FAILURE
 *
 * `saved_errno' es el errno que dejó getaddrinfo: solo se usa con
 * EAI_SYSTEM, y hay que guardarlo antes de llamar a cualquier otra cosa.
 */
enum socks5_rep gai_error_to_rep(const int gai_error, const int saved_errno);

/**
 * serializa en buff la respuesta al request: VER REP RSV ATYP BND.ADDR
 * BND.PORT.
 *
 * Si `rep' es SOCKS5_REP_SUCCEEDED y `bnd' es una sockaddr AF_INET o
 * AF_INET6, BND es esa dirección y puerto. En cualquier otro caso
 * (error, `bnd' NULL o de otra familia) BND es ATYP=01 0.0.0.0:0.
 *
 * Retorna la cantidad de bytes escritos, o -1 si no hay espacio
 * suficiente en el buffer (en ese caso no escribe nada).
 */
int
request_marshall(buffer *b, const enum socks5_rep rep,
                 const struct sockaddr *bnd);

#endif
