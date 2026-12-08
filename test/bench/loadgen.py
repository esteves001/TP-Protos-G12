#!/usr/bin/env python3
# loadgen.py - origin y generador de carga para test/bench/bench.sh.
#
# Tres modos (uno por invocación):
#
#   origin   --port P --workers W
#       Origin TCP local: W procesos con SO_REUSEPORT. Cada conexión espera
#       un byte y después manda bloques de 64 KB hasta que el otro lado
#       cierre. No termina solo: bench.sh lo mata.
#
#   download --port P --origin O --clients N --workers W --duration D
#            --hs-timeout T --proxy-pid PID
#       N clientes SOCKS (sin auth) hacen CONNECT a 127.0.0.1:O por el proxy,
#       con T segundos de plazo (los que no reciben REP 00 cuentan como error
#       de handshake). Cuando todos terminaron (barrera), los que conectaron
#       piden datos a la vez y leen durante D segundos. Mide la CPU del proxy
#       (usuario + sistema, /proc/PID/stat) solo durante la descarga.
#       Imprime una línea: "<hs ok> <hs err> <dl err> <bytes> <cpu %>".
#
#   hold     --port P --clients N --duration D --proxy-pid PID
#       N clientes abren la conexión, mandan el hello y la dejan abierta.
#       Tras 1 s cuenta cuántos recibieron respuesta (los demás esperan en el
#       backlog porque al proxy no le quedan fds) y mide la CPU del proxy
#       durante D segundos con las conexiones así. Imprime:
#       "<respondidos> <sin respuesta> <fds del proxy> <cpu %>".
#
# Es el generador de test/e2e/stress.sh, sacado a un archivo y con el modo
# `hold'. Linux solamente (/proc). Solo biblioteca estándar.
import argparse
import asyncio
import multiprocessing as mp
import os
import select
import socket
import struct
import sys
import time

HZ = os.sysconf("SC_CLK_TCK")


def proxy_cpu(pid):
    """Ticks de CPU (usuario + sistema) del proceso y el instante de lectura."""
    with open("/proc/%d/stat" % pid) as f:
        fields = f.read().rsplit(")", 1)[1].split()
    return int(fields[11]) + int(fields[12]), time.monotonic()


def cpu_percent(c0, t0, c1, t1):
    return 100.0 * (c1 - c0) / HZ / (t1 - t0)


def proxy_fds(pid):
    try:
        return len(os.listdir("/proc/%d/fd" % pid))
    except OSError:
        return -1


# ------------------------------------------------------------------ origin
def origin(args):
    chunk = b"x" * 65536

    async def serve(r, w):
        try:
            await r.readexactly(1)
            while True:
                w.write(chunk)
                await w.drain()
        except (OSError, asyncio.IncompleteReadError):
            pass
        finally:
            w.close()

    def run():
        s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
        s.bind(("127.0.0.1", args.port))
        s.listen(4096)

        async def main():
            srv = await asyncio.start_server(serve, sock=s)
            async with srv:
                await srv.serve_forever()

        asyncio.run(main())

    for _ in range(args.workers - 1):
        if os.fork() == 0:
            run()
            os._exit(0)
    run()


