# Proxy SOCKSv5 — TP Final, Protocolos de Comunicación (ITBA, 2026/2)

Servidor proxy SOCKSv5 (RFC 1928) con autenticación usuario/contraseña (RFC 1929), en C11,
un solo thread, sockets no bloqueantes multiplexados con `pselect`. Incluye protocolo propio de
administración/monitoreo y su cliente.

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

Dependencias (Ubuntu): `build-essential git valgrind check pkg-config curl netcat-openbsd iperf3 xxd python3`
(`python3` solo lo usan `test/e2e/etapa1.sh`, `test/e2e/etapa2.sh`, `test/e2e/etapa3.sh` y `test/e2e/etapa5.sh`).
Target: Linux. macOS no es target.

## Verificar

```sh
make test                                   # tests unitarios (admin, admin_parser, buffer, config, hello, netutils,
                                            # parser, parser_utils, request, selector, stm)
test/e2e/smoke.sh bin/socks5d 1080              # humo: hello 05 01 00 → 05 00; 05 01 02 → 05 FF; SIGTERM → exit 0
test/e2e/smoke.sh bin/socks5d 1080 "valgrind --leak-check=full --error-exitcode=1"
test/e2e/etapa1.sh bin/socks5d 1080 [valgrind]  # proxy contra un origin local (python3 -m http.server)
test/e2e/etapa2.sh bin/socks5d 1080 [valgrind]  # destinos IPv6 y FQDN (origin en ::1 y 127.0.0.1); necesita loopback IPv6
test/e2e/etapa3.sh bin/socks5d 1080 [valgrind]  # autenticación usuario/contraseña (-u juan:1234) y usuarios en caliente
test/e2e/etapa5.sh bin/socks5d 1080 [valgrind]  # protocolo de admin en :8080 (puerto + 7000) y bin/client
make clean && make debug && make test       # tests unitarios con ASan/UBSan; después los scripts de nuevo
```

## Ejecutar

```sh
ulimit -n 4096
./bin/socks5d -p 1080 -P 8080 -a admin:secreto -u juan:1234
```

Opciones de `socks5d`:

| Opción | Qué hace | Default |
|---|---|---|
| `-l <dirección>` | dirección del proxy SOCKS (IPv4 o IPv6 literal) | `0.0.0.0` y `::` |
| `-p <puerto>` | puerto del proxy SOCKS | `1080` |
| `-L <dirección>` | dirección del servicio de administración (IPv4 o IPv6 literal) | `127.0.0.1` |
| `-P <puerto>` | puerto del servicio de administración | `8080` |
| `-a <usuario>:<clave>` | credencial de administración. Sin ella el servicio escucha pero todo `AUTH` falla | — |
| `-u <usuario>:<clave>` | usuario del proxy (hasta 10 por línea de comandos; más con `adduser`). Con al menos uno, el proxy exige autenticación usuario/contraseña (RFC 1929); sin ninguno, solo acepta conexiones sin autenticación | — |
| `-h`, `-v` | ayuda y versión | |

### Cliente de administración

`bin/client [-L dirección] [-P puerto] [-a usuario:clave] COMANDO [ARG]...` con las mismas `-L`, `-P` y `-a`
que el servidor. Imprime los datos en stdout y los errores en stderr. Sale con 0 si el servidor respondió
`+OK`, 1 si respondió `-ERR` y 2 ante un error de uso o de conexión.

```sh
./bin/client -a admin:secreto config                  # buffer_size 4096 / linger_timeout 5 / connect_timeout 10
./bin/client -a admin:secreto set buffer_size 8192    # tamaño de buffer de las conexiones nuevas
./bin/client -a admin:secreto set linger_timeout 3    # segundos de espera tras un reply de error (1-9)
./bin/client -a admin:secreto set connect_timeout 5   # segundos para resolver y por intento de connect (1-60)
./bin/client -a admin:secreto stats                   # métricas
./bin/client -a admin:secreto users                   # usuarios del proxy
./bin/client -a admin:secreto adduser juan 1234
./bin/client -a admin:secreto passwd juan 5678
./bin/client -a admin:secreto deluser juan
```

El protocolo es texto por líneas y también se puede usar a mano con `nc 127.0.0.1 8080` (ver
`docs/protocolo-admin.txt`). Los cambios de usuarios (`adduser`, `deluser`, `passwd`) aplican a las conexiones
nuevas; las ya autenticadas siguen hasta que terminan. La tabla admite hasta 64 usuarios (`USERS_MAX`).
Mientras no esté la etapa de métricas, `stats` responde `-ERR 503`.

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
| Pruebas de punta a punta (`smoke.sh`, `etapa1.sh`, `etapa2.sh`, `etapa3.sh`, `etapa5.sh`) | `test/e2e/` |
| Cambios hechos al esqueleto de la cátedra | `docs/cambios-esqueleto.md` |
| Especificación protocolo de admin | `docs/protocolo-admin.txt` |
| Informe | `docs/informe.pdf` |
| Consigna de la cátedra | `docs/consigna-20262-r0.txt` |
| Patches originales del esqueleto (ya aplicados en la historia git) | `docs/patches/` |
| Binarios (`bin/socks5d`, `bin/client`) y objetos | `bin/` (ignorado por git) |

## Materiales de la cátedra

`selector`, `stm`, `buffer`, `parser`, `parser_utils`, `netutils`, `args`, `socks5nio` y `main` provienen
del esqueleto de Juan F. Codagnone (ITBA, 2017–2018), aplicado vía los patches en `docs/patches/`.
Cambios sobre ese código se documentan en el informe.
