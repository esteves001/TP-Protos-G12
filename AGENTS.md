# AGENTS.md — Proxy SOCKSv5 (TP Final, Protocolos de Comunicación, ITBA)

Este archivo es la guía de contexto para cualquier agente de IA o persona que trabaje en este repo.
Leelo entero antes de tocar código. Las reglas de la sección "Restricciones duras" no son negociables:
violarlas significa que el TP se desaprueba.

## 1. Qué es este proyecto

Servidor proxy **SOCKSv5** (RFC 1928) con autenticación usuario/contraseña (RFC 1929), escrito en **C11**,
con **un solo thread** que atiende todas las conexiones mediante **sockets no bloqueantes multiplexados**
(`pselect` vía el módulo `selector`). Incluye además:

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
├── src/                  servidor socks5d
│   ├── selector.c/h      multiplexor (cátedra)
│   ├── stm.c/h           motor de máquina de estados (cátedra)
│   ├── buffer.c/h        buffer con punteros R/W (cátedra)
│   ├── parser.c/h        motor genérico de parsers byte a byte (cátedra)
│   ├── parser_utils.c/h  parsers reusables, strcmpi (cátedra)
│   ├── netutils.c/h      sockaddr_to_human, I/O bloqueante para el cliente (cátedra)
│   ├── args.c/h          línea de comandos con getopt (cátedra)
│   ├── main.c            arranque: args, sockets pasivos, loop del selector
│   ├── socks5.h          constantes del protocolo (VER, métodos, CMD, ATYP, REP)
│   ├── socks5nio.c/h     struct socks5, fd_handler, tabla de estados, accept
│   ├── hello.c/h         parser + marshall del hello (RFC 1928 §3)
│   ├── request.c/h       parser + marshall del request/reply, errno → REP
│   ├── auth.c/h          parser + marshall user/pass (RFC 1929)        [pendiente, etapa 3]
│   ├── users.c/h         tabla de usuarios mutable en runtime          [pendiente, etapa 3]
│   ├── metrics.c/h       contadores                                    [pendiente, etapa 4]
│   ├── log.c/h           registro de acceso                            [pendiente, etapa 4]
│   └── admin.c/h         servidor del protocolo de administración      [pendiente, etapa 5]
├── client/               cliente del protocolo de administración       [vacío, etapa 5]
├── test/                 *_test.c (libcheck: buffer, hello, netutils, parser, parser_utils, request,
│                         selector, stm), tests.h (helpers cátedra), smoke.sh, etapa1.sh; stress [etapa 6]
├── docs/
│   ├── protocolo-admin.txt   especificación del protocolo de admin (estilo RFC) [solo índice, etapa 5]
│   ├── informe.pdf                                                     [pendiente, etapa 7]
│   ├── cambios-esqueleto.md  registro de cambios sobre el código de la cátedra
│   ├── consigna-20262-r0.txt consigna de la cátedra (Internet-Draft, rev 0)
│   ├── parser_utils_ejemplo.dot  grafo de ejemplo del esqueleto (era src/foo.dot)
│   └── patches/              patches originales del esqueleto, ya aplicados con git am
└── bin/                  binarios y objetos generados (ignorado por git)
```

Si se mueve o renombra algo, actualizar este archivo.

## 4. Comandos

```sh
make                 # compila bin/socks5d y bin/client
make clean
make test            # compila y corre los tests de libcheck
make debug           # -O0 -g -fsanitize=address,undefined (si está definido)

# correr
ulimit -n 4096
./bin/socks5d -p 1080 -P 8080 -u juan:1234
./bin/client -P 8080 ...
test/smoke.sh bin/socks5d 1080 [valgrind]   # humo: hello 05 01 00 → 05 00, 05 01 02 → 05 FF, SIGTERM → 0
test/etapa1.sh bin/socks5d 1080 [valgrind]  # proxy contra origin local: 200 MB + RSS, REP 05/07/08, de a un byte, concurrencia

# probar a mano
curl --socks5-hostname juan:1234@127.0.0.1:1080 http://example.com   # manda el FQDN al proxy
curl --socks5 127.0.0.1:1080 http://1.1.1.1                           # resuelve local, manda IP
nc 127.0.0.1 8080                                                     # protocolo de admin si es texto

