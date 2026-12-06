#ifndef PASSIVE_H_Hn4Wq8Zr2Tc6Ly0Bv3Kx7Jm1
#define PASSIVE_H_Hn4Wq8Zr2Tc6Ly0Bv3Kx7Jm1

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

#endif
