#!/usr/bin/env bash
# etapa6.sh - pruebas de integración de la Etapa 6 (escalabilidad,
#             timeouts y seguridad del admin). Ver docs/etapa6.md.
#
# Uso: test/e2e/etapa6.sh [bin/socks5d] [puerto] [valgrind]
#
#   valgrind  corre cada proxy bajo `valgrind --leak-check=full
#             --error-exitcode=1`.
#
# Variables de entorno opcionales:
#   ADMIN_PORT   puerto del protocolo de admin   (default: puerto + 7000)
#   ORIGIN_PORT  puerto del origin local          (default: puerto + 17000)
#
# Levanta un proxy por sección (cada una necesita otro límite de fds u otra
# configuración) y lo termina con SIGTERM al final de la sección.
#
# Verifica:
#   EMFILE (proxy con ulimit -n 64, 80 clientes que no cierran)
#   1. el proxy llega al límite de fds y no queda al 100 % de CPU
#   2. el proxy sigue vivo con todos sus fds ocupados
#   3. al cerrar 20 clientes, los que esperaban en el backlog reciben el hello
#   4. una sesión de admin que esperaba en el backlog recibe el saludo
#   5. SIGTERM -> exit 0 (bajo valgrind: sin errores ni leaks)
#   Timeouts de inactividad (proxy con -u juan:1234, idle_timeout 2 por SET)
#   6. SET idle_timeout 2 por el admin
#   7. HELLO: un cliente que no manda nada se cierra a los ~2 s
#   8. AUTH: después del hello, sin mandar la autenticación, se cierra a los ~2 s
#   9. REQUEST: autenticado, sin mandar el request, se cierra a los ~2 s
#  10. el plazo del handshake no se renueva con cada byte (de a un byte por segundo)
#  11. COPY: un túnel sin tráfico se cierra a los ~2 s
#  12. COPY: un túnel con un byte cada 0,5 s sigue vivo 4 s (el plazo se renueva)
#  13. SIGTERM -> exit 0
#   Admin (idle_timeout 2 por SET)
#  14. sesión sin AUTH: saludo y cierre a los ~2 s
#  15. sin AUTH, mandar comandos no renueva el plazo
#  16. autenticada e inactiva: cierre a los ~2 s del último comando
#  17. autenticada, con un comando por segundo: sigue abierta más que idle_timeout
#  18. con 8 sesiones abiertas, la 9.ª recibe -ERR 429 y se cierra
#  19. al cerrarse una, la siguiente recibe el saludo
#  20. SIGTERM -> exit 0
#  21. -a con usuario vacío: el servidor no arranca (exit 1)
#  22. -a con un espacio en la clave: exit 1
#  23. -a con un byte no ASCII: exit 1
#  24. -a con usuario de 256 bytes: exit 1
#   Salida estándar
#  25. SIGTERM -> exit 0 (proxy de esta sección)
#  26. stdout tiene solo la línea del registro de acceso (un request REP 05)
#  27. Listening on, Management on y el aviso de SIGTERM salen por stderr
#   Escala (poll y self-pipe; proxy con ulimit -n 4096)
#  28. 600 clientes simultáneos: todos reciben REP 00 y el proxy usa fds > 1024
#  29. las 600 conexiones copian datos a la vez (ping/pong por cada una)
#  30. un FQDN (localhost) se atiende en < 0,5 s: el aviso del thread de DNS
#      despierta al selector sin esperar su timeout de 1 s
#  31. SIGTERM -> exit 0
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

STARTUP='^(Listening on|Management on) TCP |^signal [0-9]+, cleaning up and exiting$'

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

# ticks de CPU (usuario + sistema) del proceso $1
cpu_ticks() {
    awk '{ print $14 + $15 }' "/proc/$1/stat"
}

# levanta el proxy con los argumentos dados; $1 = límite de fds ("" = el actual)
start_proxy() {
    local nofile=$1
    shift
    local run=("$BIN" -l 127.0.0.1 -p "$PORT" -L 127.0.0.1 -P "$ADMIN_PORT" -a "$CRED" "$@")
    if [ "$MODE" = valgrind ]; then
        run=(valgrind --leak-check=full --show-leak-kinds=all --error-exitcode=1
             --log-file="$tmp/valgrind.log" "${run[@]}")
    fi
    if [ -n "$nofile" ]; then
        bash -c 'ulimit -n "$1"; shift; exec "$@"' _ "$nofile" "${run[@]}" \
            >"$tmp/proxy.out" 2>"$tmp/proxy.err" &
    else
        "${run[@]}" >"$tmp/proxy.out" 2>"$tmp/proxy.err" &
    fi
    proxy_pid=$!
    wait_port "$PORT"       || { bad "el proxy no levantó en $PORT"; exit 1; }
    wait_port "$ADMIN_PORT" || { bad "el admin no levantó en $ADMIN_PORT"; exit 1; }
}