# memoria
valgrind --leak-check=full --show-leak-kinds=all ./bin/socks5d
```

Entorno de referencia: VM Ubuntu 26.04 LTS, **aarch64**, gcc 15.2.0, GNU Make 4.4.1, valgrind 3.26.0, check 0.15.2.
Dependencias: `build-essential git valgrind check pkg-config curl netcat-openbsd iperf3 xxd python3`
(`python3` solo para `test/etapa1.sh`: origin HTTP local y cliente que detecta RST).
El desarrollo se hace por SSH remoto sobre la VM; macOS no es target (faltan `MSG_NOSIGNAL`, etc.).

- `make test` necesita libcheck (`check` + `pkg-config`); sin eso el link falla.
- Cada verificación (`make test`, `smoke.sh`, `etapa1.sh`) se corre en tres variantes: normal, bajo valgrind
  (0 errores, sin leaks) y con ASan/UBSan (`make clean && make debug && make test`).
- `make debug` requiere `make clean` antes: los `.o` de `make` no llevan ASan/UBSan y se mezclarían
  (el Makefile lo rechaza con un error). Escribe la marca `bin/.debug` antes de compilar cualquier objeto,
  así que `make test` (y `make`) posteriores siguen con sanitizers hasta `make clean`. `make clean` va solo
  (`make clean all` se rechaza). Sin make recursivo: `make -j debug test` es seguro.
  Flujo: `make clean && make debug && make test`.
- El `ulimit -n` de la VM es **524288**. El stress test tiene que dejar registrado con qué límite se corrió,
  y probarse también con `ulimit -n 1024` y `ulimit -n 4096` (el techo de `FD_SETSIZE` es 1024, ver §7).

## 5. Arquitectura (lo que hay que tener en la cabeza para tocar cualquier cosa)

### Tres capas desacopladas

```
selector (pselect)  →  socksv5_read/write/block/close(key)  →  stm_handler_*  →  on_read_ready/... del estado actual
   no sabe de SOCKS         8 líneas de pegamento                 salta de estado      devuelve el próximo estado
```

El selector llama al `fd_handler` registrado para el fd. En `socks5nio.c` ese handler delega en la
`state_machine` de la conexión. Cada estado implementa `on_arrival`, `on_departure`, `on_read_ready`,
`on_write_ready`, `on_block_ready` según necesite, y **devuelve el id del próximo estado**. El motor `stm`
ejecuta `on_departure` del viejo y `on_arrival` del nuevo al saltar.

### Una conexión = un `struct socks5`

- Compartido por `client_fd` y `origin_fd`: ambos se registran en el selector con el mismo puntero en `data`.
- `references` cuenta cuántos fds lo referencian. `handle_close` → `socks5_destroy` libera solo con la última.
- Uniones `client {hello, request, copy}` y `orig {conn, copy}`: los estados son excluyentes en el tiempo, así
  que comparten memoria. Una alocación por conexión, con pool de reuso.
- `socksv5_done` desregistra y cierra los fds; `socks5_destroy` libera memoria. Son cosas distintas, no mezclar.

### Estados de una conexión SOCKS

| Estado | Interés | Qué hace | Siguiente |
|---|---|---|---|
| HELLO_READ | OP_READ client | parser hello | HELLO_WRITE |
| HELLO_WRITE | OP_WRITE client | manda `05 METHOD` | AUTH_READ si METHOD=02, REQUEST_READ si 00, CLOSING si FF |
| AUTH_READ | OP_READ client | parser RFC 1929 (VER=**01**) | AUTH_WRITE |
| AUTH_WRITE | OP_WRITE client | manda `01 STATUS` | REQUEST_READ si ok, ERROR si no |
| REQUEST_READ | OP_READ client | parser request | RESOLV si ATYP=03, CONNECTING si 01/04 |
| RESOLV | OP_NOOP (thread) | `getaddrinfo` en pthread, vuelve por `on_block_ready` | CONNECTING |
| CONNECTING | OP_WRITE origin, OP_READ client | `connect` no bloqueante, `SO_ERROR` + `getpeername`; si falla, próxima `addrinfo`. Lo que mande el cliente va a c2o; su EOF se recuerda para COPY | REQUEST_WRITE |
| REQUEST_WRITE | OP_WRITE client | manda `05 REP ...` (REP=00 solo si conectó) | COPY si ok, CLOSING si no |
| COPY | READ/WRITE ambos | túnel bidireccional con backpressure; error de IO en un lado (`copy_fail`) = ese lado muere, se le entrega al otro lo que quedaba en el buffer y se descarta lo que mande hasta su EOF (con plazo) | DONE |
| CLOSING | OP_READ client | tras un reply de error (`05 FF` o REP≠00): `shutdown(SHUT_WR)` y descartar hasta el EOF del cliente, para cerrar con FIN y no RST. Plazo `SOCKS5_LINGER_SECONDS` | DONE |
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

### DNS en thread

`REQUEST_READ` con ATYP=03 hace `pthread_create` con una copia del nombre y puerto. El thread hace
`getaddrinfo(name, port, {ai_family=AF_UNSPEC, ai_socktype=SOCK_STREAM})`, guarda el resultado en
`s->origin_resolution`, llama `selector_notify_block(selector, client_fd)` y termina (detached).
El selector interrumpe su `pselect` por señal y llama `handle_block` → `on_block_ready` de RESOLV.
El thread no toca nada más del `struct socks5`.

### Mapeo errno → REP (request.c)

| Situación | REP |
|---|---|
| conectó | 00 |
| error interno | 01 |
| `ENETUNREACH` | 03 |
| `EHOSTUNREACH`, FQDN no resuelve | 04 |
| `ECONNREFUSED` | 05 |
| `ETIMEDOUT` | 06 |
| CMD ≠ CONNECT | 07 |
| ATYP desconocido | 08 |

### Plazos (deadline por conexión)

Cada `struct socks5` tiene un `deadline` (segundos de `CLOCK_MONOTONIC`, 0 = sin plazo) y está en una lista
de conexiones vivas (`active`, desde `socks5_new` hasta que se suelta la última referencia). `main.c` llama a
`socksv5_sweep(selector)` después de cada `selector_select`; revisa la lista como mucho una vez por segundo y
cierra con `socksv5_done` las conexiones con plazo vencido. El `select_timeout` es 1 s para que el sweep corra
aunque no haya actividad. Hoy lo usan CLOSING y la espera del EOF del lado sano tras `copy_fail`
(`SOCKS5_LINGER_SECONDS` = 5, así el cierre llega en ≤ 6 s; RFC 1928 §6 pide ≤ 10 s tras un REP de error).
Es el mecanismo a reusar para el timeout de connect (etapa 2) y los de inactividad (etapa 6).

### Estado compartido sin locks

Métricas, tabla de usuarios y configuración se leen y escriben **solo** desde el thread del selector
(incluyendo los handlers del protocolo de admin). No hace falta mutex. El único thread aparte (DNS) solo escribe
`origin_resolution` de su propia conexión antes de notificar.

## 6. Convenciones de código

- Estilo del esqueleto: 4 espacios, llaves K&R, `snake_case`, funciones `static` salvo las exportadas en `.h`,
  `goto finally` para limpieza en funciones con varios recursos, `#define N(x) (sizeof(x)/sizeof((x)[0]))`.
