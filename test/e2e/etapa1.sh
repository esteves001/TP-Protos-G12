#!/usr/bin/env bash
# etapa1.sh - pruebas de integración de la Etapa 1 (proxy TCP SOCKS5, IPv4,
#             sin autenticación) contra un origin HTTP local.
#
# Uso: test/e2e/etapa1.sh [bin/socks5d] [puerto] [valgrind]
#
#   valgrind  corre el proxy bajo `valgrind --leak-check=full
#             --error-exitcode=1` (achica el archivo grande, ver BIG_MB).
#
# Variables de entorno opcionales:
#   ORIGIN_PORT  puerto del origin local          (default: puerto + 17000)
#   ADMIN_PORT   puerto del protocolo de admin   (default: puerto + 7000)
#   BIG_MB       tamaño del archivo grande en MB  (default: 200; 40 con valgrind)
#   RSS_MAX_KB   crecimiento de RSS tolerado      (default: 16384)
#   NCONC        cantidad de curl simultáneos     (default: 20)
#
# Verifica:
#   1. curl --socks5 contra el origin local
#   2. descarga del archivo grande: contenido idéntico (sha256)
#   3. descarga del archivo grande: RSS del proxy acotado
#   4. cliente lento (--limit-rate): el proxy no acumula lo que manda el origin
#   5. puerto cerrado -> curl falla
#   6. puerto cerrado -> REP 05 con BND 0.0.0.0:0
#   7. después de un REP 05 el proxy sigue atendiendo
#   8. hello + request + HTTP mandados de a un byte (printf + sleep + nc),
#      con half-close del cliente
#   9. hello + request + HTTP en una sola escritura (pipelining)
#  10. CMD BIND -> REP 07
#  11. ATYP desconocido (05) -> REP 08
#  12. NCONC curl simultáneos
#  13. http://1.1.1.1 por el proxy, si hay salida a internet
#  14. clientes que se van (RST) mientras se conecta a una IP que no
#      responde: el proxy libera sus fds enseguida
#  15. clientes que reciben 05 FF y no cierran: el proxy los suelta en <= 10 s
#      (RFC 1928 §6)
#  16. SIGTERM -> el proxy termina con 0 (bajo valgrind: sin errores ni leaks)
set -u

BIN=${1:-bin/socks5d}
PORT=${2:-1080}
MODE=${3:-}
ORIGIN_PORT=${ORIGIN_PORT:-$((PORT + 17000))}
ADMIN_PORT=${ADMIN_PORT:-$((PORT + 7000))}
if [ "$MODE" = valgrind ]; then
    BIG_MB=${BIG_MB:-40}
else
    BIG_MB=${BIG_MB:-200}
fi
RSS_MAX_KB=${RSS_MAX_KB:-16384}
NCONC=${NCONC:-20}

fail=0
tmp=$(mktemp -d)
proxy_pid=
origin_pid=

