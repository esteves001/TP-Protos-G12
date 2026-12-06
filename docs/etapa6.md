# Etapa 6: escalabilidad, timeouts y stress

Rama `etapa-6`. Requisitos de la consigna que cubre: §1.1 (al menos 500 clientes simultáneos) y §2.3
(performance, escalabilidad, disponibilidad y pruebas de stress). Este documento es para alguien del grupo
que no estuvo: qué se decidió y por qué, qué se cambió en cada paso y qué problemas aparecieron. Sirve de
base para el informe y para la defensa.

Pasos (un commit cada uno): 1) `poll` en vez de `select`; 2) aviso de DNS por self-pipe; 3) `EMFILE` en el
accept; 4) timeouts de inactividad; 5) seguridad del admin; 6) mensajes de arranque a stderr; 7) stress;
8) `test/e2e/etapa6.sh`.

## 1. Decisiones tomadas

### 1.1 `poll` en vez de `select` (y no `epoll`)

**Qué:** `src/lib/selector.c` usa `poll(2)` en lugar de `pselect(2)`. La interfaz (`selector.h`) no cambió
en este paso, así que el resto del TP no se enteró.

**El problema:** `select` trabaja con `fd_set`, un bitmap de tamaño fijo `FD_SETSIZE` = 1024 bits. Con 500
clientes el servidor usa ~1006 fds (2 por conexión: cliente y origin, más los pasivos SOCKS IPv4/IPv6, el
de admin, stdin/stdout/stderr). Un cliente más y se pasa: `FD_SET(1024, &set)` escribe fuera del `fd_set`
(comportamiento indefinido, pisa la memoria que esté al lado en `struct fdselector`). El esqueleto lo
evitaba rechazando cualquier fd ≥ 1024 (`INVALID_FD`), o sea que con `ulimit -n` alto el servidor no podía
pasar de ~500 conexiones: justo el mínimo que pide la consigna, sin margen.

**Alternativas:**

| | `select` (esqueleto) | `poll` (elegido) | `epoll` |
|---|---|---|---|
| Techo de fds | `FD_SETSIZE` = 1024, fijo en compilación | `RLIMIT_NOFILE` (`ulimit -n`) | `RLIMIT_NOFILE` |
| Costo por vuelta | O(fd máximo) en el kernel y al recorrer | O(fds registrados) | O(fds listos) |
| Portabilidad | POSIX | POSIX | solo Linux |
| Cambios al selector | — | solo `selector.c` | `selector.c` + manejo de estado en el kernel (`epoll_ctl` por cada cambio de interés) |

**Por qué `poll`:** saca el techo, es POSIX (la consigna no pide Linux), y el cambio queda encerrado en
`selector.c` con la misma estructura del esqueleto: donde había `fd_set master_r/master_w` (lo que interesa)
y `slave_r/slave_w` (lo que devolvió el kernel) ahora hay un arreglo `struct pollfd pfds[]` con `events`
(interés) y `revents` (resultado). Para la cantidad que pide la consigna (500 clientes, unos miles de fds),
recorrer el arreglo entero en cada vuelta es barato.

**Qué se pierde:** `poll` sigue siendo O(n) por vuelta: con decenas de miles de conexiones casi todas
quietas, `epoll` escalaría mejor. No es el caso de uso del TP, y `epoll` ataría el TP a Linux y pediría
llevar la cuenta de qué fds ya están dados de alta en el kernel. Además se pierde la máscara atómica de
`pselect` (ver 1.2: se reemplaza el aviso por señal).

**Tamaño de la tabla:** la de items (`fds`) sigue indexada por número de fd (como el esqueleto) y crece por
duplicación; el arreglo que se le pasa a `poll` es aparte y compacto (ver 1.2). El máximo ya no es `FD_SETSIZE` sino el límite blando de `RLIMIT_NOFILE`, leído con
`getrlimit` cada vez que hay que crecer (el proceso puede cambiarlo en caliente). `selector_new(n)` toma `n`
como sugerencia y lo recorta al máximo en vez de fallar: bajo valgrind con `ulimit -n 1024` el programa ve
1012 fds y el `selector_new(1024)` de `main.c` habría dejado al servidor sin arrancar.

**Un fd sin interés no se le pasa a `poll`:** `poll` informa `POLLHUP`/`POLLERR` aunque `events` sea 0. Si
un fd con interés `OP_NOOP` (p. ej. un lado del COPY con los dos buffers trabados, o el pasivo pausado por
`EMFILE`) quedara en el arreglo con `events = 0`, un `POLLHUP` lo despertaría en cada vuelta: CPU al 100 %.
Por eso esos fds no entran al arreglo de `poll` (en el paso 1 iban con `fd = -1`, que `poll` ignora; desde
el arreglo compacto directamente no se agregan). Es lo mismo que pasaba con `select`, donde un fd sin interés
no estaba en ningún `fd_set`.

**Qué cuenta como listo:** `select` marcaba un socket con error o cerrado como legible y escribible. `poll`
lo informa aparte, así que `POLLERR | POLLHUP` se suman tanto a la lectura como a la escritura (el handler
se entera del error al hacer `recv`/`send`/`getsockopt`, igual que antes).

### 1.2 Aviso de DNS por self-pipe en vez de señal

**Qué:** cuando el thread de `getaddrinfo` termina, `selector_notify_block` encola el aviso (como antes) y
escribe un byte en un pipe propio del selector (`wake[1]`). El otro extremo (`wake[0]`) está siempre en la
lista de `poll` para lectura, así que la espera vuelve enseguida; el selector vacía el pipe y despacha los
avisos encolados. El esqueleto hacía `pthread_kill(selector_thread, SIGALRM)` y dependía de que `pselect`
desbloqueara la señal de forma atómica durante la espera.

**Alternativas (las de AGENTS.md §7):**

- (a) self-pipe, elegida.
- (b) Dejar la señal y tratar en `main.c` el error del `pselect` interrumpido como apagado limpio. Tapa el
  síntoma del falso positivo de valgrind (§7) solo en el apagado: el SIGALRM del aviso de DNS lo dispara
  igual en medio de la ejecución.