- Un módulo = `foo.c` + `foo.h` con include guard. El `.h` documenta la interfaz con comentarios estilo doxygen
  como el esqueleto.
- Parsers: struct con `state` + campos parciales, función `*_parser_init`, `*_parser_feed(p, byte)` que devuelve
  el nuevo estado, `*_consume(buffer, parser, &error)` que alimenta desde un buffer, `*_is_done(state, &error)`,
  `*_marshall(buffer, ...)` para la respuesta. Copiar el patrón de `hello`.
- Cada parser nuevo lleva su `test/foo_test.c` con libcheck que lo alimenta **de a un byte** y también con
  mensajes inválidos.
- Tests: cada caso prueba **una sola cosa**, y solo comportamiento protocolar y estándar (RFC 1928/1929,
  consigna, uso normal de clientes como curl). No agregar casos para escenarios raros (p. ej. un origin que
  cierra con RST mientras el cliente sigue mandando). Si aparece un bug en un escenario raro, primero se cuenta
  y se pregunta al grupo, antes de agregar test o arreglo.
- Todo bug del esqueleto que se corrige lleva su test de regresión, que tiene que fallar con el código viejo.
- `recv`/`send` siempre con `MSG_NOSIGNAL` en `send` (evita SIGPIPE) o `signal(SIGPIPE, SIG_IGN)` en `main`.
- Errores de `selector_*` se verifican siempre (`SELECTOR_SUCCESS`). Un fd nunca se cierra sin desregistrarlo
  antes (`selector_unregister_fd`), o `pselect` falla con `EBADF`.
- No hardcodear tamaños de buffer ni timeouts: salen de la configuración en runtime, leídos al crear cada conexión.
  Excepción temporal hasta la etapa 5 (todavía no existe la configuración en runtime): `SOCKS5_BUFFER_SIZE` y
  `SOCKS5_LINGER_SECONDS` en `socks5nio.c`, marcados con `TODO(etapa-5)`.
- Logs de acceso a `stdout`, una línea por conexión: `fecha ISO 8601, usuario, ip:puerto cliente, destino tal
  como lo pidió (FQDN o IP), puerto, REP`. Mensajes de diagnóstico a `stderr`.
