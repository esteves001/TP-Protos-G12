# bench: aarch64, 2 CPUs, 2026-11-27T01:58:44Z

- commit: a18da1d
- kernel: Linux 7.0.0-43-generic; gcc: gcc (Ubuntu 15.2.0-16ubuntu1) 15.2.0; python: Python 3.14.4
- proxy: bin/socks5d; descarga de 5 s por corrida; handshake con plazo de 10 s; generador y origin con 2 procesos; 3 repeticiones intercaladas; proxy en la CPU 0; generador y origin en 1-1
- ulimit -n: duro 524288; proxy con 4096 en escala y buffer
- simultáneas y aceptadas salen de STATS e incluyen la conexión de prueba con la que se espera a que el proxy levante; CPU del proxy en % de un core durante la descarga

## escala

poll (actual) vs pselect (d2ccc10) con `ulimit -n` 4096 y N clientes. Con pselect el techo es FD_SETSIZE (1024 fds, ~510 conexiones); con poll lo pone el ulimit.

| binario | ulimit -n | clientes | rep | simultáneas | aceptadas | handshake ok | errores handshake | errores descarga | throughput total (MB/s) | por conexión (MB/s) | RSS pico (MB) | CPU del proxy (%) | SIGTERM |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| poll (a18da1d) | 4096 | 1 | 1 | 1 | 2 | 1 | 0 | 0 | 1374.6 | 1374.63 | 1.7 | 83 | 0 |
| poll (a18da1d) | 4096 | 10 | 1 | 10 | 11 | 10 | 0 | 0 | 1205.7 | 120.57 | 1.8 | 73 | 0 |
| poll (a18da1d) | 4096 | 100 | 1 | 100 | 101 | 100 | 0 | 0 | 1433.2 | 14.33 | 2.6 | 82 | 0 |
| poll (a18da1d) | 4096 | 250 | 1 | 250 | 251 | 250 | 0 | 0 | 1371.4 | 5.49 | 4.2 | 88 | 0 |
| poll (a18da1d) | 4096 | 500 | 1 | 500 | 501 | 500 | 0 | 0 | 521.8 | 1.04 | 7.4 | 84 | 0 |
| poll (a18da1d) | 4096 | 750 | 1 | 750 | 751 | 750 | 0 | 0 | 314.2 | 0.42 | 9.8 | 76 | 0 |
| poll (a18da1d) | 4096 | 1000 | 1 | 1000 | 1001 | 1000 | 0 | 0 | 235.4 | 0.24 | 11.1 | 71 | 0 |
| poll (a18da1d) | 4096 | 2000 | 1 | 2000 | 2001 | 2000 | 0 | 0 | 315.5 | 0.16 | 21.2 | 82 | 0 |
| pselect (d2ccc10) | 4096 | 1 | 1 | 1 | 2 | 1 | 0 | 0 | 1508.5 | 1508.53 | 1.7 | 89 | 0 |
| pselect (d2ccc10) | 4096 | 10 | 1 | 10 | 11 | 10 | 0 | 0 | 2234.3 | 223.43 | 1.8 | 89 | 0 |
| pselect (d2ccc10) | 4096 | 100 | 1 | 100 | 101 | 100 | 0 | 0 | 1793.2 | 17.93 | 4.5 | 88 | 0 |
| pselect (d2ccc10) | 4096 | 250 | 1 | 250 | 251 | 250 | 0 | 0 | 1403.2 | 5.61 | 5.2 | 89 | 0 |
| pselect (d2ccc10) | 4096 | 500 | 1 | 500 | 501 | 500 | 0 | 0 | 726.1 | 1.45 | 7.7 | 89 | 0 |
| pselect (d2ccc10) | 4096 | 750 | 1 | 522 | 751 | 509 | 241 | 0 | 568.5 | 1.12 | 6.7 | 88 | 0 |
| pselect (d2ccc10) | 4096 | 1000 | 1 | 527 | 1001 | 507 | 493 | 0 | 578.5 | 1.14 | 7.7 | 89 | 0 |
| pselect (d2ccc10) | 4096 | 2000 | 1 | ? | ? | 510 | 1490 | 0 | 533.2 | 1.05 | 8.4 | 90 | 0 |
| poll (a18da1d) | 4096 | 1 | 2 | 1 | 2 | 1 | 0 | 0 | 1537.1 | 1537.06 | 1.7 | 90 | 0 |
| poll (a18da1d) | 4096 | 10 | 2 | 10 | 11 | 10 | 0 | 0 | 2169.8 | 216.98 | 1.8 | 90 | 0 |
| poll (a18da1d) | 4096 | 100 | 2 | 100 | 101 | 100 | 0 | 0 | 1731.1 | 17.31 | 4.4 | 89 | 0 |
| poll (a18da1d) | 4096 | 250 | 2 | 250 | 251 | 250 | 0 | 0 | 1403.1 | 5.61 | 5.0 | 89 | 0 |
| poll (a18da1d) | 4096 | 500 | 2 | 500 | 501 | 500 | 0 | 0 | 497.1 | 0.99 | 6.5 | 85 | 0 |
| poll (a18da1d) | 4096 | 750 | 2 | 750 | 751 | 750 | 0 | 0 | 278.9 | 0.37 | 10.4 | 70 | 0 |
| poll (a18da1d) | 4096 | 1000 | 2 | 1000 | 1001 | 1000 | 0 | 0 | 251.3 | 0.25 | 11.9 | 71 | 0 |
| poll (a18da1d) | 4096 | 2000 | 2 | 2000 | 2001 | 2000 | 0 | 0 | 317.6 | 0.16 | 21.1 | 82 | 0 |
| pselect (d2ccc10) | 4096 | 1 | 2 | 1 | 2 | 1 | 0 | 0 | 1552.6 | 1552.56 | 1.7 | 88 | 0 |
| pselect (d2ccc10) | 4096 | 10 | 2 | 10 | 11 | 10 | 0 | 0 | 1975.8 | 197.58 | 1.7 | 80 | 0 |
| pselect (d2ccc10) | 4096 | 100 | 2 | 100 | 101 | 100 | 0 | 0 | 1801.0 | 18.01 | 4.0 | 87 | 0 |
| pselect (d2ccc10) | 4096 | 250 | 2 | 250 | 251 | 250 | 0 | 0 | 1450.0 | 5.80 | 5.1 | 88 | 0 |
| pselect (d2ccc10) | 4096 | 500 | 2 | 500 | 501 | 500 | 0 | 0 | 609.2 | 1.22 | 7.1 | 85 | 0 |
| pselect (d2ccc10) | 4096 | 750 | 2 | 529 | 751 | 494 | 256 | 0 | 548.3 | 1.11 | 7.1 | 89 | 0 |
| pselect (d2ccc10) | 4096 | 1000 | 2 | 514 | 1001 | 509 | 491 | 0 | 469.7 | 0.92 | 7.1 | 83 | 0 |
| pselect (d2ccc10) | 4096 | 2000 | 2 | ? | ? | 510 | 1490 | 0 | 570.7 | 1.12 | 7.5 | 89 | 0 |
| poll (a18da1d) | 4096 | 1 | 3 | 1 | 2 | 1 | 0 | 0 | 1615.8 | 1615.79 | 1.7 | 89 | 0 |
| poll (a18da1d) | 4096 | 10 | 3 | 10 | 11 | 10 | 0 | 0 | 2160.1 | 216.01 | 1.8 | 90 | 0 |
| poll (a18da1d) | 4096 | 100 | 3 | 100 | 101 | 100 | 0 | 0 | 1643.3 | 16.43 | 2.6 | 86 | 0 |
| poll (a18da1d) | 4096 | 250 | 3 | 250 | 251 | 250 | 0 | 0 | 1179.4 | 4.72 | 5.3 | 80 | 0 |
| poll (a18da1d) | 4096 | 500 | 3 | 500 | 501 | 500 | 0 | 0 | 598.8 | 1.20 | 7.7 | 82 | 0 |
| poll (a18da1d) | 4096 | 750 | 3 | 750 | 751 | 750 | 0 | 0 | 291.5 | 0.39 | 9.3 | 81 | 0 |
| poll (a18da1d) | 4096 | 1000 | 3 | 1000 | 1001 | 1000 | 0 | 0 | 302.2 | 0.30 | 12.3 | 78 | 0 |
| poll (a18da1d) | 4096 | 2000 | 3 | 2000 | 2001 | 2000 | 0 | 0 | 271.0 | 0.14 | 19.9 | 79 | 0 |
| pselect (d2ccc10) | 4096 | 1 | 3 | 1 | 2 | 1 | 0 | 0 | 1515.8 | 1515.76 | 1.7 | 88 | 0 |
| pselect (d2ccc10) | 4096 | 10 | 3 | 10 | 11 | 10 | 0 | 0 | 2060.4 | 206.04 | 1.8 | 88 | 0 |
| pselect (d2ccc10) | 4096 | 100 | 3 | 100 | 101 | 100 | 0 | 0 | 1820.3 | 18.20 | 3.7 | 89 | 0 |
| pselect (d2ccc10) | 4096 | 250 | 3 | 250 | 251 | 250 | 0 | 0 | 1337.1 | 5.35 | 5.7 | 87 | 0 |
| pselect (d2ccc10) | 4096 | 500 | 3 | 500 | 501 | 500 | 0 | 0 | 585.0 | 1.17 | 7.3 | 86 | 0 |
| pselect (d2ccc10) | 4096 | 750 | 3 | ? | ? | 510 | 240 | 0 | 466.1 | 0.91 | 6.7 | 85 | 0 |
| pselect (d2ccc10) | 4096 | 1000 | 3 | 571 | 1001 | 506 | 494 | 0 | 561.2 | 1.11 | 8.8 | 91 | 0 |
| pselect (d2ccc10) | 4096 | 2000 | 3 | ? | ? | 510 | 1490 | 0 | 545.9 | 1.07 | 7.1 | 86 | 0 |

