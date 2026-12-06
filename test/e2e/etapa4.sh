#!/usr/bin/env bash
# etapa4.sh - pruebas de integración de la Etapa 4 (registro de acceso y
#             métricas) contra un origin HTTP local. El proxy arranca con
#             -u juan:1234; el registro sale por su stdout y las métricas se
#             leen con STATS por el protocolo de admin.
#
# Uso: test/e2e/etapa4.sh [bin/socks5d] [puerto] [valgrind]
#
#   valgrind  corre el proxy bajo `valgrind --leak-check=full
#             --error-exitcode=1`.
#
# Variables de entorno opcionales:
#   ADMIN_PORT   puerto del protocolo de admin   (default: puerto + 7000)
#   ORIGIN_PORT  puerto del origin local          (default: puerto + 17000)
#   CLOSED_PORT  puerto sin nadie escuchando      (default: puerto + 27000)
#   CLIENT       cliente de admin                 (default: bin/client)
#
# Verifica:
#   1. curl --socks5 juan:1234@ al origin local
#   2. el registro tiene una línea con 8 campos separados por tab y fecha ISO 8601 UTC
#   3. usuario, ip del cliente, destino, puerto y REP 0 de esa línea
#   4. la fecha de la línea es la de ahora (± 5 s)
#   5. curl --socks5-hostname: el destino se registra como FQDN (localhost)
#   6. puerto cerrado -> línea con REP 5
#   7. BIND -> línea con REP 7
#   8. ATYP desconocido -> línea con destino `-' y REP 8
#   9. una línea por request respondido: ni más ni menos
#  10. STATS historic_connections = conexiones SOCKS hechas hasta acá
#  11. STATS current_connections = 0 con todo cerrado
#  12. STATS current_connections = 5 con 5 clientes abiertos
#  13. STATS max_concurrent_connections >= 5
#  14. current_connections vuelve a 0 cuando cierran
#  15. descarga de 256 KB: bytes_origin_to_client crece al menos eso
#  16. bytes_transferred = bytes_client_to_origin + bytes_origin_to_client
#  17. clave incorrecta -> auth_failures 1 (y sin línea de registro)
#  18. requests_failed = 3 (REP 5, 7 y 8)
#  19. bin/client stats imprime historic_connections igual que STATS
#  20. SIGTERM -> el proxy termina con 0 (bajo valgrind: sin errores ni leaks)
set -u

BIN=${1:-bin/socks5d}
PORT=${2:-1080}
MODE=${3:-}
ADMIN_PORT=${ADMIN_PORT:-$((PORT + 7000))}
ORIGIN_PORT=${ORIGIN_PORT:-$((PORT + 17000))}
CLOSED_PORT=${CLOSED_PORT:-$((PORT + 27000))}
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

proxy_alive() {
    kill -0 "$proxy_pid" 2>/dev/null
}

# "\x05\x01..." del puerto en network order
port_bytes() {
    printf '\\x%02x\\x%02x' $(($1 >> 8)) $(($1 & 255))
}

# hex de lo que devuelve el proxy
hex() {
    od -An -tx1 | tr -d ' \n'
}

# manda $1 (con escapes de printf) al proxy y devuelve el hex de la respuesta
socks() {
    printf "$1" | nc -w 3 127.0.0.1 "$PORT" | hex
}

# sesión de admin: manda $1 y devuelve lo que respondió, sin CR
admin() {
    printf "$1" | nc -w 5 127.0.0.1 "$ADMIN_PORT" | tr -d '\r'
}

HELLO='\x05\x01\x02'
AUTH_OK='\x01\x04juan\x041234'
AUTH_BAD='\x01\x04juan\x049999'

# líneas del registro de acceso (las de stdout con el tipo `A' en el 3er campo)
log_lines() {
    awk -F'\t' '$3 == "A"' "$tmp/proxy.out"
}
last_log() {
    log_lines | tail -1
}
field() {       # campo $2 de la línea $1
    printf '%s\n' "$1" | cut -f "$2"
}

