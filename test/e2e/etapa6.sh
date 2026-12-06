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
    if [ -s "$tmp/proxy.err" ]; then
        echo "--- stderr del proxy ($what):"
        cat "$tmp/proxy.err"
    fi
}

echo "ulimit -n $(ulimit -n)${MODE:+, $MODE}"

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

[ $fail -eq 0 ] && echo "== etapa6: todo ok" || echo "== etapa6: HUBO FALLAS"
exit $fail