## buffer_size

Binario actual con `ulimit -n` 4096; antes de cada corrida `SET buffer_size` por el admin (las conexiones nuevas toman el tamaño nuevo). Dos buffers por conexión: RSS crece con buffer_size × N.

| buffer_size | clientes | rep | simultáneas | handshake ok | errores handshake | errores descarga | throughput total (MB/s) | por conexión (MB/s) | RSS pico (MB) | CPU del proxy (%) | SIGTERM |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| 1024 | 1 | 1 | 1 | 1 | 0 | 0 | 533.6 | 533.60 | 1.7 | 92 | 0 |
| 2048 | 1 | 1 | 1 | 1 | 0 | 0 | 931.6 | 931.61 | 1.7 | 91 | 0 |
| 4096 | 1 | 1 | 1 | 1 | 0 | 0 | 1591.6 | 1591.61 | 1.7 | 90 | 0 |
| 8192 | 1 | 1 | 1 | 1 | 0 | 0 | 2254.1 | 2254.10 | 1.7 | 74 | 0 |
| 16384 | 1 | 1 | 1 | 1 | 0 | 0 | 3624.9 | 3624.90 | 3.6 | 73 | 0 |
| 32768 | 1 | 1 | 1 | 1 | 0 | 0 | 3513.2 | 3513.17 | 1.7 | 57 | 0 |
| 65536 | 1 | 1 | 1 | 1 | 0 | 0 | 3529.4 | 3529.40 | 1.8 | 49 | 0 |
| 1024 | 100 | 1 | 100 | 100 | 0 | 0 | 667.3 | 6.67 | 2.0 | 89 | 0 |
| 2048 | 100 | 1 | 100 | 100 | 0 | 0 | 1129.0 | 11.29 | 2.2 | 89 | 0 |
| 4096 | 100 | 1 | 100 | 100 | 0 | 0 | 1662.3 | 16.62 | 4.4 | 88 | 0 |
| 8192 | 100 | 1 | 100 | 100 | 0 | 0 | 1956.2 | 19.56 | 4.1 | 87 | 0 |
| 16384 | 100 | 1 | 100 | 100 | 0 | 0 | 1993.3 | 19.93 | 4.9 | 81 | 0 |
| 32768 | 100 | 1 | 100 | 100 | 0 | 0 | 2393.3 | 23.93 | 8.4 | 79 | 0 |
| 65536 | 100 | 1 | 100 | 100 | 0 | 0 | 2416.1 | 24.16 | 9.7 | 69 | 0 |
| 1024 | 500 | 1 | 500 | 500 | 0 | 0 | 290.0 | 0.58 | 4.4 | 88 | 0 |
| 2048 | 500 | 1 | 500 | 500 | 0 | 0 | 735.2 | 1.47 | 6.0 | 90 | 0 |
| 4096 | 500 | 1 | 500 | 500 | 0 | 0 | 571.3 | 1.14 | 6.4 | 90 | 0 |
| 8192 | 500 | 1 | 500 | 500 | 0 | 0 | 471.1 | 0.94 | 10.6 | 84 | 0 |
| 16384 | 500 | 1 | 500 | 500 | 0 | 0 | 731.2 | 1.46 | 18.6 | 78 | 0 |
| 32768 | 500 | 1 | 500 | 500 | 0 | 0 | 891.1 | 1.78 | 34.5 | 68 | 0 |
| 65536 | 500 | 1 | 500 | 500 | 0 | 0 | 1046.8 | 2.09 | 36.9 | 63 | 0 |
| 1024 | 1 | 2 | 1 | 1 | 0 | 0 | 497.5 | 497.54 | 1.7 | 89 | 0 |
| 2048 | 1 | 2 | 1 | 1 | 0 | 0 | 931.3 | 931.33 | 3.7 | 91 | 0 |
| 4096 | 1 | 2 | 1 | 1 | 0 | 0 | 1489.0 | 1488.98 | 1.7 | 89 | 0 |
| 8192 | 1 | 2 | 1 | 1 | 0 | 0 | 2690.3 | 2690.34 | 1.7 | 89 | 0 |
| 16384 | 1 | 2 | 1 | 1 | 0 | 0 | 3608.7 | 3608.71 | 1.7 | 73 | 0 |
| 32768 | 1 | 2 | 1 | 1 | 0 | 0 | 3576.0 | 3575.98 | 1.8 | 56 | 0 |
| 65536 | 1 | 2 | 1 | 1 | 0 | 0 | 3538.9 | 3538.86 | 1.8 | 50 | 0 |
| 1024 | 100 | 2 | 100 | 100 | 0 | 0 | 712.1 | 7.12 | 2.0 | 89 | 0 |
| 2048 | 100 | 2 | 100 | 100 | 0 | 0 | 1146.7 | 11.47 | 4.2 | 89 | 0 |
| 4096 | 100 | 2 | 100 | 100 | 0 | 0 | 1761.4 | 17.61 | 2.6 | 88 | 0 |
| 8192 | 100 | 2 | 100 | 100 | 0 | 0 | 1995.2 | 19.95 | 4.2 | 87 | 0 |
| 16384 | 100 | 2 | 100 | 100 | 0 | 0 | 2252.3 | 22.52 | 5.7 | 85 | 0 |
| 32768 | 100 | 2 | 100 | 100 | 0 | 0 | 2341.2 | 23.41 | 8.3 | 78 | 0 |
| 65536 | 100 | 2 | 100 | 100 | 0 | 0 | 2303.5 | 23.03 | 8.7 | 66 | 0 |
| 1024 | 500 | 2 | 500 | 500 | 0 | 0 | 331.6 | 0.66 | 4.0 | 90 | 0 |
| 2048 | 500 | 2 | 500 | 500 | 0 | 0 | 740.3 | 1.48 | 4.7 | 90 | 0 |
| 4096 | 500 | 2 | 500 | 500 | 0 | 0 | 507.3 | 1.01 | 8.2 | 89 | 0 |
| 8192 | 500 | 2 | 500 | 500 | 0 | 0 | 601.6 | 1.20 | 10.9 | 82 | 0 |
| 16384 | 500 | 2 | 500 | 500 | 0 | 0 | 891.0 | 1.78 | 18.1 | 82 | 0 |
| 32768 | 500 | 2 | 500 | 500 | 0 | 0 | 1025.9 | 2.05 | 34.3 | 71 | 0 |
| 65536 | 500 | 2 | 500 | 500 | 0 | 0 | 1012.6 | 2.03 | 36.8 | 66 | 0 |
| 1024 | 1 | 3 | 1 | 1 | 0 | 0 | 519.9 | 519.90 | 1.7 | 91 | 0 |
| 2048 | 1 | 3 | 1 | 1 | 0 | 0 | 944.1 | 944.06 | 1.7 | 92 | 0 |
| 4096 | 1 | 3 | 1 | 1 | 0 | 0 | 1657.3 | 1657.34 | 1.7 | 90 | 0 |
| 8192 | 1 | 3 | 1 | 1 | 0 | 0 | 2766.3 | 2766.26 | 1.7 | 90 | 0 |
| 16384 | 1 | 3 | 1 | 1 | 0 | 0 | 3488.9 | 3488.93 | 1.7 | 73 | 0 |
| 32768 | 1 | 3 | 1 | 1 | 0 | 0 | 3586.1 | 3586.07 | 1.8 | 57 | 0 |
| 65536 | 1 | 3 | 1 | 1 | 0 | 0 | 2315.2 | 2315.18 | 1.8 | 36 | 0 |
| 1024 | 100 | 3 | 100 | 100 | 0 | 0 | 705.2 | 7.05 | 2.0 | 90 | 0 |
| 2048 | 100 | 3 | 100 | 100 | 0 | 0 | 1160.3 | 11.60 | 2.2 | 89 | 0 |
| 4096 | 100 | 3 | 100 | 100 | 0 | 0 | 1658.0 | 16.58 | 4.0 | 88 | 0 |
| 8192 | 100 | 3 | 100 | 100 | 0 | 0 | 1918.0 | 19.18 | 4.8 | 87 | 0 |
| 16384 | 100 | 3 | 100 | 100 | 0 | 0 | 2315.2 | 23.15 | 5.7 | 86 | 0 |
| 32768 | 100 | 3 | 100 | 100 | 0 | 0 | 2247.1 | 22.47 | 8.0 | 76 | 0 |
| 65536 | 100 | 3 | 100 | 100 | 0 | 0 | 2329.9 | 23.30 | 8.7 | 67 | 0 |
| 1024 | 500 | 3 | 500 | 500 | 0 | 0 | 341.4 | 0.68 | 4.3 | 90 | 0 |
| 2048 | 500 | 3 | 500 | 500 | 0 | 0 | 584.0 | 1.17 | 4.6 | 90 | 0 |
| 4096 | 500 | 3 | 500 | 500 | 0 | 0 | 591.4 | 1.18 | 8.0 | 88 | 0 |
| 8192 | 500 | 3 | 500 | 500 | 0 | 0 | 517.0 | 1.03 | 10.3 | 79 | 0 |
| 16384 | 500 | 3 | 500 | 500 | 0 | 0 | 812.0 | 1.62 | 18.8 | 82 | 0 |
| 32768 | 500 | 3 | 500 | 500 | 0 | 0 | 966.0 | 1.93 | 34.7 | 67 | 0 |
| 65536 | 500 | 3 | 500 | 500 | 0 | 0 | 1028.4 | 2.06 | 37.8 | 67 | 0 |