# valor de la métrica $1 según STATS
metric() {
    admin "${ADMIN_AUTH}STATS\r\nQUIT\r\n" | awk -v k="$1" '$1 == k { print $2 }'
}
# espera hasta 3 s a que la métrica $1 valga $2 (los cierres llegan un
# instante después de que el cliente termina)
wait_metric() {
    local v
    for _ in $(seq 1 15); do
        v=$(metric "$1")
        [ "$v" = "$2" ] && { echo "$v"; return 0; }
        sleep 0.2
    done
    echo "$v"
    return 1
}

# ---------------------------------------------------------------- origin
mkdir -p "$tmp/www"
echo "hola-mundo" > "$tmp/www/index.txt"
BIG=$((256 * 1024))
head -c "$BIG" /dev/urandom > "$tmp/www/big.bin"

python3 -m http.server "$ORIGIN_PORT" --bind 127.0.0.1 -d "$tmp/www" \
    >/dev/null 2>&1 &
origin_pid=$!

# ---------------------------------------------------------------- proxy
ARGS=(-l 127.0.0.1 -p "$PORT" -L 127.0.0.1 -P "$ADMIN_PORT" -a "$CRED" -u juan:1234)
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
if nc -z 127.0.0.1 "$CLOSED_PORT" 2>/dev/null; then
    bad "hay algo escuchando en $CLOSED_PORT (CLOSED_PORT): elegí otro"; exit 1
fi
echo "proxy pid $proxy_pid en :$PORT, admin en :$ADMIN_PORT, origin en :$ORIGIN_PORT," \
     "usuario juan:1234, ulimit -n $(ulimit -n)${MODE:+, $MODE}"

ORIGIN="http://127.0.0.1:$ORIGIN_PORT"
ADMIN_AUTH="AUTH $(echo "$CRED" | tr ':' ' ')\r\n"
# conexiones SOCKS que hace este script, sobre las que ya contó el proxy
# (el `nc -z' de wait_port es una)
base=$(metric historic_connections)
conns=0

# ---------------------------------------------------------------- 1. curl ok
got=$(curl -sS -m 10 --socks5 "juan:1234@127.0.0.1:$PORT" "$ORIGIN/index.txt" 2>&1)
conns=$((conns + 1))
[ "$got" = "hola-mundo" ] && ok "curl --socks5 juan:1234@ al origin local" \
    || bad "curl con credenciales: '$got'"

# ---------------------------------------------------------------- 2. formato
l=$(last_log)
nf=$(printf '%s\n' "$l" | awk -F'\t' '{ print NF }')
if [ "$nf" = 8 ] \
   && printf '%s\n' "$(field "$l" 1)" | grep -Eq '^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$'; then
    ok "registro: 8 campos separados por tab, fecha ISO 8601 UTC ($(field "$l" 1))"
else
    bad "registro, formato: '$l' (campos: $nf)"
fi

# ---------------------------------------------------------------- 3. campos
if [ "$(field "$l" 2)" = juan ] && [ "$(field "$l" 3)" = A ] \
   && [ "$(field "$l" 4)" = 127.0.0.1 ] && [ "$(field "$l" 5)" -gt 0 ] 2>/dev/null \
   && [ "$(field "$l" 6)" = 127.0.0.1 ] && [ "$(field "$l" 7)" = "$ORIGIN_PORT" ] \
   && [ "$(field "$l" 8)" = 0 ]; then
    ok "registro: juan desde 127.0.0.1:$(field "$l" 5) a 127.0.0.1:$ORIGIN_PORT, REP 0"
else
    bad "registro, campos: '$l'"
fi

# ---------------------------------------------------------------- 4. fecha
ts=$(date -u -d "$(field "$l" 1)" +%s 2>/dev/null)
now=$(date -u +%s)
if [ -n "$ts" ] && [ $((now - ts)) -ge -1 ] && [ $((now - ts)) -le 5 ]; then
    ok "registro: la fecha es la de ahora ($((now - ts)) s)"
else
    bad "registro, fecha: '$(field "$l" 1)' vs ahora $(date -u +%Y-%m-%dT%H:%M:%SZ)"
