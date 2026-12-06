#ifndef ADMIN_PARSER_H_Hk3Wq8Zr5Tn1Vm7Lc2Px9Bd4Js6Fy0Ge
#define ADMIN_PARSER_H_Hk3Wq8Zr5Tn1Vm7Lc2Px9Bd4Js6Fy0Ge

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "buffer.h"

/**
 * admin_parser.c - parser incremental de una línea del protocolo de
 *                  administración (docs/protocolo-admin.txt §5).
 *
 *   comando = *SP palabra *( 1*SP argumento ) *SP [CR] LF
 *
 * Se alimenta de a un byte y termina en el LF. Ante un error descarta el
 * resto de la línea, así el próximo comando se parsea desde el principio.
 */

/** largo máximo de una línea, terminador incluido */
#define ADMIN_LINE_MAX     512
#define ADMIN_KEYWORD_MAX  16
#define ADMIN_ARG_MAX      255
#define ADMIN_ARGS_MAX     2

enum admin_command {
    ADMIN_CMD_AUTH,
    ADMIN_CMD_QUIT,
    ADMIN_CMD_STATS,
    ADMIN_CMD_USERS,
    ADMIN_CMD_ADDUSER,
    ADMIN_CMD_DELUSER,
    ADMIN_CMD_PASSWD,
    ADMIN_CMD_CONFIG,
    ADMIN_CMD_SET,
};

/** estados del parser */
enum admin_state {
    /** leyendo la línea */
    admin_line,

    // estados terminales
    /** línea válida: `command' y `args' completos */
    admin_done,
    /** palabra clave desconocida o línea vacía (400) */
    admin_error_unknown_command,
    /** cantidad de argumentos incorrecta para el comando (400) */
    admin_error_arguments,
    /** byte de control, CR suelto o argumento demasiado largo (400) */
    admin_error_invalid,
    /** más de ADMIN_LINE_MAX bytes (413) */
    admin_error_too_long,
};

struct admin_parser {
    enum admin_state   state;
    enum admin_command command;
    uint8_t            argc;
    char               keyword[ADMIN_KEYWORD_MAX + 1];
    char               args[ADMIN_ARGS_MAX][ADMIN_ARG_MAX + 1];

    /******** zona privada ********/
    size_t             line_len;
    size_t             token_len;
    unsigned           tokens;
    bool               in_token;
    bool               cr;
    /** primer error de la línea, se reporta al llegar el LF */
    enum admin_state   error;
};

/** inicializa el parser para una línea nueva */
void
admin_parser_init(struct admin_parser *p);

/** entrega un byte al parser. retorna el nuevo estado */
enum admin_state
admin_parser_feed(struct admin_parser *p, const uint8_t b);

/**
 * alimenta el parser desde el buffer hasta terminar una línea o vaciarlo.
 * No consume bytes de la línea siguiente.
 *
 * @param errored parametro de salida. si es diferente de NULL se deja dicho
 *   si la línea terminó con error.
 */
enum admin_state
admin_consume(buffer *b, struct admin_parser *p, bool *errored);

/** si el estado es terminal. En `errored' deja si se debe a un error */
bool
admin_is_done(const enum admin_state state, bool *errored);

#endif