## emfile

`ulimit -n 64` y 80 clientes que mandan el hello y no cierran: ~55 entran y el resto espera en el backlog. CPU del proxy durante 4 s con los fds agotados: sin la pausa del accept (0f3a346), `accept` falla con EMFILE en cada vuelta del selector.

| binario | rep | respondidos | en backlog | fds del proxy | CPU del proxy (%) | SIGTERM |
|---|---:|---:|---:|---:|---:|---|
| con pausa (a18da1d) | 1 | 58 | 22 | 64 | 0 | 0 |
| sin pausa (0f3a346) | 1 | 58 | 22 | 64 | 92 | 0 |
| con pausa (a18da1d) | 2 | 58 | 22 | 64 | 0 | 0 |
| sin pausa (0f3a346) | 2 | 58 | 22 | 64 | 92 | 0 |
| con pausa (a18da1d) | 3 | 58 | 22 | 64 | 0 | 0 |
| sin pausa (0f3a346) | 3 | 58 | 22 | 64 | 92 | 0 |

== bench: todo ok

## Lectura

**Entorno.** Esta corrida fue con la VM en **2 CPUs** (la de `docs/stress-resultados.md` tenía 6): el proxy
solo en la CPU 0 y el generador más el origin apretados en la CPU 1. Por eso la CPU del proxy queda en
85–90 % y nunca en 100 %: en los puntos con muchas conexiones (poll con 750–1000: 71–76 %) el que no da
abasto es el generador, no el proxy, y el throughput ahí es una cota inferior. Las conclusiones de
conexiones, memoria y EMFILE no dependen de eso; la curva de throughput con N ≥ 500 conviene repetirla con
la VM en 4 o 6 CPUs (`EXPERIMENTS=escala`, ~10 min). El reloj de la VM estaba atrasado (la cabecera dice
2026-11-27; la corrida fue el 2026-12-08).

