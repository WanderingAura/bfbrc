#!/usr/bin/env python3
"""Time each 1brc implementation across thread counts and graph time against threads.

Usage:
    python3 scripts/benchmark.py measurements.txt
    python3 scripts/benchmark.py measurements.txt --threads 1,2,4,8,16 --runs 10

Generate a measurements file first with build/create_measurements <rows>.

The binaries are built with CMake into build/ (Release flags are set per-target in
CMakeLists.txt). Pass --no-build to time whatever is already in the build directory.
"""

import argparse
import csv
import os
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent

# (binary name, label shown on the graph, line color, marker)
IMPLEMENTATIONS = [
    ("1brc_simd", "01 simd", "#2a78d6", "o"),
    ("1brc_no_dyn", "02 no chunks", "#eb6834", "s"),
    ("1brc_dyn", "03 chunked", "#1baf7a", "^"),
]

TEXT_PRIMARY = "#1a1a19"
TEXT_SECONDARY = "#5f5e5a"
GRID_COLOR = "#e4e3dd"


def build(build_dir: Path, cxx: str | None) -> None:
    env = os.environ.copy()
    if cxx:
        env["CXX"] = cxx
    build_dir.mkdir(parents=True, exist_ok=True)
    subprocess.run(["cmake", str(REPO_ROOT)], cwd=build_dir, env=env, check=True,
                   stdout=subprocess.DEVNULL)
    subprocess.run(["cmake", "--build", ".", "-j"], cwd=build_dir, env=env, check=True)


def default_thread_counts() -> list[int]:
    """Powers of two up to the number of CPUs, plus the CPU count itself."""
    cpus = os.cpu_count() or 1
    counts = []
    n = 1
    while n < cpus:
        counts.append(n)
        n *= 2
    counts.append(cpus)
    return counts


def run_binary(binary: Path, data_file: Path, threads: int, workdir: str) -> float:
    start = time.perf_counter()
    subprocess.run([str(binary), str(data_file), str(threads)], cwd=workdir, check=True,
                   stdout=subprocess.DEVNULL)
    return time.perf_counter() - start


def time_binary(binary: Path, data_file: Path, thread_counts: list[int], runs: int,
                warmup: int) -> dict[int, list[float]]:
    # The binaries write station_data.txt into their cwd, so run them somewhere disposable.
    with tempfile.TemporaryDirectory() as workdir:
        for _ in range(warmup):
            run_binary(binary, data_file, max(thread_counts), workdir)
        return {t: [run_binary(binary, data_file, t, workdir) for _ in range(runs)]
                for t in thread_counts}


def write_csv(results: dict[str, dict[int, list[float]]], output: Path) -> None:
    with open(output, "w", newline="") as f:
        writer = csv.writer(f)
        writer.writerow(["implementation", "threads", "mean_s", "min_s", "max_s"])
        for label, by_threads in results.items():
            for threads, times in by_threads.items():
                writer.writerow([label, threads, f"{statistics.mean(times):.4f}",
                                 f"{min(times):.4f}", f"{max(times):.4f}"])
    print(f"saved results to {output}")


def plot(results: dict[str, dict[int, list[float]]], data_file: Path, runs: int,
         output: Path) -> None:
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    from matplotlib.ticker import FixedLocator, NullLocator

    styles = {label: (color, marker) for _, label, color, marker in IMPLEMENTATIONS}
    fig, ax = plt.subplots(figsize=(8, 4.8), dpi=150)

    # nudge each series sideways a little so overlapping error bars stay readable
    offsets = [1.0 + 0.03 * (i - (len(results) - 1) / 2) for i in range(len(results))]
    all_threads = sorted({t for by_threads in results.values() for t in by_threads})

    for (label, by_threads), offset in zip(results.items(), offsets):
        color, marker = styles[label]
        threads = list(by_threads)
        means = [statistics.mean(t) for t in by_threads.values()]
        lows = [m - min(t) for m, t in zip(means, by_threads.values())]
        highs = [max(t) - m for m, t in zip(means, by_threads.values())]
        ax.errorbar([t * offset for t in threads], means, yerr=[lows, highs], label=label,
                    color=color, marker=marker, markersize=6, linewidth=2,
                    elinewidth=1.2, capsize=3, zorder=3)

    size_gb = data_file.stat().st_size / 1e9
    ax.set_title(f"1brc wall time vs threads — {data_file.name} ({size_gb:.2f} GB), "
                 f"mean of {runs} runs", loc="left", fontsize=11, color=TEXT_PRIMARY)
    ax.set_xscale("log", base=2)
    ax.xaxis.set_major_locator(FixedLocator(all_threads))
    ax.xaxis.set_minor_locator(NullLocator())
    ax.set_xticklabels([str(t) for t in all_threads])
    ax.set_xlabel("threads", color=TEXT_SECONDARY)
    ax.set_ylabel("seconds (lower is better)", color=TEXT_SECONDARY)
    ax.set_ylim(bottom=0)
    ax.grid(True, color=GRID_COLOR, linewidth=0.8, zorder=0)
    ax.tick_params(colors=TEXT_SECONDARY, length=0)
    for side in ("top", "right", "left"):
        ax.spines[side].set_visible(False)
    ax.spines["bottom"].set_color(GRID_COLOR)
    ax.legend(frameon=False, labelcolor=TEXT_PRIMARY)
    ax.text(0, -0.17, "error bars show min–max across runs", transform=ax.transAxes,
            fontsize=8, color=TEXT_SECONDARY)

    fig.tight_layout()
    fig.savefig(output)
    print(f"saved graph to {output}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("data_file", type=Path, help="measurements file to process")
    parser.add_argument("--threads", type=lambda s: [int(t) for t in s.split(",")],
                        default=default_thread_counts(),
                        help="comma-separated thread counts (default: powers of two up to "
                             "the CPU count, plus the CPU count)")
    parser.add_argument("--runs", type=int, default=5,
                        help="timed runs per implementation and thread count")
    parser.add_argument("--warmup", type=int, default=1,
                        help="untimed runs first, so the file is in the page cache")
    parser.add_argument("--build-dir", type=Path, default=REPO_ROOT / "build")
    parser.add_argument("--cxx", default="clang++", help="compiler for the CMake build")
    parser.add_argument("--no-build", action="store_true", help="skip the CMake build")
    parser.add_argument("--output", type=Path, default=Path("benchmark.png"),
                        help="graph path; the results are also saved next to it as .csv")
    args = parser.parse_args()

    data_file = args.data_file.resolve()
    if not data_file.is_file():
        parser.error(f"{data_file} does not exist (create one with build/create_measurements <rows>)")
    if any(t < 1 or t > 256 for t in args.threads):
        parser.error("thread counts must be between 1 and 256")
    thread_counts = sorted(set(args.threads))

    if not args.no_build:
        build(args.build_dir, args.cxx)

    results = {}
    for binary_name, label, _, _ in IMPLEMENTATIONS:
        binary = args.build_dir / binary_name
        if not binary.exists():
            print(f"skipping {label}: {binary} not found", file=sys.stderr)
            continue
        print(label)
        results[label] = time_binary(binary, data_file, thread_counts, args.runs, args.warmup)
        for threads, times in results[label].items():
            print(f"  {threads:>3} threads  mean {statistics.mean(times):.3f}s  "
                  f"min {min(times):.3f}s  max {max(times):.3f}s")

    if not results:
        print("no binaries were timed", file=sys.stderr)
        return 1

    write_csv(results, args.output.with_suffix(".csv"))
    plot(results, data_file, args.runs, args.output)
    return 0


if __name__ == "__main__":
    sys.exit(main())