fi

# ---------------------------------------------------------------- 5. FQDN
got=$(curl -sS -m 15 --socks5-hostname "juan:1234@127.0.0.1:$PORT" \
    "http://localhost:$ORIGIN_PORT/index.txt" 2>&1)
conns=$((conns + 1))
l=$(last_log)
if [ "$got" = "hola-mundo" ] && [ "$(field "$l" 6)" = localhost ] \
   && [ "$(field "$l" 7)" = "$ORIGIN_PORT" ] && [ "$(field "$l" 8)" = 0 ]; then
    ok "registro: el destino FQDN se registra tal como lo pidió (localhost)"
else
    bad "registro, FQDN: curl '$got', línea '$l'"
fi

# ---------------------------------------------------------------- 6. REP 5
got=$(socks "${HELLO}${AUTH_OK}"'\x05\x01\x00\x01\x7f\x00\x00\x01'"$(port_bytes "$CLOSED_PORT")")
conns=$((conns + 1))
l=$(last_log)
if [ "${got:0:12}" = "050201000505" ] && [ "$(field "$l" 6)" = 127.0.0.1 ] \
   && [ "$(field "$l" 7)" = "$CLOSED_PORT" ] && [ "$(field "$l" 8)" = 5 ]; then
    ok "registro: puerto cerrado -> REP 5 (127.0.0.1:$CLOSED_PORT)"
else
    bad "registro, REP 5: respuesta '$got', línea '$l'"
fi

# ---------------------------------------------------------------- 7. REP 7
got=$(socks "${HELLO}${AUTH_OK}"'\x05\x02\x00\x01\x7f\x00\x00\x01'"$(port_bytes "$ORIGIN_PORT")")
conns=$((conns + 1))
l=$(last_log)
if [ "${got:0:12}" = "050201000507" ] && [ "$(field "$l" 6)" = 127.0.0.1 ] \
   && [ "$(field "$l" 7)" = "$ORIGIN_PORT" ] && [ "$(field "$l" 8)" = 7 ]; then
    ok "registro: BIND -> REP 7"
else
    bad "registro, REP 7: respuesta '$got', línea '$l'"
fi

# ---------------------------------------------------------------- 8. REP 8
got=$(socks "${HELLO}${AUTH_OK}"'\x05\x01\x00\x05\x7f\x00\x00\x01'"$(port_bytes "$ORIGIN_PORT")")
conns=$((conns + 1))
l=$(last_log)
if [ "${got:0:12}" = "050201000508" ] && [ "$(field "$l" 6)" = - ] \
   && [ "$(field "$l" 7)" = 0 ] && [ "$(field "$l" 8)" = 8 ]; then
    ok "registro: ATYP desconocido -> destino '-', puerto 0, REP 8"
else
    bad "registro, REP 8: respuesta '$got', línea '$l'"
fi

# ---------------------------------------------------------------- 9. una por request
n=$(log_lines | wc -l | tr -d ' ')
[ "$n" = 5 ] && ok "registro: una línea por request respondido ($n de 5)" \
    || bad "registro: $n líneas, esperaba 5: $(log_lines | tr '\n' '|')"

# ---------------------------------------------------------------- 10. historic
got=$(metric historic_connections)
[ "$got" = $((base + conns)) ] && ok "STATS historic_connections = $got ($base al arrancar + $conns)" \
    || bad "STATS historic_connections: '$got', esperaba $((base + conns))"

# ---------------------------------------------------------------- 11. current 0
got=$(wait_metric current_connections 0)
[ "$got" = 0 ] && ok "STATS current_connections = 0 con todo cerrado" \
    || bad "STATS current_connections con todo cerrado: '$got'"

# ---------------------------------------------------------------- 12. current 5
timeout 20 python3 -I - "$PORT" <<'EOF' &
import socket, sys, time
cs = []
for _ in range(5):
    c = socket.create_connection(("127.0.0.1", int(sys.argv[1])))
    c.sendall(b"\x05\x01\x02")
    assert c.recv(2) == b"\x05\x02"
    cs.append(c)
