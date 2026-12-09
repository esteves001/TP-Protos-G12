# AGENTS.md — Proxy SOCKSv5 (TP Final, Protocolos de Comunicación, ITBA)

Este archivo es la guía de contexto para cualquier agente de IA o persona que trabaje en este repo.
Leelo entero antes de tocar código. Las reglas de la sección "Restricciones duras" no son negociables:
violarlas significa que el TP se desaprueba.

## 1. Qué es este proyecto

Servidor proxy **SOCKSv5** (RFC 1928) con autenticación usuario/contraseña (RFC 1929), escrito en **C11**,
con **un solo thread** que atiende todas las conexiones mediante **sockets no bloqueantes multiplexados**
(`poll` vía el módulo `selector`; hasta la Etapa 5 era `pselect`, ver `docs/etapa6.md`). Incluye además:

- Un **protocolo propio de administración/monitoreo** (métricas y configuración en caliente) en un puerto aparte.
- Un **cliente** de ese protocolo (ejecutable separado).
- Logs de acceso por conexión.
- Makefile, tests unitarios (libcheck), informe y README.

Entrega: tarball del clon del repo git (con historia). Defensa presencial: cada integrante debe poder explicar
cualquier parte del código. Documento de análisis y plan completo del grupo:
https://claude.ai/artifact/QMrypgpZewyf7eTvTvWphU

## 2. Restricciones duras (condiciones excluyentes de aprobación)

1. **Nada bloquea en el thread principal.** Ni `accept`, ni `recv`, ni `send`, ni `connect`, ni `getaddrinfo`.
   Toda operación de I/O ocurre dentro de un handler del selector, sobre un fd previamente puesto en
   `O_NONBLOCK` con `selector_fd_set_nio`, y solo cuando el selector avisó que el fd está listo.
   - `connect()` se hace no bloqueante: se espera `EINPROGRESS`, se suscribe `OP_WRITE` y se verifica con
     `getsockopt(SO_ERROR)`.
   - `getaddrinfo()` **solo** dentro de un `pthread` lanzado para eso, que al terminar llama
     `selector_notify_block()`. Nunca en el thread principal.
   - Las funciones `sock_blocking_*` de `netutils.c` **solo** pueden usarse en el cliente de administración
     (`client/`), nunca en el servidor.
2. **Lecturas y escrituras parciales son la norma.** Todo parser es incremental (consume byte a byte y guarda
   estado entre llamadas). Toda escritura usa el `buffer` y recuerda cuánto falta enviar. Nunca asumir que un
   `recv` trae un mensaje completo ni que un `send` escribe todo.
3. **C11 estricto.** `-std=c11 -pedantic -Wall -Wextra`. El código debe compilar sin warnings.
   `_POSIX_C_SOURCE=200809L` se define en `CFLAGS`, no en los fuentes.
4. **Solo código permitido.** El esqueleto de la cátedra (Juan Codagnone) se usa con atribución. Cualquier otra
   librería o fragmento de terceros requiere licencia OSI y aprobación previa de la cátedra en el foro.
   **No agregar dependencias externas sin consultar al grupo.**
5. **Memoria acotada por conexión.** Dos buffers de tamaño fijo por conexión. Nunca acumular un flujo en
   memoria. El copy entre cliente y origin usa backpressure (ver sección 5).

## 3. Layout del repositorio

```
.
├── AGENTS.md             este archivo
├── README.md             cómo compilar, ejecutar, opciones; ubicación de todo
├── Makefile
├── src/                  servidor socks5d: un .c por módulo, agrupados por subsistema
│   ├── lib/              esqueleto de la cátedra, genérico (no se reformatea: .clang-format propio)
│   │   ├── selector.c    multiplexor (poll + self-pipe para avisos de otros threads)
│   │   ├── stm.c         motor de máquina de estados
│   │   ├── buffer.c      buffer con punteros R/W
│   │   ├── parser.c      motor genérico de parsers byte a byte
│   │   ├── parser_utils.c parsers reusables, strcmpi
│   │   └── netutils.c    sockaddr_to_human, I/O bloqueante para el cliente
│   ├── socks5/           protocolo SOCKSv5
│   │   ├── socks5nio.c   struct socks5, fd_handler, tabla de estados, accept
│   │   ├── hello.c       parser + marshall del hello (RFC 1928 §3)
│   │   ├── auth.c        parser + marshall user/pass (RFC 1929)
│   │   ├── request.c     parser + marshall del request/reply, errno → REP
│   │   └── resolv.c      getaddrinfo en un thread aparte, con aviso al selector
│   ├── admin/            protocolo de administración
│   │   ├── admin.c       servidor del protocolo de admin, sesión y contrato `admin_ops`
│   │   └── admin_parser.c parser incremental de líneas del protocolo de admin
│   └── server/           arranque y estado del servidor
│       ├── main.c        arranque: args, sockets pasivos, loop del selector
│       ├── args.c        línea de comandos con getopt (cátedra)
│       ├── config.c      configuración en runtime (tabla de claves con rango)
│       ├── users.c       tabla de usuarios mutable en runtime (64, contrato admin_ops)
│       ├── passive.c     sockets pasivos (SOCKS y admin), IPv4/IPv6 literal, IPV6_V6ONLY; pausa ante EMFILE
│       ├── metrics.c     contadores (contrato admin_ops: metric_at)
│       └── log.c         registro de acceso (una línea por request, stdout)
├── include/              un .h por módulo, con las mismas carpetas que src/ (lib, socks5, admin,
│                         server). socks5/socks5.h: constantes del protocolo (VER, métodos, CMD, ATYP, REP)
├── client/
│   └── client.c          cliente del protocolo de admin (bin/client, I/O bloqueante)
├── test/
│   ├── unit/             *_test.c (libcheck: admin, admin_parser, auth, buffer, config, hello, log, metrics,
│   │                     netutils, parser, parser_utils, passive, request, resolv, selector, stm, users),
│   │                     tests.h (helpers cátedra)
│   ├── e2e/              smoke.sh, etapa1.sh a etapa6.sh, stress.sh (conexiones simultáneas y throughput)
│   └── bench/            mediciones para el informe: bench.sh (escala poll vs pselect, buffer_size, EMFILE;
│                         markdown con repeticiones), loadgen.py (origin + generador). Los gráficos se arman
│                         fuera del repo a partir del .md (ver docs/bench/README.md)
├── docs/
│   ├── bench/                README y resultados de test/bench/bench.sh (resultados-<arch>.md + gráficos)
│   ├── protocolo-admin.txt   especificación del protocolo de admin (estilo RFC, versión 1)
│   ├── informe.pdf                                                     [pendiente, etapa 7]
│   ├── cambios-esqueleto.md  registro de cambios sobre el código de la cátedra
│   ├── etapa6.md             Etapa 6: decisiones (poll, self-pipe, EMFILE, timeouts, admin, stress),
│   │                         cambios por paso y complicaciones. Base del informe para esos temas
│   ├── stress-resultados.md  resultados de test/e2e/stress.sh (1024, 4096 y 524288 fds)
│   ├── consigna-20262-r0.txt consigna de la cátedra (Internet-Draft, rev 0)
│   ├── parser_utils_ejemplo.dot  grafo de ejemplo del esqueleto (era src/foo.dot)
│   └── patches/              patches originales del esqueleto, ya aplicados con git am
└── bin/                  binarios y objetos generados (ignorado por git)
```

Si se mueve o renombra algo, actualizar este archivo.

- Un módulo nuevo va en `src/<subsistema>/foo.c` + `include/<subsistema>/foo.h`. El `Makefile` toma solo
  cualquier `.c` en una subcarpeta de `src/` y pone un `-I` por cada carpeta de `include/`, así que los
  `#include` no llevan la carpeta: `#include "hello.h"`.
- Un `.c` o `.h` suelto en `src/` (o un test suelto en `test/`) corta el `make` con un error: pasa al mergear
  una rama creada antes de la reestructura. Se mueve con `git mv` a su carpeta y listo.

## 4. Comandos

```sh
make                 # compila bin/socks5d y bin/client
make clean
make test            # compila y corre los tests de libcheck
make debug           # -O0 -g -fsanitize=address,undefined (si está definido)

# correr
ulimit -n 4096
./bin/socks5d -p 1080 -P 8080 -a admin:secreto -u juan:1234
./bin/client -P 8080 -a admin:secreto config            # también stats, users, adduser, deluser, passwd, set
./bin/client -P 8080 -a admin:secreto set buffer_size 8192
test/e2e/smoke.sh bin/socks5d 1080 [valgrind]   # humo: hello 05 01 00 → 05 00, 05 01 02 → 05 FF, SIGTERM → 0
test/e2e/etapa1.sh bin/socks5d 1080 [valgrind]  # proxy contra origin local: 200 MB + RSS, REP 05/07/08, de a un byte, concurrencia
test/e2e/etapa2.sh bin/socks5d 1080 [valgrind]  # destinos IPv6 (origin en ::1): curl, ATYP 04 con BND ::1, REP 05
test/e2e/etapa3.sh bin/socks5d 1080 [valgrind]  # auth RFC 1929 con -u juan:1234: hello exige 02, 01 00/01 01, curl user:pass@, usuarios en caliente
test/e2e/etapa4.sh bin/socks5d 1080 [valgrind]  # registro de acceso en stdout (campos, FQDN, REP 5/7/8) y STATS (historic, current, bytes, auth_failures)
test/e2e/etapa5.sh bin/socks5d 1080 [valgrind]  # admin en :8080 (puerto + 7000): AUTH, códigos, CONFIG/SET, pipelining, cliente
test/e2e/etapa6.sh bin/socks5d 1080 [valgrind]  # EMFILE, timeouts de inactividad, admin (timeout, límite, -a), stdout, 600 clientes
test/e2e/stress.sh bin/socks5d 1080             # stress (~6 min): 1..2000 clientes × ulimit -n 1024/4096/524288 → tabla markdown
test/bench/bench.sh bin/socks5d 1080 > docs/bench/resultados-$(uname -m).md   # informe (~20 min): escala poll vs pselect,
                                                # buffer_size, EMFILE; 3 reps; compila d2ccc10 y 0f3a346 en un git worktree. Pasos para la VM: docs/bench/README.md

# probar a mano
curl --socks5-hostname juan:1234@127.0.0.1:1080 http://example.com   # manda el FQDN al proxy
curl --socks5 127.0.0.1:1080 http://1.1.1.1                           # resuelve local, manda IP
nc 127.0.0.1 8080                                                     # protocolo de admin (texto, CRLF)

# memoria
valgrind --leak-check=full --show-leak-kinds=all ./bin/socks5d
```

