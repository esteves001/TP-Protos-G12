#!/usr/bin/env bash
# etapa2.sh - pruebas de integración de la Etapa 2 (destinos IPv6 y FQDN)
#             contra un origin HTTP local.
#
# Uso: test/e2e/etapa2.sh [bin/socks5d] [puerto] [valgrind]
#
#   valgrind  corre el proxy bajo `valgrind --leak-check=full
#             --error-exitcode=1`.
#
# Variables de entorno opcionales:
#   ORIGIN_PORT  puerto del origin local          (default: puerto + 17000)
#   ORIGIN4_PORT puerto del origin solo IPv4      (default: ORIGIN_PORT + 1)
#   CLIENT       cliente de admin                 (default: bin/client junto a BIN)
#
# Para los casos de timeout se usan destinos que no contestan el SYN: un
# socket en listen(0) cuya cola se llena y nunca se acepta (Linux descarta
# los SYN siguientes). connect_timeout se baja a 2 s por el admin.
#   ADMIN_PORT   puerto del protocolo de admin   (default: puerto + 7000)
#
# Necesita loopback IPv6 (::1). El origin escucha en ::1 y en 127.0.0.1 en el
# mismo puerto, así `localhost' llega sin importar el orden en que resuelva.
#
# Verifica:
#   1. curl --socks5 a http://[::1]:puerto (ATYP 04)
#   2. request ATYP 04 a mano: REP 00 con BND ::1 (ATYP 04) y el GET pasa
#   3. ATYP 04 a un puerto cerrado -> REP 05 con BND 0.0.0.0:0
#   4. curl --socks5-hostname a http://localhost:puerto (ATYP 03)
#   5. request ATYP 03 a mano (localhost): REP 00 y el GET pasa
#   6. FQDN que no existe (.invalid, RFC 6761) -> REP 04 con BND 0.0.0.0:0
#   7. FQDN + GET de a un byte: el thread de resolución y el parser
#      toleran el request fragmentado
#   8. FQDN con varias direcciones y una caída: `localhost' a un origin que
#      escucha solo en 127.0.0.1. Si `localhost' resuelve primero a ::1 (lo
#      dice la salida) el proxy tiene que fallar ahí y conectar por IPv4; si
#      resuelve solo a 127.0.0.1 el caso pasa sin ejercitar la iteración.
#   9. FQDN cuyas direcciones fallan todas -> REP 05 con BND 0.0.0.0:0
#  10. SET connect_timeout 2 por el admin
#  11. IPv4 a un destino que no contesta -> REP 06 en ~connect_timeout
#  12. mientras ese connect espera, el proxy atiende otro pedido al instante
#  13. FQDN cuya primera dirección no contesta: vence su plazo y conecta por
#      la siguiente. `localhost' a un puerto que en ::1 no contesta y en
#      127.0.0.1 tiene el origin; como en el caso 8, solo ejercita la
#      iteración si `localhost' resuelve primero a ::1.
#  14. otro proxy con -l ::1: curl --socks5 [::1]:puerto+1 llega al origin
#  15. ese proxy termina con 0 (bajo valgrind: sin errores ni leaks)
#  16. otro proxy sin -l (escucha en 0.0.0.0 y ::): llega por 127.0.0.1
#  17. el mismo, por [::1]
#  18. ese proxy termina con 0 (bajo valgrind: sin errores ni leaks)
#  19. 300 requests ATYP 03 (localhost) a la vez: todos REP 00. Regresión:
#      el selector despachaba handle_block con su mutex de avisos tomado y
#      el thread de resolución avisaba con el mutex de resolv.c tomado, que
#      el handler (resolv_take) también toma: dos locks en orden cruzado, el
#      proxy entero quedaba trabado (ni SIGTERM lo sacaba)
#  20. después de eso sigue atendiendo (curl con IP literal)
#  21. SIGTERM -> el proxy termina con 0 (bajo valgrind: sin errores ni leaks)
set -u