- (c) Una supresión de valgrind. Esconde el aviso sin cambiar el comportamiento: el `EFAULT` que provoca
  valgrind al reemplazar el argumento seguiría tirando abajo el servidor bajo valgrind.
- `eventfd` en vez de pipe: un solo fd y un contador en vez de bytes, pero es solo Linux. El pipe es POSIX
  y el costo de un fd más es nulo.

**Por qué:** con `poll` (paso 1) ya no hay forma atómica de "desbloquear la señal solo durante la espera"
(`ppoll` existe, pero es una extensión de Linux, no POSIX). Sin eso queda una carrera: un aviso que llega
entre el desbloqueo y la entrada a `poll` no la interrumpe y espera al timeout. Con el self-pipe no hay
carrera: si el byte llega antes de que el selector entre a `poll`, queda en el pipe y `poll` vuelve en el
acto. Además desaparece la causa del falso positivo `pselect6(sig)` de valgrind (§7), que hacía fallar al
azar `etapa2.sh ... valgrind`, y el selector deja de tocar señales del proceso (el esqueleto bloqueaba
`SIGALRM` en todo el programa y le instalaba un handler).

**Qué se pierde:** dos fds por selector (uno solo hay en el servidor). La respuesta de defensa "¿por qué
`pselect`?" cambia: ya no se usa; se usa `poll` + self-pipe, la técnica clásica de D. J. Bernstein para
despertar un loop de eventos desde otro thread o desde un handler.

**Detalle:** el pipe no ocupa un item del selector (no es un fd registrado): va siempre primero en el
arreglo que se le pasa a `poll`. Primero se lo registró como un item más, con su `handle_read`, pero
chocaba con los tests que registran fds ficticios (5, 10): el pipe real podía tener justo ese número. Y
cambiaba `max_fd`, que un test de la cátedra verifica.

**El arreglo de `poll` se arma en cada vuelta y es compacto** (`pollfd_build`): el self-pipe y después,
en orden de fd, solo los fds con interés. Cada item recuerda su posición (`pidx`) para que
`selector_unregister_fd` limpie su `revents` (el equivalente del `FD_CLR` sobre `slave_*`). En el paso 1
el arreglo estaba indexado por número de fd, y en el paso 2 el pipe ocupaba una entrada extra: con el
último fd posible en uso (`RLIMIT_NOFILE - 1`), `poll` recibía `RLIMIT_NOFILE + 1` entradas y fallaba con
`EINVAL` (complicación 3.5). Armarlo cuesta O(fd máximo) por vuelta, lo mismo que ya costaba recorrer los
`fd_set` en `handle_iteration` con `select`.

**SIGTERM:** sigue interrumpiendo `poll` (`EINTR`, `main.c` instala el handler sin `SA_RESTART`) y el
loop sale. Si llega justo entre el chequeo de `done` y la entrada a `poll`, el servidor sale cuando vence
la espera (como mucho `select_timeout`, 1 s). Se acepta: el apagado no es urgente y evitarlo pediría
escribir en el self-pipe desde el handler de la señal, pero el pipe es interno del selector.

### 1.3 `EMFILE`/`ENFILE` en el accept: pausar el socket pasivo

**El problema:** cuando el proceso llega a `RLIMIT_NOFILE`, `accept` falla con `EMFILE` (o `ENFILE` si
es el sistema entero el que no tiene fds). La conexión sigue en el backlog del socket pasivo, así que en la
vuelta siguiente el pasivo sigue "listo para leer", el selector vuelve a llamar al accept, falla otra vez,
y así: el loop gira al 100 % de CPU sin atender nada nuevo hasta que se libere un fd. Medido con el código
de `main` en la VM (`ulimit -n 64`, 80 clientes que no cierran): **200 de 200 ticks de CPU en 2 s**.

**Qué se hace:** si `accept` falla con `EMFILE`/`ENFILE`, el pasivo pasa a `OP_NOOP` (`passive_pause`):
`poll` deja de mirarlo y las conexiones esperan en el backlog (128). Al liberar una conexión (SOCKS o
admin, en su `handle_close`, justo antes del `close` del fd) todos los pasivos pausados vuelven a
`OP_READ` (`passive_resume`). Además `main.c` llama en cada vuelta a `passive_retry`, que reanuda como
mucho una vez por segundo: cubre el caso `ENFILE`, en el que los fds los tiene otro proceso y puede que
ninguna conexión propia se libere. Si siguen faltando fds, el accept falla una vez y se pausa de nuevo: un
intento por segundo, no un loop.

**Alternativas:**

- *Reservar un fd* (abrir `/dev/null` al arrancar; ante `EMFILE`, cerrarlo, aceptar, cerrar la conexión y
  reabrirlo; la técnica que recomienda la documentación de libev y que usa libuv). Saca a los clientes del
  backlog con un cierre inmediato en vez de dejarlos esperando. (nginx hace algo parecido a lo elegido:
  deja de aceptar un rato y vuelve a probar.) Más código y una carrera con otros threads que abran fds (el de DNS); para el TP,
  esperar en el backlog es mejor que rechazar.
- *Dormir* un rato en el accept: bloquea el thread principal (prohibido, §2).
- *No hacer nada*: CPU al 100 % hasta que se libere un fd.

**Qué se pierde:** mientras está pausado, los clientes nuevos esperan en el backlog sin respuesta; si el
backlog se llena, el kernel descarta los SYN y el cliente reintenta. El pasivo del admin se pausa junto con
el de SOCKS (es el mismo límite de fds): sin fds libres el administrador tampoco entra hasta que se libere
uno.

### 1.4 Timeouts de inactividad: una clave, `idle_timeout` (1–3600 s, 120 por defecto)

