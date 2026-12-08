#!/usr/bin/env bash
# bench.sh - mediciones para el informe: tres experimentos que justifican
#            decisiones de diseño, con repeticiones, en una tabla markdown
#            por experimento. Los gráficos del informe se arman fuera del
#            repo a partir de ese markdown.
#
# Uso: test/bench/bench.sh [bin/socks5d] [puerto] > docs/bench/resultados-<host>.md
#
# Experimentos (variable EXPERIMENTS, default "escala buffer emfile"):
#
#   escala   poll vs pselect y techo del thread único. El binario actual y
#            el último con pselect (commit OLD_SELECT, compilado en un
#            worktree aparte) atienden N clientes con `ulimit -n` NOFILE:
#            conexiones simultáneas (STATS), throughput, RSS y CPU vs N.
#            Con pselect el techo es FD_SETSIZE (~510 conexiones); con poll
#            lo pone el ulimit. La CPU del proxy en ~100 % de un core dice
#            que el límite de throughput es el thread único.
#
#   buffer   `buffer_size` (SET por el admin antes de cada corrida) vs
#            throughput y RSS, para N = BUFFER_CLIENTS clientes. Justifica
#            el default (4096) y el rango (1024–65536).
#
#   emfile   pausa del accept ante EMFILE/ENFILE. El binario actual y el
#            último sin la pausa (commit OLD_EMFILE) con `ulimit -n 64` y 80
#            clientes que no cierran: CPU del proxy con el backlog lleno
#            (100 % sin la pausa, ~0 % con ella).
#
# Variables de entorno opcionales:
#   REPS            repeticiones de cada punto         (default: 3)
#   NOFILE          `ulimit -n` del proxy en escala/buffer (default: 4096)
#   CLIENTS         clientes de escala   (default: "1 10 100 250 500 750 1000 2000")
#   BUFFERS         buffer_size a probar (default: "1024 2048 4096 8192 16384 32768 65536")
#   BUFFER_CLIENTS  clientes de buffer   (default: "1 100 500")
#   DURATION        segundos de descarga por corrida  (default: 5)
#   HS_TIMEOUT      plazo del handshake SOCKS (s)     (default: 10)
#   WORKERS         procesos del generador y del origin (default: nproc)
#   OLD_SELECT      commit con pselect                (default: d2ccc10)
#   OLD_EMFILE      commit sin la pausa del accept    (default: 0f3a346)
#   PIN             1 = proxy en la CPU 0, generador y origin en las demás
#                   con taskset (default: 1; 0 si hay una sola CPU)
#   ADMIN_PORT, ORIGIN_PORT, CLIENT  como en test/e2e/stress.sh
#
# Método (igual que stress.sh): proxy nuevo por corrida; los N clientes
# hacen el handshake con plazo y, cuando todos terminaron, descargan a la
# vez durante DURATION s desde un origin local (test/bench/loadgen.py). Las
# repeticiones se intercalan (una vuelta completa por rep) para que una
# deriva de la máquina no caiga toda sobre un punto. Cada fila es una
# corrida; la mediana y el min/max se calculan al graficar.
#
# Necesita Linux (/proc), python3, nc, getconf, taskset (opcional) y, para
# los binarios viejos, correr desde un clon de git (`git worktree`). Tarda
# ~20 min con los defaults. Termina con 1 si el binario actual tuvo errores
# dentro de su capacidad (2N + 10 <= NOFILE) o no terminó con 0; los
# binarios viejos pueden fallar: es lo que se mide.
set -u

BIN=${1:-bin/socks5d}
PORT=${2:-1080}
EXPERIMENTS=${EXPERIMENTS:-"escala buffer emfile"}
REPS=${REPS:-3}
NOFILE=${NOFILE:-4096}
CLIENTS=${CLIENTS:-"1 10 100 250 500 750 1000 2000"}
BUFFERS=${BUFFERS:-"1024 2048 4096 8192 16384 32768 65536"}
BUFFER_CLIENTS=${BUFFER_CLIENTS:-"1 100 500"}
DURATION=${DURATION:-5}
HS_TIMEOUT=${HS_TIMEOUT:-10}
WORKERS=${WORKERS:-$(nproc)}
OLD_SELECT=${OLD_SELECT:-d2ccc10}
OLD_EMFILE=${OLD_EMFILE:-0f3a346}
PIN=${PIN:-1}
ADMIN_PORT=${ADMIN_PORT:-$((PORT + 7000))}
ORIGIN_PORT=${ORIGIN_PORT:-$((PORT + 17000))}
CLIENT=${CLIENT:-bin/client}
CRED=admin:secreto
LOADGEN=$(dirname "$0")/loadgen.py