Entorno de referencia: VM Ubuntu 26.04 LTS, **aarch64**, gcc 15.2.0, GNU Make 4.4.1, valgrind 3.26.0, check 0.15.2.
Dependencias: `build-essential git valgrind check pkg-config curl netcat-openbsd iperf3 xxd python3`
(`python3` para todos los scripts de `test/e2e/` salvo `smoke.sh`: origins locales, clientes de prueba y el
generador de carga de `stress.sh`).
El desarrollo se hace por SSH remoto sobre la VM; macOS no es target (faltan `MSG_NOSIGNAL`, etc.).

- `make test` necesita libcheck (`check` + `pkg-config`); sin eso el link falla.
- Cada verificación (`make test`, `smoke.sh`, `etapa1.sh` a `etapa6.sh`) se corre en tres variantes: normal, bajo valgrind
  (0 errores, sin leaks) y con ASan/UBSan (`make clean && make debug && make test`). `make test` bajo valgrind:
  `valgrind --leak-check=full --error-exitcode=1 bin/test/foo_test` por suite (valgrind sigue los `fork` de libcheck).
- `make debug` requiere `make clean` antes: los `.o` de `make` no llevan ASan/UBSan y se mezclarían
  (el Makefile lo rechaza con un error). Escribe la marca `bin/.debug` antes de compilar cualquier objeto,
  así que `make test` (y `make`) posteriores siguen con sanitizers hasta `make clean`. `make clean` va solo
  (`make clean all` se rechaza). Sin make recursivo: `make -j debug test` es seguro.
  Flujo: `make clean && make debug && make test`.
- El límite duro de fds de la VM es **524288** (el blando de una sesión SSH, 1024). `stress.sh` arranca cada
  proxy con `ulimit -n` 1024, 4096 y 524288 y lo deja en la tabla; resultados en `docs/stress-resultados.md`.
  Con `poll` ya no hay techo de `FD_SETSIZE` (1024): el máximo de conexiones lo pone `ulimit -n` (2 fds por
  conexión).
- `ulimit -n N` en bash fija también el límite **duro**: después no se puede subir en esa shell (usar
  `ulimit -Sn` para tocar solo el blando). valgrind decide al arrancar cuántos fds ve el programa (el
  límite blando menos ~12 que se reserva) y no deja subirlo: por eso el paso 9 corre con `ulimit -Sn 4096`
  (`selector_test` abre un fd 1500).

### Verificación de una etapa en la VM (para un agente que corre ahí)

Secuencia completa, en este orden, desde la raíz del repo y en la rama a verificar. Cada comando se corre
entero y se analiza su salida antes de pasar al siguiente. Si uno falla, anotar la salida completa del
fallo y seguir con el resto: el informe final tiene que decir qué pasó y qué no.

```sh
make clean && make                                   # 1
make test                                            # 2
test/e2e/smoke.sh  bin/socks5d 1080                      # 3
test/e2e/etapa1.sh bin/socks5d 1080                      # 4  (~30 s, baja 200 MB)
test/e2e/etapa2.sh bin/socks5d 1080                      # 4b (~20 s; en la VM ~30 s: `.invalid` tarda 10 s)
test/e2e/etapa3.sh bin/socks5d 1080                      # 5  (~10 s, el caso 18 espera 5 s a propósito)
test/e2e/etapa4.sh bin/socks5d 1080                      # 5b (~10 s, el caso 12 mantiene 5 clientes 4 s)
test/e2e/etapa5.sh bin/socks5d 1080                      # 6
test/e2e/etapa6.sh bin/socks5d 1080                      # 6b (~1 min)
test/e2e/etapa3.sh bin/socks5d 1080 valgrind             # 7  (2-3× más lento)
test/e2e/etapa4.sh bin/socks5d 1080 valgrind             # 7b
test/e2e/etapa5.sh bin/socks5d 1080 valgrind             # 8
test/e2e/etapa2.sh bin/socks5d 1080 valgrind             # 8b (levanta 3 proxies bajo valgrind)
test/e2e/etapa6.sh bin/socks5d 1080 valgrind             # 8c (~2 min; 2 casos se saltean, ver docs/etapa6.md 3.6)
VG="valgrind -q --leak-check=full --error-exitcode=1"
(ulimit -Sn 4096; for t in bin/test/*_test; do $VG $t | tail -1; done)                   # 9
for i in $(seq 1 30); do $VG bin/test/resolv_test >/dev/null 2>&1 || echo "falla $i"; done; echo fin   # 9b (~1 min; carreras de threads)
make clean && make debug && make test                # 10 ASan/UBSan
test/e2e/etapa2.sh bin/socks5d 1080                      # 10b bajo ASan/UBSan
test/e2e/etapa3.sh bin/socks5d 1080                      # 11 bajo ASan/UBSan
test/e2e/etapa4.sh bin/socks5d 1080                      # 11b bajo ASan/UBSan
test/e2e/etapa5.sh bin/socks5d 1080                      # 12 bajo ASan/UBSan
test/e2e/etapa6.sh bin/socks5d 1080                      # 12b bajo ASan/UBSan
make clean
```

Salida esperada:

| # | Qué mirar | Esperado |
|---|---|---|
| 1, 10 | líneas con `warning:` o `error:` | ninguna |
| 2, 10 | una línea `100%: Checks: N, Failures: 0, Errors: 0` por suite | 17 suites: admin_parser 23, admin 34, auth 22, buffer 1, config 22, hello 7, log 11, metrics 19, netutils 2, parser 1, parser_utils 1, passive 4, request 27, resolv 6, selector 17, stm 1, users 34. `resolv` puede fallar en la VM por un DNS lento (ver abajo) |
| 3 | líneas `ok` / `FAIL` | 5 `ok`, 0 `FAIL`; `SIGTERM: exit code 0` |
| 4 | última línea | `== etapa1: todo ok` (16 `ok`; el caso `http://1.1.1.1` se salta sin internet) |
| 4b, 10b | última línea | `== etapa2: todo ok` (21 `ok`; necesita loopback IPv6). Los casos 8 y 13 dicen si ejercitan la iteración (solo si `localhost` resuelve primero a `::1`) |
| 5, 11 | última línea | `== etapa3: todo ok` (21 `ok`) |
| 5b, 11b | última línea | `== etapa4: todo ok` (20 `ok`; necesita `date -d`, GNU) |
| 6, 12 | última línea | `== etapa5: todo ok` (26 `ok`) |
| 6b, 12b | última línea | `== etapa6: todo ok` (31 `ok`; necesita `/proc`) |
| 8c | última línea | `== etapa6: todo ok` (29 `ok` y 2 `skip`) |
| 7, 7b, 8, 8b, 8c | antes del `todo ok` | `valgrind: All heap blocks were freed -- no leaks are possible` y `valgrind: ERROR SUMMARY: 0 errors from 0 contexts` (en 8c, una vez por proxy) |
| 9 | una línea por suite | `100%: ...` sin ninguna línea `==PID==` de valgrind en medio |
| 9b | salida | solo `fin`, ninguna línea `falla N`. Una sola falla en 30 es un bug (ya no hay ventana conocida: §5, "Threads joinables") |
| 11, 11b, 12, 12b | sección `--- stderr del proxy:` al final | ausente o vacía (las líneas de arranque `Listening on` / `Management on` no se muestran). `AddressSanitizer`, `LeakSanitizer` o `runtime error:` = falla |

Cómo clasificar una falla:

- `el origin no levantó` → falta `python3`. Entorno, no código.
- `el proxy no levantó` / `el admin no levantó` → puerto ocupado. Los scripts usan `puerto`, `puerto+7000` (admin)
  y `puerto+17000` (origin); con `1080` el admin cae en `8080`. Reintentar con otro puerto base
  (`test/e2e/etapa3.sh bin/socks5d 2080`). Entorno, no código.
- `make test` no linkea (`cannot find -lcheck`) → falta `check` o `pkg-config`. Entorno.
- `FAIL` en un caso con el proxy vivo → bug de código o del script. Guardar la línea `FAIL` completa (trae lo
  que llegó vs. lo esperado) y la sección `--- stderr del proxy:`.
- `SIGTERM: exit code` ≠ 0 bajo valgrind → leak o error de memoria; el script imprime las líneas `definitely
  lost` / `ERROR SUMMARY` y el log completo. (El falso positivo `pselect6(sig)` de las etapas anteriores ya no
  puede aparecer: desde la Etapa 6 no hay `pselect` ni señal de aviso, ver §7.)
- `test_resolv_unknown_name` falla con `Assertion '1 == block_calls' failed ... block_calls == 0` → el DNS
  tardó más que los 20 s que espera el test en contestar que `no-existe.invalid` no existe. En la VM
  `getent ahosts no-existe.invalid` tarda de 11 a 20 s (systemd-resolved prueba también los dominios de
  búsqueda). Entorno, no código: repetir y anotarlo como intermitente (`docs/etapa6.md`, 3.8).
- `100%` con `Checks` distinto de la tabla → se agregaron o perdieron tests; no es falla pero hay que
  actualizar esta tabla y §9.
- Un `FAIL` que no se repite al correr de nuevo → anotarlo igual como intermitente, con la salida. No
  "arreglar" el test para que pase.