**Qué:** una conexión SOCKS tiene `idle_timeout` segundos desde el accept para terminar el handshake
(HELLO, AUTH y REQUEST). Ese plazo **no se renueva** con cada byte. En COPY, el plazo arranca al entrar y
**se renueva con cada byte** que pasa en cualquier dirección (`recv` o `send` con `n > 0`). Se reusa el
mecanismo de plazos de las etapas 1 y 2 (`s->deadline` + `socksv5_sweep`, una vez por segundo): vencido,
el sweep cierra la conexión con `socksv5_done`, como ya hacía en CLOSING.

**Por qué el handshake no se renueva:** si se renovara con cada byte, un cliente que manda un byte cada
`idle_timeout - 1` segundos (un *slowloris*) retendría dos fds durante horas (hello + auth + request son
hasta ~1000 bytes). Un cliente real termina el handshake en milisegundos, así que un plazo total no le
cuesta nada. En COPY sí se renueva: una descarga larga puede tardar mucho más que `idle_timeout` y lo que
importa es que no esté parada.

**Los otros estados** ya tenían plazo: RESOLV y cada intento de CONNECTING usan `connect_timeout` (que
pisa el de inactividad; al terminar cada intento vuelve a 0); CLOSING y la espera después de `copy_fail`
usan `linger_timeout`. HELLO_WRITE, AUTH_WRITE y REQUEST_WRITE mandan respuestas de 2 a 22 bytes que
entran siempre en el buffer del socket: no se quedan esperando. Para que el tráfico no renueve la espera
de `linger_timeout` (lo que manda el lado sano después de `copy_fail` se descarta), `struct socks5` lleva
un flag `lingering`; antes esa condición se deducía de `deadline == 0`, que ya no vale porque en COPY
siempre hay plazo.

**Una sola clave o dos:** lo más simple que cumple es una clave (la consigna §1.7 menciona "timeouts" como
algo configurable en caliente, sin más). Dos (handshake y túnel) permitirían un handshake corto y un túnel
largo; con una sola, el valor es un compromiso.

**Valor por defecto, 120 s:** más que el keep-alive de los servidores HTTP comunes (nginx 75 s, Apache 5 s)
y que el de Firefox (115 s), así que en una conexión HTTP persistente casi siempre cierra primero un
extremo y no el proxy. Y acota a 2 minutos lo que un cliente callado en el handshake retiene sus fds.
**Rango 1–3600:** 1 s sirve para los tests; más de una hora sin un byte no es "inactividad" sino una
conexión olvidada, y para sesiones largas sin tráfico (SSH) lo correcto es el keep-alive de la aplicación
(`ServerAliveInterval`).

**Qué se pierde:** una sesión interactiva por el proxy (SSH, IMAP IDLE) sin keep-alive se corta a los
2 minutos sin tráfico (configurable con `SET idle_timeout`). Un cambio por `SET` se aplica a los plazos que
se fijen después: una conexión en el handshake conserva el suyo; en COPY toma el nuevo con el próximo byte.
La resolución es de un segundo: con `idle_timeout 2` la conexión se cierra entre 2 y 3 s.

### 1.5 Seguridad del admin: timeout, límite de sesiones y validación de `-a`

Salieron del code review de la Etapa 5: una conexión al admin que nunca mandaba `AUTH` ocupaba un fd para
siempre, y nada limitaba cuántas se podían abrir.

**Timeout:** las sesiones de admin usan la misma clave `idle_timeout` (sin clave nueva: un solo número que
entender y configurar). Igual que el handshake SOCKS, **antes del `AUTH` el plazo corre desde el accept y
no se renueva**: mandar comandos sin autenticarse (que responden `-ERR 401`) no estira la sesión. Después
del `AUTH`, se renueva con cada byte que manda el cliente (no con lo que manda el servidor: un cliente que
no lee una respuesta larga también está inactivo). Vencido, se cierra sin enviar nada. `admin.c` lleva su
propia lista de sesiones y su `admin_sweep` (una vez por segundo, como `socksv5_sweep`): las conexiones de
admin no son `struct socks5` y no están en la lista de `socks5nio.c`.

**Límite de sesiones: 8** (`ADMIN_MAX_CONNECTIONS` en `admin.h`). Una conexión más se acepta, recibe
`-ERR 429 demasiadas sesiones de administracion` en lugar del saludo y se cierra.

- *Por qué rechazar y no pausar el pasivo* (como con `EMFILE`): el cliente se entera enseguida de por qué
  no entra (`bin/client` muestra el `-ERR`) en vez de quedarse colgado en el backlog.
- *Por qué 429*: los códigos del protocolo siguen la semántica de HTTP (400, 401, 403, 404, 409, 413, 422,
  503, 507) y 429 es "Too Many Requests". 503 ya significa "operación no disponible".
- *Por qué 8 y constante:* las sesiones son de un administrador o de un script de monitoreo; con 8 sobra.
  Cada una ocupa un fd y ~1,3 KB. No es un timeout ni un tamaño de buffer, así que no va a la tabla de
  `config.c` (§6 de AGENTS.md); si hiciera falta cambiarlo en caliente, se agrega una fila.
- *Qué se pierde:* quien ocupe las 8 sesiones (sin autenticarse) deja afuera al administrador hasta
  `idle_timeout` segundos (120 por defecto). Mitigación: el admin escucha por defecto solo en `127.0.0.1`.

**Validación de `-a`:** `args.c` ya exigía de 1 a 255 bytes en usuario y clave. Ahora además exige bytes
0x21–0x7E, que es lo que el protocolo acepta como argumento de `AUTH` (§2 de `protocolo-admin.txt`): con un
espacio, un acento o un control en la credencial, el servidor arrancaba con un admin imposible de
autenticar. Ahora sale con 1 y el motivo. Solo para `-a`: los usuarios del proxy (`-u`) siguen el RFC 1929,
que admite cualquier octeto.

### 1.6 stdout solo para el registro de acceso

