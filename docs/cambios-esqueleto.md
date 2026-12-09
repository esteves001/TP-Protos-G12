# Cambios sobre el esqueleto de la cátedra

Registro de toda modificación a los archivos provistos por la cátedra
(Juan F. Codagnone, ITBA). Va al informe, sección "problemas encontrados".

Formato: archivo, qué se cambió, por qué, commit.

## selector.c

- `selector_fd_set_nio`: `fcntl(fd, F_GETFD, 0)` → `fcntl(fd, F_GETFL, 0)`.
  `F_GETFD` devuelve los flags del *descriptor* (`FD_CLOEXEC`), no los del
  *open file description*. El `F_SETFL` posterior recibía flags equivocados:
  funcionaba por casualidad (los flags de fd son 0 normalmente) pero podía
  pisar `O_APPEND` u otros flags del archivo. Etapa 0.
- Nota: el `fcntl(i, F_GETFD, 0)` en el manejo de `EBADF` dentro de
  `selector_select` es correcto (solo detecta si el fd es válido) y queda.
- `selector_notify_block(s, fd)` → `selector_notify_block(s, fd, data)`.
  `handle_block_notifications` buscaba al destinatario del aviso solo por
  número de fd: si la conexión que lanzó el trabajo (el `getaddrinfo` de
  RESOLV) se cerraba y su fd se reusaba antes del aviso, el resultado le
  llegaba a la conexión nueva. Ahora el job guarda el `data` del que lo
  lanzó (el campo `data` de `struct blocking_job` ya existía, sin usar) y el
  aviso se despacha solo si el fd sigue registrado con ese mismo `data`; si
  no, se descarta. Regresión en `selector_test.c`
  (`test_selector_notify_block_reused_fd`, falla con el código viejo). La
  comparación de punteros alcanza porque la conexión retiene una referencia
  mientras corre el trabajo, así que su `struct socks5` no vuelve al pool
  ni se reusa antes del aviso. Etapa 2.
- `selector_new` asigna `selector_thread = pthread_self()`. Antes quedaba en
  0 (del `memset`) hasta el primer `selector_select`, y un
  `selector_notify_block` anterior hacía `pthread_kill(0, SIGALRM)`: en
  glibc ≥ 2.34 eso desreferencia el `pthread_t` y mata el proceso con
  SIGSEGV (en glibc anteriores devolvía `ESRCH` y el aviso quedaba encolado
  sin señal, hasta que el timeout del `pselect` lo recogiera). Apareció como
  falla intermitente de `resolv_test` en la VM: el thread de `getaddrinfo`
  terminaba antes de que el test llamara a `selector_select` por primera
  vez. En el servidor no se da (los threads de resolución nacen desde un
  handler, o sea dentro de un `selector_select`), pero el selector no tiene
  por qué depender de eso. Regresión
  `test_selector_notify_block_before_first_select` (SIGSEGV con el código
  viejo). Etapa 4.

- `pselect` → `poll` (Etapa 6, paso 1). Con `select` el techo era
  `FD_SETSIZE` (1024) y un fd ≥ 1024 en un `fd_set` escribía fuera de él;
  con 500 clientes se usan ~1006 fds. Los `fd_set master_*/slave_*` pasan a
  un arreglo `struct pollfd pfds[]` paralelo a `fds` (`events` = interés,
  `revents` = resultado; un fd sin interés no se le pasa a `poll`, para
  que `POLLHUP` no lo despierte en cada vuelta). Desde el arreglo posterior al
  paso 2, `pfds` es compacto y se arma antes de cada `poll`
  (`pollfd_build`: self-pipe + fds con interés; cada item guarda su `pidx`
  para que `unregister` limpie su `revents`): indexado por fd más la
  entrada del pipe, `poll` daba `EINVAL` con el último fd posible en uso. `ITEMS_MAX_SIZE` sale de
  `RLIMIT_NOFILE` (`items_max_size()`), `INVALID_FD` ya no corta en
  `FD_SETSIZE`, y `EBADF` se detecta con `POLLNVAL`. `selector.h` no
  cambia. Al sacar el techo aparecieron dos bugs que tapaba: registrar un
  fd igual a `fd_size` escribía fuera del arreglo (`>` → `>=`, regresión
  `test_selector_register_fd_equal_to_capacity`) y `unregister` /
  `set_interest` / el aviso de bloqueo indexaban sin mirar la capacidad
  (`FD_OUT_OF_RANGE`). `selector_new(n)` recorta `n` al máximo en vez de
  fallar. Detalle y alternativas en `docs/etapa6.md`.