- Commits chicos y frecuentes, en español o inglés pero consistente, con el nombre real del autor. La cátedra
  revisa la historia de git para evaluar participación.

## 7. Cosas conocidas del esqueleto de la cátedra

- `selector_fd_set_nio` usaba `F_GETFD` donde debe usar `F_GETFL`. **Corregido** en la Etapa 0, con test de
  regresión en `selector_test.c` (agregado el 2026-12-05); mencionar en el informe.
- `ITEMS_MAX_SIZE = FD_SETSIZE = 1024`: 500 clientes × 2 fds está al borde. Decisión pendiente: documentar el
  techo o reimplementar `selector.c` con `poll` manteniendo la interfaz de `selector.h`.
- `listen(fd, 20)` en `main.c` era poco para el stress test. **Corregido** en la Etapa 0 (`listen(fd, 128)`).
- `main.c`: `select_timeout` bajado de 10 s a 1 s y llamada a `socksv5_sweep` después de cada
  `selector_select` (ver "Plazos" en §5). Etapa 1.
- `main.c` escucha solo en `AF_INET`. Debe soportar `-l` con IPv6.
- `stm.h` tenía un `struct selector_key *key;` global suelto. **Eliminado** en la Etapa 0.
- `args.c` tiene `-N` (disectors). Probablemente sirva para apagar el sniffer de credenciales POP3
  (requisito 9 de la consigna, solo 2.ª entrega). Esperar el documento de parámetros de la cátedra.
- `selector_unregister_fd` no limpiaba `slave_r/slave_w`: un fd cerrado y reusado en la misma iteración de
  `handle_iteration` heredaba avisos viejos (permitía responder REP 00 antes de conectar). **Corregido** en la
  Etapa 1, con test de regresión en `selector_test.c`.
- `handle_block_notifications` busca la conexión solo por número de fd: si el fd se cerró y se reusó
  mientras corría `getaddrinfo`, el aviso del thread le llega a otra conexión. **Pendiente**: resolverlo antes
  de implementar RESOLV (Etapa 2).
- `hello_process` solo acepta método `0x00`; hay que extenderlo para `0x02` según haya usuarios configurados.
- `socksv5_passive_accept`: si `accept` falla con `EMFILE`/`ENFILE`, la conexión queda en el backlog, el fd
  pasivo sigue listo y el loop queda al 100 % de CPU. **Pendiente** (etapa 6, aparece con `ulimit -n 1024`):
  pasar el fd pasivo a `OP_NOOP` y volver a `OP_READ` al liberar una conexión.
- `socks5nio.c` original **no compilaba**: tenía huecos (`…`) en el enum de estados, en los structs por estado,
  en `struct socks5` y en la tabla `client_statbl`, y referenciaba headers inexistentes (`hello.h`, `request.h`,
  `socks5.h`, `socks5nio.h`). En la Etapa 0 se crearon `socks5.h` (constantes), `socks5nio.h`, `hello.{h,c}` y
  se completaron los huecos con lo mínimo (HELLO_READ/HELLO_WRITE/DONE/ERROR, pool, `socks5_new`); el resto de
  los estados quedó como `TODO(etapa-1)`. Además `hello_process` no enviaba el `05 FF` antes de cerrar,
  `d->method` quedaba sin inicializar y `main.c` salía con código 1 en la terminación normal. Todo documentado
  en `docs/cambios-esqueleto.md`.
- Siguen pendientes: `-N` en `args.c`, la escucha IPv6, el aviso de DNS a la conexión equivocada y `EMFILE` en `accept`.
- La VM de referencia es aarch64, pero la cátedra probablemente corrija en **x86_64**. Antes de la entrega hay
  que correr `make test`, `test/smoke.sh` y `test/etapa1.sh` en las dos arquitecturas. La Etapa 1 se verificó
  en x86_64 (Ubuntu 22.04, gcc 11.4.0, valgrind 3.18.1); falta hacerlo en la VM aarch64.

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

- [x] Etapa 0 (cerrada 2026-11-24, rama `etapa-0` → `main`): patches aplicados, Makefile con deps automáticas, compila sin warnings, 7 suites de libcheck al 100 % (incluye `hello_test`), humo `test/smoke.sh` ok bajo valgrind y ASan/UBSan, `fcntl` y `stm.h` corregidos, `args` integrado en `main`, `hello` implementado, `socks5nio.c` compila con TODOs de etapa 1.
- [x] Etapa 1 (2026-12-03/04, ramas `etapa-1-request` → `etapa-1-proxy`, **falta merge a `main`**): hello +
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
  - Verificado: 8 suites de libcheck (42 checks), `test/smoke.sh` y `test/etapa1.sh` normal, bajo valgrind
    (0 errores, sin leaks) y con ASan/UBSan, en x86_64 (Ubuntu 22.04, gcc 11.4.0, valgrind 3.18.1). Última
    corrida: 2026-12-05. Falta correrlo en la VM aarch64 de referencia.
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
    desde la configuración (etapa 5).