`Listening on TCP ...`, `Management on TCP ...` y el `signal 15, cleaning up and exiting` del handler de
SIGTERM salen por **stderr**. stdout queda solo para el registro de acceso (una línea por request), así se
puede redirigir a un archivo o a un procesador de logs sin filtrar nada. El handler de la señal además
pasa de `printf` (que no es async-signal-safe: si la señal cae dentro de otro `printf`, el del registro,
puede corromper el buffer de stdio) a un `write(2)` sobre stderr, y la bandera `done` pasa a
`volatile sig_atomic_t` (el único tipo que C11 garantiza para escribir desde un handler).

### 1.7 Diseño del stress test

La consigna (§2.3) pide responder en el informe cuál es la máxima cantidad de conexiones simultáneas y cómo
se degrada el throughput. `test/e2e/stress.sh` lo mide así:

- **Una corrida por par (límite de fds, clientes):** `ulimit -n` 1024, 4096 y 524288 (el blando de una
  sesión, uno intermedio y el duro de la VM) × 1, 10, 100, 500, 1000 y 2000 clientes. Cada corrida
  levanta un proxy nuevo con ese límite (`bash -c 'ulimit -n N; exec ...'`), así las métricas y la
  memoria no arrastran nada de la anterior. El generador y el origin corren con el límite más alto posible:
  el límite que se estudia es el del proxy.
- **Dos fases:** primero los N clientes hacen el handshake SOCKS (sin auth, CONNECT a un origin local), con
  10 s de plazo; después, cuando **todos** terminaron (una barrera), los que conectaron piden datos a la vez
  y leen durante 5 s. Así todas las conexiones están abiertas al mismo tiempo durante la medición (es lo que
  significa "simultáneas") y el throughput se mide con las N activas, no con las que van quedando.
- **Qué se mide:** conexiones simultáneas según el proxy (`max_concurrent_connections` por `STATS`) y
  aceptadas (`historic_connections`); handshakes ok y fallidos (un cliente que no recibió el REP 00 en 10 s,
  p. ej. porque no quedan fds y espera en el backlog); errores en la descarga (conexión cortada antes de
  tiempo); throughput total (bytes recibidos por los clientes / 5 s) y por conexión (total / conexiones);
  pico de memoria del proxy (`VmHWM` de `/proc`); CPU del proxy durante la descarga (% de un core); y que
  termine con exit 0 al SIGTERM.
- **Origin y generador en Python** (asyncio, un proceso por CPU; el origin con `SO_REUSEPORT`): `python3`
  ya es dependencia de los tests, no hace falta `iperf3` (que no habla SOCKS) ni escribir un generador en C.
  El origin manda bloques de 64 KB sin parar: el tamaño de la descarga lo fija el tiempo, no un archivo.
- **Por qué medir la CPU del proxy:** el generador y el origin corren en la misma máquina y compiten por la
  CPU. Si durante la descarga el proxy está al 100 % de un core, el límite es el proxy (que es un solo
  thread) y no el generador; si estuviera por debajo, el número mediría al generador.
- **Qué se pierde:** es loopback (sin latencia ni pérdida de red) y con el `buffer_size` por defecto (4096);
  la VM tiene 6 CPUs compartidas entre proxy, generador y origin. Los números son de esta máquina, no
  absolutos; lo que importa es la forma de la curva y dónde está el límite.
- **Criterio de falla:** el script termina con 1 si alguna corrida con N dentro de la capacidad (2 fds por
  conexión más ~10 propios: `2N + 10 ≤ ulimit -n`) tuvo errores, o si el proxy no terminó con 0. Por encima
  de la capacidad los errores de handshake son lo que se quiere medir, no una falla.

## 2. Cambios hechos

### Paso 1: `poll` en vez de `select`

Archivos: `src/lib/selector.c` (esqueleto, anotado en `docs/cambios-esqueleto.md`),
`test/unit/selector_test.c`.

| Con `select` | Con `poll` |
|---|---|
| `fd_set master_r, master_w` | `pfds[fd].events` (`POLLIN` / `POLLOUT` según `OP_READ` / `OP_WRITE`) |
| `fd_set slave_r, slave_w` + `memcpy` antes de cada llamada | `pfds[fd].revents` (`poll` no toca `fd` ni `events`: no hace falta copiar) |
| `items_update_fdset_for_fd` (`FD_SET` / `FD_CLR`) | `items_update_pollfd` (`fd = -1` si no hay interés) |
| `FD_ISSET(fd, &slave_r)` en `handle_iteration` | `revents & (POLLIN \| POLLERR \| POLLHUP)` |
| `FD_CLR(fd, &slave_*)` en `selector_unregister_fd` (regresión de la Etapa 1) | `pollfd_init(pfds + fd)` (pone `revents = 0`) |
| `pselect(max_fd + 1, ..., &timespec, &emptyset)` | `poll(pfds, max_fd + 1, timeout_ms)` |
| `EBADF` de `pselect` (fd cerrado sin desregistrar) | `POLLNVAL` en `revents`: mismo mensaje `Bad descriptor detected` y `SELECTOR_IO` |
| `ITEMS_MAX_SIZE` = `FD_SETSIZE` | `items_max_size()` = `RLIMIT_NOFILE` blando |
| `INVALID_FD(fd)`: `fd < 0 \|\| fd >= 1024` | `fd < 0`; además `FD_OUT_OF_RANGE` contra la capacidad actual |

Así quedó en el paso 1 (arreglo `pfds` indexado por fd). **Estado final**, después del arreglo posterior al
paso 2 (1.2 y 3.5): `pfds` es compacto y lo arma `pollfd_build` antes de cada `poll` (self-pipe en
`pfds[0]`, después los fds con interés); `items_update_pollfd` y `pollfd_init` desaparecen
(`selector_set_interest` solo cambia `item->interest`); cada item guarda su posición `pidx`, y
`selector_unregister_fd` hace `pfds[pidx].revents = 0` (el equivalente del `FD_CLR`); `handle_iteration`
recorre el arreglo compacto; la llamada es `poll(pfds, npfds, timeout_ms)`.

Bugs del esqueleto que aparecieron al sacar el techo (los tapaba `INVALID_FD`):

