#!/usr/bin/env bash
# etapa3.sh - pruebas de integración de la Etapa 3 (autenticación
#             usuario/contraseña, RFC 1929) contra un origin HTTP local.
#             El proxy arranca con -u juan:1234, así que exige el método 02.
#
# Uso: test/e2e/etapa3.sh [bin/socks5d] [puerto] [valgrind]
#
#   valgrind  corre el proxy bajo `valgrind --leak-check=full
#             --error-exitcode=1`.
#
# Variables de entorno opcionales:
#   ADMIN_PORT   puerto del protocolo de admin   (default: puerto + 7000)
#   ORIGIN_PORT  puerto del origin local          (default: puerto + 17000)
#   NCONC        cantidad de curl simultáneos     (default: 20)
#
# Verifica:
#   1. hello que ofrece solo 00 -> 05 FF (con usuarios se exige 02)
#   2. hello que ofrece 02 -> 05 02
#   3. hello que ofrece 00 y 02 -> 05 02
#   4. credenciales correctas -> 01 00
#   5. clave incorrecta -> 01 01
#   6. usuario correcto seguido de 0x00 y basura -> 01 01 (octetos, no strcmp)
#   7. clave correcta seguida de 0x00 y basura -> 01 01
#   8. clave incorrecta -> el proxy cierra con FIN después del 01 01
#   9. VER del subprotocolo = 05 -> el proxy cierra sin reply
#  10. hello + auth + request + HTTP mandados de a un byte
#  11. hello + auth + request + HTTP en una sola escritura (pipelining)
#  12. curl --socks5 user:pass@ contra el origin local
#  13. curl con clave incorrecta falla
#  14. curl sin usuario falla
#  15. NCONC curl simultáneos autenticados
#  16. ADDUSER por el admin -> el usuario nuevo entra sin reiniciar
#  17. DELUSER por el admin -> el usuario borrado deja de entrar
#  18. PASSWD por el admin -> entra con la clave nueva
#  19. PASSWD por el admin -> no entra con la clave vieja
#  20. clientes que reciben 01 01 y no cierran: el proxy los suelta en <= 10 s
#  21. SIGTERM -> el proxy termina con 0 (bajo valgrind: sin errores ni leaks)
set -u

BIN=${1:-bin/socks5d}
PORT=${2:-1080}
MODE=${3:-}
ADMIN_PORT=${ADMIN_PORT:-$((PORT + 7000))}
ORIGIN_PORT=${ORIGIN_PORT:-$((PORT + 17000))}
NCONC=${NCONC:-20}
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

# ---------------------------------------------------------------- origin
mkdir -p "$tmp/www"
echo "hola-mundo" > "$tmp/www/index.txt"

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
echo "proxy pid $proxy_pid en :$PORT, admin en :$ADMIN_PORT, origin en :$ORIGIN_PORT," \
     "usuario juan:1234, ulimit -n $(ulimit -n)${MODE:+, $MODE}"

ORIGIN="http://127.0.0.1:$ORIGIN_PORT"
ADMIN_AUTH="AUTH $(echo "$CRED" | tr ':' ' ')\r\n"

# ---------------------------------------------------------------- 1. solo 00
got=$(socks '\x05\x01\x00')
[ "$got" = "05ff" ] && ok "hello solo con 00 -> 05 FF ($got)" \
    || bad "hello solo con 00: esperaba 05ff, llegó '$got'"

# ---------------------------------------------------------------- 2. 02
got=$(socks "$HELLO")
[ "$got" = "0502" ] && ok "hello con 02 -> 05 02 ($got)" \
    || bad "hello con 02: esperaba 0502, llegó '$got'"

# ---------------------------------------------------------------- 3. 00 y 02
got=$(socks '\x05\x02\x00\x02')
[ "$got" = "0502" ] && ok "hello con 00 y 02 -> 05 02 ($got)" \
    || bad "hello con 00 y 02: esperaba 0502, llegó '$got'"

# ---------------------------------------------------------------- 4. auth ok
got=$(socks "${HELLO}${AUTH_OK}")
[ "$got" = "05020100" ] && ok "credenciales correctas -> 01 00 ($got)" \
    || bad "credenciales correctas: esperaba 05020100, llegó '$got'"

# ---------------------------------------------------------------- 5. auth mal
got=$(socks "${HELLO}${AUTH_BAD}")
[ "$got" = "05020101" ] && ok "clave incorrecta -> 01 01 ($got)" \
    || bad "clave incorrecta: esperaba 05020101, llegó '$got'"

