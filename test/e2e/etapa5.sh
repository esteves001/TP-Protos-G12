#!/usr/bin/env bash
# etapa5.sh - pruebas de integración de la Etapa 5 (protocolo de
#             administración, configuración en caliente y cliente).
#
# Uso: test/e2e/etapa5.sh [bin/socks5d] [puerto] [valgrind]
#
#   valgrind  corre el proxy bajo `valgrind --leak-check=full
#             --error-exitcode=1`.
#
# Variables de entorno opcionales:
#   ADMIN_PORT   puerto del protocolo de admin   (default: puerto + 7000)
#   ORIGIN_PORT  puerto del origin local          (default: puerto + 17000)
#   CLIENT       cliente de admin                 (default: bin/client)
#
# Verifica:
#   1. saludo +OK al conectar
#   2. AUTH correcto -> +OK
#   3. AUTH incorrecto -> 403
#   4. comando antes de AUTH -> 401
#   5. comando desconocido -> 400
#   6. línea de más de 512 bytes -> 413
#   7. CONFIG lista buffer_size, linger_timeout, connect_timeout e idle_timeout
#   8. SET buffer_size válido -> +OK
#   9. CONFIG refleja el SET anterior
#  10. SET fuera de rango -> 422
#  11. SET de una clave inexistente -> 404
#  12. con buffer_size cambiado, una descarga por el proxy llega completa
#  13. comando mandado de a un byte
#  14. dos comandos en un mismo segmento -> dos respuestas en orden
#  15. QUIT cierra la conexión
#  16. dos clientes de admin a la vez
#  17. STATS lista historic_connections, current_connections y bytes_transferred
#  18. USERS sin usuarios cargados -> lista vacía
#  19. ADDUSER -> +OK y USERS lo lista; repetido -> 409
#  20. DELUSER inexistente -> 404; existente -> +OK
#  21. PASSWD inexistente -> 404 (el camino feliz se prueba en etapa3.sh)
#  22. bin/client config imprime las claves
#  23. bin/client set sale con 0
#  24. bin/client set deja el valor aplicado
#  25. bin/client ante -ERR sale con 1
#  26. SIGTERM con una sesión de admin abierta -> el proxy termina con 0
#      (bajo valgrind: sin errores ni leaks)
set -u

BIN=${1:-bin/socks5d}
PORT=${2:-1080}
MODE=${3:-}
ADMIN_PORT=${ADMIN_PORT:-$((PORT + 7000))}
ORIGIN_PORT=${ORIGIN_PORT:-$((PORT + 17000))}
CLIENT=${CLIENT:-bin/client}
CRED=admin:secreto

fail=0
tmp=$(mktemp -d)
proxy_pid=
origin_pid=