- `selector_register` agrandaba el arreglo solo si `fd > fd_size`: un fd **igual** a `fd_size` escribía un
  item fuera del arreglo. Ahora `>=`. Regresión `test_selector_register_fd_equal_to_capacity` (con el
  código viejo, `selector_new(0)` deja `fd_size = 2` y registrar el fd 2 no agranda: falla el
  `fd_size > fd`).
- `selector_unregister_fd`, `selector_set_interest` y `handle_block_notifications` indexaban `fds[fd]` sin
  mirar la capacidad actual (con el techo fijo, un fd < 1024 podía estar más allá de un arreglo todavía
  chico). Ahora devuelven `SELECTOR_IARGS` / descartan el aviso. Check `test_selector_fd_out_of_range`.

Por qué el resto del TP no cambió: `socks5nio.c`, `admin.c` y `main.c` solo usan la interfaz
(`selector_register`, `selector_set_interest`, `selector_select`, `selector_unregister_fd`,
`selector_notify_block`). Lo que cambia es cómo se espera, no qué se le avisa a cada handler: los mismos
eventos llegan a los mismos `handle_read`/`handle_write`.

Aviso de DNS en este paso: `poll` no tiene el argumento de máscara de `pselect`, así que la señal de aviso
(`SIGALRM`, bloqueada desde `selector_init`) se desbloquea con `pthread_sigmask` solo mientras dura el
`poll`. Queda la carrera que `pselect` evitaba (un aviso que llega entre el desbloqueo y la entrada a `poll`
se atiende al vencer el timeout, como mucho 1 s). Es transitorio: el paso 2 reemplaza la señal por un
self-pipe.

También en este paso, `src/server/main.c`: SIGTERM y SIGINT con `sigaction` en vez de `signal()` (ver
3.3; apareció al probar el `poll` en x86_64).

Cómo se probó:

- `selector_test`: 11 → 14 checks. Los checks del esqueleto que registraban el fd máximo
  (`ITEMS_MAX_SIZE - 1`) fijan antes el límite a 4096 (`fix_nofile`), porque ahora el máximo depende de la
  máquina y en un contenedor puede ser `RLIM_INFINITY` (se alocaría un item por fd posible). La regresión de
  la Etapa 1 (`test_selector_unregister_clears_pending`) simula lo que devolvió el kernel con `revents` en
  vez de `FD_SET` sobre `slave_*`. Nuevos:
  - `test_selector_fd_above_fd_setsize`: un pipe real pasado con `dup2` al fd 1500 (> 1024), registrado,
    y `selector_select` despacha su lectura. Después, con interés `OP_NOOP` y el otro extremo cerrado
    (`POLLHUP`), no despacha.
  - `test_selector_register_fd_equal_to_capacity` y `test_selector_fd_out_of_range` (arriba).
- `make test` (17 suites al 100 %), `smoke.sh` y `etapa1.sh` a `etapa5.sh` en la VM aarch64 y en el
  contenedor x86_64: todo ok.
- `smoke.sh ... valgrind` con `ulimit -n 1024` (límite duro incluido): ok, 0 errores.

### Paso 2: aviso por self-pipe

Archivos: `src/lib/selector.c`, `include/lib/selector.h` (sale el campo `signal` de `struct
selector_init` y se actualiza el comentario de la librería), `src/server/main.c` (ya no pasa
`.signal = SIGALRM`), `test/unit/selector_test.c`, `test/unit/resolv_test.c`.

- `selector_init` solo copia la configuración (antes: `sigprocmask` + `sigaction` de la señal).
- `selector_new` crea el pipe (`wake_open`, los dos extremos no bloqueantes); `selector_destroy` lo
  cierra (`wake_close`).
- `selector_notify_block`: `pthread_kill` → `write(wake[1], "", 1)`. Si el pipe está lleno (`EAGAIN`) ya
  hay un despertar pendiente y alcanza.
- `selector_select`: arma el arreglo (`pollfd_build`: el pipe en `pfds[0]` y los fds con interés detrás)
  y llama a `poll(pfds, npfds, ...)` sin tocar la máscara de señales; si `pfds[0]` está listo,
  `wake_drain` lee hasta `EAGAIN` antes de despachar. (Arreglo compacto desde el commit siguiente al
  paso 2, ver 3.5; en el paso 2 era `pfds[fd + 1]` y `poll(pfds, max_fd + 2)`.)
- Sale el campo `selector_thread` (era para el `pthread_kill`; su arreglo de la Etapa 4, asignarlo en
  `selector_new`, queda sin objeto). El check de esa regresión sigue: ahora prueba que un aviso anterior
  al primer `select` se entrega.

Cómo se probó:

- `selector_test` 14 → 15: `test_selector_notify_block_wakes_select` lanza un thread que avisa a los
  50 ms mientras el selector espera con timeout de 10 s: `selector_select` vuelve enseguida (< 5 s) y
  despacha el aviso a su dueño.
- `resolv_test` (6, con el selector real) al 100 %, también con `CK_FORK=no` y bajo valgrind.
- `make test`, `smoke.sh` y `etapa1.sh` a `etapa5.sh` en x86_64 y aarch64: todo ok, SIGTERM con 0.
- `etapa2.sh bin/socks5d 2080 valgrind` 10 veces seguidas en la VM aarch64 (el script que más fallaba
  por el falso positivo, porque levanta y mata 3 proxies): ver el resultado abajo, en 3.4.

### Paso 3: `EMFILE`/`ENFILE` en el accept

Archivos: `src/server/passive.c` e `include/server/passive.h` (`passive_out_of_fds`, `passive_pause`,
`passive_resume`, `passive_retry`; el estado es una lista de a lo sumo cuatro fds pausados),
`src/socks5/socks5nio.c` (`socksv5_passive_accept` pausa ante `EMFILE`/`ENFILE`; `socksv5_close`
reanuda), `src/admin/admin.c` (lo mismo en `admin_passive_accept` y `admin_conn_close`), `src/server/main.c`
(`passive_retry` después de `socksv5_sweep`). Antes de este paso hubo que arreglar el selector (3.5).