time.sleep(4)             # quedan abiertas mientras el script consulta STATS
for c in cs:
    c.close()
EOF
holder=$!
conns=$((conns + 5))
got=$(wait_metric current_connections 5)
[ "$got" = 5 ] && ok "STATS current_connections = 5 con 5 clientes abiertos" \
    || bad "STATS current_connections con 5 abiertos: '$got'"

# ---------------------------------------------------------------- 13. max
got=$(metric max_concurrent_connections)
[ "${got:-0}" -ge 5 ] 2>/dev/null && ok "STATS max_concurrent_connections = $got (>= 5)" \
    || bad "STATS max_concurrent_connections: '$got'"

# ---------------------------------------------------------------- 14. vuelve a 0
wait "$holder" 2>/dev/null
got=$(wait_metric current_connections 0)
[ "$got" = 0 ] && ok "STATS current_connections vuelve a 0 cuando cierran" \
    || bad "STATS current_connections tras cerrar: '$got'"

# ---------------------------------------------------------------- 15. bytes o2c
o2c0=$(metric bytes_origin_to_client)
curl -s -m 20 --socks5 "juan:1234@127.0.0.1:$PORT" "$ORIGIN/big.bin" > "$tmp/big.out"
conns=$((conns + 1))
o2c1=$(metric bytes_origin_to_client)
if cmp -s "$tmp/big.out" "$tmp/www/big.bin" && [ $((o2c1 - o2c0)) -ge "$BIG" ]; then
    ok "descarga de $BIG bytes: bytes_origin_to_client creció $((o2c1 - o2c0))"
else
    bad "bytes_origin_to_client: antes $o2c0, después $o2c1, archivo $(wc -c < "$tmp/big.out") bytes"
fi

# ---------------------------------------------------------------- 16. suma
c2o=$(metric bytes_client_to_origin)
o2c=$(metric bytes_origin_to_client)
tot=$(metric bytes_transferred)
if [ "$c2o" -gt 0 ] 2>/dev/null && [ "$tot" = $((c2o + o2c)) ]; then
    ok "bytes_transferred = $tot = $c2o (c2o) + $o2c (o2c)"
else
    bad "bytes_transferred '$tot' vs c2o '$c2o' + o2c '$o2c'"
fi

# ---------------------------------------------------------------- 17. auth fail
got=$(socks "${HELLO}${AUTH_BAD}")
conns=$((conns + 1))
af=$(metric auth_failures)
n=$(log_lines | wc -l | tr -d ' ')
if [ "$got" = "05020101" ] && [ "$af" = 1 ] && [ "$n" = 6 ]; then
    ok "clave incorrecta: auth_failures = 1 y sin línea de registro"
else
    bad "clave incorrecta: respuesta '$got', auth_failures '$af', líneas $n (esperaba 6)"
fi

# ---------------------------------------------------------------- 18. failed
got=$(metric requests_failed)
[ "$got" = 3 ] && ok "STATS requests_failed = 3 (REP 5, 7 y 8)" \
    || bad "STATS requests_failed: '$got', esperaba 3"

# ---------------------------------------------------------------- 19. bin/client
got=$("$CLIENT" -L 127.0.0.1 -P "$ADMIN_PORT" -a "$CRED" stats 2>&1 | awk '$1 == "historic_connections" { print $2 }')
[ "$got" = $((base + conns)) ] && ok "bin/client stats: historic_connections $got" \
    || bad "bin/client stats: '$got', esperaba $((base + conns))"

# ---------------------------------------------------------------- 20. SIGTERM
proxy_alive || bad "el proxy murió durante las pruebas"
kill -TERM "$proxy_pid"
wait "$proxy_pid"; rc=$?
proxy_pid=
if [ $rc -eq 0 ]; then
    ok "SIGTERM: exit code 0${MODE:+ ($MODE sin errores)}"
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

[ $fail -eq 0 ] && echo "== etapa4: todo ok" || echo "== etapa4: HUBO FALLAS"
exit $fail
