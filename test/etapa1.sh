#!/usr/bin/env bash
# etapa1.sh - pruebas de integración de la Etapa 1 (proxy TCP SOCKS5, IPv4,
#             sin autenticación) contra un origin HTTP local.
#
# Uso: test/etapa1.sh [bin/socks5d] [puerto] [valgrind]
#
#   valgrind  corre el proxy bajo `valgrind --leak-check=full
#             --error-exitcode=1` (achica el archivo grande, ver BIG_MB).
#
# Variables de entorno opcionales:
#   ORIGIN_PORT  puerto del origin local          (default: puerto + 17000)
#   BIG_MB       tamaño del archivo grande en MB  (default: 200; 40 con valgrind)
#   RSS_MAX_KB   crecimiento de RSS tolerado      (default: 16384)
#   NCONC        cantidad de curl simultáneos     (default: 20)
#
# Verifica:
#   1. curl --socks5 contra el origin local
#   2. descarga del archivo grande: contenido idéntico y RSS del proxy acotado
#   3. cliente lento (--limit-rate): el proxy no acumula lo que manda el origin
#   4. puerto cerrado -> REP 05, curl falla, cierre con FIN (no RST) aunque
#      el cliente haya mandado datos (hasta 256 KB), y el proxy sigue vivo
#   5. hello + request + HTTP mandados de a un byte (printf + sleep + nc),
#      con half-close del cliente
#   6. hello + request + HTTP en una sola escritura (pipelining)
#   7. CMD BIND -> REP 07, ATYP FQDN -> REP 08 (hasta la etapa 2)
#   8. NCONC curl simultáneos
#   9. http://1.1.1.1 por el proxy, si hay salida a internet
#  10. el origin cierra con RST mientras el cliente sigue mandando: el
#      cliente recibe la respuesta entera y un cierre limpio; si después no
#      cierra, el proxy lo suelta por plazo
#  11. clientes que se van (RST) mientras se conecta a una IP que no
#      responde: el proxy libera sus fds enseguida
#  12. clientes que reciben 05 FF y no cierran: el proxy los suelta en <= 10 s
#      (RFC 1928 §6)
#  13. SIGTERM -> el proxy termina con 0 (bajo valgrind: sin errores ni leaks)
set -u

BIN=${1:-bin/socks5d}
PORT=${2:-1080}
MODE=${3:-}
ORIGIN_PORT=${ORIGIN_PORT:-$((PORT + 17000))}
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
        "$BIN" -l 127.0.0.1 -p "$PORT" >"$tmp/proxy.out" 2>"$tmp/proxy.err" &
else
    "$BIN" -l 127.0.0.1 -p "$PORT" >"$tmp/proxy.out" 2>"$tmp/proxy.err" &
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

# ---------------------------------------------------------------- 2. grande
rss0=$(rss_kb)
curl -sS -m 300 $SOCKS -o "$tmp/big.out" "$ORIGIN/big.bin" 2>"$tmp/curl-big.err" &
cpid=$!
rss_max=$rss0
while kill -0 $cpid 2>/dev/null; do
    r=$(rss_kb); [ "$r" -gt "$rss_max" ] && rss_max=$r
    sleep 0.05
done
wait $cpid; rc=$?
got_sum=$(sha256sum < "$tmp/big.out" 2>/dev/null | cut -d' ' -f1)
rm -f "$tmp/big.out"
if [ $rc -eq 0 ] && [ "$got_sum" = "$big_sum" ]; then
    ok "descarga de ${BIG_MB} MB íntegra (sha256)"
else
    bad "descarga de ${BIG_MB} MB: curl rc=$rc, sha256 distinto o vacío: $(cat "$tmp/curl-big.err")"
fi
if [ $((rss_max - rss0)) -le "$RSS_MAX_KB" ]; then
    ok "RSS del proxy durante la descarga: ${rss0} -> máx ${rss_max} kB"
else
    bad "RSS del proxy creció de ${rss0} a ${rss_max} kB (tolerancia ${RSS_MAX_KB})"
fi

# ---------------------------------------------------------------- 3. lento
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