# SIGTERM al proxy de la sección y chequeo del exit code (y de valgrind)
stop_proxy() {
    local what=$1
    proxy_alive || bad "$what: el proxy murió durante las pruebas"
    kill -TERM "$proxy_pid"
    wait "$proxy_pid"; local rc=$?
    proxy_pid=
    if [ $rc -eq 0 ]; then
        ok "$what: SIGTERM -> exit code 0${MODE:+ ($MODE sin errores)}"
    else
        bad "$what: SIGTERM -> exit code $rc"
    fi
    if [ "$MODE" = valgrind ]; then
        grep -E "ERROR SUMMARY|definitely lost|indirectly lost|possibly lost|still reachable|All heap blocks" \
            "$tmp/valgrind.log" | sed 's/^==[0-9]*== */     valgrind: /'
        [ $rc -ne 0 ] && cat "$tmp/valgrind.log"
    fi
    # las líneas de arranque y de apagado van a stderr: no se muestran
    if grep -qvE "$STARTUP" "$tmp/proxy.err" 2>/dev/null; then
        echo "--- stderr del proxy ($what):"
        grep -vE "$STARTUP" "$tmp/proxy.err"
    fi
}

echo "ulimit -n $(ulimit -n)${MODE:+, $MODE}"

# "\x05\x01..." del puerto en network order
port_bytes() {
    printf '\\x%02x\\x%02x' $(($1 >> 8)) $(($1 & 255))
}

# conecta al proxy, manda $1 (escapes de printf) de a $2 bytes por segundo
# (0 = todo junto), lee hasta $3 bytes de respuesta y después, si $4 no está
# vacío, lo manda (escapes de printf) y espera a que el proxy cierre.
# Imprime "<hex de la respuesta> <segundos hasta el cierre>" (desde que
# terminó de mandar); "<hex> timeout" si no cerró en 15 s.
timed_close() {
    python3 -I - "$PORT" "$(printf "$1" | od -An -tx1 | tr -d ' \n')" "$2" "$3" \
        "$(printf "${4:-}" | od -An -tx1 | tr -d ' \n')" <<'PY'
import socket, sys, time
port, rate, want = int(sys.argv[1]), int(sys.argv[3]), int(sys.argv[4])
data, after = bytes.fromhex(sys.argv[2]), bytes.fromhex(sys.argv[5])
c = socket.create_connection(("127.0.0.1", port))
c.settimeout(15)
got = b""
t0 = time.monotonic()
try:
    if rate == 0:
        c.sendall(data)
    else:
        for i in range(0, len(data), rate):
            c.sendall(data[i:i + rate])
            time.sleep(1)
    while len(got) < want:
        b = c.recv(want - len(got))
        if not b:
            break
        got += b
    if after:
        c.sendall(after)
    t0 = time.monotonic()
    while c.recv(4096):
        pass
    print(got.hex() or "-", "%.1f" % (time.monotonic() - t0))
except socket.timeout:
    print(got.hex() or "-", "timeout")
except OSError:
    print(got.hex() or "-", "%.1f" % (time.monotonic() - t0))
PY
}

# ================================================================ EMFILE
# 80 clientes contra un proxy con 64 fds: unos 55 se aceptan y el resto
# queda en el backlog (listen 128). Sin el arreglo, accept fallaba con
# EMFILE en cada vuelta del selector (CPU al 100 %).
start_proxy 64
timeout 30 python3 -I - "$PORT" "$ADMIN_PORT" > "$tmp/emfile.out" <<'EOF' &
import select, socket, sys, time
port, admin_port = int(sys.argv[1]), int(sys.argv[2])
cs = []
for _ in range(80):
    c = socket.create_connection(("127.0.0.1", port))
    c.sendall(b"\x05\x01\x00")
    cs.append(c)