- Aviso de trabajos bloqueantes por self-pipe en vez de señal (Etapa 6,
  paso 2). `selector_notify_block` escribe un byte en un pipe del selector
  (antes `pthread_kill(selector_thread, conf.signal)`); el extremo de
  lectura va en `pfds[0]` y `selector_select` lo vacía antes de despachar.
  `selector_init` ya no toca señales y `selector.h` pierde el campo
  `signal` de `struct selector_init` (y `struct fdselector` el
  `selector_thread`). Elimina la carrera señal/espera que dejaba `poll` y
  el falso positivo `pselect6(sig)` de valgrind (AGENTS.md §7).
- `handle_block_notifications` despachaba `handle_block` con
  `resolution_mutex` tomado (2026-12-09, después de la Etapa 6). Ahora saca
  la lista de avisos entera bajo el mutex, lo suelta y despacha sin él; los
  avisos que lleguen mientras tanto quedan en una lista nueva y su byte en
  el self-pipe hace que se atiendan en la próxima vuelta. Con el código
  original había dos locks en orden cruzado: el thread de `resolv.c` avisa
  (`selector_notify_block`, que toma `resolution_mutex`) con su propio
  mutex tomado, y el handler (`resolv_block` → `resolv_take`) toma ese
  mismo mutex con `resolution_mutex` tomado. Si un thread terminaba su
  `getaddrinfo` mientras el selector despachaba un lote de dos o más
  avisos, los dos quedaban esperando para siempre y el proxy entero dejaba
  de atender (ni SIGTERM lo sacaba: el handler marca `done` pero el loop
  nunca vuelve). Reproducido 10 de 10 con 300 requests FQDN simultáneos;
  Helgrind lo marca como `lock order violated` con los dos stacks. No lo
  pescaban los e2e (FQDN de a uno; los 600 clientes de `etapa6.sh` usan IP
  literal) ni Helgrind sobre `resolv_test` (su `handle_block` no llama a
  `resolv_take`). Regresión: `test_selector_handle_block_waits_notifier`
  (`selector_test.c`, con el código viejo no termina y libcheck lo corta
  por timeout) y `etapa2.sh` casos 19-20. Regla que deja: nunca llamar a
  un callback ajeno con un mutex tomado.

## stm.h

- Eliminado el global suelto `struct selector_key *key;`. Era una variable
  global definida en un header (una definición por cada .c que lo incluye)
  sin uso alguno. Como efecto colateral esa línea era lo único que declaraba
  `struct selector_key` antes de los prototipos; se reemplazó por la
  declaración forward `struct selector_key;` (sin ella gcc avisa "declared
  inside parameter list" y los punteros a función no tipan). Etapa 0.

## args.c

- `version()`: texto actualizado a "2026/2 -- Grupo 12"; "AQUI VA LA
  LICENCIA" reemplazado por la atribución al esqueleto de la cátedra y la
  aclaración de uso académico sin licencia propia (decisión del grupo). Etapa 0.
- `usage()` recibe el código de salida (`usage(progname, status)`): `-h`
  termina con 0 (es ayuda, no error). Antes hacía `exit(1)` siempre, lo que
  rompe scripts que chequean el código de salida. Los errores de argumentos
  siguen saliendo con 1. Etapa 0.
- `port()`: rechaza el puerto 0 (`sl < 1` en vez de `sl < 0`): el mensaje
  decía rango 1-… pero 0 pasaba. Mensaje corregido: "should in in the range
  of 1-65536" → "should be in the range of 1-65535" (65536 no entra en 16
  bits). Etapa 0.
- Ayuda de `-v`: "versión versión" → "versión". Etapa 0.

## socks5nio.c