Al terminar, reportar: arquitectura (`uname -m`), versiones (`gcc --version | head -1`, `valgrind --version`),
`ulimit -n`, y por cada uno de los pasos (12 numerados más los `b`): ok / falla con la evidencia. Si todo pasó, actualizar en §9 la
línea "Verificado ..." de la etapa correspondiente con la arquitectura, la fecha y las versiones.

## 5. Arquitectura (lo que hay que tener en la cabeza para tocar cualquier cosa)

### Tres capas desacopladas

```
selector (poll)     →  socksv5_read/write/block/close(key)  →  stm_handler_*  →  on_read_ready/... del estado actual
   no sabe de SOCKS         8 líneas de pegamento                 salta de estado      devuelve el próximo estado
```

El selector llama al `fd_handler` registrado para el fd. En `socks5nio.c` ese handler delega en la
`state_machine` de la conexión. Cada estado implementa `on_arrival`, `on_departure`, `on_read_ready`,
`on_write_ready`, `on_block_ready` según necesite, y **devuelve el id del próximo estado**. El motor `stm`
ejecuta `on_departure` del viejo y `on_arrival` del nuevo al saltar.

### Una conexión = un `struct socks5`

- Compartido por `client_fd` y `origin_fd`: ambos se registran en el selector con el mismo puntero en `data`.
- `references` cuenta cuántos fds lo referencian. `handle_close` → `socks5_destroy` libera solo con la última.
- Uniones `client {hello, auth, request, copy}` y `orig {copy}`: los estados son excluyentes en el tiempo, así
  que comparten memoria. Una alocación por conexión, con pool de reuso. (CONNECTING no tiene struct propio:
  usa `client.request`, el reply va al mismo `wb`.)
- `socksv5_done` desregistra y cierra los fds; `socks5_destroy` libera memoria. Son cosas distintas, no mezclar.

### Estados de una conexión SOCKS

| Estado | Interés | Qué hace | Siguiente |
|---|---|---|---|
| HELLO_READ | OP_READ client | parser hello | HELLO_WRITE |
| HELLO_WRITE | OP_WRITE client | manda `05 METHOD`. METHOD = 02 si hay usuarios cargados y el cliente lo ofreció, 00 si no hay usuarios y lo ofreció, FF si no | AUTH_READ si METHOD=02, REQUEST_READ si 00, CLOSING si FF |
| AUTH_READ | OP_READ client | se entra por `auth_start` (consume lo que ya está en `rb`); parser RFC 1929 (VER=**01**), `users_check`, guarda `username` | AUTH_WRITE; ERROR si mal formado |
| AUTH_WRITE | OP_WRITE client | manda `01 STATUS` | REQUEST_READ si STATUS=00, CLOSING si no (RFC 1929 §2) |
| REQUEST_READ | OP_READ client | parser request | RESOLV si ATYP=03, CONNECTING si 01/04 |
| RESOLV | OP_READ client (como CONNECTING) | `getaddrinfo` en un thread (`resolv.c`), vuelve por `on_block_ready`. Plazo `connect_timeout` | CONNECTING; REQUEST_WRITE si no resolvió o venció el plazo (REP 04/01) |
| CONNECTING | OP_WRITE origin, OP_READ client | `connect` no bloqueante, `SO_ERROR` + `getpeername`; si falla o vence su plazo (`connect_timeout`, uno por intento), próxima `addrinfo`. Lo que mande el cliente va a c2o; su EOF se recuerda para COPY | REQUEST_WRITE (REP 06 si venció el último intento) |
| REQUEST_WRITE | OP_WRITE client | manda `05 REP ...` (REP=00 solo si conectó) | COPY si ok, CLOSING si no |
| COPY | READ/WRITE ambos | túnel bidireccional con backpressure; error de IO en un lado (`copy_fail`) = ese lado muere, se le entrega al otro lo que quedaba en el buffer y se descarta lo que mande hasta su EOF (con plazo) | DONE |
| CLOSING | OP_READ client | tras un reply de error (`05 FF` o REP≠00): `shutdown(SHUT_WR)` y descartar hasta el EOF del cliente, para cerrar con FIN y no RST. Plazo `linger_timeout` (config) | DONE |
| DONE / ERROR | — | `socksv5_done` | — |

Cualquier estado pasa a ERROR ante error de I/O o de parseo.

### Copy con backpressure

Dos buffers: `c2o` (client→origin) y `o2c` (origin→client). Después de cada I/O se recalculan los intereses:

```
interés(client_fd) = (buffer_can_write(c2o) ? OP_READ : 0) | (buffer_can_read(o2c) ? OP_WRITE : 0)
interés(origin_fd) = (buffer_can_write(o2c) ? OP_READ : 0) | (buffer_can_read(c2o) ? OP_WRITE : 0)
```

Si un buffer está lleno, se deja de leer del lado que lo llena; TCP frena al emisor solo.
`recv` == 0 en un lado ⇒ cuando su buffer se vació, `shutdown(SHUT_WR)` del otro lado (half-close) y
seguir copiando en la otra dirección. La conexión termina cuando ambas direcciones cerraron.

### DNS en thread (resolv.c)

`REQUEST_READ` con ATYP=03 llama `resolv_start(selector, client_fd, s, fqdn, port)`, que aloca un
`struct resolv_job` (copia del nombre y del puerto) y lanza un thread (joinable, ver "Apagado") con todas
las señales bloqueadas. El thread hace `getaddrinfo(name, port, {AF_UNSPEC, SOCK_STREAM, IPPROTO_TCP,
AI_NUMERICSERV})`, deja el resultado **en el job** y avisa con `selector_notify_block(selector, client_fd, s)`.
El aviso escribe un byte en el self-pipe del selector, su `poll` vuelve y llama `handle_block` →
`on_block_ready` de RESOLV (`resolv_block`), que retira el resultado con `resolv_take` y conecta. (Hasta la
Etapa 5 el aviso era `pthread_kill` con SIGALRM y `pselect`; ver `docs/etapa6.md` §1.2.)

- El thread **nunca toca el `struct socks5`**: `s` viaja solo como identificador para el selector.
- Quién libera el job lo decide un mutex (`resolv.c`): si el thread termina primero, lo libera
  `resolv_take` (o `resolv_abandon`); si la conexión se libera antes (error, sweep, apagado),
  `socks5_destroy` llama `resolv_abandon` y lo libera el thread al terminar, **sin avisar**. Así el
  thread nunca usa un selector ya destruido, y no hace falta retener una referencia a la conexión.
- `socksv5_block` descarta avisos viejos: solo despacha si la conexión está en RESOLV con un job, y
  `resolv_take` devuelve false si ese job todavía no terminó (el aviso era de un job abandonado y el
  `struct socks5` volvió del pool con el mismo fd). Sin ese guard, `stm_handler_block` aborta en un
  estado sin `on_block_ready`.
- El selector despacha `handle_block` **sin** `resolution_mutex` tomado (corregido el 2026-12-09, ver §7):
  `resolv_take` toma el mutex de `resolv.c`, que el thread tiene tomado mientras avisa con
  `selector_notify_block` (que toma `resolution_mutex`). Con el despacho bajo el mutex eran dos locks en
  orden cruzado y el proxy entero se trababa con varios FQDN a la vez. Regla: ningún callback ajeno se
  llama con un mutex tomado.
- El FQDN pedido sigue en `s->client.request.request.dest_addr.fqdn` hasta `copy_start` (la unión
  `client` se pisa en COPY): por eso el log de acceso se escribe en `request_reply`, al decidir el REP.
- **Apagado (decisión de la Etapa 2): se espera a los threads, con tope de 5 s.** Un job abandonado (venció
  `connect_timeout` o se cerró la conexión) deja su thread en `getaddrinfo` hasta que el DNS conteste. Si el
  proceso terminaba en ese momento, el thread moría a mitad de la consulta y valgrind marcaba su TLS como
  "possibly lost" (pasaba en la VM, donde `no-existe.invalid` tarda ~10 s: `etapa2.sh ... valgrind` fallaba
  1 de cada 2). Ahora `resolv.c` cuenta los threads vivos (`live`, bajo el mutex) y `main.c`, después de
  `selector_destroy`, llama `resolv_shutdown(RESOLV_SHUTDOWN_SECONDS)` (5 s, `pthread_cond_timedwait` con
  `CLOCK_MONOTONIC`). Si vence el tope sale igual y lo avisa por stderr.
  - Por qué no cancelarlos (`pthread_cancel`): no garantiza que glibc libere lo que tenía alocado dentro de
    `getaddrinfo` (el aviso de valgrind podría seguir), y una cancelación en el lugar equivocado deja el
    mutex tomado o el job sin liberar. `pthread_kill` con una señal mortal mata el proceso entero. La única
    ventaja (SIGTERM inmediato) no compensa.
  - Por qué con tope: un DNS que no contesta no debe impedir apagar el servidor. Peor caso: el SIGTERM tarda
    5 s más.
  - **Threads joinables (Etapa 4).** Con threads detached quedaba una ventana: `live--` corre antes del
    `return`, y glibc libera el TLS y el estado del resolver del thread *después* del `return`. Si el proceso
    salía en ese instante, valgrind marcaba esos bloques como "possibly lost" (en la VM, `resolv_test` bajo
    valgrind fallaba 1 de cada N aunque el test llamara a `resolv_shutdown`). Ahora `resolv.c` lleva una
    lista de `struct thread_node` (tid + `done`, bajo el mismo mutex); `thread_done` marca el nodo y
    `reap_done` hace `pthread_join` de los marcados y libera el nodo. Se llama en `resolv_start` (así los
    terminados no se acumulan como zombies entre apagados) y en `resolv_shutdown` (cuando vuelve `true`, no
    queda ningún thread ni a mitad de su salida). El join nunca espera a un externo: solo se joinea un
    thread que ya pasó `thread_done`, y lo que le falta es el epílogo de glibc (µs; ms bajo valgrind). Es
    la única espera a otro thread en el thread del selector: decirlo así en el informe. Los que siguen en
    `getaddrinfo` al vencer el tope quedan en la lista y el proceso sale igual, como antes.

