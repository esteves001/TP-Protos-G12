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

**Tamaño del arreglo:** sigue siendo una tabla indexada por número de fd (como el esqueleto), que crece por
duplicación. El máximo ya no es `FD_SETSIZE` sino el límite blando de `RLIMIT_NOFILE`, leído con
`getrlimit` cada vez que hay que crecer (el proceso puede cambiarlo en caliente). `selector_new(n)` toma `n`
como sugerencia y lo recorta al máximo en vez de fallar: bajo valgrind con `ulimit -n 1024` el programa ve
1012 fds y el `selector_new(1024)` de `main.c` habría dejado al servidor sin arrancar.

**Un fd sin interés no se le pasa a `poll`:** `poll` informa `POLLHUP`/`POLLERR` aunque `events` sea 0. Si
un fd con interés `OP_NOOP` (p. ej. un lado del COPY con los dos buffers trabados, o el pasivo pausado por
`EMFILE`) quedara en el arreglo con `events = 0`, un `POLLHUP` lo despertaría en cada vuelta: CPU al 100 %.
Por eso esas entradas llevan `fd = -1`, que `poll` ignora. Es lo mismo que pasaba con `select`, donde un fd
sin interés no estaba en ningún `fd_set`.

**Qué cuenta como listo:** `select` marcaba un socket con error o cerrado como legible y escribible. `poll`
lo informa aparte, así que `POLLERR | POLLHUP` se suman tanto a la lectura como a la escritura (el handler
se entera del error al hacer `recv`/`send`/`getsockopt`, igual que antes).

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
