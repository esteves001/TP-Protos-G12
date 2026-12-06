# Resultados del stress test

Generados con `test/e2e/stress.sh` (diseño y criterios en `docs/etapa6.md` §1.7). Cada fila es una corrida
con un proxy nuevo arrancado con ese `ulimit -n`: N clientes SOCKS (sin auth) hacen el handshake con 10 s de
plazo y, cuando todos terminaron, descargan a la vez durante 5 s desde un origin local. `buffer_size` por
defecto (4096). Todo por loopback; el generador y el origin (Python, un proceso por CPU) corren en la misma
máquina que el proxy.

Columnas: **simultáneas** = `max_concurrent_connections` del proxy (por `STATS`); **aceptadas** =
`historic_connections` (las dos incluyen la conexión de prueba con la que el script espera a que el proxy
levante); **errores handshake** = clientes sin REP 00 en 10 s; **errores descarga** = conexiones cortadas
antes de tiempo; **throughput** = bytes recibidos por los clientes / 5 s; **RSS pico** = `VmHWM` del proxy;
**CPU** = uso del proxy durante la descarga, en % de un core (es un solo thread: 100 % es su techo).

## Corrida de referencia: VM aarch64

Ubuntu 26.04, 6 CPUs, 5,3 GB de RAM, gcc 15.2.0. Sesión con `ulimit -n` 1024 (duro 524288). Comando:
`test/e2e/stress.sh bin/socks5d 3080` (rama `etapa-6`).

```
# stress: aarch64, 6 CPUs, 2026-12-06T21:14:53Z
# proxy bin/socks5d, buffer_size por defecto, descarga de 5 s por corrida, handshake con plazo de 10 s, generador y origin con 6 procesos
```

| ulimit -n | clientes | simultáneas (max_concurrent) | aceptadas (historic) | handshake ok | errores handshake | errores descarga | throughput total (MB/s) | por conexión (MB/s) | RSS pico (MB) | CPU del proxy en la descarga | SIGTERM |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| 1024 | 1 | 1 | 2 | 1 | 0 | 0 | 1099.9 | 1099.89 | 1.7 | 97 % | 0 |
| 1024 | 10 | 10 | 11 | 10 | 0 | 0 | 1548.4 | 154.84 | 1.7 | 100 % | 0 |
| 1024 | 100 | 100 | 101 | 100 | 0 | 0 | 570.7 | 5.71 | 2.6 | 98 % | 0 |
| 1024 | 500 | 500 | 501 | 500 | 0 | 0 | 348.4 | 0.70 | 6.5 | 97 % | 0 |
| 1024 | 1000 | 510 | 601 | 509 | 491 | 0 | 252.4 | 0.50 | 6.8 | 95 % | 0 |
| 1024 | 2000 | 510 | 639 | 509 | 1491 | 0 | 396.6 | 0.78 | 8.2 | 96 % | 0 |
| 4096 | 1 | 1 | 2 | 1 | 0 | 0 | 1211.2 | 1211.16 | 1.7 | 97 % | 0 |
| 4096 | 10 | 10 | 11 | 10 | 0 | 0 | 1517.8 | 151.78 | 1.8 | 98 % | 0 |
| 4096 | 100 | 100 | 101 | 100 | 0 | 0 | 1454.5 | 14.54 | 2.6 | 99 % | 0 |
| 4096 | 500 | 500 | 501 | 500 | 0 | 0 | 470.1 | 0.94 | 7.5 | 97 % | 0 |
| 4096 | 1000 | 1000 | 1001 | 1000 | 0 | 0 | 493.6 | 0.49 | 12.7 | 99 % | 0 |
| 4096 | 2000 | 2000 | 2001 | 2000 | 0 | 0 | 333.5 | 0.17 | 20.0 | 67 % | 0 |
| 524288 | 1 | 1 | 2 | 1 | 0 | 0 | 2008.0 | 2008.03 | 1.7 | 97 % | 0 |
| 524288 | 10 | 10 | 11 | 10 | 0 | 0 | 1310.6 | 131.06 | 1.8 | 99 % | 0 |
| 524288 | 100 | 100 | 101 | 100 | 0 | 0 | 1340.9 | 13.41 | 4.0 | 98 % | 0 |
| 524288 | 500 | 500 | 501 | 500 | 0 | 0 | 578.3 | 1.16 | 8.1 | 98 % | 0 |
| 524288 | 1000 | 1000 | 1001 | 1000 | 0 | 0 | 517.9 | 0.52 | 11.4 | 99 % | 0 |
| 524288 | 2000 | 2000 | 2001 | 2000 | 0 | 0 | 324.6 | 0.16 | 21.3 | 67 % | 0 |

`== stress: todo ok`

## Corrida en x86_64 (contenedor Ubuntu 25.04 emulado con Rosetta en la Mac)

gcc 14.2.0, 10 CPUs. Mismo comando con puerto 1080. Los números absolutos no son comparables con la VM
(emulación, otra CPU), pero la forma de la curva sí.

```
# proxy bin/socks5d, buffer_size por defecto, descarga de 5 s por corrida, handshake con plazo de 10 s, generador y origin con 10 procesos

```