### Mapeo errno → REP (request.c)

`errno_to_rep(errno)` para `socket`/`connect`/`SO_ERROR` y `gai_error_to_rep(gai, errno)` para `getaddrinfo`
(con `EAI_SYSTEM` delega en `errno_to_rep`).

| Situación | REP |
|---|---|
| conectó | 00 |
| error interno; `EAI_MEMORY`, `EAI_FAMILY`, `EAI_SOCKTYPE`, `EAI_SERVICE` | 01 |
| `ENETUNREACH`, `ENETDOWN`, `EAFNOSUPPORT` (host sin IPv6) | 03 |
| `EHOSTUNREACH`; FQDN no resuelve: `EAI_NONAME`, `EAI_FAIL`, `EAI_AGAIN` (y `EAI_NODATA`/`EAI_ADDRFAMILY` si existen) | 04 |
| `ECONNREFUSED` | 05 |
| `ETIMEDOUT` | 06 |
| CMD ≠ CONNECT | 07 |
| ATYP desconocido | 08 |

### Plazos (deadline por conexión)

Cada `struct socks5` tiene un `deadline` (segundos de `CLOCK_MONOTONIC`, 0 = sin plazo) y está en una lista
de conexiones vivas (`active`, desde `socks5_new` hasta que se suelta la última referencia). `main.c` llama a
`socksv5_sweep(selector)` después de cada `selector_select`; revisa la lista como mucho una vez por segundo y
atiende las conexiones con plazo vencido. El `select_timeout` es 1 s para que el sweep corra aunque no haya
actividad. Usos:

- CLOSING y la espera del EOF del lado sano tras `copy_fail`: `linger_timeout` de la config (5 por defecto y
  como mucho 9, así el cierre llega en ≤ 10 s; RFC 1928 §6 pide ≤ 10 s tras un REP de error). Vencido, el sweep
  cierra con `socksv5_done`.
- RESOLV y cada intento de connect en CONNECTING: `connect_timeout` (`connect_deadline`). Vencido, el sweep
  **no cierra**: marca `s->timed_out` y le entrega al estado su evento (`socksv5_block` en RESOLV,
  `socksv5_write` sobre origin_fd en CONNECTING). `resolv_block` abandona el job y responde REP 04;
  `connecting_write` lo toma como un connect fallido con `ETIMEDOUT` (próxima dirección o REP 06). Así la
  transición pasa por la `stm`, sin tocar `stm.c`. Al terminar cada intento (o al quedarse sin direcciones)
  el plazo vuelve a 0, para que uno viejo no cierre la conexión antes de mandar el reply.

- Inactividad (Etapa 6, `idle_timeout`): al aceptar, plazo para HELLO, AUTH y REQUEST, que **no** se
  renueva con cada byte (un cliente que manda de a uno no lo estira); en COPY se fija al entrar y se renueva
  con cada `recv`/`send` con `n > 0` (salvo `lingering`: tras `copy_fail` rige `linger_timeout`). Vencido,
  el sweep cierra. Detalle y valores en `docs/etapa6.md` §1.4.

### Configuración en runtime (config.c)

Tabla `defs[]` de claves con nombre, rango y valor: `buffer_size` (1024–65536, 4096), `linger_timeout`
(1–9 s, 5), `connect_timeout` (1–60 s, 10) e `idle_timeout` (1–3600 s, 120; Etapa 6). `config_get(CONFIG_*)` lee, `config_set(nombre, valor)` valida (`CONFIG_UNKNOWN_KEY`,
`CONFIG_OUT_OF_RANGE`) y `config_entry(i, ...)` recorre para `CONFIG`. Para agregar una clave alcanza con
un valor nuevo en `enum config_key` y una fila en `defs[]` (así se agregó `idle_timeout`): el admin la
lista y la deja cambiar sin tocarlo.

`socks5_new` lee `buffer_size` al crear cada conexión: los dos buffers van al final de `struct socks5`
(miembro flexible `raw_buff[]`, una sola alocación de `sizeof(struct socks5) + 2 * buffer_size`) y el tamaño queda
en `s->buffer_size`. Si el `struct socks5` que sale del pool tiene otro tamaño, se libera y se aloca uno nuevo.
Las conexiones abiertas conservan su tamaño. `linger_deadline` lee `linger_timeout` cada vez que fija un plazo.

### Protocolo de administración (admin.c, admin_parser.c)

Especificación completa en `docs/protocolo-admin.txt`. Texto por líneas (CRLF o LF, máx. 512 bytes), saludo
`+OK`, respuestas `+OK`/`-ERR <código>`, multilínea terminadas en `.` con dot-stuffing, pipelining. Comandos:
`AUTH`, `QUIT`, `STATS`, `USERS`, `ADDUSER`, `DELUSER`, `PASSWD`, `CONFIG`, `SET`.

- `main.c` abre el socket pasivo con `passive_socket(-L, -P)` (IPv4 o IPv6 literal, `inet_pton`) y lo
  registra con `admin_passive_accept` y, en `data`, un `struct admin_server` (ops + credencial de `-a`).
- Por conexión, un `struct admin_conn` (malloc, se libera en `handle_close`) con dos buffers de
  `ADMIN_LINE_MAX` (512) bytes, el parser y una `stm` de dos estados: `ADMIN_WRITE` (vacía `wb`; si quedó una
  respuesta multilínea a medias la continúa; si no, procesa lo que ya hay en `rb` antes de pedir `OP_READ`) y
  `ADMIN_READ` (`recv`, parser, ejecuta). Arranca en `ADMIN_WRITE` con el saludo.
- Etapa 6: como mucho `ADMIN_MAX_CONNECTIONS` (8) sesiones; una más recibe `-ERR 429` y se cierra. Plazo
  `idle_timeout`: sin `AUTH`, desde el accept y sin renovarse; autenticada, se renueva con cada byte del
  cliente. `admin.c` lleva su lista de sesiones y `admin_sweep` (main.c la llama después de
  `socksv5_sweep`).
- La lógica de sesión (`admin_session_*`) no toca sockets: escribe en un `buffer`. Las respuestas multilínea se
  generan por partes con un cursor (`admin_session_continue`), nunca se asume que entran enteras. Así se
  prueba en `test/unit/admin_test.c` sin red.
- Contrato con las Etapas 3 y 4 (`struct admin_ops` en `admin.h`, punteros a función como `fd_handler`):

  ```c
  enum admin_user_result (*user_add)   (const char *name, const char *pass);  // OK / EXISTS / FULL
  enum admin_user_result (*user_del)   (const char *name);                    // OK / NOT_FOUND
  enum admin_user_result (*user_passwd)(const char *name, const char *pass);  // OK / NOT_FOUND
  bool (*user_at)  (size_t i, const char **name);                             // false al terminar
  bool (*metric_at)(size_t i, const char **name, unsigned long long *value);  // false al terminar
  ```

  Resultados → códigos: `ADMIN_USER_EXISTS` 409, `ADMIN_USER_NOT_FOUND` 404, `ADMIN_USER_FULL` 507. Un puntero
  en `NULL` responde 503. `main.c` los cablea con `users_*` (etapa 3) y `metrics_at` (etapa 4). `STATS` debe
  incluir `historic_connections`, `current_connections` y `bytes_transferred` (consigna §1.6).

### Usuarios (users.c)

Tabla fija de `USERS_MAX` (64) entradas, compacta (borrar mueve la última al hueco), nombre y clave de 1..255
bytes en texto plano. `users_check(name, len, pass, len)` compara octetos con largo (RFC 1929 §2), no C strings; `users_add/del/passwd/at` tienen las firmas
del contrato `admin_ops` y `main.c` las cablea. `users_count()` decide la política del hello. Los cambios
aplican a conexiones nuevas; las ya autenticadas no vuelven a consultar la tabla.

### Métricas (metrics.c) y registro de acceso (log.c)

`metrics.c`: un arreglo de `unsigned long long` indexado por `enum metric`, con nombre por entrada;
`metrics_at(i, &name, &value)` tiene la firma de `metric_at` en `admin_ops` y `main.c` la cablea (`STATS`).
Para agregar una métrica: un valor en el enum, su nombre en `names[]` y la llamada que la incrementa.
Contadores: `historic_connections`, `current_connections`, `max_concurrent_connections`,
`bytes_transferred`, `bytes_client_to_origin`, `bytes_origin_to_client`, `requests_succeeded`,
`requests_failed`, `auth_failures`. Dónde se incrementan en `socks5nio.c`:

| Evento | Llamada | Dónde |
|---|---|---|
| conexión creada | `metrics_connection_opened` | `socks5_new` |
| última referencia soltada | `metrics_connection_closed` | `socks5_destroy` |
| bytes aceptados por `send` en COPY, por sentido | `metrics_bytes_*` | `copy_write` (no en `copy_read`: lo que queda en el buffer al cerrar no viajó) |
| REP decidido | `metrics_request_replied(rep)` | `request_reply` |
| STATUS 01 de RFC 1929 | `metrics_auth_failed` | `auth_process` |

`log.c`: `log_access_format(buf, size, when, client, username, request, rep)` arma la línea (probada en
`log_test.c`, con fecha fija) y `log_access(...)` la imprime en stdout con `time(NULL)`. Formato, campos
separados por tab: `fecha ISO 8601 UTC`, `usuario` (`-` sin auth), `A` (tipo de registro: acceso; la 2.ª
entrega agrega otro para POP3), `ip cliente`, `puerto cliente`, `destino tal como lo pidió` (FQDN o IP; `-`
si ATYP desconocido), `puerto destino`, `REP` decimal. Bytes de control y espacios del usuario y del FQDN
se cambian por `?` (vienen del cliente: un `\n` inventaría registros). Se escribe en `request_reply`, al
decidir el REP (una línea por request respondido; conexiones que mueren antes del request no dejan línea).
`main.c` pone stdout en modo línea (`setvbuf(_IOLBF)`) para que cada registro salga en el acto aunque
stdout sea un pipe o archivo. Todo lo demás va a stderr: diagnóstico, los mensajes de arranque
`Listening on` / `Management on` y el aviso de SIGTERM (Etapa 6; antes salían por stdout).

