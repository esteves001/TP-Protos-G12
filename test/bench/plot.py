#!/usr/bin/env python3
# plot.py - gráficos para el informe a partir del markdown de bench.sh.
#
# Uso: test/bench/plot.py docs/bench/resultados-vm.md [-o docs/bench] [--format svg,pdf]
#
# Lee las secciones `## escala`, `## buffer_size` y `## emfile` (las que
# haya), agrupa las repeticiones (mediana, mínimo y máximo) y escribe un
# archivo por sección: <prefijo>-escala.<fmt>, <prefijo>-buffer.<fmt>,
# <prefijo>-emfile.<fmt>, donde <prefijo> es el nombre del .md sin
# extensión. Además imprime en stdout una tabla markdown con las medianas,
# para pegar en el informe.
#
# Necesita matplotlib (no es dependencia del repo: se corre en la máquina
# de quien arma el informe, p. ej. en un venv: pip install matplotlib).
import argparse
import math
import os
import re
import statistics
import sys

try:
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    from matplotlib.ticker import LogLocator, NullFormatter
except ImportError:
    sys.exit("falta matplotlib: python3 -m venv venv && venv/bin/pip install matplotlib")

# Paleta categórica en orden fijo (azul, naranja, aqua, amarillo, magenta).
PALETTE = ["#2a78d6", "#eb6834", "#1baf7a", "#eda100", "#e87ba4"]
INK = "#1f1f1f"
MUTED = "#6b6b6b"
GRID = "#e3e3e0"


# ------------------------------------------------------------------ parsing
def parse_markdown(path):
    """Devuelve {nombre de sección: [filas]}; cada fila es {columna: valor}."""
    sections, current, header = {}, None, None
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.rstrip("\n")
            m = re.match(r"^## (\S+)", line)
            if m:
                current, header = m.group(1), None
                sections[current] = []
                continue
            if current is None or not line.startswith("|"):
                continue
            cells = [c.strip() for c in line.strip().strip("|").split("|")]
            if header is None:
                header = cells
            elif all(re.fullmatch(r":?-+:?", c) for c in cells):
                continue
            elif len(cells) == len(header):
                sections[current].append(dict(zip(header, cells)))
    return sections


def num(value):
    try:
        return float(value)
    except (TypeError, ValueError):
        return math.nan


def col(rows, name):
    """Nombre exacto o el primero que empiece así (las unidades van entre paréntesis)."""
    if not rows:
        return name
    for k in rows[0]:
        if k == name or k.startswith(name):
            return k
    raise KeyError("no hay una columna '%s' en %s" % (name, list(rows[0])))


def summarize(rows, keys, metrics):
    """Agrupa por `keys` y, por métrica, devuelve (mediana, min, max) de las repeticiones."""
    groups = {}
    for r in rows:
        groups.setdefault(tuple(r[k] for k in keys), []).append(r)
    out = []
    for key, rs in groups.items():
        entry = dict(zip(keys, key))
        for m in metrics:
            vals = [num(r[m]) for r in rs if not math.isnan(num(r[m]))]
            entry[m] = (statistics.median(vals), min(vals), max(vals)) if vals else None
        entry["_n"] = len(rs)
        out.append(entry)
    return out


# ------------------------------------------------------------------- estilo
def style():
    plt.rcParams.update({
        "font.size": 9,
        "axes.edgecolor": MUTED,
        "axes.labelcolor": INK,
        "axes.titlesize": 10,
        "axes.titleweight": "bold",
        "axes.titlecolor": INK,
        "axes.spines.top": False,
        "axes.spines.right": False,
        "axes.grid": True,
        "grid.color": GRID,
        "grid.linewidth": 0.6,
        "axes.axisbelow": True,
        "xtick.color": MUTED,
        "xtick.labelsize": 8,
        "ytick.labelsize": 8,
        "ytick.color": MUTED,
        "lines.linewidth": 1.6,
        "lines.markersize": 5,
        "legend.frameon": False,
        "legend.fontsize": 8,
        "figure.dpi": 150,
        "savefig.bbox": "tight",
    })


def plot_series(ax, x, stats, color, label, marker="o"):
    """Línea de medianas con banda min–max."""
    med = [s[0] for s in stats]
    lo = [s[1] for s in stats]
    hi = [s[2] for s in stats]
    ax.fill_between(x, lo, hi, color=color, alpha=0.15, linewidth=0)
    ax.plot(x, med, color=color, marker=marker, label=label,
            markeredgecolor="white", markeredgewidth=1)