time.sleep(1.0)
answered = [c for c in cs if select.select([c], [], [], 0)[0]]
pending  = [c for c in cs if c not in answered]
print("answered", len(answered), flush=True)
a = socket.create_connection(("127.0.0.1", admin_port))   # al backlog
time.sleep(4.0)                       # el script mide la CPU mientras tanto
for c in answered[:20]:
    c.close()
deadline = time.time() + 5
got = 0
for c in pending[:15]:
    c.settimeout(max(0.1, deadline - time.time()))
    try:
        if c.recv(2) == b"\x05\x00":
            got += 1
    except OSError:
        pass
print("pending", len(pending), "served", got, flush=True)
a.settimeout(5)
try:
    greet = a.recv(64)
except OSError:
    greet = b""
print("admin", greet.decode(errors="replace").strip(), flush=True)
EOF
holder=$!
sleep 2.5
nfd=$(ls "/proc/$proxy_pid/fd" 2>/dev/null | wc -l)
t0=$(cpu_ticks "$proxy_pid"); sleep 2; t1=$(cpu_ticks "$proxy_pid")
hz=$(getconf CLK_TCK)
used=$((t1 - t0))

# ---------------------------------------------------------------- 1. CPU
if [ "$nfd" -ge 50 ] && [ "$used" -le $((2 * hz / 4)) ]; then
    ok "EMFILE: con $nfd fds abiertos (límite 64) usa $used de $((2 * hz)) ticks de CPU en 2 s"
else
    bad "EMFILE: $nfd fds abiertos, $used de $((2 * hz)) ticks de CPU en 2 s (esperaba >= 50 fds y <= 25 %)"
fi

# ---------------------------------------------------------------- 2. vivo
proxy_alive && ok "EMFILE: el proxy sigue vivo sin fds libres" \
    || bad "EMFILE: el proxy murió sin fds libres"

wait "$holder"
answered=$(awk '$1 == "answered" { print $2 }' "$tmp/emfile.out")
pending=$(awk '$1 == "pending" { print $2 }' "$tmp/emfile.out")
served=$(awk '$1 == "pending" { print $4 }' "$tmp/emfile.out")
greet=$(awk '$1 == "admin" { print $2 }' "$tmp/emfile.out")

# ---------------------------------------------------------------- 3. backlog
# Bajo valgrind no se puede verificar: getrlimit le informa al programa el
# límite menos los fds que valgrind se reserva (52 de 64), pero accept puede
# devolver fds de esa reserva; selector_register los rechaza (MAXFD) y el
# cliente recibe RST. Ver docs/etapa6.md, complicación 3.6.
if [ "$MODE" = valgrind ]; then
    echo "skip EMFILE: backlog atendido al liberar (bajo valgrind: atendidos '$served' de 15; ver 3.6)"
elif [ "${pending:-0}" -ge 15 ] && [ "$served" = 15 ]; then
    ok "EMFILE: al cerrar 20 clientes, 15 de los $pending que esperaban reciben 05 00 ($answered atendidos de entrada)"
else
    bad "EMFILE: atendidos de entrada '$answered', esperando '$pending', atendidos al liberar '$served' (esperaba 15)"
fi

# ---------------------------------------------------------------- 4. admin
if [ "$MODE" = valgrind ]; then
    echo "skip EMFILE: saludo del admin que esperaba (bajo valgrind: '$greet'; ver 3.6)"
elif [ "$greet" = "+OK" ]; then
    ok "EMFILE: la sesión de admin que esperaba recibe el saludo"
else
    bad "EMFILE: saludo del admin '$greet'"
fi

# ---------------------------------------------------------------- 5. SIGTERM
stop_proxy "EMFILE"

# ================================================================ TIMEOUTS
# origin: con "drip" manda un byte cada 0,5 s ocho veces y cierra (4 s de
# túnel con tráfico); con otra cosa no hace nada hasta que el proxy cierre
timeout 300 python3 -I - "$ORIGIN_PORT" <<'EOF' &
import socket, sys, threading, time
srv = socket.create_server(("127.0.0.1", int(sys.argv[1])))
def serve(c):
    with c:
        try:
            if c.recv(16).startswith(b"drip"):
                for _ in range(8):
                    c.sendall(b"x")
                    time.sleep(0.5)
            else:
                c.recv(16)
        except OSError:
            pass