### Estado compartido sin locks

Métricas, tabla de usuarios y configuración se leen y escriben **solo** desde el thread del selector
(incluyendo los handlers del protocolo de admin). No hace falta mutex. El único thread aparte (DNS) solo escribe
el resultado en su `resolv_job` (bajo el mutex de `resolv.c`) y avisa con `selector_notify_block`, que encola
bajo el mutex del selector y escribe en el self-pipe.

### Sin fds (EMFILE/ENFILE) — Etapa 6

Si `accept` falla con `EMFILE`/`ENFILE`, el pasivo (SOCKS o admin) pasa a `OP_NOOP` (`passive_pause`) y las
conexiones esperan en el backlog; vuelve a `OP_READ` (`passive_resume`) cuando se cierra cualquier conexión
(`socksv5_close`, `admin_conn_close`) o, como mucho una vez por segundo, por `passive_retry` (main.c). Sin
esto el loop quedaba al 100 % de CPU. Ver `docs/etapa6.md` §1.3.

## 6. Convenciones de código

- Formato: el de `.clang-format` (base LLVM, 4 espacios, 100 columnas, llaves en la misma línea, **tipo de
  retorno en la misma línea que el nombre**, `if (` con espacio, nombres y `=` alineados en bloques de
  declaraciones seguidas). El código existente todavía tiene el estilo
  del esqueleto (tipo de retorno en otra línea, `if(`): el reformateo de todo el código propio se hace más
  adelante, en un solo commit, cuando estén mergeadas las ramas abiertas. Hasta entonces, **formatear solo lo
  que uno cambia**: `git clang-format` antes de commitear (formatea las líneas modificadas respecto del índice).
  No correr `make format` sobre todo el repo por ahora.
- El código de la cátedra (`src/lib/`, `include/lib/`, `test/unit/tests.h`) no se reformatea nunca, para que
  siga comparable con `docs/patches/` (sus carpetas tienen un `.clang-format` con `DisableFormat: true`).
- `snake_case`, funciones `static` salvo las exportadas en `.h`, `goto finally` para limpieza en funciones con
  varios recursos, `#define N(x) (sizeof(x)/sizeof((x)[0]))`.
- Un módulo = `src/<subsistema>/foo.c` + `include/<subsistema>/foo.h` con include guard. El `.h` documenta la interfaz con comentarios estilo doxygen
  como el esqueleto.
- Parsers: struct con `state` + campos parciales, función `*_parser_init`, `*_parser_feed(p, byte)` que devuelve
  el nuevo estado, `*_consume(buffer, parser, &error)` que alimenta desde un buffer, `*_is_done(state, &error)`,
  `*_marshall(buffer, ...)` para la respuesta. Copiar el patrón de `hello`.
- Cada parser nuevo lleva su `test/unit/foo_test.c` con libcheck que lo alimenta **de a un byte** y también con
  mensajes inválidos.
- Tests: cada caso prueba **una sola cosa**, y solo comportamiento protocolar y estándar (RFC 1928/1929,
  consigna, uso normal de clientes como curl). No agregar casos para escenarios raros (p. ej. un origin que
  cierra con RST mientras el cliente sigue mandando). Si aparece un bug en un escenario raro, primero se cuenta
  y se pregunta al grupo, antes de agregar test o arreglo.
- Cada test fija el estado que necesita: no depende del orden ni del aislamiento por `fork` de libcheck (tiene
  que pasar también con `CK_FORK=no`).
- Todo bug del esqueleto que se corrige lleva su test de regresión, que tiene que fallar con el código viejo.
- `recv`/`send` siempre con `MSG_NOSIGNAL` en `send` (evita SIGPIPE) o `signal(SIGPIPE, SIG_IGN)` en `main`.
- Errores de `selector_*` se verifican siempre (`SELECTOR_SUCCESS`). Un fd nunca se cierra sin desregistrarlo
  antes (`selector_unregister_fd`), o `poll` lo marca con `POLLNVAL` y el selector termina con error.
- No hardcodear tamaños de buffer ni timeouts: salen de la configuración en runtime (`config.c`), leídos al crear
  cada conexión.
- Logs de acceso a `stdout`, una línea por conexión: `fecha ISO 8601, usuario, ip:puerto cliente, destino tal
  como lo pidió (FQDN o IP), puerto, REP`. Mensajes de diagnóstico a `stderr`.
- Commits chicos y frecuentes, en español o inglés pero consistente, con el nombre real del autor. La cátedra
  revisa la historia de git para evaluar participación.

## 7. Cosas conocidas del esqueleto de la cátedra

- `selector_fd_set_nio` usaba `F_GETFD` donde debe usar `F_GETFL`. **Corregido** en la Etapa 0, con test de
  regresión en `selector_test.c` (agregado el 2026-12-05); mencionar en el informe.
- `ITEMS_MAX_SIZE = FD_SETSIZE = 1024`: 500 clientes × 2 fds estaba al borde. **Resuelto** en la Etapa 6:
  `selector.c` usa `poll` (misma interfaz de `selector.h`; solo salió el campo `signal` de `selector_init`) y
  el máximo es `RLIMIT_NOFILE`. Al sacar el techo aparecieron dos bugs que tapaba (registro de un fd igual a
  `fd_size` fuera del arreglo; `unregister`/`set_interest` sin mirar la capacidad), corregidos con
  regresión. Ver `docs/etapa6.md`.
- `listen(fd, 20)` en `main.c` era poco para el stress test. **Corregido** en la Etapa 0 (`listen(fd, 128)`).
- `main.c`: `select_timeout` bajado de 10 s a 1 s y llamada a `socksv5_sweep` después de cada
  `selector_select` (ver "Plazos" en §5). Etapa 1.
- `main.c` escuchaba solo en `AF_INET`. **Corregido** en la Etapa 2: `-l` acepta IPv4 o IPv6 literal y sin `-l`
  escucha en `0.0.0.0` y `::` (`passive_socket`, con `IPV6_V6ONLY`; sin IPv6 en el host sigue solo con IPv4).
- **Resuelto en la Etapa 6** (opción (a): self-pipe en `selector.c`, sin `pselect` ni señales; `etapa2.sh ...
  valgrind` 10 de 10 limpias). Lo que sigue queda como historia: valgrind (3.24 x86_64, 3.26 aarch64; glibc ≥ 2.41) reportaba a veces "Syscall param pselect6(sig) points to
  unaddressable byte(s)" cuando una señal (SIGTERM, o el SIGALRM del aviso de DNS) llega durante el `pselect`.
  Es falso: el `sig` que pasamos es `&emptyset`, un static válido, y la struct `{ss, len}` está en el stack de
  glibc. Lo que se entendió en la Etapa 4 (2026-12-06): al creerlo inválido valgrind **reemplaza el argumento
  por 1** antes de la syscall, el kernel devuelve `EFAULT`, `selector_select` lo toma como `SELECTOR_IO` y
  `main` sale con `serving: Bad address` y código 2. Sin valgrind no pasa nunca (el kernel recibe el puntero
  válido). Relacionado con los frames `__syscall_cancel` de glibc 2.41+ (valgrind KDE bug 502126; antecedente
  del mismo wrapper: Red Hat bug 1344082). Hace flaky cualquier `etapaN.sh ... valgrind` (en `etapa2.sh`, que
  levanta y mata 3 proxies, falla seguido). **Pendiente** de decidir en el grupo, fuera del alcance de la
  Etapa 4; opciones evaluadas: (b) `main.c`: si `done` ya está en true, un error del `selector_select` que la
  propia señal interrumpió no es error (apagado limpio, exit 0); (c) `test/valgrind.supp` con una sola
  supresión `pselect6(sig)` + `fun:selector_select`, usada por los scripts (está escrita, quedó fuera del
  repo); (a) reemplazar el aviso por señal por un self-pipe en `selector.c` (sin `pselect` ni señales; encaja
  con la decisión `select` vs `poll` de la etapa 6, cambia la respuesta "¿por qué pselect?"). Mientras: repetir
  la corrida.
- `main.c` y `args.c`: socket de admin y opción `-a <usuario>:<clave>` (Etapa 5). Detalle en
  `docs/cambios-esqueleto.md`.
- `stm.h` tenía un `struct selector_key *key;` global suelto. **Eliminado** en la Etapa 0.
- `args.c` tiene `-N` (disectors). Probablemente sirva para apagar el sniffer de credenciales POP3
  (requisito 9 de la consigna, solo 2.ª entrega). Esperar el documento de parámetros de la cátedra.
- `selector_unregister_fd` no limpiaba `slave_r/slave_w`: un fd cerrado y reusado en la misma iteración de
  `handle_iteration` heredaba avisos viejos (permitía responder REP 00 antes de conectar). **Corregido** en la
  Etapa 1, con test de regresión en `selector_test.c`.
- `handle_block_notifications` buscaba la conexión solo por número de fd: si el fd se cerraba y se reusaba
  mientras corría `getaddrinfo`, el aviso del thread le llegaba a otra conexión. **Corregido** en la Etapa 2:
  `selector_notify_block(s, fd, data)` y el aviso solo se despacha si el fd sigue registrado con ese `data`.
  Regresión en `selector_test.c`.
- `selector_new` dejaba `selector_thread` en 0 hasta el primer `selector_select`: un `selector_notify_block`
  anterior hacía `pthread_kill(0, ...)` → SIGSEGV (glibc ≥ 2.34). Lo exponía `resolv_test` de forma
  intermitente en la VM (el thread de DNS terminaba antes del primer `select`); en el servidor no se da.
  **Corregido** en la Etapa 4: `selector_new` asigna `pthread_self()`. Regresión en `selector_test.c` (11).
  (Desde la Etapa 6 el aviso es por self-pipe y `selector_thread` no existe; el check queda.)