def log_x(ax, values):
    """Eje log con un tick por valor medido; se omite la etiqueta de los que
    quedarían a menos de ~0.22 décadas del anterior (750 junto a 500 y 1000)."""
    ax.set_xscale("log")
    labels, last = [], None
    for v in values:
        if last is None or math.log10(v) - math.log10(last) >= 0.22:
            labels.append("%d" % v)
            last = v
        else:
            labels.append("")
    ax.set_xticks(values)
    ax.set_xticklabels(labels)
    ax.xaxis.set_minor_locator(LogLocator(subs=()))
    ax.xaxis.set_minor_formatter(NullFormatter())


def label_order(labels):
    """Binario actual primero (azul), el viejo después (naranja)."""
    def rank(l):
        l = l.lower()
        return 0 if l.startswith(("poll", "con pausa")) else 1
    return sorted(dict.fromkeys(labels), key=rank)


def reps(summ):
    n = max(r["_n"] for r in summ)
    return "%d corrida%s" % (n, "" if n == 1 else "s")


def save(fig, prefix, name, formats):
    for fmt in formats:
        path = "%s-%s.%s" % (prefix, name, fmt)
        fig.savefig(path)
        print("->", path, file=sys.stderr)
    plt.close(fig)


def md_table(title, keys, rows, metrics):
    print("### %s (mediana de %d repeticiones)\n" % (title, max(r["_n"] for r in rows)))
    print("| " + " | ".join(keys + metrics) + " |")
    print("|" + "|".join("---:" if k not in ("binario",) else "---" for k in keys + metrics) + "|")
    for r in rows:
        cells = [str(r[k]) for k in keys]
        for m in metrics:
            cells.append("-" if r[m] is None else ("%g" % r[m][0]))
        print("| " + " | ".join(cells) + " |")
    print()


# ------------------------------------------------------------------- escala
def plot_escala(rows, prefix, formats):
    c_bin, c_n = col(rows, "binario"), col(rows, "clientes")
    # "handshake ok" y no "simultáneas" de STATS: el binario con pselect crea
    # la conexión (cuenta en max_concurrent) y la cierra enseguida si no la
    # puede registrar; lo que ven los clientes es el REP 00.
    metrics = [col(rows, "handshake ok"), col(rows, "throughput total"),
               col(rows, "CPU del proxy"), col(rows, "RSS pico")]
    summ = summarize(rows, [c_bin, c_n], metrics)
    labels = label_order(r[c_bin] for r in summ)
    ns = sorted({int(num(r[c_n])) for r in summ})

    fig, axes = plt.subplots(2, 2, figsize=(10.5, 6.4))
    titles = ["Conexiones atendidas a la vez", "Throughput total",
              "CPU del proxy durante la descarga", "Memoria (RSS pico)"]
    ylabels = ["conexiones", "MB/s", "% de un core", "MB"]
    for ax, metric, title, ylabel in zip(axes.flat, metrics, titles, ylabels):
        if metric == metrics[0]:
            ax.plot(ns, ns, color=MUTED, linestyle=":", linewidth=1, label="una por cliente")
        for i, label in enumerate(labels):
            pts = sorted((int(num(r[c_n])), r[metric]) for r in summ
                         if r[c_bin] == label and r[metric] is not None)
            if pts:
                plot_series(ax, [p[0] for p in pts], [p[1] for p in pts],
                            PALETTE[i], label.split(" (")[0])
        log_x(ax, ns)
        ax.set_title(title, loc="left")
        ax.set_ylabel(ylabel)
        ax.set_xlabel("clientes")
        ax.set_ylim(bottom=0)
        if metric == metrics[2]:
            ax.set_ylim(0, 110)
    axes.flat[0].legend(loc="upper left")
    fig.suptitle("Escala: poll vs pselect (ulimit -n %s, mediana y rango de %s)"
                 % (rows[0][col(rows, "ulimit")], reps(summ)),
                 x=0.01, ha="left", fontsize=10, color=INK)
    fig.tight_layout()
    save(fig, prefix, "escala", formats)
    md_table("escala", [c_bin, c_n], sorted(summ, key=lambda r: (r[c_bin], int(num(r[c_n])))),
             metrics)