El archivo original no compilaba: tenía huecos (`…`) y referenciaba headers
inexistentes (`hello.h`, `request.h`, `socks5nio.h`, `socks5.h`).
Se completó con lo mínimo para la Etapa 0 (ver commit "socks5nio: headers
faltantes..."):

- `#include "request.h"` reemplazado por un `TODO(etapa-1)`: el parser del
  request no existe todavía.
- `hello_process` original devolvía `ERROR` directamente cuando no había
  método aceptable, con lo cual el `05 FF` que ya se había marshalleado nunca
  se enviaba. Ahora siempre pasa a `HELLO_WRITE`, y `hello_write` pasa a
  `ERROR` recién después de vaciar el buffer de salida (RFC 1928 §3: el
  servidor responde `FF` y el cliente cierra).
- `hello_read_init`: se inicializa `d->method = NO_ACCEPTABLE_METHODS`. El
  original dejaba el campo sin inicializar y el callback solo lo escribe si
  llega un método aceptable, así que con `05 01 02` se leía basura.
- `socks5_destroy`: antes de encolar en el pool libera `origin_resolution`
  (si no, el `freeaddrinfo` quedaba pendiente hasta el reuso).
- `socksv5_pool_destroy`: usa `socks5_destroy_` en vez de `free` por el mismo
  motivo, y resetea `pool`/`pool_size`.
- `socks5_new`: al sacar del pool decrementa `pool_size`; el pool del
  esqueleto original solo incrementaba.

### Etapa 1

- `hello_read` / `hello_write`: ante `recv`/`send` == -1 pasaban siempre a
  `ERROR`. Con sockets no bloqueantes `EAGAIN`/`EWOULDBLOCK`/`EINTR` solo
  significan "reintentar en el próximo evento": ahora se queda en el mismo
  estado (helper `io_retry`). Mismo criterio en todos los estados nuevos.
- `hello_write`: al terminar de enviar pasaba a `DONE` (placeholder de la
  Etapa 0). Ahora entra a `REQUEST_READ` llamando a `request_start`, en vez
  de solo suscribir `OP_READ` como el esqueleto: si el cliente mandó el
  request en el mismo segmento que el hello, esos bytes ya están en
  `read_buffer` y no llegaría ningún `OP_READ` para procesarlos.
- `REQUEST_READ` y `COPY` no usan `on_arrival`: su inicialización necesita
  devolver el próximo estado (procesar bytes ya bufferizados, o `ERROR` si
  falla `selector_set_interest`) y `on_arrival` es `void`. Se entra por
  `request_start` / `copy_start`, llamadas desde el estado anterior.
- Los huecos de `struct request_st`, `struct connecting`, `struct copy` y
  `struct socks5` (`origin_addr`, `origin_addr_len`) se completaron
  siguiendo los nombres que sugería el esqueleto. `struct connecting` guarda
  punteros a `client_fd`, `origin_fd`, `wb` y al `status` del request.
- Si el `connect` falla (inmediato o por `SO_ERROR`) se responde el REP de
  `errno_to_rep` con BND 0.0.0.0:0 antes de cerrar. El `origin_fd` fallido
  queda registrado con `OP_NOOP` y lo cierra `socksv5_done`, en lugar de
  desregistrarlo desde su propio handler.
- `read_buffer` y `write_buffer` no se resetean entre estados: en `COPY`
  `read_buffer` es c2o y `write_buffer` es o2c, así que los datos que el
  cliente mandó detrás del request se reenvían al origin.

## main.c

- Parseo manual de `argc/argv` reemplazado por `parse_args` (args.c).
  Firma `main(const int, char **)` porque `parse_args` recibe `char **`
  (getopt no toma `const char **`).
- `listen(fd, 20)` → `listen(fd, 128)`: 20 es poco para el stress test.
- `signal(SIGPIPE, SIG_IGN)` agregado antes del loop.
- Socket pasivo toma dirección y puerto de `-l`/`-p` (antes solo el puerto
  posicional y `INADDR_ANY`).
- Etapa 2: el socket pasivo SOCKS se abre con `passive_socket` (módulo nuevo
  `passive.c`, que también usa el admin) y acepta IPv6. Sin `-l` se abren
  dos: `0.0.0.0` y `::` (con `IPV6_V6ONLY`, si no Linux rechaza el segundo
  bind con `EADDRINUSE`). `args.c`: el default de `socks_addr` pasa de
  `"0.0.0.0"` a `NULL` ("todas") y la ayuda de `-l` lo dice.
- Etapa 2: al salir, después de `selector_destroy`, `resolv_shutdown(5)`
  espera hasta 5 s a los threads de resolución que sigan en `getaddrinfo`
  (abandonados por timeout o por cierre). Sin esto el proceso podía terminar
  con uno a mitad de la consulta y valgrind lo reportaba como "possibly
  lost". Se eligió esperar con tope y no cancelarlos: ver AGENTS.md §5.
- Salida normal (SIGTERM/SIGINT): el esqueleto hacía `err_msg = "closing"`
  al salir del loop, con lo que `finally` ejecutaba `perror("closing")`
  ("Interrupted system call") y retornaba 1 aun cuando todo había ido bien.
  Se eliminó ese bloque: la salida limpia retorna 0. Detectado por el smoke
  test de la Etapa 0 (`test/smoke.sh`).

## Etapa 5 (protocolo de administración)

### socks5nio.c

- Se eliminaron `SOCKS5_BUFFER_SIZE` y `SOCKS5_LINGER_SECONDS` (excepción
  temporal hasta tener configuración en runtime). Ahora salen de `config.c`,
  que el admin puede cambiar en caliente.
- `struct socks5`: los arrays fijos `raw_buff_a`/`raw_buff_b` se reemplazaron
  por un miembro flexible `raw_buff[]` al final, más `buffer_size`.
  `socks5_new` aloca `sizeof(struct socks5) + 2 * buffer_size` en una sola
  llamada, como antes, y apunta `read_buffer` y `write_buffer` a las dos
  mitades. Si el `struct socks5` que sale del pool tiene otro tamaño (se
  cambió `buffer_size` desde que se creó), se libera y se aloca uno nuevo.
  Las conexiones abiertas conservan su tamaño.
- `linger_deadline` lee `linger_timeout` de la config cada vez que fija un
  plazo.
- Se corrigieron los comentarios que nombraban `SOCKS5_LINGER_SECONDS`.

### main.c

- Abre el socket pasivo de administración con `admin_passive_socket(-L, -P)`
  (desde la Etapa 2, `passive_socket` en `passive.c`)
  (IPv4 o IPv6 literal con `inet_pton`, sin `getaddrinfo`) y lo registra en
  el mismo selector con `admin_passive_accept`. En `data` va un
  `struct admin_server` con las operaciones (`admin_ops`) y la credencial de
  `-a`, en vez de variables globales. Si falla la apertura, el servidor
  termina igual que si falla el socket SOCKS.
- Sin `-a` avisa por stderr que todo `AUTH` va a fallar.
- Cierra el socket de administración al salir, igual que el de SOCKS.
- `admin_ops` queda con todos los punteros en `NULL` hasta que existan los
  módulos de usuarios (etapa 3) y métricas (etapa 4): esos comandos responden
  `-ERR 503`.

### args.c / args.h

- Opción nueva `-a <usuario>:<clave>` (credencial de administración), en el
  `usage` y en `struct socks5args` (`admin`). Reusa `user()` para separar
  usuario y clave.

### Makefile

- Sin cambios: ya compilaba `client/*.c` con `netutils.o` y `buffer.o`, y
  linkea en los tests todos los objetos de `src/` menos `main.o`.

## Etapa 3 (autenticación usuario/contraseña)

Módulos nuevos, sin tocar código de la cátedra: `users.{c,h}` (tabla de
usuarios) y `auth.{c,h}` (parser RFC 1929, mismo patrón que `hello`).

### socks5nio.c

- `on_hello_method` aceptaba solo `0x00`. Ahora elige según la tabla de
  usuarios: con al menos uno exige `0x02` (usuario/contraseña); sin ninguno,
  solo `0x00`. Cualquier otro método se ignora y si no apareció el requerido
  se responde `05 FF` como antes.
- `hello_write` ramifica con un `switch` sobre el método elegido:
  `0x02` → `auth_start`, `0x00` → `request_start`, otro → `closing_start`.
- Estados nuevos `AUTH_READ` y `AUTH_WRITE` (`struct auth_st` en la unión
  `client`), entre `HELLO_WRITE` y `REQUEST_READ`. `AUTH_READ` entra por
  `auth_start`, que consume lo que ya había en `rb` antes de pedir `OP_READ`
  (mismo motivo que `request_start`). Con credenciales inválidas responde
  `01 01` y pasa a `CLOSING` (RFC 1929 §2); con mensaje mal formado pasa a
  `ERROR` sin reply.
- `struct socks5` gana `username[256]` (el usuario autenticado, para el log
  de acceso de la etapa 4). La clave no se guarda.

### main.c

- Carga los `-u` en la tabla con `users_add` antes de abrir sockets; un
  duplicado o un campo inválido aborta el arranque con código 1.
- `admin_ops` apunta a `users_add/del/passwd/at`. `metric_at` sigue en `NULL`
  (etapa 4), así que `STATS` responde `503`.

### args.c

- `user()` valida que usuario y clave tengan de 1 a 255 bytes (límite de
  RFC 1929, también el del parser del admin). Vale para `-u` y `-a`.

## Etapa 2 (IPv6, FQDN)

Módulo nuevo `resolv.{h,c}` (getaddrinfo en un thread aparte). Cambios sobre
código de la cátedra:

### selector.c / selector.h

- `selector_notify_block` recibe `data` (ver la sección `selector.c` arriba).

### socks5nio.c

- `request_process`: ATYP 04 conecta directo (antes respondía REP 08) y
  ATYP 03 pasa al estado nuevo `RESOLV` (el hueco que el esqueleto dejaba
  entre `REQUEST_READ` y `CONNECTING`). `RESOLV` lee al cliente igual que
  `CONNECTING` (`early_client_read`, extraída de `connecting_read`) y vuelve
  por `on_block_ready` cuando el thread avisa.
- `socksv5_block`: antes delegaba siempre en `stm_handler_block`, que hace
  `abort()` si el estado actual no tiene `on_block_ready`. Ahora descarta
  los avisos que no son del job en curso (conexión fuera de `RESOLV` o sin
  job), que pueden llegar si el `struct socks5` volvió del pool con el mismo
  fd.
- `socks5_destroy`: si la conexión se libera con una resolución pendiente,
  la abandona (`resolv_abandon`).
- `request_connect(key)` pasa a `origin_connect(selector, s)` +
  `origin_try_connect` + `origin_next`: no depende del fd que disparó el
  evento (se llama desde client_fd y desde origin_fd) y prueba la próxima
  dirección del FQDN mientras el connect falle de entrada. Si `socket()`
  falla el REP sale de `errno_to_rep` (antes siempre 01).
- `connecting_write`: si el connect falla y quedan direcciones, desregistra
  y cierra ese origin_fd y sigue con la próxima (consigna §3.4); antes
  respondía el error de la primera.
- `socksv5_sweep`: antes cerraba toda conexión con plazo vencido. Ahora, en
  `RESOLV` y `CONNECTING` (plazo `connect_timeout`, clave nueva de
  `config.c`), marca `timed_out` y entrega el evento del estado
  (`socksv5_block` / `socksv5_write`), que lo atiende como un fallo: REP 04
  o próxima dirección / REP 06. Sin esto un destino que no contesta el SYN
  dejaba la conexión colgada lo que tarde el kernel (~2 min en Linux).

## Etapa 4 (registro de acceso y métricas)

Módulos nuevos `metrics.{h,c}` y `log.{h,c}` (en `server/`). Cambios sobre
código de la cátedra:

### socks5nio.c

- `request_reply(selector, s, rep, bnd)`: antes recibía `client_fd`, `wb` y
  `*status` sueltos; ahora recibe el `struct socks5` y ahí mismo escribe la
  línea del registro de acceso (`log_access`) y cuenta el request
  (`metrics_request_replied`). Es el único punto por el que pasa todo REP,
  desde client_fd (errores del request, RESOLV) o desde origin_fd
  (CONNECTING), y el último momento en que `client.request` (con el FQDN tal
  como lo pidió el cliente) está entero: COPY pisa la unión.
- `struct connecting` eliminado (y con él `orig.conn`): solo guardaba
  punteros a campos del `struct socks5` para `request_reply`; `connecting_write`
  usa `s` directamente.
- `socks5_new` / `socks5_destroy`: `metrics_connection_opened` al crear la
  conexión y `metrics_connection_closed` al soltar la última referencia (así
  historic y current quedan balanceados también si `socksv5_passive_accept`
  falla después de crear el estado).
- `copy_write`: cuenta los bytes que `send` aceptó, por sentido
  (`metrics_bytes_*`). Se cuentan al enviar, no al leer: lo que queda en el
  buffer al cerrar nunca viajó.
- `auth_process`: `metrics_auth_failed` ante STATUS 01.

### main.c

- `setvbuf(stdout, NULL, _IOLBF, 0)` al arrancar: el registro de acceso sale
  por stdout y con un pipe o un archivo stdio lo dejaría en su buffer hasta
  llenarlo (4-8 KB: decenas de líneas que no se verían hasta mucho después o
  hasta el cierre). En modo línea cada registro sale entero y en el acto.
- `metrics_init()` y `.metric_at = metrics_at` en `admin_ops`: `STATS` deja
  de responder 503.

## Etapa 6 (escalabilidad, timeouts y stress)

Detalle, alternativas y complicaciones en `docs/etapa6.md`.

- `selector.c`: `pselect` → `poll` (ver la sección `selector.c` arriba).
- `test/unit/selector_test.c` (test de la cátedra): los checks que registran
  el fd máximo fijan antes `RLIMIT_NOFILE` a 4096 (`fix_nofile`), porque el
  máximo ya no es la constante `FD_SETSIZE`; la regresión de `slave_*` usa
  `revents`; `selector_new(max + 1)` ya no da `NULL` (recorta). Tres checks
  nuevos: fd 1500 despachado por `poll`, registro de un fd igual a la
  capacidad y fds fuera de rango.
- `main.c`: SIGTERM y SIGINT con `sigaction` en vez de `signal()`. Con
  `_POSIX_C_SOURCE` (sin `_DEFAULT_SOURCE`) glibc le da a `signal()`
  semántica System V: el handler sirve una vez y un segundo SIGTERM mataba
  el proceso (bajo Rosetta, el primero: `smoke.sh` daba exit 143).
- `main.c` (pasos 3 y 5): después de `socksv5_sweep`, `admin_sweep`
  (inactividad de las sesiones de admin) y `passive_retry` (reintento del
  accept pausado por `EMFILE`/`ENFILE`).
- `main.c` (paso 6): `Listening on` y `Management on` a stderr (stdout es
  solo para el registro de acceso); el handler de SIGTERM escribe con
  `write(2)` a stderr (el esqueleto hacía `printf`, que no es
  async-signal-safe, a stdout) y `done` es `volatile sig_atomic_t`.
- `args.c` (paso 5): `-a` exige además bytes 0x21-0x7E en usuario y clave
  (`admin_token`), lo que el protocolo de admin acepta como argumento de
  `AUTH`; con otros bytes el servidor arrancaba con un admin imposible de
  autenticar. Sale con 1 y el motivo.

## Warnings corregidos (gcc 14.2, `-std=c11 -pedantic -Wall -Wextra`)

Con `-D_GNU_SOURCE` fuera de `CFLAGS` (solo `-D_POSIX_C_SOURCE=200809L`)
ningún símbolo dejó de compilar: no hace falta `_GNU_SOURCE`.

| Archivo | Warning | Fix |
|---|---|---|
| `parser_utils.c:9` | `'ret' may be used uninitialized` en `parser_utils_strcmpi_event` (el `switch` no tiene `default`) | `const char *ret = "unknown";` |
| `selector.c:52` | `unused parameter 'signal'` en `wake_handler` | `(void) signal;` |
| `socks5nio.c:281` | `unused parameter 'state'` en `hello_read_init` | `(void) state;` |
| `parser.c:63` | `comparison of integer expressions of different signedness` (`when` es `int`, `ANY` es `unsigned`; solo aparece con `-O0`, es decir en `make debug`) | cast `(unsigned) state[i].when == ANY` |
| `stm.h:48..82` | `'struct selector_key' declared inside parameter list` (aparece al sacar el global, ver arriba) | `struct selector_key;` forward |

Los tests de la cátedra (`test/*_test.c`) compilan sin warnings sin cambios.

## Reestructura de carpetas

Los archivos de la cátedra se movieron con `git mv` sin cambiar su contenido
(`git log --follow` sigue su historia). Las rutas de este documento son las
de antes de la reestructura.

| Antes | Después |
|---|---|
| `src/{selector,stm,buffer,parser,parser_utils,netutils}.c` | `src/lib/` |
| `src/{selector,stm,buffer,parser,parser_utils,netutils}.h` | `include/lib/` |
| `src/args.c`, `src/main.c`, `src/socks5nio.c` | `src/server/args.c`, `src/server/main.c`, `src/socks5/socks5nio.c` |
| `src/args.h`, `src/socks5nio.h` | `include/server/args.h`, `include/socks5/socks5nio.h` |
| `test/*_test.c`, `test/tests.h` | `test/unit/` |

`src/lib/` e `include/lib/` tienen un `.clang-format` con `DisableFormat: true`:
el formato del código propio no se aplica al esqueleto, para que siga
comparable con `docs/patches/`.
