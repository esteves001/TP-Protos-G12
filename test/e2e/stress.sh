#!/usr/bin/env bash
# stress.sh - prueba de stress del proxy (consigna §2.3): máxima cantidad de
#             conexiones simultáneas y degradación del throughput.
#
# Uso: test/e2e/stress.sh [bin/socks5d] [puerto]
#
# Variables de entorno opcionales:
#   NOFILES      límites de fds del proxy a probar  (default: "1024 4096 524288")
#   CLIENTS      cantidades de clientes             (default: "1 10 100 500 1000 2000")
#   DURATION     segundos de descarga por corrida   (default: 5)
#   HS_TIMEOUT   plazo para el handshake SOCKS (s)  (default: 10)
#   WORKERS      procesos del generador de carga    (default: nproc)
#   ADMIN_PORT   puerto del admin                   (default: puerto + 7000)
#   ORIGIN_PORT  puerto del origin local            (default: puerto + 17000)
#   CLIENT       cliente de admin                   (default: bin/client)
#
# Por cada límite de fds (el `ulimit -n' con el que arranca el proxy) y
# cada cantidad N de clientes, levanta un proxy nuevo y:
#   1. abre N clientes SOCKS (sin auth) contra un origin local; cada uno
#      tiene HS_TIMEOUT segundos para recibir el REP 00 del CONNECT. Los que
#      no lo reciben (p. ej. porque al proxy no le quedan fds y esperan en
#      el backlog) cuentan como error de handshake;
#   2. cuando todos terminaron el handshake, los que conectaron piden datos
#      a la vez y leen durante DURATION segundos. El origin manda sin parar;
#      throughput total = bytes recibidos / DURATION, y por conexión = total
#      / conexiones;
#   3. mide la CPU que usó el proxy durante la descarga (en % de un core: es
#      un solo thread, 100 % es su techo) y lee max_concurrent_connections e historic_connections por STATS
#      (las dos cuentan también la conexión de prueba con la que se espera
#      a que el proxy levante), el pico de memoria del proxy (VmHWM de
#      /proc) y lo termina con SIGTERM.
#
# El generador de carga y el origin son Python (asyncio, WORKERS procesos)
# y corren en la misma máquina que el proxy: compiten por la CPU, así que
# los números son una cota inferior de lo que da el proxy solo.
#
# Imprime una tabla en markdown. Termina con 1 si alguna corrida con
# N <= capacidad (2 fds por conexión más ~10 propios del proxy) tuvo
# errores o si el proxy no terminó con 0; las corridas por encima de la
# capacidad pueden tener errores (es lo que se mide).
set -u

BIN=${1:-bin/socks5d}
PORT=${2:-1080}
NOFILES=${NOFILES:-"1024 4096 524288"}
CLIENTS=${CLIENTS:-"1 10 100 500 1000 2000"}
DURATION=${DURATION:-5}
HS_TIMEOUT=${HS_TIMEOUT:-10}
WORKERS=${WORKERS:-$(nproc)}
ADMIN_PORT=${ADMIN_PORT:-$((PORT + 7000))}
ORIGIN_PORT=${ORIGIN_PORT:-$((PORT + 17000))}
CLIENT=${CLIENT:-bin/client}
CRED=admin:secreto

tmp=$(mktemp -d)
proxy_pid=
origin_pid=
fail=0

