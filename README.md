# Proxy SOCKSv5 — TP Final, Protocolos de Comunicación (ITBA, 2026/2)

Servidor proxy SOCKSv5 (RFC 1928) con autenticación usuario/contraseña (RFC 1929), en C11,
un solo thread, sockets no bloqueantes multiplexados con `poll` (sin el techo de 1024 fds de `select`).
Incluye protocolo propio de administración/monitoreo y su cliente. Probado con 2000 clientes simultáneos
(mediciones en [`docs/bench/resultados-aarch64.md`](docs/bench/resultados-aarch64.md) y en la sección 7.2
del informe).

Guía completa de arquitectura, restricciones y convenciones: [`AGENTS.md`](AGENTS.md).
Consigna de la cátedra: [`docs/consigna-20262-r0.txt`](docs/consigna-20262-r0.txt).

## Compilar

```sh
make            # bin/socks5d y bin/client
make test       # compila y corre todos los tests de libcheck (test/unit/*_test.c)
make clean
make clean && make debug   # -O0 -g -fsanitize=address,undefined (requiere clean previo)
```

Flags: `-std=c11 -pedantic -Wall -Wextra -D_POSIX_C_SOURCE=200809L`. Compila sin warnings.
Las dependencias entre `.c` y headers se generan solas (`-MMD -MP`).

Dependencias (Ubuntu): `build-essential valgrind check pkg-config curl netcat-openbsd xxd python3`. Para
compilar alcanza con `build-essential`; el resto es para los tests y las mediciones (`check` y `pkg-config`
para `make test`; `valgrind`, `curl` y `netcat-openbsd` para los scripts de `test/e2e/`; `python3` para
los origins locales, los clientes de prueba y el generador de carga de `test/e2e/` y `test/bench/`, todos
salvo `smoke.sh`; `xxd` para probar el protocolo a mano). Target: Linux. macOS no es target.

## Verificar

```sh
make test                                   # tests unitarios (admin, admin_parser, auth, buffer, config, hello, log,
                                            # metrics, netutils, parser, parser_utils, passive, request, resolv,
                                            # selector, stm, users)
test/e2e/smoke.sh bin/socks5d 1080              # humo: hello 05 01 00 → 05 00; 05 01 02 → 05 FF; SIGTERM → exit 0
test/e2e/smoke.sh bin/socks5d 1080 "valgrind --leak-check=full --error-exitcode=1"
test/e2e/etapa1.sh bin/socks5d 1080 [valgrind]  # proxy contra un origin local (python3 -m http.server)
test/e2e/etapa2.sh bin/socks5d 1080 [valgrind]  # destinos IPv6 y FQDN (origin en ::1 y 127.0.0.1); necesita loopback IPv6
test/e2e/etapa3.sh bin/socks5d 1080 [valgrind]  # autenticación usuario/contraseña (-u juan:1234) y usuarios en caliente
test/e2e/etapa4.sh bin/socks5d 1080 [valgrind]  # registro de acceso en stdout y métricas por STATS
test/e2e/etapa5.sh bin/socks5d 1080 [valgrind]  # protocolo de admin en :8080 (puerto + 7000) y bin/client
test/e2e/etapa6.sh bin/socks5d 1080 [valgrind]  # sin fds (EMFILE), timeouts de inactividad, seguridad del admin,
                                                # stdout solo con el registro, 600 clientes con fds > 1024
test/e2e/stress.sh bin/socks5d 1080             # stress: 1 a 2000 clientes con ulimit -n 1024, 4096 y 524288 (~5 min)
make clean && make debug && make test       # tests unitarios con ASan/UBSan; después los scripts de nuevo
test/bench/bench.sh bin/socks5d 1080 > docs/bench/resultados-$(uname -m).md   # mediciones del informe (~20 min): poll vs
                                                # pselect con 1 a 2000 clientes, buffer_size, CPU sin fds (EMFILE); 3 repeticiones,
                                                # compila los binarios viejos en un git worktree; tabla markdown por experimento
```

## Ejecutar

```sh
ulimit -n 4096
./bin/socks5d -p 1080 -P 8080 -a admin:secreto -u juan:1234
```

Cada conexión usa dos fds (cliente y origin): con `ulimit -n 1024` entran ~500 conexiones simultáneas, con
4096 ~2000. Sin fds libres, las conexiones nuevas esperan en el backlog hasta que se libere una (no se
rechazan ni se consume CPU). Los mensajes de arranque (`Listening on ...`) van a stderr; stdout es solo
para el registro de acceso.