**escala: `poll` vs `pselect`.** Con `ulimit -n 4096`, el binario con `pselect` atiende como mucho
**507–510 conexiones** aunque lleguen 750, 1000 o 2000 (las demás no reciben el REP 00 en 10 s: techo de
`FD_SETSIZE` = 1024 fds, 2 por conexión); con `poll`, **750, 1000 y 2000 de 2000**, sin un solo error en
las 3 repeticiones. Con 2000 clientes el binario viejo ni siquiera contesta `STATS` (celdas `?`): la
sesión de admin tampoco consigue un fd < 1024. La memoria crece lineal, ~10 KB por conexión (21 MB con
2000; `pselect` se queda en ~7,5 MB porque nunca pasa de 510).

Costo: a igual cantidad de conexiones, `pselect` rinde entre 5 y 15 % más que `poll` (100 clientes:
1801 vs 1643 MB/s; 500: 609 vs 522). Es consistente con que cada vuelta de `poll` arma y recorre un
arreglo de N entradas, mientras que `select` recorre un bitmap fijo de 1024 bits; el binario actual además
hace más trabajo por vuelta (sweep de plazos, timeouts de inactividad). Por encima de 510 la comparación
de throughput no es directa: `pselect` reparte entre 510 conexiones (1,1 MB/s cada una) lo que `poll`
reparte entre 750–2000 (0,16–0,4 MB/s cada una), y el generador de 1 core carga más con `poll`. Para el
informe: `poll` cuesta ≲ 15 % de throughput con ≤ 500 conexiones y elimina el techo; la consigna pide
500 simultáneas y con `pselect` el margen era de 10 conexiones.