Cómo se probó: `test/e2e/etapa6.sh`, sección EMFILE (proxy con `ulimit -n 64`, 80 clientes que mandan el
hello y no cierran):

1. el proxy llega a 64 fds abiertos y usa 0 de 200 ticks de CPU en 2 s (umbral: ≤ 25 %; antes, 200 de 200);
2. sigue vivo;
3. al cerrar 20 de los clientes atendidos, los primeros 15 que esperaban en el backlog reciben `05 00`;
4. una sesión de admin abierta mientras no había fds recibe el saludo `+OK`;
5. SIGTERM → 0.

En la VM aarch64 (3 corridas) y en el contenedor x86_64: todo ok. Bajo valgrind los casos 3 y 4 se saltean
(ver 3.6), los demás pasan con 0 errores y sin leaks. Además, la secuencia completa de los scripts
anteriores sigue ok.

### Paso 4: timeouts de inactividad

Archivos:

- `include/server/config.h`, `src/server/config.c`: `CONFIG_IDLE_TIMEOUT`, fila `idle_timeout` (1–3600,
  120) en `defs[]`. El admin la lista y la deja cambiar sin tocarlo (diseño de la Etapa 5).
- `src/socks5/socks5nio.c`: `idle_deadline(s)`; se llama en `socks5_new` (plazo del handshake), en
  `copy_start` y en `copy_read`/`copy_write` con `n > 0` si no está `lingering`. `copy_next` usa el flag
  `lingering` para fijar una sola vez el plazo de `linger_timeout`. El `default` del sweep ya cerraba.
- `docs/protocolo-admin.txt` (clave nueva, ejemplos de `CONFIG`), `README.md`.

Cómo se probó:

- `config_test` 20 → 22 (default 120; rango 0 y 3601 rechazados, 3600 aceptado). `admin_test`: el check de
  `CONFIG` multilínea incluye `idle_timeout` (lo fija con `SET` antes). `etapa5.sh` casos 7 y 22: cuatro
  claves.
- `test/e2e/etapa6.sh`, sección de timeouts (proxy con `-u juan:1234`, `SET idle_timeout 2` por el
  cliente de admin, origin propio que retiene la conexión o manda un byte cada 0,5 s): HELLO, AUTH y
  REQUEST sin completar se cierran a los ~2 s; un handshake mandado de a un byte por segundo se corta antes
  de terminar (no se renueva); un túnel sin tráfico se cierra a los ~2 s; un túnel con un byte cada 0,5 s
  recibe sus 8 bytes en 4 s (el plazo se renovó). Ok en aarch64, bajo valgrind (0 errores, sin leaks) y en
  x86_64; `etapa1.sh` a `etapa5.sh` siguen ok.

### Paso 5: seguridad del admin

Archivos:

- `include/admin/admin.h`: `ADMIN_MAX_CONNECTIONS` (8) y `admin_sweep`.
- `src/admin/admin.c`: `struct admin_conn` suma `fd`, `deadline` y punteros de una lista de sesiones
  abiertas (`conns`, `conn_count`); `admin_passive_accept` rechaza con `-ERR 429` (un `send` no
  bloqueante) si ya hay 8 y si no fija el plazo; `admin_read` lo renueva si la sesión está autenticada;
  `admin_conn_close` saca la sesión de la lista; `admin_sweep` cierra las vencidas.
- `src/server/main.c`: `admin_sweep(selector)` en cada vuelta.
- `src/server/args.c` (cátedra, en `docs/cambios-esqueleto.md`): `admin_token` y su chequeo en `-a`.
- `docs/protocolo-admin.txt`: límite y código 429, cierre por inactividad, `idle_timeout` también para el
  admin, consideraciones de seguridad.

Cómo se probó: `test/e2e/etapa6.sh`, sección admin (`SET idle_timeout 2`): una sesión sin `AUTH` se
cierra a los ~2 s; mandando 8 comandos sin `AUTH` (uno por segundo) se cierra igual a los ~4 s (no se
renueva); autenticada e inactiva se cierra a los ~2 s del último comando; autenticada con un comando por
segundo sigue abierta 6 s; con 8 sesiones abiertas la 9.ª recibe `-ERR 429` y se cierra; al cerrar una, la
siguiente recibe `+OK`. Y cuatro casos de `-a` inválido (usuario vacío, espacio en la clave, byte no ASCII,
256 bytes) que terminan con exit 1. Los unit tests de la sesión (`admin_test`, sin sockets) no cambian: lo
nuevo está en la capa de conexión.

### Paso 6: mensajes de arranque y de apagado a stderr

Archivos: `src/server/main.c` (dos `fprintf(stdout, ...)` → `stderr`; handler con `write` y bandera
`volatile sig_atomic_t`); `test/e2e/etapa1.sh` a `etapa5.sh` y `etapa6.sh`: la sección `--- stderr del
proxy:` filtra esas líneas (si no, saldría siempre y la tabla de §4 espera que en las corridas con
ASan/UBSan esté ausente o vacía). `smoke.sh` ya mostraba su stderr siempre y no cambia.

Cómo se probó: `etapa6.sh`, sección stdout: un proxy que atiende un request (REP 05) y termina con
SIGTERM deja exactamente una línea en stdout, con los 8 campos del registro y el tipo `A`; stderr tiene
`Listening on TCP 127.0.0.1:<puerto>`, `Management on TCP 127.0.0.1:<admin>` y `signal 15, cleaning up and
exiting`. `etapa1.sh` a `etapa5.sh` siguen ok (`etapa4.sh` lee el registro de stdout).

### Paso 7: stress

Archivos: `test/e2e/stress.sh` (diseño en 1.7) y `docs/stress-resultados.md` (las tres corridas, con el
análisis). El código del servidor no cambió en este paso.

Cómo se probó: corridas completas (18 combinaciones) en la VM aarch64 y en el contenedor x86_64; las dos
terminan con `== stress: todo ok`. Los números y su lectura están en `docs/stress-resultados.md`.

### Paso 8: `test/e2e/etapa6.sh`

