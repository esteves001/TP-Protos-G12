# Proxy SOCKSv5 — TP Especial, Protocolos de Comunicación (ITBA, 2026/2) — Grupo 12

Servidor proxy SOCKSv5 (RFC 1928) con autenticación usuario/contraseña (RFC 1929), escrito en C11. Atiende
todas las conexiones con un solo thread, sockets no bloqueantes y un selector sobre `poll`. Incluye un
protocolo propio de administración y monitoreo, y un cliente para ese protocolo. Probado con 2000 clientes
simultáneos (sección 6.2 del informe).

## Ubicación de los materiales

| Qué | Dónde |
|---|---|
| Informe | `docs/informe.pdf` |
| Especificación del protocolo de administración | `docs/protocolo-admin.txt` |
| Servidor `socks5d`: fuentes por subsistema (`lib`, `socks5`, `admin`, `server`) | `src/<subsistema>/` |
| Headers, con las mismas carpetas que `src/` | `include/<subsistema>/` |
| Cliente de administración | `client/` |
| Archivo de construcción | `Makefile` |
| Tests unitarios (libcheck) | `test/unit/` |
| Pruebas de extremo a extremo (`smoke.sh`, `etapa1.sh` a `etapa6.sh`) y de stress (`stress.sh`) | `test/e2e/` |
| Mediciones del informe: `bench.sh` (poll contra pselect, `buffer_size`, EMFILE) y `loadgen.py` (origin y generador de carga) | `test/bench/` |
| Resultados de las mediciones y cómo se generan | `docs/bench/` |
| Resultados del stress test | `docs/stress-resultados.md` |
| Decisiones y problemas de la Etapa 6 (`poll`, timeouts, stress) | `docs/etapa6.md` |
| Cambios hechos al esqueleto de la cátedra | `docs/cambios-esqueleto.md` |
| Patches originales del esqueleto (ya aplicados en la historia de git) | `docs/patches/` |
| Consigna de la cátedra | `docs/consigna-20262-r0.txt` |
| Guía de desarrollo: arquitectura, restricciones, convenciones y estado del proyecto | `AGENTS.md` |
| Identidades de git de los integrantes (para `git log` y `git shortlog`) | `.mailmap` |

## Instalación y compilación

Probado en Ubuntu 26.04 LTS (aarch64, gcc 15.2.0, GNU Make 4.4.1) y Ubuntu 25.04 (x86_64, gcc 14.2.0).
El target es Linux. No hay instalador: los binarios se ejecutan desde `bin/`.

```sh
tar -xzf TP-Protos-G12.tar.gz        # o: git clone https://github.com/esteves001/TP-Protos-G12.git
cd TP-Protos-G12
sudo apt update
sudo apt install build-essential check pkg-config valgrind curl netcat-openbsd xxd python3 git
make
```

Para compilar alcanza con `build-essential`. El resto se usa para las pruebas: `check` y `pkg-config` para
`make test`; `valgrind`, `curl`, `netcat-openbsd` y `python3` para los scripts de `test/e2e/` (todos salvo
`smoke.sh` usan `python3`); `xxd` para probar SOCKS a mano; `git` para `test/bench/bench.sh`.

| Comando | Qué hace |
|---|---|
| `make` | compila `bin/socks5d` y `bin/client` |
| `make test` | compila y corre las 17 suites de tests unitarios |
| `make clean && make debug` | compila con `-O0 -g -fsanitize=address,undefined`; `make test` posteriores siguen con sanitizers hasta el próximo `make clean` |
| `make clean` | borra `bin/` |

Flags: `-std=c11 -pedantic -Wall -Wextra -D_POSIX_C_SOURCE=200809L`. Compila sin warnings.

## Artefactos generados

Todo queda en `bin/`, que git ignora:

| Artefacto | Qué es |
|---|---|
| `bin/socks5d` | servidor proxy SOCKSv5, con el servicio de administración |
| `bin/client` | cliente de administración |
| `bin/test/*_test` | tests unitarios (los genera `make test`) |
| `bin/obj/` | objetos intermedios |