**buffer_size.** Con 1 cliente el throughput crece casi lineal con el buffer hasta 16 KB (520 → 930 →
1590 → 2690 → 3610 MB/s: ×1,7 por duplicación) y después se aplana en ~3,5 GB/s con la CPU del proxy
bajando a 50 %: ahí el límite es el generador. Con 100 clientes la rodilla está entre 8 y 16 KB (4 KB:
1662, 8 KB: 1956, 16 KB: 2252, 32 KB: 2341 MB/s) y el RSS pasa de 4 a 5,7 MB. Con 500 clientes la curva
no es monótona (2 KB: 735, 4 KB: 571, 8 KB: 517, luego 812 / 966 / 1028 con 16 / 32 / 64 KB), los rangos
se solapan y el proxy está por debajo de 90 % de CPU: es la zona donde el generador de 1 core manda, así
que esos puntos no sirven para ordenar tamaños cercanos. Lo que sí es claro: el RSS con 500 conexiones va
de 4,3 MB (1 KB) a 37 MB (64 KB), ×8,6, mientras el throughput como mucho se triplica. (El RSS con 64 KB
no llega a los 64 MB nominales porque cuenta páginas tocadas: bajo carga `recv` rara vez llena el buffer.)

Lectura para el default: 4096 triplica el throughput de 1024 sin costo de memoria medible, y queda en el
tramo donde cada duplicación todavía paga; 8–16 KB darían +20–35 % con pocas conexiones a cambio de 2–4×
la memoria por conexión con muchas. Con estos datos no se justifica cambiarlo; sí justifican que sea
configurable en caliente (`SET buffer_size`): pocas conexiones grandes → subirlo; muchas → dejarlo.

**emfile.** Con 64 fds y 80 clientes, en las 3 repeticiones entran 58, quedan 22 en el backlog y el proxy
tiene sus 64 fds ocupados en los dos binarios. Sin la pausa del accept el proxy gasta **92 %** de un core
sin hacer nada (`accept` → `EMFILE` → el pasivo sigue listo → otra vuelta); con la pausa, **0 %**.