- [ ] Etapa 2: IPv6, FQDN con thread, iteración de addrinfo, errno → REP, escucha IPv6. **Antes de RESOLV**:
  resolver el aviso de DNS a la conexión equivocada (ver §7): guardar `data` en el job y compararlo con
  `item->data`, o descartar los jobs del fd al desregistrar.
- [ ] Etapa 3: users + auth RFC 1929. Hito: `curl --socks5-hostname user:pass@...`.
- [ ] Etapa 4: log de acceso + métricas.
- [ ] Etapa 5: protocolo de admin (doc primero), servidor y cliente.
- [ ] Etapa 6: timeouts, decisión poll vs select, stress tests, valgrind limpio. El stress tiene que responder
  (va al informe, lo exige la consigna): máxima cantidad de conexiones simultáneas y cómo se degrada el
  throughput.
- [ ] Etapa 7: informe (11 secciones en orden), README, script de demo.
- [ ] 2.ª entrega: sniffer de credenciales POP3 (requisito 9 de la consigna), probablemente apagable con `-N`.

### Estado actual (2026-12-05)

- Ramas: el código de `main` sigue en el merge de la Etapa 0 (`b3c71d1`). La Etapa 1 está completa en
  `etapa-1-proxy` (incluye `etapa-1-request`), pusheada a `origin`; **falta el merge a `main`**. Este archivo
  es el mismo en las dos ramas y describe el estado de `etapa-1-proxy`: hasta el merge, en `main` todavía no
  existen `src/request.{c,h}`, `test/request_test.c`, `test/etapa1.sh`, los estados REQUEST_READ…CLOSING ni
  los plazos (§5). Al mergear, borrar esta aclaración.
- Regla: el `AGENTS.md` de `main` refleja siempre el estado completo del proyecto, incluido el trabajo que
  todavía está en otras ramas. Cada vez que se actualiza en una rama, llevar el mismo archivo a `main`.
- Qué funciona: proxy SOCKS5 sin autenticación hacia destinos IPv4 (probado con HTTP, HTTPS y keep-alive;
  sirve para cualquier TCP), conexiones persistentes, backpressure, errores REP 05/07/08, cierre con FIN tras
  un reply de error, plazos por conexión.
- Qué no: FQDN e IPv6 (REP 08), usuario/contraseña (`05 01 02` → `05 FF`), timeout de connect y de
  inactividad (solo hay plazo tras un error), log, métricas, admin, cliente, informe.
- Para cerrar la Etapa 1, en orden:
  1. Autoría (§6): los commits de la Etapa 1 figuran como `gnaso10`. Como ya están pusheados, no reescribir la
     historia: agregar la entrada del autor real en `.mailmap` (igual que con `esteves001`).
  2. Correr `make test`, `test/smoke.sh` y `test/etapa1.sh` (normal, valgrind, ASan/UBSan) en la VM aarch64.
  3. Merge `etapa-1-proxy` → `main`.
- Siguiente: Etapa 2, en una rama `etapa-2` desde `main` ya mergeado. Primero el fix del aviso de DNS (§7),
  después IPv6 en CONNECTING, RESOLV con thread, iteración de `addrinfo`, errno → REP completo, timeout de
  connect con el mecanismo de plazos y `-l` con IPv6 en `main.c`.
- Decisiones abiertas del grupo: `python3` como dependencia de test (§2.4, lo usa `test/etapa1.sh`);
  `select` vs `poll` (§7); formato del protocolo de admin; política de auth (¿con usuarios cargados se exige
  `0x02`?).

## 10. Referencias

- RFC 1928 — SOCKS Protocol Version 5
- RFC 1929 — Username/Password Authentication for SOCKS V5
- RFC 6724 — orden de direcciones que devuelve `getaddrinfo`
- POSIX.1-2008 Utility Conventions (argumentos de línea de comandos)
- "The new pselect() system call", LWN, 2006 — por qué el selector usa `pselect` y señales
- Esqueleto de la cátedra: Juan F. Codagnone, ITBA, 2017–2018 (selector, stm, buffer, parser, netutils, args, socks5nio)