# ---------------------------------------------------------------- 4. cerrado
# un puerto cerrado: se bindea uno efímero y se lo suelta
closed=$(python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1]); s.close()')
out=$(curl -sS -m 10 $SOCKS "http://127.0.0.1:$closed/" 2>&1); rc=$?
if [ $rc -ne 0 ]; then
    ok "puerto cerrado: curl falla (rc=$rc: $out)"
else
    bad "puerto cerrado: curl no falló"
fi
got=$(printf "\x05\x01\x00\x05\x01\x00\x01\x7f\x00\x00\x01$(port_bytes "$closed")" \
      | nc -w 5 127.0.0.1 "$PORT" | hex)
if [ "$got" = "05000505000100000000""0000" ]; then
    ok "puerto cerrado: REP 05 con BND 0.0.0.0:0 ($got)"
else
    bad "puerto cerrado: esperaba 0500 0505000100000000 0000, llegó '$got'"
fi
# el cliente manda datos detrás del request (20 veces ~1 KB y 5 veces 256 KB,
# más que lo que entra en los buffers); quedan sin leer cuando el proxy
# responde REP 05. El cierre tiene que ser FIN (recv -> b''), nunca RST: con
# RST algunos stacks descartan el REP antes de que el cliente lo lea. Linux
# no lo descarta, así que el RST se detecta con SO_ERROR.
rst_out=$(python3 -I - "$PORT" "$closed" <<'EOF'
import socket, struct, sys, time
port, closed = int(sys.argv[1]), int(sys.argv[2])
fin = rst = 0
for size in [900] * 20 + [256 * 1024] * 5:
    c = socket.create_connection(("127.0.0.1", port))
    c.sendall(b"\x05\x01\x00"); c.recv(2)
    c.sendall(b"\x05\x01\x00\x01\x7f\x00\x00\x01" + struct.pack("!H", closed))
    c.sendall(b"x" * size)
    time.sleep(0.05)
    try:
        rep = c.recv(10)
        ok = len(rep) >= 2 and rep[1] == 5 and c.recv(100) == b""
        # Linux entrega lo que ya estaba en cola aunque después llegue un
        # RST: se mira SO_ERROR para saber si el proxy cerró con RST.
        time.sleep(0.1)
        if c.getsockopt(socket.SOL_SOCKET, socket.SO_ERROR) != 0:
            rst += 1
        elif ok:
            fin += 1
    except ConnectionResetError:
        rst += 1
    c.close()
print(f"{fin} {rst}")
EOF
)
if [ "$rst_out" = "25 0" ]; then
    ok "REP 05 con datos pendientes del cliente (hasta 256 KB): cierra con FIN, sin RST (25/25)"
else
    bad "REP 05 con datos pendientes: FIN/RST = $rst_out (esperaba 25 0)"
fi
if proxy_alive && [ "$(curl -sS -m 10 $SOCKS "$ORIGIN/index.txt")" = "hola-mundo" ]; then
    ok "el proxy sigue atendiendo después del REP 05"
else
    bad "el proxy no responde después del REP 05"
fi

# ---------------------------------------------------------------- 5. de a uno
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

# ---------------------------------------------------------------- 6. junto
printf "$slow_bytes" | nc -N -w 10 127.0.0.1 "$PORT" > "$tmp/fast.out"
head=$(head -c 12 "$tmp/fast.out" | hex)
if [ "${head:0:16}" = "050005000001""7f00" ] && grep -q "hola-mundo" "$tmp/fast.out"; then
    ok "hello + request + GET en una sola escritura"
else
    bad "en una sola escritura: cabecera '$head'"
fi

# ---------------------------------------------------------------- 7. REP 07/08
got=$(printf "\x05\x01\x00\x05\x02\x00\x01\x7f\x00\x00\x01$(port_bytes "$ORIGIN_PORT")" \
      | nc -w 5 127.0.0.1 "$PORT" | hex)
[ "$got" = "05000507000100000000""0000" ] && ok "CMD BIND -> REP 07" \
    || bad "CMD BIND: llegó '$got'"
got=$(printf "\x05\x01\x00\x05\x01\x00\x03\x09localhost$(port_bytes "$ORIGIN_PORT")" \
      | nc -w 5 127.0.0.1 "$PORT" | hex)