while True:
    c, _ = srv.accept()
    threading.Thread(target=serve, args=(c,), daemon=True).start()
EOF
origin_pid=$!
start_proxy "" -u juan:1234
wait_port "$ORIGIN_PORT" || { bad "el origin no levantó en $ORIGIN_PORT"; exit 1; }
HELLO='\x05\x01\x02'
AUTH_OK='\x01\x04juan\x041234'
CONNECT='\x05\x01\x00\x01\x7f\x00\x00\x01'"$(port_bytes "$ORIGIN_PORT")"
# "a los ~2 s": idle_timeout 2 y el sweep revisa una vez por segundo, así
# que entre 1 y 4,5 s (bajo valgrind hasta 7)
LO=0.9
HI=4.5
[ "$MODE" = valgrind ] && HI=7.0
in_range() {   # $1 entre LO y HI
    awk -v t="$1" -v lo="$LO" -v hi="$HI" 'BEGIN { exit !(t ~ /^[0-9.]+$/ && t >= lo && t <= hi) }'
}

# ---------------------------------------------------------------- 6. SET
got=$("$CLIENT" -L 127.0.0.1 -P "$ADMIN_PORT" -a "$CRED" set idle_timeout 2 2>&1); rc=$?
[ $rc -eq 0 ] && ok "SET idle_timeout 2 por el admin" \
    || bad "SET idle_timeout 2: rc=$rc '$got'"

# ---------------------------------------------------------------- 7. HELLO
read -r rep t <<< "$(timed_close '' 0 0)"
in_range "$t" && ok "inactividad en HELLO: cerró a los $t s" \
    || bad "inactividad en HELLO: '$rep' '$t'"

# ---------------------------------------------------------------- 8. AUTH
read -r rep t <<< "$(timed_close "$HELLO" 0 2)"
if [ "$rep" = 0502 ] && in_range "$t"; then
    ok "inactividad en AUTH: hello 05 02 y cerró a los $t s"
else
    bad "inactividad en AUTH: '$rep' '$t'"
fi

# ---------------------------------------------------------------- 9. REQUEST
read -r rep t <<< "$(timed_close "${HELLO}${AUTH_OK}" 0 4)"
if [ "$rep" = 05020100 ] && in_range "$t"; then
    ok "inactividad en REQUEST: autenticado y cerró a los $t s"
else
    bad "inactividad en REQUEST: '$rep' '$t'"
fi

# ---------------------------------------------------------------- 10. de a un byte
# hello (3 bytes) + auth (11) de a un byte por segundo: 14 s si el plazo se
# renovara con cada byte; tiene que cortar antes de terminar
t0=$(date +%s)
read -r rep t <<< "$(timed_close "${HELLO}${AUTH_OK}" 1 4)"
dt=$(( $(date +%s) - t0 ))
if [ "$rep" != 05020100 ] && [ "$dt" -le 9 ]; then
    ok "el plazo del handshake no se renueva con cada byte: cortó a los $dt s"
else
    bad "handshake de a un byte: respuesta '$rep', $dt s"
fi

# ---------------------------------------------------------------- 11. COPY idle
read -r rep t <<< "$(timed_close "${HELLO}${AUTH_OK}${CONNECT}" 0 14 'idle\n')"
if [ "${rep:0:12}" = 050201000500 ] && in_range "$t"; then
    ok "inactividad en COPY: túnel sin tráfico cerrado a los $t s"
else
    bad "inactividad en COPY: '$rep' '$t'"
fi

# ---------------------------------------------------------------- 12. COPY renovado
got=$(timeout 20 python3 -I - "$PORT" "$ORIGIN_PORT" <<'EOF'
import socket, struct, sys, time
c = socket.create_connection(("127.0.0.1", int(sys.argv[1])))
c.sendall(b"\x05\x01\x02" + b"\x01\x04juan\x041234"
          + b"\x05\x01\x00\x01\x7f\x00\x00\x01" + struct.pack("!H", int(sys.argv[2])))
r = b""
while len(r) < 14:
    r += c.recv(14 - len(r))
t0 = time.monotonic()
c.sendall(b"drip\n")
data = b""
while True:
    b = c.recv(16)
    if not b:
        break
    data += b
print(len(data), "%.1f" % (time.monotonic() - t0))
EOF
)
read -r n t <<< "$got"
if [ "$n" = 8 ] && awk -v t="$t" 'BEGIN { exit !(t >= 3.5) }'; then
    ok "COPY con un byte cada 0,5 s: los 8 bytes en $t s (más que idle_timeout)"