# ------------------------------------------------------------------- buffer
def plot_buffer(rows, prefix, formats):
    c_b, c_n = col(rows, "buffer_size"), col(rows, "clientes")
    metrics = [col(rows, "throughput total"), col(rows, "RSS pico"), col(rows, "CPU del proxy")]
    summ = summarize(rows, [c_n, c_b], metrics)
    ns = sorted({int(num(r[c_n])) for r in summ})
    bs = sorted({int(num(r[c_b])) for r in summ})

    fig, axes = plt.subplots(1, 2, figsize=(10.5, 3.6))
    for ax, metric, title, ylabel in zip(axes, metrics[:2],
                                         ["Throughput total", "Memoria (RSS pico)"],
                                         ["MB/s", "MB"]):
        for i, n in enumerate(ns):
            pts = sorted((int(num(r[c_b])), r[metric]) for r in summ
                         if int(num(r[c_n])) == n and r[metric] is not None)
            if pts:
                plot_series(ax, [p[0] for p in pts], [p[1] for p in pts],
                            PALETTE[i], "%d cliente%s" % (n, "" if n == 1 else "s"))
        log_x(ax, bs)
        ax.set_title(title, loc="left")
        ax.set_xlabel("buffer_size (bytes)")
        ax.set_ylabel(ylabel)
        ax.set_ylim(bottom=0)
        ax.axvline(4096, color=MUTED, linestyle=":", linewidth=1)
    axes[0].text(4096, axes[0].get_ylim()[1] * 0.97, " default", color=MUTED,
                 fontsize=8, va="top")
    axes[0].legend(loc="lower right")
    fig.suptitle("buffer_size: throughput y memoria (mediana y rango de %s)" % reps(summ),
                 x=0.01, ha="left", fontsize=10, color=INK)
    fig.tight_layout()
    save(fig, prefix, "buffer", formats)
    md_table("buffer_size", [c_n, c_b],
             sorted(summ, key=lambda r: (int(num(r[c_n])), int(num(r[c_b])))), metrics)


# ------------------------------------------------------------------- emfile
def plot_emfile(rows, prefix, formats):
    c_bin = col(rows, "binario")
    metrics = [col(rows, "CPU del proxy"), col(rows, "respondidos"), col(rows, "en backlog"),
               col(rows, "fds del proxy")]
    summ = summarize(rows, [c_bin], metrics)
    labels = label_order(r[c_bin] for r in summ)
    by = {r[c_bin]: r for r in summ}

    fig, ax = plt.subplots(figsize=(4.6, 3.2))
    for i, label in enumerate(labels):
        s = by[label][metrics[0]]
        if s is None:
            continue
        med, lo, hi = s
        ax.bar(i, med, width=0.55, color=PALETTE[i], linewidth=0)
        ax.errorbar(i, med, yerr=[[med - lo], [hi - med]], color=INK, capsize=3, linewidth=1)
        ax.text(i, med + 3, "%.0f %%" % med, ha="center", color=INK, fontsize=9)
    ax.set_xticks(range(len(labels)))
    ax.set_xticklabels([l.split(" (")[0] for l in labels], color=INK)
    ax.set_ylim(0, 115)
    ax.set_ylabel("% de un core")
    ax.set_title("CPU del proxy con los fds agotados (ulimit -n 64, 80 clientes)", loc="left")
    ax.grid(axis="x", visible=False)
    fig.tight_layout()
    save(fig, prefix, "emfile", formats)
    md_table("emfile", [c_bin], summ, metrics)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("markdown")
    ap.add_argument("-o", "--outdir", default=None,
                    help="carpeta de salida (default: la del .md)")
    ap.add_argument("--format", default="svg,pdf", help="formatos separados por coma")
    args = ap.parse_args()

    sections = parse_markdown(args.markdown)
    outdir = args.outdir or os.path.dirname(os.path.abspath(args.markdown))
    prefix = os.path.join(outdir, os.path.splitext(os.path.basename(args.markdown))[0])
    formats = [f.strip() for f in args.format.split(",") if f.strip()]
    style()

    plotted = 0
    for name, fn in (("escala", plot_escala), ("buffer_size", plot_buffer),
                     ("emfile", plot_emfile)):
        rows = sections.get(name)
        if rows:
            fn(rows, prefix, formats)
            plotted += 1
        else:
            print("sin datos para", name, file=sys.stderr)
    if not plotted:
        sys.exit("no encontré ninguna sección con tabla en %s" % args.markdown)


if __name__ == "__main__":
    main()