cleanup() {
    # cualquier hijo que haya quedado (curl/nc en background, origin, proxy)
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

rss_kb() {
    awk '/^VmRSS:/ { print $2 }' "/proc/$proxy_pid/status" 2>/dev/null || echo 0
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

# ---------------------------------------------------------------- origin
mkdir -p "$tmp/www"
echo "hola-mundo" > "$tmp/www/index.txt"
head -c $((BIG_MB * 1024 * 1024)) /dev/urandom > "$tmp/www/big.bin"
big_sum=$(sha256sum < "$tmp/www/big.bin" | cut -d' ' -f1)

python3 -m http.server "$ORIGIN_PORT" --bind 127.0.0.1 -d "$tmp/www" \
    >/dev/null 2>&1 &
origin_pid=$!

# ---------------------------------------------------------------- proxy
if [ "$MODE" = valgrind ]; then
    valgrind --leak-check=full --show-leak-kinds=all --error-exitcode=1 \
        --log-file="$tmp/valgrind.log" \
        "$BIN" -l 127.0.0.1 -p "$PORT" -P "$ADMIN_PORT" >"$tmp/proxy.out" 2>"$tmp/proxy.err" &
else
    "$BIN" -l 127.0.0.1 -p "$PORT" -P "$ADMIN_PORT" >"$tmp/proxy.out" 2>"$tmp/proxy.err" &
fi
proxy_pid=$!

wait_port "$ORIGIN_PORT" || { bad "el origin no levantó en $ORIGIN_PORT"; exit 1; }
wait_port "$PORT"        || { bad "el proxy no levantó en $PORT"; exit 1; }
echo "proxy pid $proxy_pid en :$PORT, origin en :$ORIGIN_PORT," \
     "archivo grande ${BIG_MB} MB, ulimit -n $(ulimit -n)${MODE:+, $MODE}"

SOCKS="--socks5 127.0.0.1:$PORT"
ORIGIN="http://127.0.0.1:$ORIGIN_PORT"

# ---------------------------------------------------------------- 1. básico
got=$(curl -sS -m 10 $SOCKS "$ORIGIN/index.txt" 2>&1)
if [ "$got" = "hola-mundo" ]; then
    ok "curl --socks5 al origin local"
else
    bad "curl --socks5 al origin local: '$got'"
fi

# ---------------------------------------------------------------- 2. grande: íntegra
curl -sS -m 300 $SOCKS -o "$tmp/big.out" "$ORIGIN/big.bin" 2>"$tmp/curl-big.err"; rc=$?
got_sum=$(sha256sum < "$tmp/big.out" 2>/dev/null | cut -d' ' -f1)
rm -f "$tmp/big.out"
if [ $rc -eq 0 ] && [ "$got_sum" = "$big_sum" ]; then
    ok "descarga de ${BIG_MB} MB íntegra (sha256)"
else
    bad "descarga de ${BIG_MB} MB: curl rc=$rc, sha256 distinto o vacío: $(cat "$tmp/curl-big.err")"
fi

# ---------------------------------------------------------------- 3. grande: RSS
rss0=$(rss_kb)
curl -sS -m 300 $SOCKS -o /dev/null "$ORIGIN/big.bin" 2>/dev/null &
cpid=$!
rss_max=$rss0
while kill -0 $cpid 2>/dev/null; do
    r=$(rss_kb); [ "$r" -gt "$rss_max" ] && rss_max=$r
    sleep 0.05
done
wait $cpid
if [ $((rss_max - rss0)) -le "$RSS_MAX_KB" ]; then
    ok "RSS del proxy durante la descarga: ${rss0} -> máx ${rss_max} kB"
else
    bad "RSS del proxy creció de ${rss0} a ${rss_max} kB (tolerancia ${RSS_MAX_KB})"
fi

# ---------------------------------------------------------------- 4. lento
# el origin escribe todo lo rápido que puede; el cliente lee a 2 MB/s.
# Sin backpressure el proxy acumularía la diferencia en memoria.
rss0=$(rss_kb)
curl -sS -m 3 --limit-rate 2M $SOCKS -o /dev/null "$ORIGIN/big.bin" 2>/dev/null &
cpid=$!
rss_max=$rss0
while kill -0 $cpid 2>/dev/null; do
    r=$(rss_kb); [ "$r" -gt "$rss_max" ] && rss_max=$r
    sleep 0.05
done
wait $cpid
if [ $((rss_max - rss0)) -le "$RSS_MAX_KB" ]; then
    ok "cliente lento: RSS ${rss0} -> máx ${rss_max} kB (backpressure)"
else
    bad "cliente lento: RSS creció de ${rss0} a ${rss_max} kB"
fi

# ---------------------------------------------------------------- 5. cerrado: curl
# un puerto cerrado: se bindea uno efímero y se lo suelta
closed=$(python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1]); s.close()')
out=$(curl -sS -m 10 $SOCKS "http://127.0.0.1:$closed/" 2>&1); rc=$?
if [ $rc -ne 0 ]; then
    ok "puerto cerrado: curl falla (rc=$rc: $out)"
else
    bad "puerto cerrado: curl no falló"
fi

# ---------------------------------------------------------------- 6. cerrado: REP 05
got=$(printf "\x05\x01\x00\x05\x01\x00\x01\x7f\x00\x00\x01$(port_bytes "$closed")" \
      | nc -w 5 127.0.0.1 "$PORT" | hex)
if [ "$got" = "05000505000100000000""0000" ]; then
    ok "puerto cerrado: REP 05 con BND 0.0.0.0:0 ($got)"
else
    bad "puerto cerrado: esperaba 0500 0505000100000000 0000, llegó '$got'"
fi

# ---------------------------------------------------------------- 7. sigue vivo
if proxy_alive && [ "$(curl -sS -m 10 $SOCKS "$ORIGIN/index.txt")" = "hola-mundo" ]; then
    ok "el proxy sigue atendiendo después del REP 05"
else
    bad "el proxy no responde después del REP 05"
fi

# ---------------------------------------------------------------- 8. de a uno
slow_bytes="\x05\x01\x00\x05\x01\x00\x01\x7f\x00\x00\x01$(port_bytes "$ORIGIN_PORT")GET /index.txt HTTP/1.0\r\n\r\n"
send_slow() {
    # un printf por byte, con pausa: cada recv del proxy trae uno solo.
    # Se itera sobre el hex porque $(...) descartaría los bytes 0x00.
    local h
    for h in $(printf "$slow_bytes" | od -An -v -tx1); do
        printf "\\x$h"
        sleep 0.02
    done
}
send_slow | nc -N -w 10 127.0.0.1 "$PORT" > "$tmp/slow.out"
head=$(head -c 12 "$tmp/slow.out" | hex)
if [ "${head:0:16}" = "050005000001""7f00" ] && grep -q "hola-mundo" "$tmp/slow.out"; then
    ok "hello + request + GET de a un byte, con half-close ($head)"
else
    bad "de a un byte: cabecera '$head', cuerpo: $(tail -c 40 "$tmp/slow.out" | tr -d '\r')"
fi

# ---------------------------------------------------------------- 9. junto
printf "$slow_bytes" | nc -N -w 10 127.0.0.1 "$PORT" > "$tmp/fast.out"
head=$(head -c 12 "$tmp/fast.out" | hex)
if [ "${head:0:16}" = "050005000001""7f00" ] && grep -q "hola-mundo" "$tmp/fast.out"; then
    ok "hello + request + GET en una sola escritura"
else
    bad "en una sola escritura: cabecera '$head'"
fi

# ---------------------------------------------------------------- 10. BIND
got=$(printf "\x05\x01\x00\x05\x02\x00\x01\x7f\x00\x00\x01$(port_bytes "$ORIGIN_PORT")" \
      | nc -w 5 127.0.0.1 "$PORT" | hex)
[ "$got" = "05000507000100000000""0000" ] && ok "CMD BIND -> REP 07" \
    || bad "CMD BIND: llegó '$got'"

# ---------------------------------------------------------------- 11. ATYP desconocido
# FQDN e IPv6 se prueban en etapa2.sh
got=$(printf "\x05\x01\x00\x05\x01\x00\x05\x7f\x00\x00\x01$(port_bytes "$ORIGIN_PORT")" \
      | nc -w 5 127.0.0.1 "$PORT" | hex)
[ "$got" = "05000508000100000000""0000" ] && ok "ATYP desconocido (05) -> REP 08" \
    || bad "ATYP desconocido: llegó '$got'"

# ---------------------------------------------------------------- 12. concurrentes
pids=()
for i in $(seq 1 "$NCONC"); do
    curl -sS -m 30 $SOCKS -o "$tmp/c$i.out" "$ORIGIN/index.txt" 2>/dev/null &
    pids+=($!)
done
nok=0
for i in $(seq 1 "$NCONC"); do
    wait "${pids[$((i - 1))]}" && [ "$(cat "$tmp/c$i.out")" = "hola-mundo" ] \
        && nok=$((nok + 1))
done
[ $nok -eq "$NCONC" ] && ok "$NCONC curl simultáneos" \
    || bad "curl simultáneos: $nok de $NCONC bien"

# ---------------------------------------------------------------- 13. internet
if curl -sS -m 3 -o /dev/null http://1.1.1.1 2>/dev/null; then
    code=$(curl -sS -m 10 -o /dev/null -w '%{http_code}' $SOCKS http://1.1.1.1)
    if [ "$code" != "000" ]; then
        ok "curl --socks5 http://1.1.1.1 -> HTTP $code"
    else
        bad "curl --socks5 http://1.1.1.1 falló"
    fi
else
    echo "skip curl --socks5 http://1.1.1.1 (sin salida a internet)"
fi

# ---------------------------------------------------------------- 14. cliente se va
# 10 clientes piden una IP que no responde y se van con RST. Sin leer al
# cliente durante CONNECTING, el proxy retenía los fds hasta que el kernel
# abandonaba el connect (~2 min).
fds=$(timeout 30 python3 -I - "$PORT" "$proxy_pid" <<'EOF'
import os, socket, struct, sys, time
port, pid = int(sys.argv[1]), int(sys.argv[2])
nfds = lambda: len(os.listdir(f"/proc/{pid}/fd"))
base, cs = nfds(), []
for _ in range(10):
    c = socket.create_connection(("127.0.0.1", port))
    c.sendall(b"\x05\x01\x00"); c.recv(2)
    c.sendall(b"\x05\x01\x00\x01" + socket.inet_aton("10.255.255.1")
              + struct.pack("!H", 80))
    cs.append(c)
time.sleep(0.5)
for c in cs:
    c.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
    c.close()
for _ in range(40):
    if nfds() <= base:
        break
    time.sleep(0.1)
print(base, nfds())
EOF
)
set -- $fds
if [ "${1:-x}" = "${2:-y}" ]; then
    ok "clientes que se van durante el connect: fds liberados ($1 -> $2)"
else
    bad "clientes que se van durante el connect: fds antes/después = '$fds'"
fi

# ---------------------------------------------------------------- 15. plazo de CLOSING
# 10 clientes reciben 05 FF y se quedan quietos sin cerrar. RFC 1928 §6 pide
# cerrar a lo sumo 10 s después de un reply de error: el proxy tiene que
# soltarlos por plazo (linger_timeout de la config, 5 s, revisado cada 1 s).
out=$(timeout 30 python3 -I - "$PORT" "$proxy_pid" <<'EOF'
import os, socket, sys, time
port, pid = int(sys.argv[1]), int(sys.argv[2])
nfds = lambda: len(os.listdir(f"/proc/{pid}/fd"))
base, cs = nfds(), []
for _ in range(10):
    c = socket.create_connection(("127.0.0.1", port))
    c.sendall(b"\x05\x01\x02")
    assert c.recv(2) == b"\x05\xff" and c.recv(10) == b""   # reply + FIN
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
    ok "05 FF a clientes que no cierran: el proxy los suelta a los ${3}s (<= 10 s)"
else
    bad "plazo de CLOSING: '$out' (esperaba retenidos 0 <=10)"
fi

# ---------------------------------------------------------------- 16. SIGTERM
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

[ $fail -eq 0 ] && echo "== etapa1: todo ok" || echo "== etapa1: HUBO FALLAS"
exit $fail