|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| 1024 | 1 | 1 | 2 | 1 | 0 | 0 | 2354.6 | 2354.58 | 5.1 | 100 % | 0 |
| 1024 | 10 | 10 | 11 | 10 | 0 | 0 | 2035.4 | 203.54 | 5.1 | 100 % | 0 |
| 1024 | 100 | 100 | 101 | 100 | 0 | 0 | 1849.7 | 18.50 | 6.0 | 100 % | 0 |
| 1024 | 500 | 500 | 501 | 500 | 0 | 0 | 731.4 | 1.46 | 9.6 | 98 % | 0 |
| 1024 | 1000 | 503 | 1001 | 501 | 499 | 0 | 753.5 | 1.50 | 9.6 | 98 % | 0 |
| 1024 | 2000 | 503 | 2001 | 501 | 1499 | 0 | 822.4 | 1.64 | 9.6 | 99 % | 0 |
| 4096 | 1 | 1 | 2 | 1 | 0 | 0 | 2110.4 | 2110.35 | 5.1 | 100 % | 0 |
| 4096 | 10 | 10 | 11 | 10 | 0 | 0 | 1905.4 | 190.54 | 5.2 | 100 % | 0 |
| 4096 | 100 | 100 | 101 | 100 | 0 | 0 | 1672.4 | 16.72 | 6.0 | 99 % | 0 |
| 4096 | 500 | 500 | 501 | 500 | 0 | 0 | 683.8 | 1.37 | 9.6 | 97 % | 0 |
| 4096 | 1000 | 1000 | 1001 | 1000 | 0 | 0 | 399.9 | 0.40 | 14.2 | 96 % | 0 |
| 4096 | 2000 | 2000 | 2001 | 2000 | 0 | 0 | 299.4 | 0.15 | 23.3 | 91 % | 0 |
| 524288 | 1 | 1 | 2 | 1 | 0 | 0 | 1410.8 | 1410.77 | 5.1 | 100 % | 0 |
| 524288 | 10 | 10 | 11 | 10 | 0 | 0 | 1650.0 | 165.00 | 5.2 | 100 % | 0 |
| 524288 | 100 | 100 | 101 | 100 | 0 | 0 | 1496.3 | 14.96 | 6.0 | 99 % | 0 |
| 524288 | 500 | 500 | 501 | 500 | 0 | 0 | 427.9 | 0.86 | 9.6 | 98 % | 0 |
| 524288 | 1000 | 1000 | 1001 | 1000 | 0 | 0 | 507.9 | 0.51 | 14.2 | 98 % | 0 |
| 524288 | 2000 | 2000 | 2001 | 2000 | 0 | 0 | 263.7 | 0.13 | 23.3 | 92 % | 0 |


`== stress: todo ok`

## Lectura

**¿Cuál es la máxima cantidad de conexiones simultáneas?** La pone el límite de fds del proceso, no el
proxy: cada conexión usa 2 fds (cliente y origin) y el proxy ~10 propios (stdin/out/err, pasivos SOCKS y
admin, self-pipe, la sesión de admin del `STATS`).

- Con `ulimit -n 1024`: **~510 conexiones** en la VM (503 en el contenedor, donde Rosetta ocupa algunos
  fds). Cumple los 500 que pide la consigna (§1.1) sin errores, con poco margen. Con 1000 y 2000 clientes
  entran esas ~510; el resto espera en el backlog del socket pasivo y no completa el handshake en los
  10 s (los "errores de handshake"). Ninguna conexión ya establecida se corta, el proxy no consume CPU de
  más esperando fds (el `accept` se pausa, paso 3) y termina con 0.
- Con `ulimit -n 4096` y 524288: **2000 de 2000** simultáneas sin errores, en las dos arquitecturas. El
  techo de `select` (1024 fds, ~500 conexiones) ya no está (paso 1). Con 4096 el límite teórico es ~2040.
  No se probó más allá de 2000.
- Memoria: el RSS pico crece lineal, ~10 KB por conexión (dos buffers de 4 KB más el `struct socks5`): unos
  20 MB con 2000 conexiones en la VM. No acumula datos (los buffers son fijos).

**¿Cómo se degrada el throughput?** El total baja a medida que crecen las conexiones, y el reparto por
conexión cae más rápido que 1/N:

- 1 a 100 clientes: entre ~1,1 y ~2 GB/s totales en la VM (con dispersión, ver abajo) y ~1,5–2,3 GB/s en
  el contenedor.
- 500 clientes: ~350–580 MB/s en la VM y ~430–730 MB/s en el contenedor: una caída de 3 a 4 veces.
- 2000 clientes: ~325–335 MB/s en la VM (0,16 MB/s por conexión) y ~265–300 MB/s en el contenedor.

Durante la descarga el proxy está entre 95 y 100 % de un core en casi todas las corridas: el cuello es el
proxy, que atiende todo desde un solo thread. Es la consecuencia directa del diseño que pide la consigna
(un thread, I/O multiplexada). Dos causas de que el total baje con N, que son hipótesis (no se perfiló):
cada vuelta de `poll` cuesta O(N) (armar el arreglo y que el kernel lo recorra), y con cientos de
conexiones los buffers y los `struct socks5` (~10 KB cada uno, 5 MB con 500) dejan de entrar en la caché.
Con 2000 clientes en la VM la CPU del proxy baja a 67 %: ahí el que no da abasto es el generador (6
procesos de Python para 2000 conexiones en la misma VM), así que ese número es una cota inferior.

**Dispersión:** las corridas comparten la máquina con el generador y el origin, y los resultados con pocas
conexiones varían bastante entre corridas iguales (en la VM, 100 clientes dio 571 MB/s con `ulimit -n`
1024 y 1455 MB/s con 4096; el límite de fds no influye cuando sobran). Para el informe conviene leer la
forma de la curva y los números de conexiones, que son exactos, más que el throughput de una fila suelta.

**Fairness:** no se midió la distribución por conexión (mínimo y máximo), solo el promedio. Ningún cliente
quedó con la descarga cortada (0 errores de descarga en todas las corridas).