## Ejecución

### Servidor: `bin/socks5d`

```sh
ulimit -n 4096
./bin/socks5d -p 1080 -P 8080 -a admin:secreto -u juan:1234
```

| Opción | Qué hace | Default |
|---|---|---|
| `-l <dirección>` | dirección del proxy SOCKS (IPv4 o IPv6 literal) | `0.0.0.0` y `::` |
| `-p <puerto>` | puerto del proxy SOCKS | `1080` |
| `-L <dirección>` | dirección del servicio de administración (IPv4 o IPv6 literal) | `127.0.0.1` |
| `-P <puerto>` | puerto del servicio de administración | `8080` |
| `-a <usuario>:<clave>` | credencial de administración: 1 a 255 bytes imprimibles sin espacios (0x21–0x7E) en cada parte. Sin ella el servicio escucha, pero todo `AUTH` falla | — |
| `-u <usuario>:<clave>` | usuario del proxy; hasta 10 por línea de comandos (se pueden agregar más con `adduser`). Con al menos uno, el proxy exige usuario/contraseña (RFC 1929); sin ninguno, solo acepta conexiones sin autenticación | — |
| `-h` | imprime la ayuda y termina con 0 | |
| `-v` | imprime la versión y termina con 0 | |

- Cada conexión usa dos descriptores (cliente y destino): con `ulimit -n 1024` entran unas 500 conexiones
  simultáneas, y con 4096, unas 2000. Sin descriptores libres, las conexiones nuevas esperan en la cola del
  sistema operativo hasta que se libere uno.
- El registro de acceso sale por **stdout**; los mensajes de arranque y de diagnóstico, por stderr. Para
  guardar el registro: `./bin/socks5d ... >> access.log`.
- `SIGTERM` o `SIGINT` cierran las conexiones, esperan hasta 5 s a las resoluciones de nombres en curso y
  terminan con código 0.

### Cliente de administración: `bin/client`

```text
bin/client [-L dirección] [-P puerto] [-a usuario:clave] COMANDO [ARG]...
```

Usa las mismas `-L`, `-P` y `-a` que el servidor (defaults `127.0.0.1` y `8080`). Ejecuta un comando por
invocación, imprime los datos en stdout y los errores en stderr. Sale con 0 si el servidor respondió `+OK`,
con 1 si respondió `-ERR` y con 2 ante un error de uso o de conexión.

```sh
./bin/client -a admin:secreto stats                   # métricas
./bin/client -a admin:secreto users                   # usuarios del proxy
./bin/client -a admin:secreto adduser maria clave     # alta
./bin/client -a admin:secreto passwd maria nueva      # cambio de clave
./bin/client -a admin:secreto deluser maria           # baja
./bin/client -a admin:secreto config                  # configuración actual
./bin/client -a admin:secreto set buffer_size 8192    # cambio de configuración
```

Claves de configuración (se cambian con `set`, sin reiniciar):

| Clave | Qué regula | Default | Rango |
|---|---|---|---|
| `buffer_size` | bytes de cada uno de los dos buffers de una conexión; vale para las conexiones nuevas | 4096 | 1024 a 65536 |
| `idle_timeout` | segundos para completar el saludo, la autenticación y el pedido, y segundos sin tráfico antes de cerrar un túnel o una sesión de administración | 120 | 1 a 3600 |
| `connect_timeout` | segundos para resolver un nombre y para cada intento de conexión al destino | 10 | 1 a 60 |
| `linger_timeout` | segundos de espera a que el cliente cierre después de una respuesta de error o de que falle un lado del túnel | 5 | 1 a 9 |

Los cambios de usuarios valen para las conexiones nuevas; las ya autenticadas siguen hasta que terminan.
La tabla admite hasta 64 usuarios. Se atienden hasta 8 sesiones de administración a la vez (una más recibe
`-ERR 429`). Nada de esto persiste al reiniciar.