for t in python3 nc getconf; do
    command -v "$t" > /dev/null || { echo "falta $t" >&2; exit 2; }
done
[ -d /proc/self ] || { echo "necesita /proc (Linux)" >&2; exit 2; }
[ -x "$BIN" ] || { echo "no existe $BIN (correr make)" >&2; exit 2; }
[ -x "$CLIENT" ] || { echo "no existe $CLIENT (correr make)" >&2; exit 2; }

tmp=$(mktemp -d)
proxy_pid=
origin_pid=
worktrees=()
fail=0

cleanup() {
    for p in $(jobs -p) $origin_pid $proxy_pid; do
        kill "$p" 2>/dev/null
    done
    wait 2>/dev/null
    for w in "${worktrees[@]}"; do
        git worktree remove --force "$w" 2>/dev/null
    done
    rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 130' INT TERM

# ------------------------------------------------------------------ afinidad
# El proxy en una CPU, el generador y el origin en las demás: así la CPU del
# proxy mide al proxy y no la pelea por el core con el generador.
proxy_pin=()
load_pin=()
ncpu=$(nproc)
if [ "$PIN" = 1 ] && [ "$ncpu" -ge 2 ] && command -v taskset > /dev/null; then
    proxy_pin=(taskset -c 0)
    load_pin=(taskset -c "1-$((ncpu - 1))")
    pin_desc="proxy en la CPU 0; generador y origin en 1-$((ncpu - 1))"
else
    pin_desc="sin afinidad"
fi

# ----------------------------------------------------------- binarios viejos
# $1 = commit. Compila ese commit en un worktree y deja la ruta del binario
# en $old_bin y su hash corto en $old_sha; devuelve 1 si no se pudo.
build_old() {
    old_bin=
    old_sha=$(git rev-parse --short "$1" 2>/dev/null) || {
        echo "<!-- no existe el commit $1: se omite -->"; return 1; }
    local dir=$tmp/wt-$old_sha
    if ! git worktree add --detach "$dir" "$old_sha" > /dev/null 2>&1; then
        echo "<!-- git worktree add $1 falló: se omite -->"; return 1
    fi
    worktrees+=("$dir")
    if ! make -C "$dir" > "$dir/make.log" 2>&1; then
        echo "<!-- make de $1 falló: se omite -->"
        sed 's/^/<!-- /; s/$/ -->/' "$dir/make.log" | tail -20
        return 1
    fi
    old_bin=$dir/bin/socks5d
}

# ------------------------------------------------------------------ helpers
wait_port() {
    for _ in $(seq 1 80); do
        nc -z 127.0.0.1 "$1" 2>/dev/null && return 0
        sleep 0.25
    done
    return 1
}

# $1 = binario, $2 = ulimit -n. Deja el pid en $proxy_pid.
start_proxy() {
    : > "$tmp/proxy.err"
    "${proxy_pin[@]}" bash -c 'ulimit -n "$1"; shift; exec "$@"' _ "$2" \
        "$1" -l 127.0.0.1 -p "$PORT" -L 127.0.0.1 -P "$ADMIN_PORT" -a "$CRED" \
        > /dev/null 2> "$tmp/proxy.err" &
    proxy_pid=$!
    if ! wait_port "$PORT" || ! wait_port "$ADMIN_PORT"; then
        echo "<!-- el proxy $1 no levantó (ulimit -n $2): $(tr '\n' ' ' < "$tmp/proxy.err") -->"
        kill "$proxy_pid" 2>/dev/null; wait "$proxy_pid" 2>/dev/null; proxy_pid=
        return 1
    fi
}

# Deja en $rc el código de salida y en $sigterm la celda de la tabla.
stop_proxy() {
    kill -TERM "$proxy_pid" 2>/dev/null
    wait "$proxy_pid"; rc=$?
    proxy_pid=
    [ $rc -eq 0 ] && sigterm=0 || sigterm="FALLA ($rc)"
    if grep -qvE '^(Listening on|Management on) TCP |^signal [0-9]+, cleaning up and exiting$' "$tmp/proxy.err"; then
        echo "<!-- stderr del proxy: $(tr '\n' ' ' < "$tmp/proxy.err") -->"
    fi
}

admin() {
    "$CLIENT" -L 127.0.0.1 -P "$ADMIN_PORT" -a "$CRED" "$@" 2>/dev/null
}

stat_value() {
    admin stats | awk -v k="$1" '$1 == k { print $2 }'
}

rss_mb() {
    awk '/^VmHWM:/ { printf "%.1f", $2 / 1024 }' "/proc/$proxy_pid/status" 2>/dev/null
}

# $1 = clientes. Con el proxy levantado: descarga, STATS, RSS y SIGTERM.
# Deja hs_ok hs_err dl_err cpu maxc hist hwm total per sigterm rc.
measure_download() {
    read -r hs_ok hs_err dl_err bytes cpu <<< "$("${load_pin[@]}" python3 -I "$LOADGEN" download \
        --port "$PORT" --origin "$ORIGIN_PORT" --clients "$1" --workers "$WORKERS" \
        --duration "$DURATION" --hs-timeout "$HS_TIMEOUT" --proxy-pid "$proxy_pid")"
    maxc=$(stat_value max_concurrent_connections); maxc=${maxc:-?}
    hist=$(stat_value historic_connections);       hist=${hist:-?}
    hwm=$(rss_mb);                                 hwm=${hwm:-?}
    total=$(awk -v b="${bytes:-0}" -v d="$DURATION" 'BEGIN { printf "%.1f", b / d / 1e6 }')
    per=$(awk -v b="${bytes:-0}" -v d="$DURATION" -v c="${hs_ok:-0}" \
        'BEGIN { if (c > 0) printf "%.2f", b / d / 1e6 / c; else printf "-" }')
    hs_ok=${hs_ok:-?}; hs_err=${hs_err:-?}; dl_err=${dl_err:-?}; cpu=${cpu:-?}
    stop_proxy
}

# el binario actual tuvo errores dentro de su capacidad -> falla del bench
check_current() {  # $1 = clientes
    if [ "$rc" -ne 0 ] || { [ $((2 * $1 + 10)) -le "$NOFILE" ] \
           && [ "$hs_err" != 0 -o "$dl_err" != 0 ]; }; then
        fail=1
    fi
}

# ------------------------------------------------------------------- origin
ulimit -n "$(ulimit -Hn)" 2>/dev/null || ulimit -n 65536 2>/dev/null
"${load_pin[@]}" python3 -I "$LOADGEN" origin --port "$ORIGIN_PORT" --workers "$WORKERS" \
    > /dev/null 2>&1 &
origin_pid=$!
wait_port "$ORIGIN_PORT" || { echo "el origin no levantó en $ORIGIN_PORT" >&2; exit 1; }

# --------------------------------------------------------------- cabecera
head_sha=$(git rev-parse --short HEAD 2>/dev/null || echo "?")
echo "# bench: $(uname -m), $ncpu CPUs, $(date -u +%Y-%m-%dT%H:%M:%SZ)"
echo
echo "- commit: $head_sha"
echo "- kernel: $(uname -sr); gcc: $(gcc --version 2>/dev/null | head -1); python: $(python3 --version)"
echo "- proxy: $BIN; descarga de $DURATION s por corrida; handshake con plazo de $HS_TIMEOUT s;" \
     "generador y origin con $WORKERS procesos; $REPS repeticiones intercaladas; $pin_desc"
echo "- ulimit -n: duro $(ulimit -Hn); proxy con $NOFILE en escala y buffer"
echo "- simultáneas y aceptadas salen de STATS e incluyen la conexión de prueba con la que se espera" \
     "a que el proxy levante; CPU del proxy en % de un core durante la descarga"
echo

# ==================================================================== escala
if [[ " $EXPERIMENTS " == *" escala "* ]]; then
    echo "## escala"
    echo
    echo "poll (actual) vs pselect ($OLD_SELECT) con \`ulimit -n\` $NOFILE y N clientes." \
         "Con pselect el techo es FD_SETSIZE (1024 fds, ~510 conexiones); con poll lo pone el ulimit."
    echo
    bins=("poll ($head_sha)|$BIN")
    if build_old "$OLD_SELECT"; then
        bins+=("pselect ($old_sha)|$old_bin")
    fi
    echo "| binario | ulimit -n | clientes | rep | simultáneas | aceptadas | handshake ok | errores handshake | errores descarga | throughput total (MB/s) | por conexión (MB/s) | RSS pico (MB) | CPU del proxy (%) | SIGTERM |"
    echo "|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|"
    for rep in $(seq 1 "$REPS"); do
        for entry in "${bins[@]}"; do
            label=${entry%%|*}; bin=${entry#*|}
            for n in $CLIENTS; do
                start_proxy "$bin" "$NOFILE" || continue
                measure_download "$n"
                echo "| $label | $NOFILE | $n | $rep | $maxc | $hist | $hs_ok | $hs_err | $dl_err | $total | $per | $hwm | $cpu | $sigterm |"
                [ "$bin" = "$BIN" ] && check_current "$n"
            done
        done
    done
    echo
fi

# ==================================================================== buffer
if [[ " $EXPERIMENTS " == *" buffer "* ]]; then
    echo "## buffer_size"
    echo
    echo "Binario actual con \`ulimit -n\` $NOFILE; antes de cada corrida \`SET buffer_size\` por el admin" \
         "(las conexiones nuevas toman el tamaño nuevo). Dos buffers por conexión: RSS crece con buffer_size × N."
    echo
    echo "| buffer_size | clientes | rep | simultáneas | handshake ok | errores handshake | errores descarga | throughput total (MB/s) | por conexión (MB/s) | RSS pico (MB) | CPU del proxy (%) | SIGTERM |"
    echo "|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|"
    for rep in $(seq 1 "$REPS"); do
        for n in $BUFFER_CLIENTS; do
            for b in $BUFFERS; do
                start_proxy "$BIN" "$NOFILE" || continue
                if ! admin set buffer_size "$b" > /dev/null; then
                    echo "<!-- SET buffer_size $b falló -->"
                    stop_proxy; fail=1; continue
                fi
                measure_download "$n"
                echo "| $b | $n | $rep | $maxc | $hs_ok | $hs_err | $dl_err | $total | $per | $hwm | $cpu | $sigterm |"
                check_current "$n"
            done
        done
    done
    echo
fi

# ==================================================================== emfile
if [[ " $EXPERIMENTS " == *" emfile "* ]]; then
    echo "## emfile"
    echo
    echo "\`ulimit -n 64\` y 80 clientes que mandan el hello y no cierran: ~55 entran y el resto espera en el" \
         "backlog. CPU del proxy durante 4 s con los fds agotados: sin la pausa del accept ($OLD_EMFILE)," \
         "\`accept\` falla con EMFILE en cada vuelta del selector."
    echo
    bins=("con pausa ($head_sha)|$BIN")
    if build_old "$OLD_EMFILE"; then
        bins+=("sin pausa ($old_sha)|$old_bin")
    fi
    echo "| binario | rep | respondidos | en backlog | fds del proxy | CPU del proxy (%) | SIGTERM |"
    echo "|---|---:|---:|---:|---:|---:|---|"
    for rep in $(seq 1 "$REPS"); do
        for entry in "${bins[@]}"; do
            label=${entry%%|*}; bin=${entry#*|}
            start_proxy "$bin" 64 || continue
            read -r answered backlog nfd cpu <<< "$("${load_pin[@]}" python3 -I "$LOADGEN" hold \
                --port "$PORT" --clients 80 --duration 4 --proxy-pid "$proxy_pid")"
            stop_proxy
            echo "| $label | $rep | ${answered:-?} | ${backlog:-?} | ${nfd:-?} | ${cpu:-?} | $sigterm |"
            [ "$bin" = "$BIN" ] && [ "$rc" -ne 0 ] && fail=1
        done
    done
    echo
fi

[ $fail -eq 0 ] && echo "== bench: todo ok" || echo "== bench: HUBO FALLAS"
exit $fail