- `hello_process` solo aceptaba método `0x00`. **Corregido** en la Etapa 3: `on_hello_method` exige `0x02` si
  hay usuarios cargados y `0x00` si no.
- `socksv5_passive_accept`: si `accept` falla con `EMFILE`/`ENFILE`, la conexión queda en el backlog, el fd
  pasivo sigue listo y el loop queda al 100 % de CPU (medido: 200 de 200 ticks en 2 s). **Corregido** en la
  Etapa 6 (también en `admin_passive_accept`): el pasivo pasa a `OP_NOOP` y vuelve a `OP_READ` al liberar
  una conexión o en un reintento por segundo (§5, "Sin fds").
- `main.c` instalaba SIGTERM/SIGINT con `signal()`: con `_POSIX_C_SOURCE` glibc le da semántica System V
  (handler de un solo uso) y un segundo SIGTERM mataba el proceso (bajo Rosetta, el primero). **Corregido**
  en la Etapa 6 con `sigaction`. El handler escribía con `printf` a stdout: ahora `write` a stderr.
- `socks5nio.c` original **no compilaba**: tenía huecos (`…`) en el enum de estados, en los structs por estado,
  en `struct socks5` y en la tabla `client_statbl`, y referenciaba headers inexistentes (`hello.h`, `request.h`,
  `socks5.h`, `socks5nio.h`). En la Etapa 0 se crearon `socks5.h` (constantes), `socks5nio.h`, `hello.{h,c}` y
  se completaron los huecos con lo mínimo (HELLO_READ/HELLO_WRITE/DONE/ERROR, pool, `socks5_new`); el resto de
  los estados quedó como `TODO(etapa-1)`. Además `hello_process` no enviaba el `05 FF` antes de cerrar,
  `d->method` quedaba sin inicializar y `main.c` salía con código 1 en la terminación normal. Todo documentado
  en `docs/cambios-esqueleto.md`.
- `handle_block_notifications` (selector.c) llamaba a `handle_block` con `resolution_mutex` tomado. Con el
  estado RESOLV eso era un **deadlock** real: el thread de `resolv.c` avisa con su mutex tomado
  (`selector_notify_block` → toma `resolution_mutex`) y el handler (`resolv_take`) toma el mutex de
  `resolv.c` con `resolution_mutex` tomado. Si un `getaddrinfo` terminaba mientras el selector despachaba un
  lote de ≥ 2 avisos, main y ese thread quedaban en `futex_wait` para siempre: el proxy no atendía nada
  más y SIGTERM no lo sacaba (hacía falta `kill -9`). Reproducido 10 de 10 con 300 requests FQDN
  simultáneos y confirmado con Helgrind (`lock order violated`, stacks `resolv_thread →
  selector_notify_block` vs `selector_select → socksv5_block → resolv_block → resolv_take`) y vgdb.
  **Corregido** el 2026-12-09: la lista de avisos se saca bajo el mutex y se despacha sin él. Regresión en
  `selector_test.c` (17; con el código viejo no termina) y `etapa2.sh` casos 19-20 (300 FQDN a la vez,
  después sigue atendiendo). Detalle en `docs/cambios-esqueleto.md`. Va al informe (bug del esqueleto).
- Sigue pendiente: `-N` en `args.c`.
- La VM de referencia es aarch64, pero la cátedra probablemente corrija en **x86_64**. Antes de la entrega hay
  que correr toda la secuencia de §4 en las dos arquitecturas. Al cierre de la Etapa 3 (2026-12-05) la
  secuencia completa (`make test`, `smoke.sh`, `etapa1.sh`, `etapa3.sh`, `etapa5.sh`, normal, valgrind y
  ASan/UBSan) pasó en x86_64 (contenedor Ubuntu 25.04) y en la VM aarch64. Repetirlo al cerrar cada etapa.

## 8. Lo que un agente NO debe hacer

- Reemplazar `selector`/`stm`/`buffer` por otra cosa, o agregar threads por conexión.
- Usar `read`/`write` bloqueantes, `sleep`, `usleep` o esperas activas en el servidor.
- Resolver nombres en el thread principal.
- Agregar librerías externas (libevent, libuv, uthash, cJSON, etc.) sin aprobación de la cátedra.
- Acumular datos de una conexión en memoria dinámica creciente (`realloc` en el copy).
- Tocar métricas o usuarios desde el thread de DNS.
- "Arreglar" warnings de macOS con `#ifdef __APPLE__`: el target es Linux.
- Reescribir archivos de la cátedra sin necesidad; si se cambia algo, documentar qué y por qué (va al informe).

## 9. Estado del proyecto y próximos pasos

Mantener esta sección al día. Marcar con `[x]` lo terminado.

- [x] Etapa 0 (cerrada 2026-11-24, rama `etapa-0` → `main`): patches aplicados, Makefile con deps automáticas, compila sin warnings, 7 suites de libcheck al 100 % (incluye `hello_test`), humo `test/e2e/smoke.sh` ok bajo valgrind y ASan/UBSan, `fcntl` y `stm.h` corregidos, `args` integrado en `main`, `hello` implementado, `socks5nio.c` compila con TODOs de etapa 1.
- [x] Etapa 1 (cerrada 2026-12-05, ramas `etapa-1-request` → `etapa-1-proxy` → `main`): hello +
  request IPv4 + connecting + copy. Hito `curl --socks5 127.0.0.1:1080 http://1.1.1.1` ok (también HTTPS y
  keep-alive).
  - `request.{h,c}` con 22 checks; estados REQUEST_READ, CONNECTING, REQUEST_WRITE, COPY y CLOSING en
    `socks5nio.c`. IPv6 y FQDN responden REP 08 hasta la etapa 2.
  - Tres code reviews corregidos: `FD_CLR` de `slave_*` en `selector_unregister_fd` + `getpeername` antes del
    REP 00; estado CLOSING (cierre con FIN tras un reply de error, sin leer sin aviso del selector); OP_READ
    del cliente en CONNECTING (cliente caído libera fds, half-close respetado); `copy_fail` (un error en un
    lado no tira el buffer hacia el otro, y al lado sano se le sigue leyendo para no cerrarle con RST);
    plazos por conexión + `socksv5_sweep` (CLOSING y espera tras `copy_fail` cierran en ≤ 6 s); Makefile
    rechaza `make clean all` y `make debug` sobre objetos normales, sin make recursivo.
  - Verificado: 8 suites de libcheck (42 checks), `test/e2e/smoke.sh` y `test/e2e/etapa1.sh` normal, bajo valgrind
    (0 errores, sin leaks) y con ASan/UBSan, en x86_64 (Ubuntu 22.04, gcc 11.4.0, valgrind 3.18.1). Última
    corrida: 2026-12-05. En la VM aarch64 pasó junto con la Etapa 3 (2026-12-05).
  - 2026-12-05: se borró de `etapa1.sh` el caso "origin cierra con RST mientras el cliente sigue mandando"
    (escenario raro, mezclaba dos chequeos y bajo valgrind fallaba 1 de cada 3 veces). Queda sabido, sin
    test: si falla el `send` al origin, `copy_fail` no lee lo que quedaba en la cola de recepción del kernel
    de `origin_fd` y eso no le llega al cliente.
  - 2026-12-05: el caso "puerto cerrado" de `etapa1.sh` se partió en tres (curl falla, REP 05, el proxy sigue
    atendiendo) y se borró su chequeo de cierre con FIN con hasta 256 KB pendientes del cliente (escenario
    raro). También se partieron "descarga grande" (sha256 / RSS) y "REP 07/08" (BIND / FQDN): `etapa1.sh`
    quedó con 16 casos, uno por chequeo.
  - Pendientes que pasan a otras etapas: timeout de connect (etapa 2, con el mecanismo de plazos);
    timeouts de inactividad en HELLO/REQUEST/COPY (etapa 6); `SOCKS5_BUFFER_SIZE` y `SOCKS5_LINGER_SECONDS`
    desde la configuración (hecho en la etapa 5).
