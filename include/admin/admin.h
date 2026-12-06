#ifndef ADMIN_H_Rb6Yn2Kq8Wf3Xs9Lt1Hd5Mc7Vp0Gj4Za
#define ADMIN_H_Rb6Yn2Kq8Wf3Xs9Lt1Hd5Mc7Vp0Gj4Za

#include <stdbool.h>
#include <stddef.h>

#include "buffer.h"
#include "selector.h"
#include "admin_parser.h"

/**
 * admin.c - servidor del protocolo de administración
 *           (docs/protocolo-admin.txt).
 *
 * La sesión (admin_session_*) interpreta comandos ya parseados y escribe
 * las respuestas en un buffer, sin tocar sockets. La parte de red
 * (admin_passive_*) la conecta al selector.
 */

/** AUTH fallidos por sesión antes de cerrar la conexión */
#define ADMIN_AUTH_ATTEMPTS 3

enum admin_user_result {
    ADMIN_USER_OK,
    ADMIN_USER_EXISTS,
    ADMIN_USER_NOT_FOUND,
    ADMIN_USER_FULL,
};

/**
 * operaciones que el admin le pide a los módulos de usuarios y métricas.
 * Un puntero en NULL hace que su comando responda 503.
 */
struct admin_ops {
    /** OK, EXISTS o FULL */
    enum admin_user_result (*user_add)   (const char *name, const char *pass);
    /** OK o NOT_FOUND */
    enum admin_user_result (*user_del)   (const char *name);
    /** OK o NOT_FOUND */
    enum admin_user_result (*user_passwd)(const char *name, const char *pass);
    /** i-ésimo usuario. Retorna false si no hay más */
    bool                   (*user_at)    (size_t i, const char **name);
    /** i-ésima métrica. Retorna false si no hay más */
    bool                   (*metric_at)  (size_t i, const char **name,
                                          unsigned long long *value);
};

/** dato del socket pasivo: operaciones y credencial de `-a' (NULL si no hay) */
struct admin_server {
    const struct admin_ops *ops;
    const char             *user;
    const char             *pass;
};

/** respuesta multilínea en curso */
enum admin_listing {
    ADMIN_LIST_NONE,
    ADMIN_LIST_STATS,
    ADMIN_LIST_USERS,
    ADMIN_LIST_CONFIG,
};

/** estado de una conexión de admin */
struct admin_session {
    const struct admin_server *server;
    bool                       authenticated;
    unsigned                   failures;
    /** hay que cerrar después de enviar lo que quedó en el buffer */
    bool                       closing;
    enum admin_listing         listing;
    /** próximo elemento del listado en curso */
    size_t                     cursor;
};

void
admin_session_init(struct admin_session *s, const struct admin_server *server);

/** escribe el saludo */
void
admin_session_greet(struct admin_session *s, buffer *wb);

/**
 * ejecuta la línea terminada en `p' y escribe la respuesta. Una respuesta
 * multilínea puede quedar a medias si no entra en `wb': ver
 * admin_session_pending.
 */
void
admin_session_execute(struct admin_session *s, const struct admin_parser *p,
                      buffer *wb);

/** si quedó una respuesta multilínea sin terminar */
bool
admin_session_pending(const struct admin_session *s);

/** sigue la respuesta multilínea con lo que entre en `wb' */
void
admin_session_continue(struct admin_session *s, buffer *wb);

/**
 * cantidad máxima de sesiones de administración abiertas a la vez. Una
 * conexión más recibe "-ERR 429 ..." en lugar del saludo y se cierra. Las
 * sesiones son de un administrador (o un script de monitoreo): con 8 sobra,
 * y acota los fds y la memoria que alguien puede ocupar abriendo
 * conexiones sin autenticarse.
 */
#define ADMIN_MAX_CONNECTIONS 8

/** handle_read del socket pasivo. `key->data' es un struct admin_server */
void
admin_passive_accept(struct selector_key *key);

/**
 * cierra las sesiones con el plazo de inactividad vencido (idle_timeout de
 * la config). Antes del AUTH el plazo corre desde el accept y no se renueva;
 * autenticada, se renueva con cada byte que manda el cliente. Revisa como
 * mucho una vez por segundo; main.c la llama en cada vuelta del selector.
 */
void
admin_sweep(fd_selector s);

#endif