else
    bad "COPY con tráfico: '$got' (esperaba 8 bytes en >= 3.5 s)"
fi

# ---------------------------------------------------------------- 13. SIGTERM
stop_proxy "timeouts"
kill "$origin_pid" 2>/dev/null; wait "$origin_pid" 2>/dev/null; origin_pid=

# ================================================================ ADMIN
# sesión de admin: abre una conexión, manda $1 (escapes de printf) de a una
# línea por segundo y espera a que el servidor cierre. Imprime "<primera
# línea recibida> <segundos desde la última línea mandada hasta el cierre>".
admin_timed_close() {
    python3 -I - "$ADMIN_PORT" "$(printf "$1" | od -An -tx1 | tr -d ' \n')" <<'PY'
import socket, sys, time
c = socket.create_connection(("127.0.0.1", int(sys.argv[1])))
c.settimeout(15)
lines = [l + b"\n" for l in bytes.fromhex(sys.argv[2]).split(b"\n") if l]
data = b""
t0 = time.monotonic()
try:
    for i, l in enumerate(lines):
        c.sendall(l)
        t0 = time.monotonic()
        if i < len(lines) - 1:
            time.sleep(1)
    while True:
        b = c.recv(4096)
        if not b:
            break
        data += b
    first = data.split(b"\r\n")[0].decode(errors="replace").replace(" ", "_")
    print(first or "-", "%.1f" % (time.monotonic() - t0))
except socket.timeout:
    print("-", "timeout")
except OSError:
    print("-", "%.1f" % (time.monotonic() - t0))
PY
}

start_proxy ""
got=$("$CLIENT" -L 127.0.0.1 -P "$ADMIN_PORT" -a "$CRED" set idle_timeout 2 2>&1); rc=$?
[ $rc -eq 0 ] || bad "SET idle_timeout 2 (admin): rc=$rc '$got'"
AUTH_LINE="AUTH $(echo "$CRED" | tr ':' ' ')"

# ---------------------------------------------------------------- 14. sin AUTH
read -r first t <<< "$(admin_timed_close '')"
if [ "${first:0:3}" = "+OK" ] && in_range "$t"; then
    ok "admin sin AUTH: saludo y cierre a los $t s"
else
    bad "admin sin AUTH: '$first' '$t'"
fi

# ---------------------------------------------------------------- 15. sin AUTH, con tráfico
# ocho comandos sin autenticar, uno por segundo (8 s): el plazo corre desde
# el accept y no se renueva, así que se cierra antes de terminar de mandarlos
t0=$(date +%s)
read -r first t <<< "$(admin_timed_close 'STATS\nSTATS\nSTATS\nSTATS\nSTATS\nSTATS\nSTATS\nSTATS\n')"
dt=$(( $(date +%s) - t0 ))
if [ "$dt" -le 6 ]; then
    ok "admin sin AUTH: mandar comandos no renueva el plazo (cerró a los $dt s)"
else
    bad "admin sin AUTH con tráfico: siguió abierta $dt s"
fi

# ---------------------------------------------------------------- 16. autenticado, inactivo
read -r first t <<< "$(admin_timed_close "${AUTH_LINE}\n")"
if [ "${first:0:3}" = "+OK" ] && in_range "$t"; then
    ok "admin autenticado e inactivo: cierre a los $t s del último comando"
else
    bad "admin autenticado e inactivo: '$first' '$t'"
fi

# ---------------------------------------------------------------- 17. autenticado, activo
# AUTH y cuatro STATS, uno por segundo: 4 s mandando, más que idle_timeout
t0=$(date +%s)
read -r first t <<< "$(admin_timed_close "${AUTH_LINE}\nSTATS\nSTATS\nSTATS\nSTATS\n")"
dt=$(( $(date +%s) - t0 ))
if [ "$dt" -ge 5 ] && in_range "$t"; then
    ok "admin autenticado con un comando por segundo: siguió abierta $dt s"
else
    bad "admin autenticado con tráfico: cerró a los $dt s ('$first' '$t')"
fi