- [x] Etapa 2 (cerrada 2026-12-06, rama `etapa-2` → `main`): IPv6, FQDN con thread, iteración de
  addrinfo, errno → REP, timeout de connect, escucha IPv6.
  - Verificado el 2026-12-06 con la secuencia completa de §4 (incluidos 4b, 8b y 10b y `etapa1.sh` bajo
    valgrind), 17 pasos ok en las dos arquitecturas: VM aarch64 (Ubuntu 26.04, gcc 15.2.0, valgrind 3.26.0,
    `ulimit -n` 1024, puerto 2080) y x86_64 (contenedor Ubuntu 25.04 emulado en la Mac, gcc 14.2.0,
    valgrind 3.24.0). 15 suites al 100 % (también bajo valgrind y ASan/UBSan), smoke 5, etapa1 16,
    etapa2 19, etapa3 21 y etapa5 26 `ok`; valgrind 0 errores; ASan/UBSan sin reportes.
  - [x] Paso 1: aviso de DNS a la conexión equivocada (§7). `selector_notify_block` lleva `data`; 3 checks
    nuevos en `selector_test.c` (10 en total).
  - [x] Paso 2: destinos IPv6 directos (ATYP 04) en `request_process`; si `socket()` falla (p. ej. host sin
    IPv6) el REP sale de `errno_to_rep`. `test/e2e/etapa2.sh` (4 casos por ahora: curl a `[::1]`, ATYP 04 a
    mano con BND `::1`, REP 05 a puerto cerrado, SIGTERM), que falla con el código anterior.
  - [x] Paso 3: `errno_to_rep` suma `ENETDOWN` y `EAFNOSUPPORT` (03); `gai_error_to_rep` nuevo para RESOLV
    (tabla en §5). `request_test` pasa de 22 a 27 checks.
  - [x] Paso 4: estado RESOLV con `resolv.{h,c}` (diseño en §5, "DNS en thread"). Cambió respecto de lo
    planeado: sin referencia extra ni "cancelada" en el sweep; la propiedad del job la decide un mutex y
    la conexión lo abandona al liberarse (el plan anterior dejaba un leak de la referencia y un
    use-after-free del selector al apagar con un thread en curso). Conecta solo a la primera dirección
    (iterar es el paso 5). `resolv_test` (4 checks, selector real), `etapa2.sh` suma FQDN (curl
    `--socks5-hostname`, a mano, `.invalid` → REP 04, de a un byte; 8 casos) y el caso 11 de `etapa1.sh`
    pasa a ATYP desconocido (05) → REP 08. Helgrind sobre `resolv_test`: sin carreras (solo el falso
    positivo de glibc "exiting thread still holds 1 lock" en `pthread_kill`).
    No se agregó `origin_domain` a `struct socks5`: el FQDN sigue disponible en el request (ver §5).
  - [x] Paso 5: iteración de direcciones (consigna §3.4). `origin_connect(selector, s)` reemplaza a
    `request_connect(key)` (se llama desde client_fd y desde origin_fd): prueba en loop mientras el connect
    falle de entrada; si falla en CONNECTING (`SO_ERROR`), `connecting_write` desregistra y cierra ese fd y
    sigue con `origin_next`. Si fallan todas, REP del **último** error. `s->origin_resolution_current` es
    NULL para IP literales. `etapa2.sh`: 10 casos (una dirección caída, todas caídas → REP 05). El caso
    "una caída" solo ejercita la iteración si `localhost` resuelve primero a `::1` (en el contenedor sí, en
    la VM no: resuelve solo a 127.0.0.1); el script lo dice en la salida. Verificado también en la VM
    aarch64 (puerto 2080: en la VM suele haber un `socks5d` de prueba ocupando el 1080).
  - [x] Paso 6: timeout de connect. Clave `connect_timeout` (1–60 s, 10): plazo para RESOLV y para cada
    intento de connect; el sweep entrega el vencimiento como evento del estado (ver §5, "Plazos"). REP 04 si
    vence la resolución, próxima dirección o REP 06 si vence un connect. `config_test` (+2), `admin_test`,
    `etapa5.sh` (casos 7 y 22: tres claves) y `etapa2.sh` 14 casos: SET por el admin, REP 06 a ~2 s contra
    un destino que no contesta (`listen(0)` con la cola llena), otro pedido se atiende mientras tanto (~20 ms),
    FQDN cuya primera dirección no contesta conecta por la siguiente. Sin test: el plazo de RESOLV (no hay
    forma confiable de hacer lento a `getaddrinfo` en un test).
  - [x] Paso 7: escucha IPv6. `passive_socket` (`src/server/passive.c`, antes `admin_passive_socket` en
    `admin.c`) sirve al SOCKS y al admin; los sockets IPv6 llevan `IPV6_V6ONLY`. `-l` acepta IPv4 o IPv6
    literal; sin `-l` escucha en `0.0.0.0` y `::` (si el host no tiene IPv6, avisa por stderr y sigue con
    IPv4). `passive_test` (4 checks) y `etapa2.sh` 19 casos (proxy con `-l ::1`, proxy sin `-l` por IPv4 e
    IPv6, cada uno termina con 0).
  - [x] Apagado con resoluciones en curso: `resolv_shutdown` con tope de 5 s (decisión documentada en §5,
    "DNS en thread"). Salió de la verificación en la VM: `etapa2.sh ... valgrind` fallaba con "possibly
    lost" porque un thread seguía en `getaddrinfo` al apagar. `resolv_test` pasa a 6 checks. (La ventana
    que quedaba con threads detached se cerró en la Etapa 4: threads joinables, ver §5.)
- [x] Etapa 3 (cerrada 2026-12-05, rama `etapa-3-auth` → `main`): users + auth
  RFC 1929. Hito `curl --socks5 juan:1234@127.0.0.1:1080 ...` ok; `--socks5-hostname` queda para la etapa 2 (FQDN).
  - `users.{c,h}` (tabla de 64, contrato `admin_ops`), `auth.{c,h}` (parser + marshall, patrón `hello`),
    estados AUTH_READ/AUTH_WRITE en `socks5nio.c`, política del hello (con usuarios se exige `02`), `username`
    en `struct socks5` para el log, `main.c` carga `-u` y cablea `admin_ops`, `args.c` valida `-u`/`-a` (1..255).
  - Tests: `users_test` (34), `auth_test` (22), `test/e2e/etapa3.sh` (21 casos). `etapa5.sh` prueba `USERS`,
    `ADDUSER`, `DELUSER`, `PASSWD` con la tabla real. `smoke.sh` y `etapa1.sh` pasan `-P` (pendiente de la 5).
  - Verificado el 2026-12-05 en x86_64 (contenedor Ubuntu 25.04) y en la VM aarch64 de referencia (secuencia
    completa de §4): `make` y `make debug` sin warnings, 13 suites al 100 % (también `CK_FORK=no`), `smoke.sh`,
    `etapa1.sh`, `etapa3.sh` y `etapa5.sh` normal, bajo valgrind (0 errores, sin leaks) y con ASan/UBSan.
  - Decisiones: con usuarios cargados se exige `02` (un cliente que solo ofrece `00` recibe `05 FF`); auth por
    conexión, sin estado entre conexiones; claves en texto plano en RAM (va al informe); `01 01` cierra vía
    CLOSING; mensaje mal formado → ERROR sin reply.
  - Bug encontrado en la VM (2026-12-05) y corregido: `users_check` comparaba con `strcmp`, así que
    `juan\0xxx` / `1234` autenticaba como `juan` (RFC 1929 §2: UNAME y PASSWD son octetos con largo). Ahora
    `users_check(name, len, pass, len)` exige mismo largo y mismos octetos (`strlen` + `memcmp`); el parser
    expone `ulen`/`plen`. No era bypass (hacía falta la credencial correcta primero) pero sí incorrección
    protocolar. Regresión en `users_test`, `auth_test` y `etapa3.sh` (casos 6-7). Va al informe.
  - `STATS` y el log de acceso quedaron para la etapa 4 (hecho).
- [x] Etapa 4 (cerrada 2026-12-06, rama `etapa-4-metricas-log` → `main`): registro de acceso + métricas.
  - `metrics.{h,c}` (9 contadores, contrato `admin_ops`), `log.{h,c}` (formato en §5), hooks en
    `socks5nio.c` (`request_reply` toma el `struct socks5` y ahí registra y cuenta; `struct connecting`
    eliminado), `main.c` (`metrics_init`, `metric_at`, stdout en modo línea). Detalle en
    `docs/cambios-esqueleto.md`.
  - Tests: `metrics_test` (19), `log_test` (11), `test/e2e/etapa4.sh` (20 casos). `etapa5.sh` caso 17 pasa de
    "STATS → 503" a "STATS lista las tres métricas de la consigna".
  - Decisiones: se registra al enviar el reply, no al cerrar (el request está entero y una conexión larga
    deja rastro enseguida); una línea por request respondido (hello `FF`, auth fallida o cliente que se va
    antes del request no dejan línea: no hay destino que registrar; la auth fallida sí cuenta en
    `auth_failures`); bytes contados al `send`, no al `recv`; fecha en UTC; campo `A` de tipo de registro
    para convivir con el sniffer POP3 de la 2.ª entrega; control chars → `?`.
  - Dos hallazgos al verificar en la VM, los dos en `resolv_test`:
    - Bug del esqueleto: SIGSEGV intermitente porque `selector_thread` valía 0 hasta el primer
      `selector_select` y el aviso hacía `pthread_kill(0, ...)` (§7). Corregido en `selector_new`; regresión
      en `selector_test` (10 → 11 checks, muere con el código viejo).
    - "possibly lost" intermitente bajo valgrind. Primero el test: salía sin `resolv_shutdown`, que `main.c`
      sí llama (`owner_destroy` lo hace ahora). Seguía fallando 1 de cada N: era la "ventana conocida" de los
      threads detached. Cerrada pasando a threads joinables con `pthread_join` desde el thread del selector
      (§5, "Threads joinables"). Verificación: 30 corridas seguidas de `resolv_test` bajo valgrind limpias.
      Decisión que va al informe: un `pthread_join` acotado (sobre un thread que ya avisó) en el thread
      principal, a cambio de cerrar la carrera en vez de suprimirla.
  - Verificado el 2026-12-06 con la secuencia completa de §4 (incluidos 5b, 7b, 9b y 11b) en la VM aarch64
    (Ubuntu 26.04, gcc 15.2.0, valgrind 3.26.0, puerto 2080) y en x86_64 (contenedor Ubuntu 25.04, gcc 14.2.0,
    valgrind 3.24.0): 17 suites al 100 % (también bajo valgrind y ASan/UBSan), `resolv_test` 30/30 bajo
    valgrind, smoke 5, etapa1 16, etapa2 19, etapa3 21, etapa4 20 y etapa5 26 `ok`; valgrind 0 errores;
    ASan/UBSan sin reportes.
    Sin tests unitarios para los hooks en `socks5nio.c` (no hay harness de la stm): los cubre `etapa4.sh`.
  - Resuelto en la Etapa 6 (Paso 6): `Listening on` / `Management on` van a stderr.