# ---------------------------------------------------------------- 6-7. 0x00 adentro
# RFC 1929 §2: UNAME y PASSWD son octetos con largo. "juan\0xxx" (8) no es
# "juan" (4). Regresión: con strcmp autenticaba.
got=$(socks "${HELLO}"'\x01\x08juan\x00xxx\x041234')
[ "$got" = "05020101" ] && ok "usuario correcto + 0x00 + basura -> 01 01 ($got)" \
    || bad "usuario con 0x00 adentro: esperaba 05020101, llegó '$got'"
got=$(socks "${HELLO}"'\x01\x04juan\x081234\x00yyy')
[ "$got" = "05020101" ] && ok "clave correcta + 0x00 + basura -> 01 01 ($got)" \
    || bad "clave con 0x00 adentro: esperaba 05020101, llegó '$got'"

# ---------------------------------------------------------------- 8. cierra con FIN
out=$(timeout 15 python3 -I - "$PORT" <<'EOF'
import socket, sys
c = socket.create_connection(("127.0.0.1", int(sys.argv[1])))
c.sendall(b"\x05\x01\x02\x01\x04juan\x049999")
c.settimeout(5)
reply = b""
while len(reply) < 4:                 # 05 02 y 01 01 van en dos sends
    reply += c.recv(4 - len(reply))
try:
    tail = c.recv(10)            # b"" si el proxy mandó FIN
except Exception as e:
    tail = type(e).__name__
print(reply.hex(), "fin" if tail == b"" else f"sin-fin:{tail}")
EOF
)
[ "$out" = "05020101 fin" ] && ok "clave incorrecta: el proxy cierra con FIN tras el 01 01" \
    || bad "clave incorrecta, cierre: '$out'"

# ---------------------------------------------------------------- 9. VER 05
got=$(socks "${HELLO}"'\x05\x04juan\x041234')
[ "$got" = "0502" ] && ok "VER del auth = 05 -> cierre sin reply ($got)" \
    || bad "VER del auth = 05: esperaba solo 0502, llegó '$got'"

# ---------------------------------------------------------------- 10. de a uno
all_bytes="${HELLO}${AUTH_OK}\x05\x01\x00\x01\x7f\x00\x00\x01$(port_bytes "$ORIGIN_PORT")GET /index.txt HTTP/1.0\r\n\r\n"
send_slow() {
    # un printf por byte, con pausa: cada recv del proxy trae uno solo.
    # Se itera sobre el hex porque $(...) descartaría los bytes 0x00.
    local h
    for h in $(printf "$all_bytes" | od -An -v -tx1); do
        printf "\\x$h"
        sleep 0.02
    done
}
send_slow | nc -N -w 10 127.0.0.1 "$PORT" > "$tmp/slow.out"
head=$(head -c 14 "$tmp/slow.out" | hex)
if [ "${head:0:16}" = "05020100""05000001" ] && grep -q "hola-mundo" "$tmp/slow.out"; then
    ok "hello + auth + request + GET de a un byte ($head)"
else
    bad "de a un byte: cabecera '$head', cuerpo: $(tail -c 40 "$tmp/slow.out" | tr -d '\r')"
fi

# ---------------------------------------------------------------- 11. junto
printf "$all_bytes" | nc -N -w 10 127.0.0.1 "$PORT" > "$tmp/fast.out"
head=$(head -c 14 "$tmp/fast.out" | hex)
if [ "${head:0:16}" = "05020100""05000001" ] && grep -q "hola-mundo" "$tmp/fast.out"; then
    ok "hello + auth + request + GET en una sola escritura"
else
    bad "en una sola escritura: cabecera '$head'"
fi

# ---------------------------------------------------------------- 12. curl ok
got=$(curl -sS -m 10 --socks5 "juan:1234@127.0.0.1:$PORT" "$ORIGIN/index.txt" 2>&1)
[ "$got" = "hola-mundo" ] && ok "curl --socks5 juan:1234@ al origin local" \
    || bad "curl con credenciales: '$got'"

# ---------------------------------------------------------------- 13. curl mal
curl -s -m 10 --socks5 "juan:9999@127.0.0.1:$PORT" "$ORIGIN/index.txt" >/dev/null 2>&1
rc=$?
[ $rc -ne 0 ] && ok "curl con clave incorrecta falla (rc=$rc)" \
    || bad "curl con clave incorrecta: no falló"

# ---------------------------------------------------------------- 14. curl sin user
curl -s -m 10 --socks5 "127.0.0.1:$PORT" "$ORIGIN/index.txt" >/dev/null 2>&1
rc=$?
[ $rc -ne 0 ] && ok "curl sin usuario falla (rc=$rc)" \
    || bad "curl sin usuario: no falló"