El script se fue armando en los pasos 3 a 6 (una sección por paso). En este paso se completa con la
sección que faltaba, la de escala, que prueba de punta a punta lo de los pasos 1 y 2. Quedan 31 casos, uno
por chequeo, con el mismo formato que los otros scripts (`ok`/`FAIL`, `== etapa6: todo ok`, modo
`valgrind`, sección `--- stderr del proxy:`). Levanta un proxy por sección (cada una necesita otro límite
de fds u otra configuración) y verifica que cada uno termine con 0 al SIGTERM.

| Sección | Casos | Paso |
|---|---|---|
| EMFILE (`ulimit -n 64`, 80 clientes) | 1–5: CPU ≤ 25 %, proxy vivo, backlog atendido al liberar, admin que esperaba, SIGTERM | 3 |
| Timeouts (`SET idle_timeout 2`) | 6–13: SET, HELLO, AUTH, REQUEST, handshake de a un byte, COPY sin tráfico, COPY con tráfico, SIGTERM | 4 |
| Admin | 14–24: sin AUTH, sin AUTH con comandos, autenticada inactiva, autenticada activa, límite de 8 (`-ERR 429`), liberar una, SIGTERM, cuatro `-a` inválidos | 5 |
| stdout | 25–27: SIGTERM, stdout solo con el registro, mensajes de arranque y apagado en stderr | 6 |
| Escala (`ulimit -n 4096`) | 28–31: 600 clientes simultáneos con fds > 1024 (el más alto, ~1205), las 600 copian datos a la vez, FQDN atendido en < 0,5 s (el aviso de DNS despierta al selector), SIGTERM | 1 y 2 |

Necesita `/proc` (CPU y fds del proxy) y `python3`. Tarda ~1 min (~2 min bajo valgrind). Bajo valgrind
los casos 3 y 4 se saltean con `skip` (complicación 3.6): quedan 29 `ok` y 2 `skip`.

Cómo se probó: en la VM aarch64 31 `ok` (normal) y 29 `ok` + 2 `skip` bajo valgrind (0 errores y sin
leaks en los 5 proxies); en el contenedor x86_64, 31 `ok`. Con ASan/UBSan, en la verificación final (§4 de
AGENTS.md).

## 3. Complicaciones encontradas

### 3.1 El check con fd 1500 falla bajo valgrind

Síntoma (VM aarch64, `valgrind -q bin/test/selector_test` en una sesión con `ulimit -n` 1024):

```
test/unit/selector_test.c:403:F:nio:test_selector_fd_above_fd_setsize:0: dup2 a 1500: Bad file descriptor (¿límite de fds < 1501? ulimit -Sn 4096)
```

Causa: valgrind decide al arrancar cuántos fds puede usar el programa (el límite blando de ese momento,
menos ~12 que se reserva para él) y no deja subirlo después con `setrlimit`. Sin valgrind el test sube el
límite blando a 4096 y anda. Además, `ulimit -n 1024` en bash fija **también el límite duro**: con eso no
se puede subir ni sin valgrind.

Solución: el paso 9 de AGENTS.md §4 (suites bajo valgrind) corre con `ulimit -Sn 4096`. El test no se
"ajustó" para que pase: si el entorno no da fds por encima de 1024, falla con un mensaje que dice por qué.

### 3.2 `selector_new(1024)` sin fds suficientes

Mientras se investigaba 3.1, con `ulimit -n 1024` bajo valgrind (el programa ve 1012) fallaban todos los
checks que crean un selector de 1024: `selector_new` devolvía `NULL` porque la capacidad pedida superaba el
máximo. Con `select` no pasaba porque el máximo era la constante 1024. El mismo `selector_new(1024)` está en
`main.c`: el servidor no habría arrancado bajo valgrind con ese límite. Solución: el tamaño inicial es una
sugerencia y se recorta (ver 1.1).

### 3.3 SIGTERM terminaba con 143 en x86_64 (`signal()` con semántica System V)

Síntoma (contenedor x86_64 emulado con Rosetta en la Mac, después del cambio a `poll`):

```
ok   hello bad ver   (04 01 00): got
FAIL SIGTERM: exit code 143
```

143 = 128 + 15: el proceso murió por la acción por defecto de SIGTERM, sin pasar por el handler (no salió
el `signal 15, cleaning up`). En la VM aarch64 y con el código de `main` no pasaba.

Causa: el Makefile compila con `-D_POSIX_C_SOURCE=200809L` y sin `_DEFAULT_SOURCE`. En ese caso glibc le da
a `signal()` semántica **System V** (`SA_RESETHAND | SA_NODEFER`): el handler se usa una vez y vuelve a
`SIG_DFL`. Se aisló con un programa mínimo (handler + `poll` en un loop): con `signal()` muere (143) bajo
Rosetta, con `sigaction` termina limpio, y compilado con `-D_DEFAULT_SOURCE` (semántica BSD) también. En la
VM nativa el mismo programa sobrevive al primer SIGTERM pero **muere con el segundo** (probado con un
handler que tarda: imprime `h` y el proceso queda muerto). O sea que el bug era nuestro y latente: un
segundo Ctrl-C o SIGTERM durante el apagado (que puede tardar hasta 5 s esperando a los threads de DNS)
mataba el servidor sin liberar nada. Rosetta lo hace visible con el primero (no se investigó por qué con
`pselect` no pasaba).

Solución: `main.c` instala el handler de SIGTERM y SIGINT con `sigaction` (sin `SA_RESETHAND` ni
`SA_RESTART`). Después: `smoke.sh` 3 de 3 con exit 0 en x86_64.

### 3.4 El falso positivo `pselect6(sig)` de valgrind desapareció