El protocolo es de texto por líneas y también se puede usar a mano con `nc 127.0.0.1 8080`. La
especificación está en `docs/protocolo-admin.txt`.

### Métricas y registro de acceso

`stats` lista una métrica por línea (`nombre valor`). Son volátiles: se pierden al reiniciar.

| Métrica | Qué cuenta |
|---|---|
| `historic_connections` | conexiones SOCKS aceptadas desde el arranque |
| `current_connections` | conexiones SOCKS abiertas en este momento |
| `max_concurrent_connections` | máximo que alcanzó `current_connections` |
| `bytes_transferred` | bytes copiados entre clientes y destinos, en ambos sentidos |
| `bytes_client_to_origin`, `bytes_origin_to_client` | lo mismo, por sentido |
| `requests_succeeded`, `requests_failed` | pedidos respondidos con REP 00 / con otro REP |
| `auth_failures` | autenticaciones usuario/contraseña rechazadas |

El registro de acceso escribe una línea por pedido respondido, con campos separados por tabulador:

```text
2026-12-06T18:00:00Z	juan	A	127.0.0.1	54321	example.com	80	0
```

Fecha y hora en UTC (ISO 8601) · usuario (`-` si no hubo autenticación) · tipo de registro (`A` = acceso) ·
IP y puerto del cliente · destino tal como lo pidió el cliente (nombre o IP; `-` si el tipo de dirección no
se reconoció) · puerto de destino · REP con el que se respondió (0 = conectó; RFC 1928 §6). Los bytes de
control del usuario y del nombre se reemplazan por `?`.

### Probar a mano

Con el servidor de arriba (usuario `juan:1234`):

```sh
curl --socks5-hostname juan:1234@127.0.0.1:1080 http://example.com   # el proxy resuelve el nombre
curl --socks5 juan:1234@127.0.0.1:1080 http://1.1.1.1                # destino IP
```

## Verificación

```sh
make test                                       # 17 suites de tests unitarios
test/e2e/smoke.sh bin/socks5d 1080              # saludo SOCKS y apagado con SIGTERM
test/e2e/etapa1.sh bin/socks5d 1080 [valgrind]  # túnel IPv4 contra un origin local
test/e2e/etapa2.sh bin/socks5d 1080 [valgrind]  # destinos IPv6 y FQDN (necesita loopback IPv6)
test/e2e/etapa3.sh bin/socks5d 1080 [valgrind]  # autenticación usuario/contraseña y usuarios en caliente
test/e2e/etapa4.sh bin/socks5d 1080 [valgrind]  # registro de acceso y métricas
test/e2e/etapa5.sh bin/socks5d 1080 [valgrind]  # protocolo de administración y bin/client
test/e2e/etapa6.sh bin/socks5d 1080 [valgrind]  # sin descriptores (EMFILE), timeouts, límites del admin
test/e2e/stress.sh bin/socks5d 1080             # stress: 1 a 2000 clientes (~6 min)
make clean && make debug && make test           # tests unitarios con AddressSanitizer y UBSan
test/bench/bench.sh bin/socks5d 1080 > docs/bench/resultados-$(uname -m).md   # mediciones del informe (~20 min)
```

Los scripts usan el puerto dado, ese puerto + 7000 (administración) y + 17000 (origin local). Con
`valgrind` como tercer argumento corren el servidor bajo valgrind. `bench.sh` compila versiones anteriores
del servidor con `git worktree`, así que se corre desde el repositorio (el tarball lo incluye).

## Materiales de la cátedra

`selector`, `stm`, `buffer`, `parser`, `parser_utils`, `netutils`, `args`, `socks5nio`, `main` y
`test/unit/tests.h` provienen del esqueleto de Juan F. Codagnone (ITBA, 2017–2018), aplicado con los
patches de `docs/patches/`. Los cambios sobre ese código están en `docs/cambios-esqueleto.md` y en la
sección 2 del informe.