# ---------------------------------------------------------------- 15. concurrencia
for i in $(seq 1 "$NCONC"); do
    curl -s -m 20 --socks5 "juan:1234@127.0.0.1:$PORT" "$ORIGIN/index.txt" \
        > "$tmp/conc.$i" &
done
wait $(jobs -p | grep -v -e "^$origin_pid$" -e "^$proxy_pid$") 2>/dev/null
nok=$(cat "$tmp"/conc.* | grep -c "^hola-mundo$")
[ "$nok" -eq "$NCONC" ] && ok "$NCONC curl simultáneos autenticados" \
    || bad "concurrencia: $nok de $NCONC respondieron bien"

# ---------------------------------------------------------------- 16. ADDUSER
got=$(printf '%s\n' "$(admin "${ADMIN_AUTH}ADDUSER ana abcd\r\nQUIT\r\n")" | sed -n 3p)
[ "$got" = "+OK" ] || bad "ADDUSER ana: '$got'"
got=$(curl -sS -m 10 --socks5 "ana:abcd@127.0.0.1:$PORT" "$ORIGIN/index.txt" 2>&1)
[ "$got" = "hola-mundo" ] && ok "ADDUSER por el admin: ana entra sin reiniciar" \
    || bad "ADDUSER por el admin, curl como ana: '$got'"

# ---------------------------------------------------------------- 17. DELUSER
got=$(printf '%s\n' "$(admin "${ADMIN_AUTH}DELUSER ana\r\nQUIT\r\n")" | sed -n 3p)
[ "$got" = "+OK" ] || bad "DELUSER ana: '$got'"
curl -s -m 10 --socks5 "ana:abcd@127.0.0.1:$PORT" "$ORIGIN/index.txt" >/dev/null 2>&1
rc=$?
[ $rc -ne 0 ] && ok "DELUSER por el admin: ana deja de entrar (rc=$rc)" \
    || bad "DELUSER por el admin: ana sigue entrando"

# ---------------------------------------------------------------- 18-19. PASSWD
got=$(printf '%s\n' "$(admin "${ADMIN_AUTH}PASSWD juan 5678\r\nQUIT\r\n")" | sed -n 3p)
[ "$got" = "+OK" ] || bad "PASSWD juan: '$got'"
got=$(curl -sS -m 10 --socks5 "juan:5678@127.0.0.1:$PORT" "$ORIGIN/index.txt" 2>&1)
[ "$got" = "hola-mundo" ] && ok "PASSWD por el admin: juan entra con la clave nueva" \
    || bad "PASSWD, clave nueva: '$got'"
curl -s -m 10 --socks5 "juan:1234@127.0.0.1:$PORT" "$ORIGIN/index.txt" >/dev/null 2>&1
rc=$?
[ $rc -ne 0 ] && ok "PASSWD por el admin: juan no entra con la clave vieja (rc=$rc)" \
    || bad "PASSWD, clave vieja: sigue entrando"

# ---------------------------------------------------------------- 20. plazo tras 01 01
# 10 clientes reciben 01 01 y se quedan quietos sin cerrar. El proxy tiene
# que soltarlos por plazo (linger_timeout, 5 s por defecto, revisado cada 1 s).
out=$(timeout 30 python3 -I - "$PORT" "$proxy_pid" <<'EOF'
import os, socket, sys, time
port, pid = int(sys.argv[1]), int(sys.argv[2])
nfds = lambda: len(os.listdir(f"/proc/{pid}/fd"))
base, cs = nfds(), []
for _ in range(10):
    c = socket.create_connection(("127.0.0.1", port))
    c.sendall(b"\x05\x01\x02\x01\x04juan\x049999")
    got = b""
    while len(got) < 4:                   # 05 02 y 01 01 van en dos sends
        got += c.recv(4 - len(got))
    assert got == b"\x05\x02\x01\x01" and c.recv(10) == b""   # reply + FIN
    cs.append(c)                          # quietos, sin cerrar
t0 = time.time()
held = nfds() > base
while nfds() > base and time.time() - t0 < 12:
    time.sleep(0.2)
print(f"{'retenidos' if held else 'no-retenidos'} {nfds() - base} {time.time() - t0:.0f}")
EOF
)
set -- $out
if [ "${1:-}" = retenidos ] && [ "${2:-}" = 0 ] && [ "${3:-99}" -le 10 ]; then
    ok "01 01 a clientes que no cierran: el proxy los suelta a los ${3}s (<= 10 s)"
else
    bad "plazo tras 01 01: '$out' (esperaba retenidos 0 <=10)"
fi

# ---------------------------------------------------------------- 21. SIGTERM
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

[ $fail -eq 0 ] && echo "== etapa3: todo ok" || echo "== etapa3: HUBO FALLAS"
exit $fail
