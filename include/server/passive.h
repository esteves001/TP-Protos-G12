#ifndef PASSIVE_H_Hn4Wq8Zr2Tc6Ly0Bv3Kx7Jm1
#define PASSIVE_H_Hn4Wq8Zr2Tc6Ly0Bv3Kx7Jm1

#include <stdbool.h>

/**
 * passive.c - sockets pasivos (servidor TCP) del proxy SOCKS y del
 *             protocolo de administración.
 */

/**
 * socket pasivo no bloqueante en `addr' (IPv4 o IPv6 literal) y `port'.
 *
 * Los sockets IPv6 llevan IPV6_V6ONLY: "::" escucha solo IPv6 y puede
 * convivir con "0.0.0.0" en el mismo puerto (sin esa opción Linux lo
 * rechaza con EADDRINUSE).
 *
 * @return el fd, o -1 con errno seteado (EINVAL si `addr' no es un literal
 *         IPv4 ni IPv6; EAFNOSUPPORT si el host no tiene IPv6)
 */
int passive_socket(const char *addr, unsigned short port);

#include "selector.h"

/**
 * true si el errno de un accept fallido es falta de descriptores: EMFILE
 * (el proceso llegó a RLIMIT_NOFILE) o ENFILE (el sistema entero).
 */
bool passive_out_of_fds(int err);

/**
 * deja de aceptar en el socket pasivo `fd' (interés OP_NOOP) hasta el
 * próximo passive_resume. Se llama cuando accept falla por falta de fds:
 * la conexión pendiente sigue en el backlog y el fd pasivo sigue listo, así
 * que con OP_READ el selector volvería a llamar al accept en cada vuelta
 * (CPU al 100 %) sin poder aceptarla.
 */
void passive_pause(fd_selector s, int fd);

/**
 * vuelve a OP_READ todos los pasivos pausados. Se llama al liberar una
 * conexión (SOCKS o admin): su fd queda libre para el próximo accept.
 * Sin pasivos pausados no hace nada.
 */
void passive_resume(fd_selector s);

/**
 * reintento periódico: como mucho una vez por segundo llama a
 * passive_resume. Cubre el caso en que ninguna conexión propia va a
 * liberarse (p. ej. ENFILE: los fds los tiene otro proceso). Si siguen
 * faltando, el accept falla una vez y se pausa de nuevo: un intento por
 * segundo, no un loop. main.c lo llama en cada vuelta del selector.
 */
void passive_retry(fd_selector s);

#endif
