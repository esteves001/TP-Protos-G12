#ifndef LOG_H_Pz4Kt7Mw2Qn9Xr1Vb6Hc3Ld8Fs5Jg0Ya
#define LOG_H_Pz4Kt7Mw2Qn9Xr1Vb6Hc3Ld8Fs5Jg0Ya

#include <stddef.h>
#include <time.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include "request.h"
#include "socks5.h"

/**
 * log.c - registro de acceso (consigna §1.8): quién se conectó a dónde y
 *         cuándo, para que un administrador pueda responder una queja.
 *
 * Una línea por request respondido, en stdout, con campos separados por
 * tabulador:
 *
 *   2026-12-06T18:00:00Z  juan  A  127.0.0.1  54321  example.com  80  0
 *   fecha ISO 8601 (UTC)  user  ^  ip cliente puerto destino      pto REP
 *
 *   - fecha: momento en que se envió el reply, UTC, segundos.
 *   - usuario: el autenticado por RFC 1929, o `-' si no hubo autenticación.
 *   - `A': tipo de registro. Acceso. (La 2.ª entrega agrega otro tipo
 *     para las credenciales POP3 capturadas.)
 *   - ip y puerto del cliente, tal como lo vio accept.
 *   - destino tal como lo pidió el cliente: el FQDN si mandó ATYP 03, la
 *     IP literal si mandó 01 o 04, `-' si el ATYP no se entendió (REP 08).
 *   - puerto destino, decimal.
 *   - REP con el que se respondió, decimal (0 = conectó; RFC 1928 §6).
 *
 * Los bytes de control y los no imprimibles del usuario y del FQDN se
 * reemplazan por `?': el FQDN viene del cliente, y un `\n' adentro
 * permitiría inventar líneas del registro.
 *
 * Se escribe al enviar el reply, no al cerrar: ahí todavía está el request
 * (`struct socks5' lo pisa al entrar a COPY) y una conexión larga no deja
 * su rastro recién al terminar.
 *
 * `log_access_format' arma la línea en un buffer, sin fecha actual ni
 * salida, para poder probarla; `log_access' es la que usa el servidor.
 */

/** tamaño que alcanza para cualquier línea (sin el `\0') */
#define LOG_ACCESS_LINE_MAX 640

/**
 * arma la línea de acceso (sin `\n') en `buf'.
 *
 * @param when     segundos desde la época, se imprime en UTC
 * @param client   dirección del cliente (AF_INET o AF_INET6)
 * @param username usuario autenticado, NULL o "" si no hubo
 * @param req      request tal como lo dejó el parser
 * @param rep      REP con el que se respondió
 * @return largo escrito, o -1 si `buf' no alcanza (como snprintf, no
 *         escribe de más)
 */
int log_access_format(char *buf, size_t size, time_t when, const struct sockaddr *client,
                      const char *username, const struct request *req, enum socks5_rep rep);

/** escribe la línea de acceso en stdout con la fecha actual */
void log_access(const struct sockaddr *client, const char *username, const struct request *req,
                enum socks5_rep rep);

#endif