# ---------------------------------------------------------------- 18. límite
got=$(timeout 15 python3 -I - "$ADMIN_PORT" <<'EOF'
import socket, sys
port = int(sys.argv[1])
cs = []
for _ in range(8):
    c = socket.create_connection(("127.0.0.1", port))
    c.settimeout(5)
    assert c.recv(64).startswith(b"+OK")
    cs.append(c)
extra = socket.create_connection(("127.0.0.1", port))
extra.settimeout(5)
first = extra.recv(128)
rest = extra.recv(128)          # b"" si cerró
cs[0].close()
again = None
for _ in range(20):             # el cierre de cs[0] llega enseguida
    n = socket.create_connection(("127.0.0.1", port))
    n.settimeout(5)
    again = n.recv(64)
    if again.startswith(b"+OK"):
        break
    n.close()
print(first.decode(errors="replace").strip().replace(" ", "_"),
      "closed" if rest == b"" else "open",
      again.decode(errors="replace").strip().replace(" ", "_"))
EOF
)
read -r first state again <<< "$got"
if [ "${first:0:8}" = "-ERR_429" ] && [ "$state" = closed ]; then
    ok "admin: con 8 sesiones abiertas, la 9.ª recibe '${first//_/ }' y se cierra"
else
    bad "admin, límite de sesiones: '$got'"
fi

# ---------------------------------------------------------------- 19. límite liberado
[ "${again:0:3}" = "+OK" ] && ok "admin: al cerrarse una de las 8, la siguiente recibe el saludo" \
    || bad "admin, después de liberar una sesión: '$got'"

# ---------------------------------------------------------------- 20. SIGTERM
stop_proxy "admin"

# ---------------------------------------------------------------- 21-24. -a
# el servidor no arranca con una credencial de admin que no se puede mandar
# en un AUTH; responde con exit 1 y el motivo
check_bad_admin() {   # $1 descripción, $2 credencial
    timeout 5 "$BIN" -l 127.0.0.1 -p "$PORT" -L 127.0.0.1 -P "$ADMIN_PORT" -a "$2" \
        >/dev/null 2>"$tmp/args.err"
    local rc=$?
    if [ $rc -eq 1 ] && [ -s "$tmp/args.err" ]; then
        ok "-a $1: exit 1 ($(head -c 60 "$tmp/args.err"))"
    else
        bad "-a $1: exit $rc '$(cat "$tmp/args.err")'"
    fi
}
check_bad_admin "con usuario vacío" ":secreto"
check_bad_admin "con un espacio en la clave" "admin:mi clave"
check_bad_admin "con un byte no ASCII" $'admin:cl\xc3\xa1ve'
check_bad_admin "con usuario de 256 bytes" "$(head -c 256 /dev/zero | tr '\0' a):secreto"

# ================================================================ STDOUT
# stdout es solo para el registro de acceso: un request (a un puerto
# cerrado, REP 05) deja exactamente una línea ahí, y los mensajes de
# arranque y de apagado salen por stderr
start_proxy ""
CLOSED=$((PORT + 27000))
printf '\x05\x01\x00\x05\x01\x00\x01\x7f\x00\x00\x01'"$(port_bytes "$CLOSED")" \
    | nc -w 3 127.0.0.1 "$PORT" > /dev/null
sleep 0.5
stop_proxy "stdout"

# ---------------------------------------------------------------- 26. stdout
nl=$(wc -l < "$tmp/proxy.out" | tr -d ' ')
nf=$(awk -F'\t' '{ print NF " " $3 }' "$tmp/proxy.out")
if [ "$nl" = 1 ] && [ "$nf" = "8 A" ]; then
    ok "stdout: solo la línea del registro de acceso ($(cut -f 6-8 "$tmp/proxy.out" | tr '\t' ' '))"
else
    bad "stdout: $nl líneas, esperaba 1 del registro: '$(cat "$tmp/proxy.out")'"
fi

# ---------------------------------------------------------------- 27. stderr
if grep -q "^Listening on TCP 127.0.0.1:$PORT\$" "$tmp/proxy.err" \
   && grep -q "^Management on TCP 127.0.0.1:$ADMIN_PORT\$" "$tmp/proxy.err" \
   && grep -q "^signal 15, cleaning up and exiting\$" "$tmp/proxy.err"; then
    ok "stderr: Listening on, Management on y el aviso de SIGTERM"
else
    bad "stderr: '$(cat "$tmp/proxy.err")'"
fi