[ "$got" = "05000508000100000000""0000" ] && ok "ATYP FQDN -> REP 08 (hasta etapa 2)" \
    || bad "ATYP FQDN: llegó '$got'"

# ---------------------------------------------------------------- 8. concurrentes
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

# ---------------------------------------------------------------- 9. internet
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

# ---------------------------------------------------------------- 10. origin RST
# El origin manda la respuesta, espera que salga toda de su cola y cierra
# con datos del cliente sin leer (-> RST al proxy) mientras el cliente sigue
# mandando. El cliente lee tarde, así que parte de la respuesta todavía está
# en el proxy cuando falla el send al origin: no se tiene que perder.
# Después el cliente no cierra: el proxy lo tiene que soltar por plazo
# (SOCKS5_LINGER_SECONDS = 5, revisado cada 1 s).
got=$(timeout 60 python3 -I - "$PORT" "$proxy_pid" <<'EOF'
import os, socket, struct, sys, threading, time, fcntl, termios
port, pid, RESP = int(sys.argv[1]), int(sys.argv[2]), 8 * 1024 * 1024
nfds = lambda: len(os.listdir(f"/proc/{pid}/fd"))
base = nfds()
srv = socket.socket(); srv.bind(("127.0.0.1", 0)); srv.listen(1)
oport = srv.getsockname()[1]
def origin():
    c, _ = srv.accept()
    c.recv(1000)
    c.sendall(b"x" * RESP)
    while fcntl.ioctl(c, termios.TIOCOUTQ, b"\0\0\0\0") != b"\0\0\0\0":
        time.sleep(0.01)
    c.close()
threading.Thread(target=origin, daemon=True).start()
cl = socket.create_connection(("127.0.0.1", port))
cl.sendall(b"\x05\x01\x00"); cl.recv(2)
cl.sendall(b"\x05\x01\x00\x01\x7f\x00\x00\x01" + struct.pack("!H", oport))
rep = b""
while len(rep) < 10:
    rep += cl.recv(10 - len(rep))
pump_err = []
def pump():
    try:
        for _ in range(400):
            cl.sendall(b"y" * 65536); time.sleep(0.002)
    except OSError as e:
        pump_err.append(e.strerror)       # p. ej. el RST le llega a este hilo
pumper = threading.Thread(target=pump, daemon=True)
pumper.start()
time.sleep(1.0)
got, err = 0, ""
try:
    while True:
        d = cl.recv(1 << 16)
        if not d:
            break
        got += len(d)
except OSError as e:
    err = f" ({e.strerror})"
pumper.join(timeout=5)                    # ¿el proxy cerró con RST? (ver caso 4)
if not err and pump_err:
    err = f" (al mandar: {pump_err[0]})"
elif not err and cl.getsockopt(socket.SOL_SOCKET, socket.SO_ERROR) != 0:
    err = " (RST)"
t0 = time.time()                          # cl sigue abierto: el proxy espera su EOF
while nfds() > base and time.time() - t0 < 10:
    time.sleep(0.2)
freed = "liberado" if nfds() <= base else "retenido"
print(f"{got}/{RESP}{err} {freed} {time.time() - t0:.0f}")
EOF
)
set -- $got
if [ "${1:-}" = "8388608/8388608" ] && [ "${2:-}" = liberado ]; then
    ok "origin cierra con RST: el cliente recibe los 8 MB enteros, y sin su EOF el proxy lo suelta a los ${3}s"
else
    bad "origin cierra con RST: '$got' (esperaba 8388608/8388608 liberado)"
fi

# ---------------------------------------------------------------- 11. cliente se va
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

# ---------------------------------------------------------------- 12. plazo de CLOSING
# 10 clientes reciben 05 FF y se quedan quietos sin cerrar. RFC 1928 §6 pide
# cerrar a lo sumo 10 s después de un reply de error: el proxy tiene que
# soltarlos por plazo (SOCKS5_LINGER_SECONDS = 5, revisado cada 1 s).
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

# ---------------------------------------------------------------- 13. SIGTERM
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
if [ -s "$tmp/proxy.err" ]; then
    echo "--- stderr del proxy:"
    cat "$tmp/proxy.err"
fi

[ $fail -eq 0 ] && echo "== etapa1: todo ok" || echo "== etapa1: HUBO FALLAS"
exit $fail
