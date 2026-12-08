# Mediciones para el informe (`test/bench/`)

Tres experimentos que justifican decisiones de diseño, con repeticiones:

| Experimento | Decisión que justifica | Gráfico |
|---|---|---|
| `escala` | `poll` en vez de `pselect` (Etapa 6, paso 1); techo del thread único; memoria lineal | conexiones atendidas, throughput, CPU y RSS vs clientes, binario actual vs último con `pselect` (`d2ccc10`) |
| `buffer_size` | default 4096 y rango 1024–65536 de `buffer_size` | throughput y RSS vs `buffer_size` para 1, 100 y 500 clientes |
| `emfile` | pausar el accept ante `EMFILE`/`ENFILE` (Etapa 6, paso 3) | CPU del proxy con los fds agotados, con y sin la pausa (`0f3a346`) |

## Cómo se generan

En la VM (Linux, desde un clon de git: los binarios viejos se compilan en un `git worktree`):

```sh
make
test/bench/bench.sh bin/socks5d 1080 > docs/bench/resultados-$(uname -m).md    # ~20 min
```

Después, en cualquier máquina con matplotlib (no es dependencia del repo). Los gráficos no se versionan
(`.gitignore`): se regeneran del `.md` cuando hacen falta.

```sh
python3 -m venv venv && venv/bin/pip install matplotlib
venv/bin/python test/bench/plot.py docs/bench/resultados-aarch64.md             # -> *-escala.svg/pdf, *-buffer.*, *-emfile.*
```

`plot.py` imprime además las medianas en markdown, para pegar en el informe. Cada fila del `.md` de
`bench.sh` es una corrida (columna `rep`); la mediana y el rango min–max los calcula `plot.py`.
Diseño, variables y método: cabecera de `test/bench/bench.sh`.

## Para correrlo en la VM (instrucciones para Claude Code)

Objetivo: generar `docs/bench/resultados-aarch64.md` y dejarlo commiteado en esta rama. No tocar código del
servidor. Pasos, en orden, desde la raíz del repo:

1. `git pull` y `make clean && make`. Sin `warning:` ni `error:`.
2. Elegir el puerto: `ss -ltn | grep -E ':(1080|8080|18080)\b'`. Si alguno está ocupado, usar base `2080`
   (el bench usa `puerto`, `puerto+7000` para el admin y `puerto+17000` para el origin).
3. Correr, en segundo plano o con `nohup` (tarda ~20 min; si la sesión SSH se corta, se pierde):
   ```sh
   test/bench/bench.sh bin/socks5d 2080 > docs/bench/resultados-$(uname -m).md 2> /tmp/bench.err
   ```
   No correr nada más pesado en la VM mientras tanto (los números miden la máquina).
4. Al terminar, revisar:
   - última línea del `.md`: `== bench: todo ok`. Si dice `HUBO FALLAS`, buscar filas con `FALLA (` en la
     columna SIGTERM o errores en el binario actual (`poll (...)`, `con pausa (...)`) y los comentarios
     `<!-- ... -->` intercalados: ahí queda el stderr del proxy y por qué se omitió algo.
   - `/tmp/bench.err` vacío (o solo mensajes de `make` de los worktrees).
   - las tres secciones (`## escala`, `## buffer_size`, `## emfile`) con tablas completas: 2 binarios × 8
     puntos × 3 reps = 48 filas en escala, 7 × 3 × 3 = 63 en buffer_size, 2 × 3 = 6 en emfile.
   - en `escala`, las filas `pselect (d2ccc10)` con 750 o más clientes **deben** tener errores de
     handshake (es el techo de `FD_SETSIZE`); las de `poll` no.
   - en `emfile`, `sin pausa` cerca de 100 % de CPU y `con pausa` cerca de 0.
   - `git worktree list` muestra solo el repo (los worktrees temporales se borran solos).
5. Si falló por entorno (`el origin no levantó` → falta `python3`; `el proxy no levantó` → puerto ocupado;
   `git worktree add ... falló` → el clon no tiene ese commit, hacer `git fetch --unshallow` o
   `git fetch origin main`), corregir y repetir desde el paso 3. Si falló por código, **no arreglar**:
   anotar la salida completa y avisar.
6. Commitear solo el resultado: `git add docs/bench/resultados-*.md && git commit -m "bench: resultados en la
   VM aarch64" && git push`. Los gráficos se generan fuera de la VM con `plot.py`.

Reportar: `uname -m`, `nproc`, `ulimit -n`, puerto usado, duración, la última línea del `.md` y cualquier
comentario `<!-- -->` que haya quedado en el archivo.