Opciones de `socks5d`:

| Opción | Qué hace | Default |
|---|---|---|
| `-l <dirección>` | dirección del proxy SOCKS (IPv4 o IPv6 literal) | `0.0.0.0` y `::` |
| `-p <puerto>` | puerto del proxy SOCKS | `1080` |
| `-L <dirección>` | dirección del servicio de administración (IPv4 o IPv6 literal) | `127.0.0.1` |
| `-P <puerto>` | puerto del servicio de administración | `8080` |
| `-a <usuario>:<clave>` | credencial de administración: 1 a 255 bytes imprimibles sin espacios (0x21–0x7E) cada parte. Sin ella el servicio escucha pero todo `AUTH` falla | — |
| `-u <usuario>:<clave>` | usuario del proxy (hasta 10 por línea de comandos; más con `adduser`). Con al menos uno, el proxy exige autenticación usuario/contraseña (RFC 1929); sin ninguno, solo acepta conexiones sin autenticación | — |
| `-h`, `-v` | ayuda y versión | |

### Cliente de administración

`bin/client [-L dirección] [-P puerto] [-a usuario:clave] COMANDO [ARG]...` con las mismas `-L`, `-P` y `-a`
que el servidor. Imprime los datos en stdout y los errores en stderr. Sale con 0 si el servidor respondió
`+OK`, 1 si respondió `-ERR` y 2 ante un error de uso o de conexión.

```sh
./bin/client -a admin:secreto config                  # buffer_size 4096 / linger_timeout 5 / connect_timeout 10 / idle_timeout 120
./bin/client -a admin:secreto set buffer_size 8192    # tamaño de buffer de las conexiones nuevas
./bin/client -a admin:secreto set linger_timeout 3    # segundos de espera tras un reply de error (1-9)
./bin/client -a admin:secreto set connect_timeout 5   # segundos para resolver y por intento de connect (1-60)
./bin/client -a admin:secreto set idle_timeout 300    # inactividad: handshake y túnel sin tráfico (1-3600)
./bin/client -a admin:secreto stats                   # métricas
./bin/client -a admin:secreto users                   # usuarios del proxy
./bin/client -a admin:secreto adduser juan 1234
./bin/client -a admin:secreto passwd juan 5678
./bin/client -a admin:secreto deluser juan
```

El protocolo es texto por líneas y también se puede usar a mano con `nc 127.0.0.1 8080` (ver
`docs/protocolo-admin.txt`). Los cambios de usuarios (`adduser`, `deluser`, `passwd`) aplican a las conexiones
nuevas; las ya autenticadas siguen hasta que terminan. La tabla admite hasta 64 usuarios (`USERS_MAX`).
Se atienden hasta 8 sesiones de administración a la vez (una más recibe `-ERR 429`); una sesión sin `AUTH`
se cierra a los `idle_timeout` segundos de abierta, y una autenticada tras `idle_timeout` segundos sin
comandos.

Timeouts (`idle_timeout`, 120 s por defecto): una conexión SOCKS tiene ese plazo desde que se acepta para
completar el handshake (hello, autenticación y request), y un túnel establecido se cierra si pasa ese
tiempo sin que viaje ningún byte.

### Métricas y registro de acceso

`stats` (o `STATS` a mano) lista una métrica por línea, `nombre valor`. Son volátiles (se pierden al
reiniciar) y las cuenta solo el thread del selector:

| Métrica | Qué cuenta |
|---|---|
| `historic_connections` | conexiones SOCKS aceptadas desde el arranque |
| `current_connections` | conexiones SOCKS vivas en este momento |
| `max_concurrent_connections` | máximo que alcanzó `current_connections` |
| `bytes_transferred` | bytes copiados entre clientes y orígenes, en ambos sentidos |
| `bytes_client_to_origin`, `bytes_origin_to_client` | lo mismo, por sentido |
| `requests_succeeded`, `requests_failed` | requests respondidos con REP 00 / con otro REP |
| `auth_failures` | autenticaciones usuario/contraseña rechazadas |

El registro de acceso va a **stdout**, una línea por request respondido (al enviar el reply), con campos
separados por tabulador:

```
2026-12-06T18:00:00Z	juan	A	127.0.0.1	54321	example.com	80	0
```