cleanup() {
    for p in $(jobs -p) $origin_pid $proxy_pid; do
        kill "$p" 2>/dev/null
    done
    wait 2>/dev/null
    rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 130' INT TERM

ok()   { echo "ok   $*"; }
bad()  { echo "FAIL $*"; fail=1; }

wait_port() {
    for _ in $(seq 1 80); do
        nc -z 127.0.0.1 "$1" 2>/dev/null && return 0
        sleep 0.25
    done
    return 1
}

# sesión de admin: manda $1 (con escapes de printf) y devuelve lo que
# respondió el servidor, sin los CR
admin() {
    printf "$1" | nc -w 5 127.0.0.1 "$ADMIN_PORT" | tr -d '\r'
}

# línea $2 (contando desde 1) de la salida $1
line() {
    printf '%s\n' "$1" | sed -n "${2}p"
}

# ---------------------------------------------------------------- origin
mkdir -p "$tmp/www"
head -c $((8 * 1024 * 1024)) /dev/urandom > "$tmp/www/big.bin"
big_sum=$(sha256sum < "$tmp/www/big.bin" | cut -d' ' -f1)

python3 -m http.server "$ORIGIN_PORT" --bind 127.0.0.1 -d "$tmp/www" \
    >/dev/null 2>&1 &
origin_pid=$!

# ---------------------------------------------------------------- proxy
ARGS=(-l 127.0.0.1 -p "$PORT" -L 127.0.0.1 -P "$ADMIN_PORT" -a "$CRED")
if [ "$MODE" = valgrind ]; then
    valgrind --leak-check=full --show-leak-kinds=all --error-exitcode=1 \
        --log-file="$tmp/valgrind.log" \
        "$BIN" "${ARGS[@]}" >"$tmp/proxy.out" 2>"$tmp/proxy.err" &
else
    "$BIN" "${ARGS[@]}" >"$tmp/proxy.out" 2>"$tmp/proxy.err" &
fi
proxy_pid=$!

wait_port "$ORIGIN_PORT" || { bad "el origin no levantó en $ORIGIN_PORT"; exit 1; }
wait_port "$PORT"        || { bad "el proxy no levantó en $PORT"; exit 1; }
wait_port "$ADMIN_PORT"  || { bad "el admin no levantó en $ADMIN_PORT"; exit 1; }
echo "proxy pid $proxy_pid en :$PORT, admin en :$ADMIN_PORT, origin en :$ORIGIN_PORT," \
     "ulimit -n $(ulimit -n)${MODE:+, $MODE}"

AUTH="AUTH $(echo "$CRED" | tr ':' ' ')\r\n"

# ---------------------------------------------------------------- 1. saludo
got=$(line "$(admin 'QUIT\r\n')" 1)
[ "$got" = "+OK socks5d admin v1" ] && ok "saludo: $got" \
    || bad "saludo: '$got'"

# ---------------------------------------------------------------- 2. AUTH ok
got=$(line "$(admin "${AUTH}QUIT\r\n")" 2)
[ "$got" = "+OK autenticado" ] && ok "AUTH correcto: $got" \
    || bad "AUTH correcto: '$got'"

# ---------------------------------------------------------------- 3. AUTH mal
got=$(line "$(admin 'AUTH admin otra\r\nQUIT\r\n')" 2)
[ "${got:0:8}" = "-ERR 403" ] && ok "AUTH incorrecto: $got" \
    || bad "AUTH incorrecto: '$got'"

# ---------------------------------------------------------------- 4. sin AUTH
got=$(line "$(admin 'CONFIG\r\nQUIT\r\n')" 2)
[ "${got:0:8}" = "-ERR 401" ] && ok "comando antes de AUTH: $got" \
    || bad "comando antes de AUTH: '$got'"

# ---------------------------------------------------------------- 5. desconocido
got=$(line "$(admin "${AUTH}FOO\r\nQUIT\r\n")" 3)
[ "${got:0:8}" = "-ERR 400" ] && ok "comando desconocido: $got" \
    || bad "comando desconocido: '$got'"

# ---------------------------------------------------------------- 6. línea larga
long=$(head -c 600 /dev/zero | tr '\0' 'x')
got=$(line "$(admin "${long}\r\nQUIT\r\n")" 2)
[ "${got:0:8}" = "-ERR 413" ] && ok "línea de 602 bytes: $got" \
    || bad "línea de 602 bytes: '$got'"

# ---------------------------------------------------------------- 7. CONFIG
out=$(admin "${AUTH}CONFIG\r\nQUIT\r\n")
keys=$(printf '%s\n' "$out" | sed -n '4,7p' | cut -d' ' -f1 | tr '\n' ' ')
if [ "$(line "$out" 3)" = "+OK" ] && [ "$keys" = "buffer_size linger_timeout connect_timeout idle_timeout " ] \
   && [ "$(line "$out" 8)" = "." ]; then
    ok "CONFIG lista: $keys"
else
    bad "CONFIG: '$out'"
fi

# ---------------------------------------------------------------- 8. SET ok
got=$(line "$(admin "${AUTH}SET buffer_size 8192\r\nQUIT\r\n")" 3)
[ "$got" = "+OK" ] && ok "SET buffer_size 8192: $got" \
    || bad "SET buffer_size 8192: '$got'"

# ---------------------------------------------------------------- 9. CONFIG refleja
got=$(admin "${AUTH}CONFIG\r\nQUIT\r\n" | grep '^buffer_size ')
[ "$got" = "buffer_size 8192" ] && ok "CONFIG refleja el SET: $got" \
    || bad "CONFIG después del SET: '$got'"

# ---------------------------------------------------------------- 10. 422
got=$(line "$(admin "${AUTH}SET buffer_size 100\r\nQUIT\r\n")" 3)
[ "${got:0:8}" = "-ERR 422" ] && ok "SET buffer_size 100: $got" \
    || bad "SET buffer_size 100: '$got'"

# ---------------------------------------------------------------- 11. 404
got=$(line "$(admin "${AUTH}SET timeout 3\r\nQUIT\r\n")" 3)
[ "${got:0:8}" = "-ERR 404" ] && ok "SET timeout: $got" \
    || bad "SET timeout: '$got'"

# ---------------------------------------------------------------- 12. descarga
admin "${AUTH}SET buffer_size 1024\r\nQUIT\r\n" >/dev/null
got_sum=$(curl -sS -m 60 --socks5 "127.0.0.1:$PORT" \
          "http://127.0.0.1:$ORIGIN_PORT/big.bin" | sha256sum | cut -d' ' -f1)
[ "$got_sum" = "$big_sum" ] \
    && ok "descarga de 8 MB con buffer_size 1024 íntegra (sha256)" \
    || bad "descarga con buffer_size 1024: sha256 distinto"

# ---------------------------------------------------------------- 13. de a un byte
send_slow() {
    local h
    for h in $(printf "${AUTH}" | od -An -v -tx1); do
        printf "\\x$h"
        sleep 0.02
    done
    printf 'QUIT\r\n'
}
got=$(line "$(send_slow | nc -w 5 127.0.0.1 "$ADMIN_PORT" | tr -d '\r')" 2)
[ "$got" = "+OK autenticado" ] && ok "AUTH de a un byte: $got" \
    || bad "AUTH de a un byte: '$got'"

# ---------------------------------------------------------------- 14. pipelining
out=$(admin "${AUTH}FOO\r\nQUIT\r\n")
got="$(line "$out" 2) | $(line "$out" 3) | $(line "$out" 4)"
[ "$got" = "+OK autenticado | -ERR 400 comando desconocido | +OK chau" ] \
    && ok "tres comandos en un segmento, respuestas en orden: $got" \
    || bad "pipelining: '$got'"

# ---------------------------------------------------------------- 15. QUIT
out=$( (printf 'QUIT\r\n'; sleep 2; printf "${AUTH}") \
       | nc -w 5 127.0.0.1 "$ADMIN_PORT" 2>/dev/null | tr -d '\r')
[ "$out" = "$(printf '+OK socks5d admin v1\n+OK chau')" ] \
    && ok "QUIT cierra: lo mandado después no tiene respuesta" \
    || bad "QUIT: '$out'"

# ---------------------------------------------------------------- 16. dos a la vez
pids=()
for i in 1 2; do
    (printf "${AUTH}"; sleep 1; printf 'CONFIG\r\nQUIT\r\n') \
        | nc -w 5 127.0.0.1 "$ADMIN_PORT" | tr -d '\r' > "$tmp/conc$i.out" &
    pids+=($!)
done
wait "${pids[@]}"
n1=$(grep -c '^buffer_size ' "$tmp/conc1.out")
n2=$(grep -c '^buffer_size ' "$tmp/conc2.out")
[ "$n1" = 1 ] && [ "$n2" = 1 ] && ok "dos clientes de admin a la vez" \
    || bad "dos clientes a la vez: $(cat "$tmp/conc1.out" "$tmp/conc2.out")"

# ---------------------------------------------------------------- 17. STATS
# las métricas en sí se prueban en etapa4.sh; acá, que el admin las lista
out=$(admin "${AUTH}STATS\r\nQUIT\r\n")
if [ "$(line "$out" 3)" = "+OK" ] \
   && printf '%s\n' "$out" | grep -q '^historic_connections [0-9][0-9]*$' \
   && printf '%s\n' "$out" | grep -q '^current_connections [0-9][0-9]*$' \
   && printf '%s\n' "$out" | grep -q '^bytes_transferred [0-9][0-9]*$'; then
    ok "STATS lista historic_connections, current_connections y bytes_transferred"
else
    bad "STATS: '$(printf '%s' "$out" | tr '\n' '|')'"
fi

# ---------------------------------------------------------------- 18. USERS vacío
out=$(admin "${AUTH}USERS\r\nQUIT\r\n")
[ "$(line "$out" 3)" = "+OK" ] && [ "$(line "$out" 4)" = "." ] \
    && ok "USERS sin usuarios cargados: lista vacía" \
    || bad "USERS sin usuarios: '$(line "$out" 3) / $(line "$out" 4)'"

# ---------------------------------------------------------------- 19. ADDUSER
out=$(admin "${AUTH}ADDUSER juan 1234\r\nUSERS\r\nADDUSER juan otra\r\nQUIT\r\n")
[ "$(line "$out" 3)" = "+OK" ] && [ "$(line "$out" 5)" = "juan" ] \
    && [ "$(line "$out" 7 | cut -c1-8)" = "-ERR 409" ] \
    && ok "ADDUSER: +OK, USERS lo lista, repetido -> $(line "$out" 7)" \
    || bad "ADDUSER: '$(printf '%s' "$out" | sed -n '3,7p' | tr '\n' '|')'"

# ---------------------------------------------------------------- 20. DELUSER
out=$(admin "${AUTH}DELUSER pepe\r\nDELUSER juan\r\nQUIT\r\n")
[ "$(line "$out" 3 | cut -c1-8)" = "-ERR 404" ] && [ "$(line "$out" 4)" = "+OK" ] \
    && ok "DELUSER: inexistente -> $(line "$out" 3), existente -> +OK" \
    || bad "DELUSER: '$(line "$out" 3) / $(line "$out" 4)'"

# ---------------------------------------------------------------- 21. PASSWD
got=$(line "$(admin "${AUTH}PASSWD pepe 5678\r\nQUIT\r\n")" 3)
[ "${got:0:8}" = "-ERR 404" ] && ok "PASSWD inexistente: $got" \
    || bad "PASSWD inexistente: '$got'"

# ---------------------------------------------------------------- 22. client config
out=$("$CLIENT" -L 127.0.0.1 -P "$ADMIN_PORT" -a "$CRED" config)
keys=$(printf '%s\n' "$out" | cut -d' ' -f1 | tr '\n' ' ')
[ "$keys" = "buffer_size linger_timeout connect_timeout idle_timeout " ] && ok "client config imprime: $keys" \
    || bad "client config: '$out'"

# ---------------------------------------------------------------- 23. client set rc
"$CLIENT" -P "$ADMIN_PORT" -a "$CRED" set linger_timeout 4; rc=$?
[ $rc -eq 0 ] && ok "client set linger_timeout 4: rc=0" \
    || bad "client set: rc=$rc"

# ---------------------------------------------------------------- 24. client set aplicado
got=$(admin "${AUTH}CONFIG\r\nQUIT\r\n" | grep '^linger_timeout ')
[ "$got" = "linger_timeout 4" ] && ok "client set aplicado: $got" \
    || bad "client set aplicado: '$got'"

# ---------------------------------------------------------------- 25. client -ERR
err=$("$CLIENT" -P "$ADMIN_PORT" -a "$CRED" set buffer_size 70000 2>&1 >/dev/null); rc=$?
[ $rc -eq 1 ] && ok "client ante -ERR: rc=1 ($err)" \
    || bad "client ante -ERR: rc=$rc '$err'"

# ---------------------------------------------------------------- 26. SIGTERM
(printf "${AUTH}"; sleep 10) | nc 127.0.0.1 "$ADMIN_PORT" >/dev/null 2>&1 &
held=$!
sleep 1
kill -0 "$proxy_pid" 2>/dev/null || bad "el proxy murió durante las pruebas"
kill -TERM "$proxy_pid"
wait "$proxy_pid"; rc=$?
proxy_pid=
kill "$held" 2>/dev/null
if [ $rc -eq 0 ]; then
    ok "SIGTERM con una sesión de admin abierta: exit code 0${MODE:+ ($MODE sin errores)}"
else
    bad "SIGTERM: exit code $rc"
fi
if [ "$MODE" = valgrind ]; then
    grep -E "ERROR SUMMARY|definitely lost|indirectly lost|possibly lost|still reachable|All heap blocks" \
        "$tmp/valgrind.log" | sed 's/^==[0-9]*== */     valgrind: /'
    [ $rc -ne 0 ] && cat "$tmp/valgrind.log"
fi
# las líneas de arranque y de apagado van a stderr (stdout es solo para el
# registro de acceso): no son un problema y no se muestran
STARTUP='^(Listening on|Management on) TCP |^signal [0-9]+, cleaning up and exiting$'
if grep -qvE "$STARTUP" "$tmp/proxy.err" 2>/dev/null; then
    echo "--- stderr del proxy:"
    grep -vE "$STARTUP" "$tmp/proxy.err"
fi

[ $fail -eq 0 ] && echo "== etapa5: todo ok" || echo "== etapa5: HUBO FALLAS"
exit $fail