BIN=${1:-bin/socks5d}
PORT=${2:-1080}
MODE=${3:-}
ORIGIN_PORT=${ORIGIN_PORT:-$((PORT + 17000))}
ORIGIN4_PORT=${ORIGIN4_PORT:-$((ORIGIN_PORT + 1))}
BLACKHOLE_PORT=$((ORIGIN_PORT + 2))   # no contesta en 127.0.0.1
HALF_PORT=$((ORIGIN_PORT + 3))        # no contesta en ::1, origin en 127.0.0.1
CLIENT=${CLIENT:-$(dirname "$BIN")/client}
ADMIN_PORT=${ADMIN_PORT:-$((PORT + 7000))}

fail=0
tmp=$(mktemp -d)
proxy_pid=
origin_pid=
origin4_pid=
only4_pid=
blackhole_pid=
half_pid=
extra_pid=

cleanup() {
    for p in $(jobs -p) $origin_pid $origin4_pid $only4_pid $blackhole_pid $half_pid $extra_pid $proxy_pid; do
        kill "$p" 2>/dev/null
    done
    wait 2>/dev/null
    rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 130' INT TERM

ok()   { echo "ok   $*"; }
bad()  { echo "FAIL $*"; fail=1; }

# wait_port host puerto
wait_port() {
    for _ in $(seq 1 80); do
        nc -z "$1" "$2" 2>/dev/null && return 0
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

# milisegundos de un reloj monotónico
now_ms() {
    python3 -c 'import time; print(int(time.monotonic() * 1000))'
}

# blackhole puerto dir...: escucha en cada dirección con listen(0) y llena la
# cola con conexiones que nunca se aceptan; los SYN siguientes se descartan
blackhole() {
    python3 - "$@" <<'PY' &
import socket, sys, time
port, keep = int(sys.argv[1]), []
for a in sys.argv[2:]:
    fam = socket.AF_INET6 if ":" in a else socket.AF_INET
    l = socket.socket(fam)
    l.bind((a, port))
    l.listen(0)
    keep.append(l)
    for _ in range(4):
        c = socket.socket(fam)
        c.setblocking(False)
        c.connect_ex((a, port))
        keep.append(c)
time.sleep(3600)
PY
}

# start_extra puerto puerto_admin [args...]: otro proxy, bajo valgrind si
# MODE=valgrind. Deja el pid en extra_pid.
start_extra() {
    local p=$1 a=$2
    shift 2
    if [ "$MODE" = valgrind ]; then
        valgrind --leak-check=full --show-leak-kinds=all --error-exitcode=1 \
            --log-file="$tmp/valgrind-$p.log" \
            "$BIN" -p "$p" -P "$a" "$@" >"$tmp/proxy-$p.out" 2>"$tmp/proxy-$p.err" &
    else
        "$BIN" -p "$p" -P "$a" "$@" >"$tmp/proxy-$p.out" 2>"$tmp/proxy-$p.err" &
    fi
    extra_pid=$!
}

# stop_extra nombre: SIGTERM al proxy extra y chequea que termine con 0
stop_extra() {
    local rc
    kill -TERM "$extra_pid"
    wait "$extra_pid"; rc=$?
    extra_pid=
    if [ $rc -eq 0 ]; then
        ok "$1 termina con 0${MODE:+ ($MODE sin errores)}"
    else
        bad "$1 terminó con $rc"
        cat "$tmp"/valgrind-*.log "$tmp"/proxy-*.err 2>/dev/null | tail -30
    fi
}

# ::1 en DST.ADDR (16 bytes)
IPV6_LOOPBACK='\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x01'

# ---------------------------------------------------------------- origin
mkdir -p "$tmp/www"
echo "hola-mundo" > "$tmp/www/index.txt"

python3 -m http.server "$ORIGIN_PORT" --bind ::1 -d "$tmp/www" \
    >/dev/null 2>&1 &
origin_pid=$!
python3 -m http.server "$ORIGIN_PORT" --bind 127.0.0.1 -d "$tmp/www" \
    >/dev/null 2>&1 &
origin4_pid=$!
# solo IPv4: para el caso de varias direcciones con una caída
python3 -m http.server "$ORIGIN4_PORT" --bind 127.0.0.1 -d "$tmp/www" \
    >/dev/null 2>&1 &
only4_pid=$!
# para los timeouts: en ::1:HALF_PORT no contesta nadie, en 127.0.0.1 el origin
blackhole "$BLACKHOLE_PORT" 127.0.0.1
blackhole_pid=$!
blackhole "$HALF_PORT" ::1
half_pid=$!
python3 -m http.server "$HALF_PORT" --bind 127.0.0.1 -d "$tmp/www" \
    >/dev/null 2>&1 &

# ---------------------------------------------------------------- proxy
if [ "$MODE" = valgrind ]; then
    valgrind --leak-check=full --show-leak-kinds=all --error-exitcode=1 \
        --log-file="$tmp/valgrind.log" \
        "$BIN" -l 127.0.0.1 -p "$PORT" -P "$ADMIN_PORT" -a admin:secreto >"$tmp/proxy.out" 2>"$tmp/proxy.err" &
else
    "$BIN" -l 127.0.0.1 -p "$PORT" -P "$ADMIN_PORT" -a admin:secreto >"$tmp/proxy.out" 2>"$tmp/proxy.err" &
fi
proxy_pid=$!

wait_port ::1 "$ORIGIN_PORT"   || { bad "el origin no levantó en [::1]:$ORIGIN_PORT (¿hay IPv6?)"; exit 1; }
wait_port 127.0.0.1 "$ORIGIN_PORT" || { bad "el origin no levantó en 127.0.0.1:$ORIGIN_PORT"; exit 1; }
wait_port 127.0.0.1 "$ORIGIN4_PORT" || { bad "el origin no levantó en 127.0.0.1:$ORIGIN4_PORT"; exit 1; }
wait_port 127.0.0.1 "$HALF_PORT"    || { bad "el origin no levantó en 127.0.0.1:$HALF_PORT"; exit 1; }
wait_port 127.0.0.1 "$PORT"    || { bad "el proxy no levantó en $PORT"; exit 1; }
echo "proxy pid $proxy_pid en :$PORT, origin en [::1]:$ORIGIN_PORT${MODE:+, $MODE}"

SOCKS="--socks5 127.0.0.1:$PORT"

# ---------------------------------------------------------------- 1. curl IPv6
got=$(curl -sS -m 10 $SOCKS "http://[::1]:$ORIGIN_PORT/index.txt" 2>&1)
if [ "$got" = "hola-mundo" ]; then
    ok "curl --socks5 a http://[::1]:$ORIGIN_PORT"
else
    bad "curl --socks5 a [::1]: '$got'"
fi

# ---------------------------------------------------------------- 2. ATYP 04 a mano
printf "\x05\x01\x00\x05\x01\x00\x04${IPV6_LOOPBACK}$(port_bytes "$ORIGIN_PORT")GET /index.txt HTTP/1.0\r\n\r\n" \
    | nc -N -w 10 127.0.0.1 "$PORT" > "$tmp/v6.out"
head=$(head -c 24 "$tmp/v6.out" | hex)
# 05 00 | 05 00 00 04 ::1 BND.PORT (efímero, no se compara)
if [ "${head:0:44}" = "0500""05000004""00000000000000000000000000000001" ] \
   && grep -q "hola-mundo" "$tmp/v6.out"; then
    ok "ATYP 04: REP 00 con BND [::1] y el GET pasa ($head)"
else
    bad "ATYP 04: cabecera '$head', cuerpo: $(tail -c 40 "$tmp/v6.out" | tr -d '\0\r')"
fi

# ---------------------------------------------------------------- 3. cerrado
# un puerto cerrado en ::1: se bindea uno efímero y se lo suelta
closed=$(python3 -c 'import socket; s=socket.socket(socket.AF_INET6); s.bind(("::1",0)); print(s.getsockname()[1]); s.close()')
got=$(printf "\x05\x01\x00\x05\x01\x00\x04${IPV6_LOOPBACK}$(port_bytes "$closed")" \
      | nc -w 5 127.0.0.1 "$PORT" | hex)
if [ "$got" = "05000505000100000000""0000" ]; then
    ok "ATYP 04 a un puerto cerrado: REP 05 con BND 0.0.0.0:0"
else
    bad "ATYP 04 a un puerto cerrado: esperaba 0500 0505000100000000 0000, llegó '$got'"
fi

# ---------------------------------------------------------------- 4. curl FQDN
got=$(curl -sS -m 10 --socks5-hostname "127.0.0.1:$PORT" "http://localhost:$ORIGIN_PORT/index.txt" 2>&1)
if [ "$got" = "hola-mundo" ]; then
    ok "curl --socks5-hostname a http://localhost:$ORIGIN_PORT"
else
    bad "curl --socks5-hostname a localhost: '$got'"
fi

# ---------------------------------------------------------------- 5. ATYP 03 a mano
fqdn_bytes="\x05\x01\x00\x05\x01\x00\x03\x09localhost$(port_bytes "$ORIGIN_PORT")GET /index.txt HTTP/1.0\r\n\r\n"
printf "$fqdn_bytes" | nc -N -w 10 127.0.0.1 "$PORT" > "$tmp/fqdn.out"
head=$(head -c 6 "$tmp/fqdn.out" | hex)
# 05 00 | 05 00 00 ATYP (01 o 04 según a qué dirección conectó)
if [ "${head:0:10}" = "0500""050000" ] && grep -q "hola-mundo" "$tmp/fqdn.out"; then
    ok "ATYP 03 (localhost): REP 00 y el GET pasa ($head)"
else
    bad "ATYP 03: cabecera '$head', cuerpo: $(tail -c 40 "$tmp/fqdn.out" | tr -d '\0\r')"
fi

# ---------------------------------------------------------------- 6. no resuelve
name=no-existe.invalid
got=$(printf "\x05\x01\x00\x05\x01\x00\x03\x$(printf %02x ${#name})$name\x00\x50" \
      | nc -w 30 127.0.0.1 "$PORT" | hex)
if [ "$got" = "05000504000100000000""0000" ]; then
    ok "FQDN que no existe ($name): REP 04 con BND 0.0.0.0:0"
else
    bad "FQDN que no existe: esperaba 0500 0504000100000000 0000, llegó '$got'"
fi

# ---------------------------------------------------------------- 7. de a un byte
send_slow() {
    # un printf por byte, con pausa: cada recv del proxy trae uno solo.
    # Se itera sobre el hex porque $(...) descartaría los bytes 0x00.
    local h
    for h in $(printf "$fqdn_bytes" | od -An -v -tx1); do
        printf "\\x$h"
        sleep 0.02
    done
}
send_slow | nc -N -w 10 127.0.0.1 "$PORT" > "$tmp/slow.out"
head=$(head -c 6 "$tmp/slow.out" | hex)
if [ "${head:0:10}" = "0500""050000" ] && grep -q "hola-mundo" "$tmp/slow.out"; then
    ok "FQDN + GET de a un byte ($head)"
else
    bad "FQDN de a un byte: cabecera '$head'"
fi

# ---------------------------------------------------------------- 8. una caída
order=$(python3 -c 'import socket; print(" ".join(a[4][0] for a in socket.getaddrinfo("localhost", 80, type=socket.SOCK_STREAM)))')
if [ "${order%% *}" = "::1" ]; then
    why="localhost -> $order: falla ::1 y conecta por 127.0.0.1"
else
    why="localhost -> $order: no ejercita la iteración en esta máquina"
fi
got=$(curl -sS -m 10 --socks5-hostname "127.0.0.1:$PORT" "http://localhost:$ORIGIN4_PORT/index.txt" 2>&1)
if [ "$got" = "hola-mundo" ]; then
    ok "FQDN con una dirección caída ($why)"
else
    bad "FQDN con una dirección caída ($why): '$got'"
fi

# ---------------------------------------------------------------- 9. todas caídas
# un puerto cerrado en ::1 y en 127.0.0.1: se bindea uno efímero dual-stack y se lo suelta
closed=$(python3 -c 'import socket; s=socket.socket(socket.AF_INET6); s.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 0); s.bind(("::",0)); print(s.getsockname()[1]); s.close()')
got=$(printf "\x05\x01\x00\x05\x01\x00\x03\x09localhost$(port_bytes "$closed")" \
      | nc -w 5 127.0.0.1 "$PORT" | hex)
if [ "$got" = "05000505000100000000""0000" ]; then
    ok "FQDN con todas sus direcciones caídas: REP 05 con BND 0.0.0.0:0 ($order)"
else
    bad "FQDN con todas sus direcciones caídas: esperaba 0500 0505000100000000 0000, llegó '$got'"
fi

# ---------------------------------------------------------------- 10. connect_timeout
got=$("$CLIENT" -P "$ADMIN_PORT" -a admin:secreto set connect_timeout 2 2>&1); rc=$?
if [ $rc -eq 0 ]; then
    ok "SET connect_timeout 2 por el admin"
else
    bad "SET connect_timeout 2: rc=$rc '$got'"
fi

# ---------------------------------------------------------------- 11. REP 06
t0=$(now_ms)
printf "\x05\x01\x00\x05\x01\x00\x01\x7f\x00\x00\x01$(port_bytes "$BLACKHOLE_PORT")" \
    | nc -w 15 127.0.0.1 "$PORT" > "$tmp/timeout.out" &
timeout_pid=$!

# ---------------------------------------------------------------- 12. no bloquea
sleep 0.3                           # que el connect de arriba ya esté en curso
t1=$(now_ms)
got=$(curl -sS -m 10 $SOCKS "http://127.0.0.1:$ORIGIN_PORT/index.txt" 2>&1)
dt=$(( $(now_ms) - t1 ))
if [ "$got" = "hola-mundo" ] && [ "$dt" -lt 1000 ]; then
    ok "con un connect esperando su plazo, otro pedido se atiende en ${dt} ms"
else
    bad "otro pedido mientras un connect espera: '$got' en ${dt} ms"
fi

wait "$timeout_pid"
dt=$(( $(now_ms) - t0 ))
got=$(hex < "$tmp/timeout.out")
if [ "$got" = "05000506000100000000""0000" ] && [ "$dt" -ge 1000 ] && [ "$dt" -le 4500 ]; then
    ok "destino que no contesta: REP 06 a los ${dt} ms (connect_timeout 2 s)"
else
    bad "destino que no contesta: esperaba 0500 0506000100000000 0000 en 1-4,5 s, llegó '$got' a los ${dt} ms"
fi

# ---------------------------------------------------------------- 13. plazo + siguiente
if [ "${order%% *}" = "::1" ]; then
    why="localhost -> $order: vence ::1 y conecta por 127.0.0.1"
else
    why="localhost -> $order: no ejercita la iteración en esta máquina"
fi
t0=$(now_ms)
got=$(curl -sS -m 15 --socks5-hostname "127.0.0.1:$PORT" "http://localhost:$HALF_PORT/index.txt" 2>&1)
dt=$(( $(now_ms) - t0 ))
if [ "$got" = "hola-mundo" ]; then
    ok "FQDN cuya primera dirección no contesta, en ${dt} ms ($why)"
else
    bad "FQDN cuya primera dirección no contesta ($why): '$got' en ${dt} ms"
fi

# ---------------------------------------------------------------- 14-15. -l ::1
P1=$((PORT + 1))
start_extra "$P1" $((ADMIN_PORT + 1)) -l ::1
if wait_port ::1 "$P1"; then
    got=$(curl -sS -m 10 --socks5 "[::1]:$P1" "http://127.0.0.1:$ORIGIN_PORT/index.txt" 2>&1)
    [ "$got" = "hola-mundo" ] && ok "proxy con -l ::1: curl --socks5 [::1]:$P1" \
        || bad "proxy con -l ::1: '$got'"
else
    bad "el proxy con -l ::1 no levantó en [::1]:$P1"
fi
stop_extra "el proxy con -l ::1"

# ---------------------------------------------------------------- 16-18. sin -l
P2=$((PORT + 2))
start_extra "$P2" $((ADMIN_PORT + 2))
if wait_port 127.0.0.1 "$P2" && wait_port ::1 "$P2"; then
    got=$(curl -sS -m 10 --socks5 "127.0.0.1:$P2" "http://127.0.0.1:$ORIGIN_PORT/index.txt" 2>&1)
    [ "$got" = "hola-mundo" ] && ok "proxy sin -l: llega por 127.0.0.1:$P2" \
        || bad "proxy sin -l por IPv4: '$got'"
    got=$(curl -sS -m 10 --socks5 "[::1]:$P2" "http://127.0.0.1:$ORIGIN_PORT/index.txt" 2>&1)
    [ "$got" = "hola-mundo" ] && ok "proxy sin -l: llega por [::1]:$P2" \
        || bad "proxy sin -l por IPv6: '$got'"
else
    bad "el proxy sin -l no levantó en 127.0.0.1:$P2 y [::1]:$P2"
fi
stop_extra "el proxy sin -l"

# ---------------------------------------------------------------- 19. FQDN a la vez
n=300
got=$(python3 - "$PORT" "$ORIGIN_PORT" "$n" <<'PY'
import socket, struct, sys, threading
proxy, origin, n = int(sys.argv[1]), int(sys.argv[2]), int(sys.argv[3])
res = [None] * n
def one(i):
    try:
        s = socket.create_connection(("127.0.0.1", proxy), timeout=60)
        s.sendall(b"\x05\x01\x00")
        if s.recv(2) != b"\x05\x00":
            res[i] = "hello"
            return
        s.sendall(b"\x05\x01\x00\x03\x09localhost" + struct.pack("!H", origin))
        r = s.recv(4)
        res[i] = "ok" if len(r) == 4 and r[1] == 0 else "rep=" + r.hex()
        s.close()
    except Exception as e:
        res[i] = type(e).__name__
ts = [threading.Thread(target=one, args=(i,)) for i in range(n)]
for t in ts:
    t.start()
for t in ts:
    t.join()
bad = [r for r in res if r != "ok"]
print(n - len(bad), *sorted(set(bad)))
PY
)
if [ "${got%% *}" = "$n" ]; then
    ok "$n requests FQDN a la vez: todos REP 00"
else
    bad "$n requests FQDN a la vez: solo ${got%% *} REP 00 (${got#* })"
fi

# ---------------------------------------------------------------- 20. sigue atendiendo
got=$(curl -sS -m 10 $SOCKS "http://127.0.0.1:$ORIGIN_PORT/index.txt" 2>&1)
if [ "$got" = "hola-mundo" ]; then
    ok "después de los $n FQDN a la vez sigue atendiendo"
else
    bad "después de los $n FQDN a la vez: '$got'"
fi

# ---------------------------------------------------------------- 21. SIGTERM
proxy_alive || bad "el proxy murió durante las pruebas"
kill -TERM "$proxy_pid"
# un proxy trabado en un mutex no atiende la señal: no esperarlo para siempre
for _ in $(seq 1 600); do
    kill -0 "$proxy_pid" 2>/dev/null || break
    sleep 0.1
done
if kill -0 "$proxy_pid" 2>/dev/null; then
    echo "     el proxy no terminó en 60 s tras SIGTERM (trabado): kill -9"
    kill -9 "$proxy_pid"
fi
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

[ $fail -eq 0 ] && echo "== etapa2: todo ok" || echo "== etapa2: HUBO FALLAS"
exit $fail