Antes del paso 2, `etapa2.sh ... valgrind` fallaba seguido con `Syscall param pselect6(sig) points to
unaddressable byte(s)`, `serving: Bad address` y exit 2 (AGENTS.md §7: valgrind reemplaza el argumento de
la máscara y el kernel devuelve `EFAULT` cuando una señal llega durante el `pselect`). Con `poll` y el
self-pipe no hay `pselect` ni señal de aviso. Verificación (VM aarch64, valgrind 3.26.0, puerto 2080):
10 corridas seguidas de `test/e2e/etapa2.sh bin/socks5d 2080 valgrind`, las 10 con
`== etapa2: todo ok`, 0 `FAIL`, `ERROR SUMMARY: 0 errors` y `All heap blocks were freed -- no leaks are
possible`.

### 3.5 `serving: Invalid argument` al quedarse sin fds (bug introducido en el paso 2)

Síntoma (VM aarch64, al probar el paso 3 con `ulimit -n 64` y 80 clientes que no cierran): el servidor
terminó solo, con exit 2.

```
sin credencial de management (-a): todo AUTH va a fallar
serving: Invalid argument
```

Causa: `poll(2)` devuelve `EINVAL` si `nfds` supera `RLIMIT_NOFILE`. Con el arreglo del paso 2 (indexado
por fd y con el self-pipe en una entrada extra) se le pasaba `max_fd + 2`; con el fd 63 en uso y límite
64, eso es 65. O sea: justo cuando el proceso se quedaba sin fds, el servidor se caía. Con el paso 1 solo
(sin la entrada extra) daba como mucho `max_fd + 1` = 64 y no pasaba.

Solución: arreglo compacto armado en cada vuelta (ver 1.2): una entrada por fd con interés más el pipe,
siempre ≤ fds abiertos ≤ `RLIMIT_NOFILE`. Regresión `test_selector_select_with_last_fd`: registra un pipe
en el fd `RLIMIT_NOFILE - 1` (el límite que ve el proceso; bajo valgrind es menor) y `selector_select` tiene
que despacharlo; con el código del paso 2 devuelve `SELECTOR_IO` (`EINVAL`). `selector_test` 15 → 16.
Después del arreglo, el mismo experimento: `CPU en 2 s: 0 ticks de 200 (fds: 64)` y, al cerrar los
clientes, el proxy vuelve a contestar `05 00`.

### 3.6 Bajo valgrind, al quedarse sin fds se pierden algunas conexiones del backlog

Síntoma (`test/e2e/etapa6.sh bin/socks5d 2080 valgrind`):

```
FAIL EMFILE: atendidos de entrada '48', esperando '32', atendidos al liberar '11' (esperaba 15)
FAIL EMFILE: saludo del admin ''
```

Sin valgrind, en las dos arquitecturas, pasa siempre (15 de 15). Se repitió a mano bajo valgrind: de los
pendientes, 20 recibieron `05 00` (uno por cada fd liberado), 6 siguieron esperando (no había más fds) y 5
recibieron **RST**.

Causa: valgrind se reserva los fds más altos del límite y le informa al programa un límite menor:
`getrlimit` devuelve 52 con `ulimit -n 64` (se vio también con un programa de prueba: 1012 con 1024). Pero
el kernel sigue con 64, y `accept` puede devolver un fd entre 52 y 63. `selector_register` lo rechaza con
`SELECTOR_MAXFD` (el selector toma el máximo de `getrlimit`) y `socksv5_passive_accept` lo cierra: ese
cliente recibe RST. Sin valgrind `getrlimit` y el kernel coinciden y un fd aceptado siempre es menor que el
límite.

Por qué quedó así: es una inconsistencia de valgrind, no del proxy. Bajo valgrind los casos 3 y 4 se
saltean con un `skip` que dice cuántos se atendieron; los casos 1, 2 y 5 (CPU, proxy vivo, 0 errores de
memoria y sin leaks en los caminos de pausa y reanudación) sí se verifican. La funcionalidad se verifica
sin valgrind y con ASan/UBSan.

### 3.7 Un heredoc dentro de otro (al escribir los tests)

Al agregar la sección de timeouts a `etapa6.sh` con un script de Python que reemplazaba texto (pasado por un
heredoc `<<'EOF'`), el texto a insertar tenía a su vez heredocs `<<'EOF'` (el origin y los clientes de
prueba en Python): el primero cortó el exterior y el resto de las líneas fue a parar al shell
(`parse error near '||'`). No se modificó nada (se verificó con `git status`). Se escribió la sección en un
archivo aparte y se insertó desde ahí. Queda como nota para quien siga editando los scripts: dentro de
`etapa6.sh` los heredocs de Python usan `EOF` y `PY`.

### 3.8 `resolv_test` falla de vez en cuando en la VM (DNS lento, no el self-pipe)

Síntoma (VM aarch64, una vez dentro de `make test` y una de 40 corridas sueltas):

```
83%: Checks: 6, Failures: 1, Errors: 0
test/unit/resolv_test.c:74:F:resolv:test_resolv_unknown_name:0: Assertion '1 == block_calls' failed: 1 == 1, block_calls == 0
```

Como el aviso cambió en el paso 2, lo primero fue descartar que se perdiera un aviso del self-pipe. No puede
ser: el test llama a `selector_select` cada 50 ms y cada vuelta revisa la cola de avisos
(`handle_block_notifications`) aunque el pipe no la haya despertado. `block_calls == 0` a los 20 s
(`WAIT_SECONDS`) significa que el thread todavía no había avisado: `getaddrinfo("no-existe.invalid")` seguía
esperando al DNS.

Causa: el resolver de la VM. `getent ahosts no-existe.invalid` tarda 15,1, 18,3 y 11,3 s en tres
corridas seguidas (`systemd-resolved`, con los dominios de búsqueda `tail6eefff.ts.net` y `Home`: prueba el
nombre con cada uno). Las corridas del loop tardaron de 10 a 19 s; la que falló, 20 s. AGENTS.md anotaba
~10 s para esto en la Etapa 2. Es del entorno y ya podía pasar antes de esta etapa.

Por qué quedó así: el test no se tocó (subir `WAIT_SECONDS` sería ajustarlo al entorno). Queda anotado en
la tabla de §4 de AGENTS.md como falla intermitente de entorno, con cómo reconocerla.