# ---------------------------------------------------------------- download
def download(args):
    request = (b"\x05\x01\x00"
               + b"\x05\x01\x00\x01\x7f\x00\x00\x01" + struct.pack("!H", args.origin))

    def worker(count, barrier, out):
        async def handshake(sem):
            async with sem:  # no más de 64 connects en vuelo por proceso
                r, w = await asyncio.open_connection("127.0.0.1", args.port)
            try:
                w.write(request)
                rep = await r.readexactly(12)  # 05 00 + 05 00 00 01 IP PORT
                if rep[:4] != b"\x05\x00\x05\x00":
                    raise OSError("rep %s" % rep.hex())
            except BaseException:
                w.close()
                raise
            return r, w

        async def fetch(r, w, end):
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
                        return got, True  # cerró antes de tiempo
                    got += len(b)
                return got, False
            except OSError:
                return got, True
            finally:
                w.close()

        async def main():
            sem = asyncio.Semaphore(64)
            tasks = [asyncio.ensure_future(handshake(sem)) for _ in range(count)]
            done, pending = await asyncio.wait(tasks, timeout=args.hs_timeout)
            for t in pending:
                t.cancel()
            conns = [t.result() for t in done
                     if not t.cancelled() and t.exception() is None]
            hs_err = count - len(conns)
            await asyncio.get_running_loop().run_in_executor(None, barrier.wait)
            end = time.monotonic() + args.duration
            res = await asyncio.gather(*(fetch(r, w, end) for r, w in conns))
            out.put((len(conns), hs_err,
                     sum(1 for _, e in res if e), sum(b for b, _ in res)))
            await asyncio.sleep(0)

        asyncio.run(main())

    workers = max(1, min(args.workers, args.clients))
    counts = [args.clients // workers + (1 if i < args.clients % workers else 0)
              for i in range(workers)]
    # fork explícito: desde Python 3.14 el default en Linux es forkserver
    ctx = mp.get_context("fork")
    # el padre también pasa la barrera: así mide la CPU del proxy solo
    # durante la descarga (todos los handshakes ya terminaron)
    barrier, out = ctx.Barrier(workers + 1), ctx.Queue()
    ps = [ctx.Process(target=worker, args=(c, barrier, out)) for c in counts]
    for p in ps:
        p.start()
    barrier.wait()
    c0, t0 = proxy_cpu(args.proxy_pid)
    tot = [0, 0, 0, 0]
    for _ in ps:
        for i, v in enumerate(out.get()):
            tot[i] += v
    try:
        c1, t1 = proxy_cpu(args.proxy_pid)
        cpu = "%.0f" % cpu_percent(c0, t0, c1, t1)
    except OSError:
        cpu = "?"  # el proxy murió durante la descarga
    for p in ps:
        p.join()
    print(*tot, cpu)


# -------------------------------------------------------------------- hold
def hold(args):
    cs = []
    for _ in range(args.clients):
        try:
            c = socket.create_connection(("127.0.0.1", args.port), timeout=2)
        except OSError:
            continue
        c.setblocking(False)
        try:
            c.sendall(b"\x05\x01\x00")
        except OSError:
            pass
        cs.append(c)
    time.sleep(1.0)
    answered = sum(1 for c in cs if select.select([c], [], [], 0)[0])
    try:
        c0, t0 = proxy_cpu(args.proxy_pid)
        time.sleep(args.duration)
        c1, t1 = proxy_cpu(args.proxy_pid)
        cpu = "%.0f" % cpu_percent(c0, t0, c1, t1)
    except OSError:
        cpu = "?"
    print(answered, len(cs) - answered, proxy_fds(args.proxy_pid), cpu)
    for c in cs:
        c.close()


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="mode", required=True)

    o = sub.add_parser("origin")
    o.add_argument("--port", type=int, required=True)
    o.add_argument("--workers", type=int, default=1)
    o.set_defaults(fn=origin)

    d = sub.add_parser("download")
    d.add_argument("--port", type=int, required=True)
    d.add_argument("--origin", type=int, required=True)
    d.add_argument("--clients", type=int, required=True)
    d.add_argument("--workers", type=int, default=1)
    d.add_argument("--duration", type=float, default=5)
    d.add_argument("--hs-timeout", type=float, default=10)
    d.add_argument("--proxy-pid", type=int, required=True)
    d.set_defaults(fn=download)

    h = sub.add_parser("hold")
    h.add_argument("--port", type=int, required=True)
    h.add_argument("--clients", type=int, required=True)
    h.add_argument("--duration", type=float, default=4)
    h.add_argument("--proxy-pid", type=int, required=True)
    h.set_defaults(fn=hold)

    args = ap.parse_args()
    args.fn(args)


if __name__ == "__main__":
    main()