# ================================================================ ESCALA
# poll en vez de select: con ulimit -n 4096, 600 clientes simultáneos usan
# ~1200 fds, o sea fds > 1024 (FD_SETSIZE). Con select el esqueleto no
# podía registrarlos.
timeout 300 python3 -I - "$ORIGIN_PORT" <<'EOF' &
import socket, sys, threading
srv = socket.create_server(("127.0.0.1", int(sys.argv[1])), backlog=1024)
def serve(c):
    with c:
        try:
            while c.recv(16):
                c.sendall(b"pong")
        except OSError:
            pass
while True:
    c, _ = srv.accept()
    threading.Thread(target=serve, args=(c,), daemon=True).start()
EOF
origin_pid=$!
start_proxy 4096
wait_port "$ORIGIN_PORT" || { bad "el origin no levantó en $ORIGIN_PORT"; exit 1; }

got=$(timeout 120 python3 -I - "$PORT" "$ORIGIN_PORT" "/proc/$proxy_pid/fd" <<'EOF'
import os, select, socket, struct, sys, time
port, origin, fddir = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3]
req = (b"\x05\x01\x00" + b"\x05\x01\x00\x01\x7f\x00\x00\x01" + struct.pack("!H", origin))
cs = []
for _ in range(600):
    c = socket.create_connection(("127.0.0.1", port))
    c.sendall(req)
    cs.append(c)
ok = 0
deadline = time.time() + 60
for c in cs:
    c.settimeout(max(0.1, deadline - time.time()))
    r = b""
    try:
        while len(r) < 12:
            b = c.recv(12 - len(r))
            if not b:
                break
            r += b
    except OSError:
        pass
    ok += r[:4] == b"\x05\x00\x05\x00"
# máximo fd abierto del proxy con las 600 conexiones vivas
top = max(int(f) for f in os.listdir(fddir))
# todas en COPY a la vez: un ping por cada una, y cada una recibe su pong
for c in cs:
    c.sendall(b"ping")
pong = 0
for c in cs:
    try:
        pong += c.recv(4) == b"pong"
    except OSError:
        pass
print(ok, top, pong)
EOF
)
read -r conn top pong <<< "$got"

# ---------------------------------------------------------------- 28. 600 clientes
if [ "$conn" = 600 ] && [ "${top:-0}" -gt 1024 ]; then
    ok "600 clientes simultáneos con ulimit -n 4096: 600 REP 00, fd más alto del proxy $top (> FD_SETSIZE)"
else
    bad "600 clientes: REP 00 '$conn', fd más alto '$top' (esperaba 600 y > 1024)"
fi

# ---------------------------------------------------------------- 29. COPY con fds altos
[ "$pong" = 600 ] && ok "las 600 conexiones copian datos a la vez (600 ping/pong)" \
    || bad "COPY con 600 conexiones: '$pong' de 600 pong"

# ---------------------------------------------------------------- 30. aviso de DNS
# el thread de getaddrinfo avisa por el self-pipe: el FQDN se atiende sin
# esperar a que venza la espera del selector (1 s)
t=$(timeout 15 python3 -I - "$PORT" "$ORIGIN_PORT" <<'EOF'
import socket, struct, sys, time
port, origin = int(sys.argv[1]), int(sys.argv[2])
best = 9.9
for _ in range(5):           # el mejor de 5: no depender de un DNS lento
    c = socket.create_connection(("127.0.0.1", port))
    c.sendall(b"\x05\x01\x00")
    c.recv(2)
    t0 = time.monotonic()
    c.sendall(b"\x05\x01\x00\x03\x09localhost" + struct.pack("!H", origin))
    r = c.recv(4)
    if r[:2] == b"\x05\x00":
        best = min(best, time.monotonic() - t0)
    c.close()
print("%.4f" % best)
EOF
)
if awk -v t="$t" 'BEGIN { exit !(t < 0.5) }'; then
    ok "FQDN localhost: REP 00 en $t s (el aviso del thread despierta al selector)"
else
    bad "FQDN localhost: REP 00 en '$t' s (esperaba < 0,5 s)"
fi

# ---------------------------------------------------------------- 31. SIGTERM
stop_proxy "escala"
kill "$origin_pid" 2>/dev/null; wait "$origin_pid" 2>/dev/null; origin_pid=

[ $fail -eq 0 ] && echo "== etapa6: todo ok" || echo "== etapa6: HUBO FALLAS"
exit $fail