fecha ISO 8601 (UTC) · usuario (`-` si no hubo autenticación) · tipo de registro (`A` = acceso) · ip y
puerto del cliente · destino tal como lo pidió el cliente (FQDN o IP literal; `-` si el ATYP no se entendió) ·
puerto destino · REP con el que se respondió (0 = conectó; RFC 1928 §6). Los bytes de control del usuario y
del FQDN se reemplazan por `?`. Los mensajes de diagnóstico van a stderr. Para guardarlo:
`./bin/socks5d ... >> access.log`.

Probar a mano:

```sh
curl --socks5-hostname juan:1234@127.0.0.1:1080 http://example.com   # FQDN al proxy
curl --socks5 127.0.0.1:1080 http://1.1.1.1                           # IP directa
```

## Ubicación de todo

| Qué | Dónde |
|---|---|
| Servidor `socks5d`: fuentes por subsistema (`lib`, `socks5`, `admin`, `server`) | `src/<subsistema>/` |
| Headers, con las mismas carpetas que `src/` | `include/<subsistema>/` |
| Cliente del protocolo de admin | `client/` |
| Tests libcheck | `test/unit/` |
| Pruebas de punta a punta (`smoke.sh`, `etapa1.sh` a `etapa6.sh`) y de stress (`stress.sh`) | `test/e2e/` |
| Mediciones para el informe: `bench.sh` (poll vs pselect, `buffer_size`, EMFILE) y `loadgen.py` (origin y generador de carga) | `test/bench/` |
| Resultados de `bench.sh` en la VM (`resultados-aarch64.md`) y cómo se generan (`README.md`); los gráficos del informe se arman fuera del repo a partir del `.md` | `docs/bench/` |
| Resultados del stress (conexiones simultáneas, throughput, memoria) | `docs/stress-resultados.md` |
| Decisiones, cambios y problemas de la Etapa 6 (`poll`, timeouts, stress) | `docs/etapa6.md` |
| Cambios hechos al esqueleto de la cátedra | `docs/cambios-esqueleto.md` |
| Especificación protocolo de admin | `docs/protocolo-admin.txt` |
| Informe | `docs/informe.pdf` |
| Consigna de la cátedra | `docs/consigna-20262-r0.txt` |
| Patches originales del esqueleto (ya aplicados en la historia git) | `docs/patches/` |
| Guía de arquitectura, restricciones, convenciones y estado del proyecto | `AGENTS.md` |
| Identidades de git de los integrantes (para `git log` y `git shortlog`) | `.mailmap` |
| Binarios (`bin/socks5d`, `bin/client`) y objetos | `bin/` (ignorado por git) |

## Entrega

Grupo 12: Geronimo Naso Rodriguez (64177), Matias Sanchez Novelli (65741), Valentino Esteves (64335).

La consigna (§3) pide un tarball que sea el producto de clonar el repositorio git, con su historia. Se
genera desde la raíz del repo, con todo commiteado en `main`:

```sh
git clone --no-local . /tmp/TP-Protos-G12 && tar czf /tmp/TP-Protos-G12.tar.gz -C /tmp TP-Protos-G12
tar tzf /tmp/TP-Protos-G12.tar.gz | grep -c '^TP-Protos-G12/bin/'    # 0: el clon no lleva bin/ ni archivos sin versionar
```

El tarball trae `.git/` (toda la historia) y solo lo versionado: ni `bin/`, ni gráficos, ni material de
defensa (`.gitignore`). Para reproducir en una máquina limpia (Ubuntu):

```sh
tar xzf TP-Protos-G12.tar.gz && cd TP-Protos-G12
sudo apt install build-essential valgrind check pkg-config curl netcat-openbsd xxd python3
make                                     # bin/socks5d y bin/client
make test                                # 17 suites de libcheck al 100 %
test/e2e/smoke.sh bin/socks5d 1080       # 5 ok, SIGTERM: exit code 0
```

## Materiales de la cátedra

`selector`, `stm`, `buffer`, `parser`, `parser_utils`, `netutils`, `args`, `socks5nio` y `main` provienen
del esqueleto de Juan F. Codagnone (ITBA, 2017–2018), aplicado vía los patches en `docs/patches/`.
Los cambios sobre ese código están en [`docs/cambios-esqueleto.md`](docs/cambios-esqueleto.md) y en la
sección 3 del informe.