cleanup() {
    for p in $(jobs -p) $origin_pid $proxy_pid; do
        kill "$p" 2>/dev/null
    done
    wait 2>/dev/null
    rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 130' INT TERM

wait_port() {
    for _ in $(seq 1 80); do
        nc -z 127.0.0.1 "$1" 2>/dev/null && return 0
        sleep 0.25
    done
    return 1
}

# el generador y el origin necesitan un fd por conexión cada uno
ulimit -n "$(ulimit -Hn)" 2>/dev/null || ulimit -n 65536 2>/dev/null

# ---------------------------------------------------------------- origin
# WORKERS procesos con SO_REUSEPORT. Cada conexión espera un byte y después
# manda bloques de 64 KB hasta que el otro lado cierre.
python3 -I - "$ORIGIN_PORT" "$WORKERS" <<'PY' > /dev/null 2>&1 &
import asyncio, os, socket, sys
port, workers = int(sys.argv[1]), int(sys.argv[2])
CHUNK = b"x" * 65536

async def serve(r, w):
    try:
        await r.readexactly(1)
        while True:
            w.write(CHUNK)
            await w.drain()
    except (OSError, asyncio.IncompleteReadError):
        pass
    finally:
        w.close()

def run():
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
    s.bind(("127.0.0.1", port))
    s.listen(4096)
    async def main():
        srv = await asyncio.start_server(serve, sock=s)
        async with srv:
            await srv.serve_forever()
    asyncio.run(main())

for _ in range(workers - 1):
    if os.fork() == 0:
        run()
run()
PY
origin_pid=$!
wait_port "$ORIGIN_PORT" || { echo "el origin no levantó en $ORIGIN_PORT"; exit 1; }

# ---------------------------------------------------------------- generador
# $1 = clientes, $2 = pid del proxy. Imprime: "<handshakes ok> <errores de
# handshake> <errores en la descarga> <bytes> <CPU del proxy en la descarga, %>"
load() {
    python3 -I - "$PORT" "$ORIGIN_PORT" "$1" "$WORKERS" "$DURATION" "$HS_TIMEOUT" "$2" \
        "$(getconf CLK_TCK)" <<'PY'
import asyncio, multiprocessing as mp, struct, sys, time
port, origin, n, workers, duration, hs_timeout, proxy_pid, hz = map(int, sys.argv[1:9])

def proxy_cpu():
    # ticks de usuario + sistema del proxy (campos 14 y 15 de /proc/pid/stat)
    with open("/proc/%d/stat" % proxy_pid) as f:
        fields = f.read().rsplit(")", 1)[1].split()
    return int(fields[11]) + int(fields[12]), time.monotonic()
REQUEST = b"\x05\x01\x00" + b"\x05\x01\x00\x01\x7f\x00\x00\x01" + struct.pack("!H", origin)

def worker(count, barrier, out):
    async def handshake(sem):
        async with sem:          # no más de 64 connects en vuelo por proceso
            r, w = await asyncio.open_connection("127.0.0.1", port)
        try:
            w.write(REQUEST)
            rep = await r.readexactly(12)    # 05 00 + 05 00 00 01 IP PORT
            if rep[:4] != b"\x05\x00\x05\x00":
                raise OSError("rep %s" % rep.hex())
        except BaseException:
            w.close()
            raise
        return r, w

    async def download(r, w, end):
        got = 0
        try:
            w.write(b"g")
            while True:
                left = end - time.monotonic()
                if left <= 0:
                    break
                try:
                    b = await asyncio.wait_for(r.read(65536), left)
                except asyncio.TimeoutError:
                    break
                if not b:
                    return got, True      # cerró antes de tiempo
                got += len(b)
            return got, False
        except OSError:
            return got, True
        finally:
            w.close()

    async def main():
        sem = asyncio.Semaphore(64)
        tasks = [asyncio.ensure_future(handshake(sem)) for _ in range(count)]
        done, pending = await asyncio.wait(tasks, timeout=hs_timeout)
        for t in pending:
            t.cancel()
        conns = [t.result() for t in done if not t.cancelled() and t.exception() is None]
        hs_err = count - len(conns)
        await asyncio.get_running_loop().run_in_executor(None, barrier.wait)
        end = time.monotonic() + duration
        res = await asyncio.gather(*(download(r, w, end) for r, w in conns))
        out.put((len(conns), hs_err, sum(1 for _, e in res if e), sum(b for b, _ in res)))
        await asyncio.sleep(0)

    asyncio.run(main())

if __name__ == "__main__":
    workers = max(1, min(workers, n))
    counts = [n // workers + (1 if i < n % workers else 0) for i in range(workers)]
    # fork explícito: desde Python 3.14 el default en Linux es forkserver,
    # que necesita el programa en un archivo (acá llega por stdin)
    ctx = mp.get_context("fork")
    # el padre también pasa la barrera: así mide la CPU del proxy solo
    # durante la descarga (todos los handshakes ya terminaron)
    barrier, out = ctx.Barrier(workers + 1), ctx.Queue()
    ps = [ctx.Process(target=worker, args=(c, barrier, out)) for c in counts]
    for p in ps:
        p.start()
    barrier.wait()
    c0, t0 = proxy_cpu()
    tot = [0, 0, 0, 0]
    for _ in ps:
        for i, v in enumerate(out.get()):
            tot[i] += v
    c1, t1 = proxy_cpu()
    for p in ps:
        p.join()
    print(*tot, "%.0f" % (100 * (c1 - c0) / hz / (t1 - t0)))
PY
}

stat_value() {
    "$CLIENT" -L 127.0.0.1 -P "$ADMIN_PORT" -a "$CRED" stats 2>/dev/null \
        | awk -v k="$1" '$1 == k { print $2 }'
}

echo "# stress: $(uname -m), $(nproc) CPUs, $(date -u +%Y-%m-%dT%H:%M:%SZ)"
echo "# proxy $BIN, buffer_size por defecto, descarga de $DURATION s por corrida," \
     "handshake con plazo de $HS_TIMEOUT s, generador y origin con $WORKERS procesos"
echo
echo "| ulimit -n | clientes | simultáneas (max_concurrent) | aceptadas (historic) | handshake ok | errores handshake | errores descarga | throughput total (MB/s) | por conexión (MB/s) | RSS pico (MB) | CPU del proxy en la descarga | SIGTERM |"
echo "|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|"

for nofile in $NOFILES; do
    for n in $CLIENTS; do
        bash -c 'ulimit -n "$1"; shift; exec "$@"' _ "$nofile" \
            "$BIN" -l 127.0.0.1 -p "$PORT" -L 127.0.0.1 -P "$ADMIN_PORT" -a "$CRED" \
            > /dev/null 2> "$tmp/proxy.err" &
        proxy_pid=$!
        if ! wait_port "$PORT" || ! wait_port "$ADMIN_PORT"; then
            echo "el proxy no levantó (ulimit -n $nofile)"; cat "$tmp/proxy.err"; exit 1
        fi

        read -r hs_ok hs_err dl_err bytes cpu <<< "$(load "$n" "$proxy_pid")"
        maxc=$(stat_value max_concurrent_connections)
        hist=$(stat_value historic_connections)
        hwm=$(awk '/^VmHWM:/ { printf "%.1f", $2 / 1024 }' "/proc/$proxy_pid/status")
        kill -TERM "$proxy_pid"; wait "$proxy_pid"; rc=$?; proxy_pid=

        total=$(awk -v b="${bytes:-0}" -v d="$DURATION" 'BEGIN { printf "%.1f", b / d / 1e6 }')
        per=$(awk -v b="${bytes:-0}" -v d="$DURATION" -v c="${hs_ok:-0}" \
            'BEGIN { if (c > 0) printf "%.2f", b / d / 1e6 / c; else printf "-" }')
        echo "| $nofile | $n | ${maxc:-?} | ${hist:-?} | ${hs_ok:-?} | ${hs_err:-?} | ${dl_err:-?} | $total | $per | $hwm | ${cpu:-?} % | $([ $rc -eq 0 ] && echo 0 || echo "FALLA ($rc)") |"

        # capacidad: 2 fds por conexión, ~10 del proxy (std, pasivos,
        # self-pipe, la sesión de admin del STATS)
        if [ $rc -ne 0 ] || { [ $((2 * n + 10)) -le "$nofile" ] \
               && [ "${hs_err:-1}" != 0 -o "${dl_err:-1}" != 0 ]; }; then
            fail=1
        fi
        if grep -qvE '^(Listening on|Management on) TCP |^signal [0-9]+, cleaning up and exiting$' "$tmp/proxy.err"; then
            echo "<!-- stderr del proxy (ulimit -n $nofile, $n clientes): $(tr '\n' ' ' < "$tmp/proxy.err") -->"
        fi
    done
done
echo
[ $fail -eq 0 ] && echo "== stress: todo ok" || echo "== stress: HUBO FALLAS"
exit $fail
