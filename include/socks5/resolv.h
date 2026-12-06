#ifndef RESOLV_H_q8Zt3LwK1pV6xN0cR5mB2yJ7
#define RESOLV_H_q8Zt3LwK1pV6xN0cR5mB2yJ7

#include <stdbool.h>
#include <netdb.h>
#include <netinet/in.h>

#include "selector.h"
#include "socks5.h"

/**
 * resolv.c - resolución de nombres (getaddrinfo) fuera del thread del
 *            selector.
 *
 * getaddrinfo(3) bloquea, así que no puede correr en el thread del
 * selector. `resolv_start' lanza un thread que resuelve y, al terminar,
 * avisa con selector_notify_block(selector, fd, data). El resultado se
 * retira con `resolv_take' desde el handle_block del fd.
 *
 * El thread nunca toca el estado de la conexión: `data' solo identifica
 * al dueño frente al selector. Quién libera el job lo decide un mutex:
 *
 *   - si el thread termina primero, deja el resultado y avisa; lo libera
 *     `resolv_take' (o `resolv_abandon', si la conexión se cerró antes de
 *     retirarlo).
 *   - si la conexión se cierra primero (`resolv_abandon'), el thread lo
 *     libera al terminar y no avisa: así no toca un selector que quizás
 *     ya se destruyó (apagado del servidor).
 *
 * Todas las funciones salvo el thread interno se llaman solo desde el
 * thread del selector.
 *
 * Los threads son joinables y se recogen con pthread_join desde el thread
 * del selector: en `resolv_start' los que ya terminaron (así no se acumulan
 * zombies) y en `resolv_shutdown' todos. Un join solo se hace sobre un
 * thread que ya avisó que terminó, así que no espera a nada externo: lo que
 * le queda es el epílogo de glibc. Con threads detached el proceso podía
 * salir mientras glibc liberaba el TLS y el estado del resolver del thread,
 * y valgrind lo reportaba como "possibly lost" de forma intermitente.
 *
 * Al apagar el servidor, `resolv_shutdown' espera (con tope) a que
 * terminen los threads que siguen en getaddrinfo, para que el proceso no
 * termine con un thread a mitad de la consulta.
 */
struct resolv_job;

/**
 * lanza la resolución de `host':`port' (TCP, IPv4 o IPv6).
 *
 * @param s     selector al que se avisa
 * @param fd    fd al que llega el handle_block
 * @param data  dueño del fd (el mismo `data' con el que está registrado)
 * @param host  nombre terminado en NUL (se copia, como mucho 255 bytes)
 * @param port  puerto en network order
 *
 * @return el job, o NULL si no se pudo lanzar (sin memoria, sin threads)
 */
struct resolv_job *resolv_start(fd_selector s, int fd, void *data, const char *host,
                                in_port_t port);

/**
 * retira el resultado de un job. Si el thread todavía no terminó (un
 * aviso viejo que no era para este job) retorna false y no cambia nada.
 * Si terminó, libera el job y retorna true con:
 *
 * @param res  la lista de direcciones (el que llama la libera con
 *             freeaddrinfo), o NULL si no resolvió
 * @param rep  SOCKS5_REP_SUCCEEDED o el REP del error (gai_error_to_rep)
 */
bool resolv_take(struct resolv_job *job, struct addrinfo **res, enum socks5_rep *rep);

/**
 * la conexión ya no quiere el resultado (se cerró). El job se libera
 * ahora si el thread terminó, o lo libera el thread al terminar. Después
 * de llamarla `job' no se puede usar más.
 */
void resolv_abandon(struct resolv_job *job);

/**
 * espera a lo sumo `seconds' a que terminen los threads de resolución que
 * sigan vivos (p. ej. abandonados porque venció su plazo y el DNS todavía
 * no contestó). Se llama una vez al apagar, después de destruir el
 * selector: bloquea, así que nunca mientras se atienden conexiones.
 *
 * getaddrinfo no se puede interrumpir de forma segura (pthread_cancel no
 * garantiza que glibc libere lo suyo), por eso se espera en vez de matar.
 * El tope evita que un DNS que no contesta impida apagar el servidor.
 * Los threads que terminaron se joinean antes de volver: cuando retorna
 * true, no queda ninguno ni a mitad de su salida.
 *
 * @return true si no quedó ninguno vivo, false si venció el tope
 */
bool resolv_shutdown(unsigned seconds);

#endif