- [x] Etapa 5 (cerrada 2026-12-05, rama `etapa-5-admin` → `main`): protocolo de admin, servidor,
  configuración en caliente y cliente.
  - `docs/protocolo-admin.txt` (versión 1), `config.{c,h}`, `admin_parser.{c,h}`, `admin.{c,h}`,
    `client/client.c`; cambios mínimos en `socks5nio.c` (buffers según `buffer_size`, plazo según
    `linger_timeout`), `main.c` (socket de admin) y `args.c` (`-a`).
  - Tests: `config_test` (18), `admin_parser_test` (23), `admin_test` (34), `test/e2e/etapa5.sh` (26 casos).
  - Verificado el 2026-12-05 en x86_64 (Ubuntu 22.04, gcc 11.4.0, valgrind 3.18.1): `make` y `make debug` sin
    warnings, 11 suites de libcheck al 100 % (también con `CK_FORK=no`), `smoke.sh`, `etapa1.sh` y `etapa5.sh`
    normal, y todo eso bajo valgrind (0 errores, sin leaks) y con ASan/UBSan. En la VM aarch64 pasó junto con
    la Etapa 3 (2026-12-05).
  - `metric_at` cableado en la Etapa 4 (`STATS` responde). Los comandos de usuarios, en la Etapa 3.
  - `smoke.sh` y `etapa1.sh` levantaban el servidor sin `-P` (admin en 8080 fijo). Resuelto en la Etapa 3.
  - Sabido, sin test (escenario raro): después de `QUIT` o del tercer `AUTH` fallido, si el cliente mandó
    más datos que quedaron sin leer, el `close` sale con RST y puede perderse la última respuesta. Arreglo:
    cierre como CLOSING (`shutdown` + descartar hasta EOF con plazo).
- [x] Etapa 6 (cerrada 2026-12-06, rama `etapa-6` → `main`): escalabilidad, timeouts, seguridad del admin y stress.
  **Todo el detalle (decisiones con alternativas, cambios por paso, complicaciones) está en
  `docs/etapa6.md`**; resultados del stress en `docs/stress-resultados.md`. Un commit por paso:
  - [x] Paso 1: `selector.c` con `poll` (misma interfaz), máximo según `RLIMIT_NOFILE`; dos bugs del
    esqueleto que tapaba el techo, con regresión; `main.c` instala SIGTERM/SIGINT con `sigaction`
    (`signal()` tenía semántica System V). `selector_test` 11 → 14.
  - [x] Paso 2: aviso de DNS por self-pipe, sin señales ni `pselect` (opción (a) de §7); sale el campo
    `signal` de `selector_init`. Desaparece el falso positivo `pselect6(sig)`: `etapa2.sh ... valgrind` 10 de
    10 limpias. `selector_test` 15. Arreglo posterior: arreglo de `poll` compacto (con el pipe en una
    entrada extra, `poll` daba `EINVAL` con el último fd en uso); `selector_test` 16.
  - [x] Paso 3: `EMFILE`/`ENFILE` en el accept de SOCKS y admin (§5, "Sin fds"): 0 % de CPU sin fds (antes
    100 %).
  - [x] Paso 4: `idle_timeout` (1–3600 s, 120) en HELLO, AUTH y REQUEST (desde el accept, sin renovarse) y
    COPY (se renueva con cada byte). `config_test` 22.
  - [x] Paso 5: admin con timeout (sin `AUTH`, sin renovarse), límite de 8 sesiones (`-ERR 429`) y `-a`
    validado (0x21–0x7E).
  - [x] Paso 6: `Listening on`, `Management on` y el aviso de SIGTERM a stderr; stdout solo para el registro.
  - [x] Paso 7: `test/e2e/stress.sh`. Con `ulimit -n` 1024 entran ~510 conexiones simultáneas; con 4096 y
    524288, 2000 sin errores. El throughput total baja de ~1–2 GB/s (1–100 clientes) a ~330 MB/s (2000) en
    la VM, con el proxy al ~100 % de un core: el límite es el thread único.
  - [x] Paso 8: `test/e2e/etapa6.sh`, 31 casos (EMFILE, timeouts, admin, stdout, 600 clientes con fds > 1024).
  - Intermitente de entorno, no de código: `test_resolv_unknown_name` en la VM cuando el DNS tarda más de
    20 s con `.invalid` (§4).
  - Verificado el 2026-12-06 con la secuencia completa de §4 (23 pasos, incluidos 6b, 8c y 12b de
    `etapa6.sh`) en la VM aarch64 (Ubuntu 26.04, gcc 15.2.0, valgrind 3.26.0, `ulimit -n` 1024 / duro
    524288, puerto 2080) y en x86_64 (contenedor Ubuntu 25.04, gcc 14.2.0, valgrind 3.24.0, puerto 1080):
    `make` y `make debug` sin warnings; 17 suites al 100 % (normal, bajo valgrind con `ulimit -Sn 4096` y con
    ASan/UBSan); smoke 5, etapa1 16, etapa2 19, etapa3 21, etapa4 20, etapa5 26 y etapa6 31 `ok` (bajo
    valgrind 29 + 2 `skip`); valgrind 0 errores y sin leaks; ASan/UBSan sin reportes; 9b limpio (30 de 30).
    `stress.sh` completo en las dos arquitecturas: `== stress: todo ok`.
- [x] Corrección post Etapa 6 (2026-12-09, rama `main`): deadlock con FQDN concurrentes (§7,
  `handle_block_notifications` despachaba con `resolution_mutex` tomado). `selector_test` 16 → 17,
  `etapa2.sh` 19 → 21 casos (300 FQDN a la vez + sigue atendiendo; el caso SIGTERM ya no espera para
  siempre a un proxy trabado: a los 60 s `kill -9` y falla). Verificado el 2026-12-09 en la VM aarch64
  (Ubuntu 26.04, gcc 15.2.0, valgrind 3.26.0): `make test`, `etapa2.sh` normal y bajo valgrind sin
  errores. En x86_64 (contenedor Ubuntu 25.04, gcc 14.2.0, valgrind 3.24.0) pasó además `make test` con
  `CK_FORK=no`, valgrind y ASan/UBSan, `etapa2.sh` bajo ASan, smoke y etapa1 a etapa6, y el repro
  (300 × 3 rondas × 10 proxies frescos, carga continua 120 s, 0 cuelgues).
- [ ] Etapa 7: informe (11 secciones en orden), README, script de demo.
- [ ] 2.ª entrega: sniffer de credenciales POP3 (requisito 9 de la consigna), probablemente apagable con `-N`.

### Estado actual (2026-12-06)

- Ramas: `main` tiene las Etapas 1 a 6 completas (merges de `etapa-1-proxy`, `etapa-5-admin` y
  `etapa-3-auth` el 2026-12-05, y de `etapa-2`, `etapa-4-metricas-log` y `etapa-6` el 2026-12-06).
- Regla: el `AGENTS.md` de `main` refleja siempre el estado completo del proyecto, incluido el trabajo que
  todavía está en otras ramas. Cada vez que se actualiza en una rama, llevar el mismo archivo a `main`.
- Qué funciona: proxy SOCKS5 hacia destinos IPv4, IPv6 y FQDN (resolución en un thread, prueba todas las
  direcciones, timeout de resolución y de connect, escucha en IPv4 e IPv6) (probado con HTTP, HTTPS y keep-alive;
  sirve para cualquier TCP), conexiones persistentes, backpressure, errores REP 05/07/08, cierre con FIN tras
  un reply de error, plazos por conexión, protocolo de admin en `127.0.0.1:8080` (`-L`, `-P`, `-a`),
  `CONFIG`/`SET` de `buffer_size`, `linger_timeout` y `connect_timeout` en caliente, cliente `bin/client`, autenticación
  usuario/contraseña (RFC 1929) exigida cuando hay `-u`, usuarios en caliente por el admin (`USERS`, `ADDUSER`,
  `DELUSER`, `PASSWD`), registro de acceso en stdout y métricas por `STATS` (`bin/client stats`). Etapa 6:
  `poll` sin techo de 1024 fds (2000 clientes simultáneos probados), aviso de DNS por self-pipe,
  accept pausado sin fds, timeouts de inactividad (`idle_timeout`), admin con timeout, límite de sesiones y
  `-a` validado, stdout solo con el registro, stress test con resultados.
- Qué no: informe (Etapa 7), `-N` (2.ª entrega).
- 2026-12-09: corregido en `main` el deadlock del selector con FQDN concurrentes (§7), verificado en la VM
  aarch64 y en x86_64.
- Verificado en las dos arquitecturas (x86_64 y VM aarch64) al cierre de la Etapa 6 (2026-12-06); repetir al
  cerrar cada etapa (ver §7).
- Siguiente: Etapa 7 (informe: `docs/etapa6.md` y `docs/stress-resultados.md`
  ya tienen el material de escalabilidad, timeouts y stress).
- Decisiones abiertas del grupo: `python3` como dependencia de test (§2.4, lo usan los scripts de
  `test/e2e/` salvo `smoke.sh`).
- Decisiones tomadas:
  - Etapa 2: al apagar se espera hasta 5 s a los threads de resolución en vez de cancelarlos
    (§5, "DNS en thread").
  - Etapa 3: con usuarios cargados se exige `0x02`.
  - Etapa 4: threads de resolución joinables (§5).
  - Etapa 5: el protocolo de admin es texto por líneas (estilo POP3), ver `docs/protocolo-admin.txt`.
  - Etapa 6: `poll` + self-pipe en vez de `pselect` + señal, `idle_timeout` único de 120 s, 8 sesiones de
    admin. Resuelto también el falso positivo de valgrind en `pselect6` (ya no hay `pselect`).

## 10. Referencias

- RFC 1928 — SOCKS Protocol Version 5
- RFC 1929 — Username/Password Authentication for SOCKS V5
- RFC 6724 — orden de direcciones que devuelve `getaddrinfo`
- POSIX.1-2008 Utility Conventions (argumentos de línea de comandos)
- "The new pselect() system call", LWN, 2006 — por qué el esqueleto usaba `pselect` y señales (reemplazado
  en la Etapa 6)
- D. J. Bernstein, "The self-pipe trick" (https://cr.yp.to/docs/selfpipe.html) — el aviso entre threads del
  selector desde la Etapa 6
- Esqueleto de la cátedra: Juan F. Codagnone, ITBA, 2017–2018 (selector, stm, buffer, parser, netutils, args, socks5nio)
