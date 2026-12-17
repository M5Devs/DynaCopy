#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""DynaCopy reproducible benchmark runner.

The runner creates three disposable workloads, runs DynaCopy and the native
baseline tools available on the host, verifies the resulting trees, and prints
a Markdown table suitable for the README.

Examples:
    python3 benchmarks/run_benchmarks.py --quick
    python3 benchmarks/run_benchmarks.py --size-mb 1024 --cache warm
    python3 benchmarks/run_benchmarks.py --workloads mixed,large --repeat 2
"""

from __future__ import annotations

import argparse
import os
import platform
import random
import shutil
import stat
import subprocess
import sys
import tempfile
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Callable, List, Optional, Sequence, Tuple

MIB = 1024 * 1024
KIB = 1024


@dataclass
class Workload:
    key: str
    title: str
    description: str
    path: Path
    files: int
    bytes: int


@dataclass
class Tool:
    key: str
    label: str
    command: Callable[[Path, Path], List[str]]
    creates_destination: bool = True
    success_codes: Tuple[int, ...] = (0,)


@dataclass
class Result:
    workload: str
    tool: str
    elapsed: float
    total_bytes: int
    returncode: int
    note: str


def log(message: str) -> None:
    print(message, file=sys.stderr, flush=True)


def remove_tree(path: Path) -> None:
    """Remove a tree, including read-only files created on Windows."""

    def on_error(func: Callable[..., None], target: str, _exc: object) -> None:
        try:
            os.chmod(target, stat.S_IWRITE | stat.S_IREAD | stat.S_IEXEC)
            func(target)
        except OSError:
            pass

    if path.exists():
        shutil.rmtree(path, onerror=on_error)


def count_tree(root: Path) -> Tuple[int, int]:
    files = 0
    total = 0
    for directory, _dirs, names in os.walk(root):
        for name in names:
            path = Path(directory) / name
            try:
                total += path.stat().st_size
                files += 1
            except OSError:
                pass
    return files, total


def random_bytes(rng: random.Random, size: int) -> bytes:
    try:
        return rng.randbytes(size)
    except AttributeError:  # Python < 3.9
        return rng.getrandbits(size * 8).to_bytes(size, "little")


def write_repeated(path: Path, size: int, block: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    remaining = size
    with path.open("wb") as stream:
        while remaining > 0:
            chunk = block[: min(len(block), remaining)]
            stream.write(chunk)
            remaining -= len(chunk)


def generate_small_files(root: Path, count: int, seed: int = 1234) -> None:
    rng = random.Random(seed)
    block = random_bytes(rng, 8 * KIB)
    for index in range(count):
        directory = root / f"d{index % 40:02d}" / f"s{(index // 40) % 12:02d}"
        size = 1 + (index * 7919 + seed) % (8 * KIB)
        write_repeated(directory / f"file-{index:05d}.bin", size, block)
    empty = root / "empty"
    empty.mkdir(parents=True, exist_ok=True)
    for index in range(5):
        (empty / f"empty-{index}.txt").write_bytes(b"")


def generate_mixed_tree(root: Path, target_bytes: int, seed: int = 5678) -> None:
    rng = random.Random(seed)
    block = random_bytes(rng, MIB)
    text_block = (
        b"// DynaCopy benchmark source\n"
        b"#include <cstdint>\n"
        b"static constexpr int kValue = 42;\n"
        b"int main() { return kValue; }\n"
    )
    categories = ["src", "include", "assets", "bin", "docs", "tests"]
    written = 0
    index = 0
    while written < target_bytes:
        category = categories[index % len(categories)]
        directory = root / category / f"group-{index % 9:02d}"
        directory.mkdir(parents=True, exist_ok=True)
        if index % 4 == 0:
            size = min(64 * KIB, max(1, target_bytes - written))
            data = text_block
            path = directory / f"source-{index:04d}.cpp"
        else:
            size = min(1 * MIB + (index * 131071) % (2 * MIB),
                       max(1, target_bytes - written))
            data = block
            path = directory / f"asset-{index:04d}.bin"
        write_repeated(path, size, data)
        written += size
        index += 1


def generate_large_file(root: Path, size_mb: int, seed: int = 9012) -> None:
    rng = random.Random(seed)
    block = random_bytes(rng, MIB)
    write_repeated(root / "large.bin", size_mb * MIB, block)


def make_workloads(workdir: Path, args: argparse.Namespace) -> List[Workload]:
    workloads: List[Workload] = []
    selected = {item.strip() for item in args.workloads.split(",") if item.strip()}
    small_count = args.small_files if args.small_files is not None else (
        250 if args.quick else 3000
    )
    mixed_mb = args.mixed_mb if args.mixed_mb is not None else (
        8 if args.quick else 160
    )
    large_mb = args.size_mb if args.size_mb is not None else (
        32 if args.quick else 768
    )

    if "small" in selected:
        path = workdir / "small-files"
        path.mkdir(parents=True, exist_ok=True)
        log(f"generating small-files workload ({small_count} files)...")
        generate_small_files(path, small_count)
        files, total = count_tree(path)
        workloads.append(
            Workload(
                "small",
                "Small-Files Storm",
                f"{small_count} tiny files (1-8 KiB) in nested folders",
                path,
                files,
                total,
            )
        )

    if "mixed" in selected:
        path = workdir / "mixed-tree"
        path.mkdir(parents=True, exist_ok=True)
        log(f"generating mixed-tree workload (~{mixed_mb} MiB)...")
        generate_mixed_tree(path, mixed_mb * MIB)
        files, total = count_tree(path)
        workloads.append(
            Workload(
                "mixed",
                "Mixed Project Tree",
                "source, text, test and binary files",
                path,
                files,
                total,
            )
        )

    if "large" in selected:
        path = workdir / "large-file"
        path.mkdir(parents=True, exist_ok=True)
        log(f"generating large-file workload ({large_mb} MiB)...")
        generate_large_file(path, large_mb)
        files, total = count_tree(path)
        workloads.append(
            Workload(
                "large",
                "Large Sequential File",
                f"single {large_mb} MiB file",
                path,
                files,
                total,
            )
        )
    return workloads


def warm_source(path: Path) -> None:
    for directory, _dirs, names in os.walk(path):
        for name in names:
            try:
                with (Path(directory) / name).open("rb") as stream:
                    while stream.read(MIB):
                        pass
            except OSError:
                pass


def drop_caches(mode: str) -> str:
    """Best-effort cache control. Returns a short note for the report."""
    if mode == "none":
        return "cache not controlled"
    if mode == "warm":
        return "source warmed before each run"
    if sys.platform.startswith("linux") and hasattr(os, "geteuid") and os.geteuid() == 0:
        try:
            subprocess.run(["sync"], check=False, stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL)
            with open("/proc/sys/vm/drop_caches", "w", encoding="ascii") as stream:
                stream.write("3\n")
            return "page cache dropped (root)"
        except OSError:
            pass
    if sys.platform == "darwin" and shutil.which("purge"):
        try:
            subprocess.run(["purge"], check=False, stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL)
            return "purge attempted"
        except OSError:
            pass
    return "cold cache requested; OS refused or is unsupported"


def find_dynacopy(explicit: Optional[str]) -> Path:
    if explicit:
        candidate = Path(explicit).expanduser()
        if candidate.is_file():
            return candidate.resolve()
        raise SystemExit(f"dynacopy binary not found: {explicit}")
    names = ["dynacopy.exe", "dynacopy"] if sys.platform.startswith("win") else ["dynacopy"]
    roots = [
        Path("build"),
        Path("build") / "Release",
        Path("build-release"),
        Path("build-release") / "Release",
        Path("build-m6"),
        Path("build-m6") / "Release",
        Path("."),
    ]
    for root in roots:
        for name in names:
            candidate = root / name
            if candidate.is_file():
                return candidate.resolve()
    found = shutil.which("dynacopy")
    if found:
        return Path(found)
    raise SystemExit("dynacopy binary not found; pass --dynacopy PATH")


def tool_available(name: str) -> bool:
    return shutil.which(name) is not None


def baseline_tools() -> List[Tool]:
    tools: List[Tool] = []
    if sys.platform.startswith("win"):
        if tool_available("robocopy"):
            tools.append(
                Tool(
                    "robocopy",
                    "robocopy",
                    lambda source, dest: [
                        "robocopy",
                        str(source),
                        str(dest),
                        "/E",
                        "/NFL",
                        "/NDL",
                        "/NJH",
                        "/NJS",
                        "/NP",
                        "/R:2",
                        "/W:1",
                    ],
                    success_codes=(0, 1, 2, 3, 4, 5, 6, 7),
                )
            )
    else:
        if tool_available("cp"):
            tools.append(
                Tool(
                    "cp",
                    "cp -R",
                    lambda source, dest: ["cp", "-R", str(source), str(dest)],
                )
            )
        if tool_available("rsync"):
            tools.append(
                Tool(
                    "rsync",
                    "rsync -a",
                    lambda source, dest: [
                        "rsync",
                        "-a",
                        str(source) + os.sep,
                        str(dest) + os.sep,
                    ],
                    creates_destination=False,
                )
            )
    return tools


def run_command(command: Sequence[str], timeout: int) -> Tuple[int, float, str]:
    started = time.perf_counter()
    try:
        completed = subprocess.run(
            list(command),
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            timeout=timeout,
            check=False,
        )
        elapsed = time.perf_counter() - started
        return completed.returncode, elapsed, completed.stdout or ""
    except subprocess.TimeoutExpired:
        elapsed = time.perf_counter() - started
        return 124, elapsed, "timed out"
    except OSError as exc:
        elapsed = time.perf_counter() - started
        return 127, elapsed, str(exc)


def verify_copy(source: Workload, destination: Path) -> None:
    source_files, source_bytes = count_tree(source.path)
    dest_files, dest_bytes = count_tree(destination)
    if source_files != dest_files or source_bytes != dest_bytes:
        raise RuntimeError(
            f"copy verification failed for {source.key}: "
            f"{dest_files}/{dest_bytes} != {source_files}/{source_bytes}"
        )


def run_tool(
    workload: Workload,
    tool: Tool,
    destination: Path,
    args: argparse.Namespace,
    cache_mode: str,
) -> Result:
    destination.parent.mkdir(parents=True, exist_ok=True)
    remove_tree(destination)
    if not tool.creates_destination:
        destination.mkdir(parents=True, exist_ok=True)
    if cache_mode == "warm":
        warm_source(workload.path)
    note_parts = []
    if cache_mode == "cold":
        note_parts.append(drop_caches("cold"))
    best_elapsed = float("inf")
    best_returncode = 0
    for iteration in range(args.repeat):
        command = tool.command(workload.path, destination)
        log("  running " + " ".join(command))
        returncode, elapsed, output = run_command(command, args.timeout)
        if returncode not in tool.success_codes:
            log(output.strip())
            raise RuntimeError(
                f"{tool.label} failed on {workload.key} with exit code {returncode}"
            )
        if elapsed < best_elapsed:
            best_elapsed = elapsed
            best_returncode = returncode
        if iteration + 1 < args.repeat:
            remove_tree(destination)
            if not tool.creates_destination:
                destination.mkdir(parents=True, exist_ok=True)
            if cache_mode == "warm":
                warm_source(workload.path)
    verify_copy(workload, destination)
    note_parts.append("best of %d" % args.repeat if args.repeat > 1 else "single run")
    return Result(
        workload.key,
        tool.label,
        best_elapsed,
        workload.bytes,
        best_returncode,
        "; ".join(note_parts),
    )


def format_seconds(value: float) -> str:
    return f"{value:.3f}"


def format_throughput(total_bytes: int, elapsed: float) -> str:
    if elapsed <= 0:
        return "-"
    return f"{total_bytes / MIB / elapsed:.1f}"


def format_size(value: int) -> str:
    if value >= MIB:
        return f"{value / MIB:.1f} MiB"
    if value >= KIB:
        return f"{value / KIB:.1f} KiB"
    return f"{value} B"


def render_markdown(
    workloads: List[Workload],
    results: List[Result],
    args: argparse.Namespace,
    dynacopy_path: Path,
    cache_note: str,
) -> str:
    lines: List[str] = []
    lines.append("## DynaCopy benchmark results")
    lines.append("")
    lines.append(
        f"Host: `{platform.platform()}` · CPU cores: `{os.cpu_count()}` · "
        f"DynaCopy: `{dynacopy_path}` · Cache: {cache_note}"
    )
    if args.repeat > 1:
        lines.append(f"Each tool was run {args.repeat} times; the fastest run is shown.")
    lines.append("")
    lines.append("### Workloads")
    lines.append("")
    lines.append("| Workload | Files | Size | Description |")
    lines.append("| --- | ---: | ---: | --- |")
    for workload in workloads:
        lines.append(
            f"| {workload.title} | {workload.files:,} | "
            f"{format_size(workload.bytes)} | {workload.description} |"
        )
    lines.append("")
    lines.append("### Copy results")
    lines.append("")
    lines.append("| Workload | Tool | Elapsed (s) | Throughput (MiB/s) | Speedup vs baseline |")
    lines.append("| --- | --- | ---: | ---: | ---: |")
    by_workload: dict[str, List[Result]] = {}
    for result in results:
        by_workload.setdefault(result.workload, []).append(result)
    for workload in workloads:
        rows = by_workload.get(workload.key, [])
        if not rows:
            continue
        baseline_rows = [row for row in rows if row.tool != "dynacopy"]
        best_baseline = min((row.elapsed for row in baseline_rows), default=None)
        for row in rows:
            speedup = "-"
            if row.tool == "dynacopy" and best_baseline is not None and row.elapsed > 0:
                speedup = f"{best_baseline / row.elapsed:.2f}x"
            lines.append(
                f"| {workload.title} | {row.tool} | {format_seconds(row.elapsed)} | "
                f"{format_throughput(row.total_bytes, row.elapsed)} | {speedup} |"
            )
    lines.append("")
    lines.append(
        "Speedup is the fastest available baseline divided by DynaCopy's elapsed "
        "time; values above `1.00x` mean DynaCopy was faster. Timings include "
        "process startup and exclude OS write-back flushing, so use the same host "
        "and cache mode when comparing runs."
    )
    lines.append("")
    return "\n".join(lines)


def parse_args(argv: Optional[Sequence[str]] = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Run reproducible DynaCopy copy benchmarks and print Markdown."
    )
    parser.add_argument("--dynacopy", help="path to the dynacopy executable")
    parser.add_argument("--workdir", help="working directory (default: a temp dir)")
    parser.add_argument("--quick", action="store_true", help="small CI smoke sizes")
    parser.add_argument("--size-mb", type=int, help="large-file size in MiB")
    parser.add_argument("--mixed-mb", type=int, help="mixed-tree size in MiB")
    parser.add_argument("--small-files", type=int, help="small-file count")
    parser.add_argument(
        "--workloads",
        default="small,mixed,large",
        help="comma-separated: small,mixed,large",
    )
    parser.add_argument(
        "--cache",
        choices=("warm", "cold", "none"),
        default="warm",
        help="cache preparation mode (default: warm)",
    )
    parser.add_argument("--repeat", type=int, default=1, help="runs per tool")
    parser.add_argument("--threads", type=int, default=0, help="dynacopy worker count")
    parser.add_argument("--timeout", type=int, default=3600, help="seconds per run")
    parser.add_argument("--md-out", help="write the Markdown table to this file")
    parser.add_argument("--keep", action="store_true", help="keep generated workloads")
    return parser.parse_args(argv)


def main(argv: Optional[Sequence[str]] = None) -> int:
    args = parse_args(argv)
    if args.repeat < 1:
        raise SystemExit("--repeat must be at least 1")
    dynacopy_path = find_dynacopy(args.dynacopy)
    if args.workdir:
        base = Path(args.workdir).expanduser()
        base.mkdir(parents=True, exist_ok=True)
        workdir = base / f"dynacopy-bench-{os.getpid()}"
    else:
        workdir = Path(tempfile.mkdtemp(prefix="dynacopy-bench-"))
    workdir.mkdir(parents=True, exist_ok=True)
    cache_note = (
        "warm (source read before each run)"
        if args.cache == "warm"
        else ("cold (best-effort OS cache drop)" if args.cache == "cold" else "uncontrolled")
    )
    if args.cache == "cold":
        cache_note = drop_caches("cold")

    try:
        workloads = make_workloads(workdir, args)
        if not workloads:
            raise SystemExit("no workloads selected")
        tools = [Tool("dynacopy", "dynacopy", lambda source, dest: (
            [str(dynacopy_path)]
            + (["--threads", str(args.threads)] if args.threads > 0 else [])
            + [str(source), str(dest)]
        ))]
        tools.extend(baseline_tools())
        if len(tools) == 1:
            log("warning: no native baseline tool found; only DynaCopy will run")
        log("tools: " + ", ".join(tool.label for tool in tools))

        results: List[Result] = []
        for workload in workloads:
            log(f"benchmarking {workload.title} ({format_size(workload.bytes)})")
            for tool in tools:
                destination = workdir / "destinations" / workload.key / tool.key
                result = run_tool(workload, tool, destination, args, args.cache)
                results.append(result)
                log(
                    f"  {tool.label}: {result.elapsed:.3f}s, "
                    f"{format_throughput(result.total_bytes, result.elapsed)} MiB/s"
                )

        markdown = render_markdown(workloads, results, args, dynacopy_path, cache_note)
        print(markdown)
        if args.md_out:
            Path(args.md_out).write_text(markdown + "\n", encoding="utf-8")
            log(f"wrote {args.md_out}")
        return 0
    except (RuntimeError, OSError) as exc:
        log(f"benchmark failed: {exc}")
        return 1
    finally:
        if args.keep:
            log(f"kept workloads at {workdir}")
        else:
            remove_tree(workdir)


if __name__ == "__main__":
    sys.exit(main())
