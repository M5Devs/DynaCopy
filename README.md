# DynaCopy

[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)
[![CI](https://github.com/M5Devs/DynaCopy/actions/workflows/ci.yml/badge.svg)](https://github.com/M5Devs/DynaCopy/actions/workflows/ci.yml)
[![Release](https://github.com/M5Devs/DynaCopy/actions/workflows/release.yml/badge.svg)](https://github.com/M5Devs/DynaCopy/actions/workflows/release.yml)

**A native C++17 GPLv3 cross-platform alternative to Robocopy & SuperCopier.**

DynaCopy is an ultra-fast, dependency-light file tree copier for Windows,
Linux and macOS. It uses native OS primitives on the hot path, a parallel copy
engine, an aligned reusable buffer pool, optional fast paths such as
`copy_file_range` and Windows unbuffered I/O, xxHash64 verification, and a
small SDL2 + Dear ImGui dashboard. The core engine does not use
`std::filesystem` for scanning or copying.

> **Status: Milestone 7 — SuperCopier-style transfer UX.** Persistent hardware
> profiles, pre-copy disk-space checks, an interactive file-collision dialog, a
> live speed limiter, a dashboard control center and an editable live queue sit
> on top of the Milestone 6 engine, integration and packaging work. Version
> **0.7.0**.

---

## Why DynaCopy?

DynaCopy is built for people who want the speed and control of a native copy
engine without being tied to one operating system or a heavyweight runtime.
It keeps the hot path small and explicit:

- **Native PAL** — `FindFirstFileExW`, `CreateFileW`, `ReadFile`, `WriteFile`,
  `SetFileTime` and long-path-aware UTF-16 conversion on Windows;
  `opendir`/`readdir`/`lstat`, `open`/`read`/`write`, `utimensat` and `mkdir`
  on POSIX.
- **Parallel by default** — a fixed worker pool drains per-file copy tasks
  through a 4096-byte aligned buffer pool.
- **Fast paths where the OS has them** — `copy_file_range` on Linux,
  `clonefile`/`fcopyfile` on macOS, and `FILE_FLAG_NO_BUFFERING` on Windows,
  with safe buffered fallbacks for odd sizes and unsupported filesystems.
- **Verification you can trust** — in-tree, dependency-free xxHash64 compares
  source and destination and removes a bad destination on mismatch.
- **Safe controls** — pause, resume, cancel, retry policies, symlink policies,
  dry-run planning, glob filters, sync/mirror/move modes and timestamp
  preservation.
- **SuperCopier-style UX** — a Control Center dashboard with one-click OS
  integration, hardware profiles (Legacy HDD / Balanced SSD / NVMe / Custom),
  a pre-copy disk-space check, an interactive *File Exists* dialog with
  *Apply to all*, a live token-bucket speed limiter and an editable transfer
  queue that accepts drag-and-drop mid-transfer.
- **Desktop and shell integration** — optional GUI plus Explorer, KDE,
  Nautilus/Nemo/Caja, Thunar, Finder Services and an opt-in clipboard agent.
- **Reproducible releases** — CPack ZIP/NSIS/TGZ/DEB packages and a tag-driven
  GitHub release workflow with SHA256 checksums.

## Comparison

| Capability | DynaCopy | Robocopy | rsync | TeraCopy |
| --- | --- | --- | --- | --- |
| Windows + Linux + macOS | ✅ | Windows only | POSIX | Windows |
| Open source | ✅ GPLv3 | ❌ Windows built-in | ✅ GPLv3 | ❌ Proprietary |
| Native copy engine | ✅ | ✅ | ✅ | ✅ |
| Parallel file copies | ✅ | ✅ | ❌ single stream | ✅ |
| Pause / resume / cancel | ✅ | ❌ | ⚠️ limited | ✅ |
| Verification | ✅ xxHash64 | ❌ | ✅ checksum options | ✅ |
| Preserve timestamps | ✅ | ✅ | ✅ | ✅ |
| Symlink policies | ✅ skip/preserve/follow | ✅ | ✅ | ⚠️ limited |
| Include / exclude filters | ✅ glob | ✅ | ✅ | ⚠️ limited |
| GUI | ✅ optional | ❌ | ❌ | ✅ |
| Shell integration | ✅ Windows/Linux/macOS | ✅ Windows | ❌ | ✅ |
| Long-path support | ✅ `\\?\` | ✅ | ✅ | ✅ |
| Portable packages | ✅ ZIP/TGZ/DEB/NSIS | ✅ built-in | ✅ distro | ✅ installer |
| Scriptable CLI | ✅ | ✅ | ✅ | ⚠️ limited |

`⚠️` means the feature exists only partially or depends on the platform/tool
version.

---

## Quick Start

Prebuilt packages are attached to [GitHub Releases](https://github.com/M5Devs/DynaCopy/releases).
Build from source below if you prefer.

### CLI

```bash
# Copy a tree using all available cores
dynacopy ./project /backup/project

# Pin workers and verify every byte
dynacopy ./project /backup/project --threads 8 --verify

# Incremental sync, then remove destination extras
dynacopy ./project /backup/project --mirror

# Move after a successful copy
dynacopy ./project /backup/project --move --verify

# Preview a filtered plan without touching the destination
dynacopy ./project /backup/project \
  --include '*.cpp' --include '*.h' --exclude 'build/*' --dry-run

# Resolve conflicts by renaming, and cap the transfer at 20 MiB/s
dynacopy ./photos /backup/photos --collision rename --speed-limit 20M

# Use a hardware profile and remember it as the default
dynacopy ./project /backup/project --profile legacy_hdd --save-config

# Copy even though the destination reports too little free space
dynacopy ./project /backup/project --skip-space-check
```

`dynacopy --help` lists every option. The CLI supports `--sync`/`--update`,
`--mirror`, `--move`, `--verify`, `--dry-run`, repeatable `--include` and
`--exclude` patterns, `--symlinks skip|preserve|follow`, retry controls,
`--collision overwrite|skip|newer|rename|cancel`, `--speed-limit <rate>`,
`--skip-space-check`, `--profile legacy_hdd|balanced_ssd|nvme_beast|custom`,
`--config <path>`, `--no-config`, `--save-config` and a `--` path terminator.
Rates accept `K`, `M` and `G` suffixes (`0` means unlimited).

Defaults live in `dynacopy.ini` (`~/.config/dynacopy/dynacopy.ini` on POSIX,
`%APPDATA%\DynaCopy\dynacopy.ini` on Windows; override with
`DYNACOPY_CONFIG`). Explicit CLI flags always win over saved defaults, and the
CLI never blocks on a prompt: `--collision ask` is rejected because the
interactive policy is GUI-only.

### GUI

```bash
# Dashboard mode: Control Center + Manual Copy tabs
dynacopy-gui

# Transfer popup mode: compact live view that starts immediately
dynacopy-gui --src ./project ./assets --dst /backup --mode copy --auto-start
```

**Dashboard mode** (no `--src`/`--dst`) opens the Control Center:

1. A one-click **Enable / Disable DynaCopy Default OS Integration & Paste
   Agent** toggle that runs the installer and starts or stops
   `dynacopy-agent`.
2. A **Hardware Profile** selector — *Legacy HDD* (2 threads, conservative
   buffers), *Balanced SSD* (6), *NVMe* (16) or *Custom* — plus a thread
   slider and **Save as default**.
3. A **Manual Copy** tab for ad-hoc transfers at any time.

**Transfer popup mode** (`--auto-start`) opens the compact live view with the
rolling speed graph, a live **Speed Limiter** slider (with 1/5/20/100 MiB/s
presets), the *File Exists* and *Insufficient Disk Space* dialogs, and a
collapsible **Queued Files** panel where pending rows can be skipped or removed
and new paths appended by drag-and-drop or the Add field.

Every preference — profile, threads, verification, timestamp preservation,
collision policy, speed limit and integration state — is persisted to
`dynacopy.ini` and reused on the next launch.

### OS integration

```bash
# Linux/macOS: KIO/Dolphin, Nautilus/Nemo/Caja, Thunar, Finder Services
dynacopy-integrate install

# Add XDG autostart / LaunchAgent clipboard watching
dynacopy-integrate install --intercept-paste

# Windows: HKCU COM context menu + Send To shortcut
dynacopy-integrate install
# Machine-wide registration (elevated shell)
dynacopy-integrate install --system

dynacopy-integrate status
dynacopy-integrate uninstall
```

The Windows package also contains `dynacopy_shell.dll`; the POSIX package
contains the clipboard helper and agent. The agent is opt-in and is not an
Explorer injection: it uses a documented clipboard watcher and a low-level
keyboard hook only when explicitly started.

### Reproduce the Benchmarks

```bash
# Fast CI smoke run
python3 benchmarks/run_benchmarks.py --quick

# Full local run, warm cache, two samples per tool
python3 benchmarks/run_benchmarks.py \
  --size-mb 768 --cache warm --repeat 2 --md-out results.md
```

The runner generates three disposable workloads:

| Workload | Default | `--quick` | Description |
| --- | --- | --- | --- |
| Small-Files Storm | 3,000 files | 250 files | 1-8 KiB files in nested folders |
| Mixed Project Tree | ~160 MiB | ~8 MiB | source, text, test and binary files |
| Large Sequential File | 768 MiB | 32 MiB | one file; tune with `--size-mb` |

It compares DynaCopy with `robocopy` on Windows and with `cp -R` and `rsync -a`
when available on Linux/macOS, verifies every copied tree, removes temporary
workloads unless `--keep` is used, and prints a Markdown table you can paste
into this README. Use `--cache warm` (default) for comparable page-cache
conditions or `--cache cold` for a best-effort cache drop on hosts where that
is permitted.

---

## Building from Source

Requirements: CMake 3.15+, a C++17 compiler, and (for the GUI) SDL2 + OpenGL.
CMake can fetch SDL2/ImGui when system packages are unavailable.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DDYNACOPY_STATIC_RUNTIME=ON \
  -DDYNACOPY_WERROR=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Useful options:

| Option | Default | Purpose |
| --- | --- | --- |
| `DYNACOPY_BUILD_GUI` | `ON` | Build `dynacopy-gui` (SDL2 + Dear ImGui) |
| `DYNACOPY_BUILD_INTEGRATION` | `ON` | Build integration tools, clipboard agents and Windows shell DLL |
| `DYNACOPY_BUILD_TESTS` | `ON` | Build the CTest suite |
| `DYNACOPY_STATIC_RUNTIME` | `OFF` | Static MSVC runtime / `-static-libstdc++ -static-libgcc` |
| `DYNACOPY_WERROR` | `OFF` | Treat warnings as errors |
| `DYNACOPY_GUI_FETCH_DEPS` | `ON` | Fetch SDL2/ImGui if system packages are missing |

For a headless, dependency-free engine build:

```bash
cmake -S . -B build-headless -DCMAKE_BUILD_TYPE=Release \
  -DDYNACOPY_BUILD_GUI=OFF -DDYNACOPY_BUILD_INTEGRATION=OFF
```

---

## Packaging & Releases

CPack produces release-ready artifacts for every supported platform.

| Platform | Artifacts | Contents |
| --- | --- | --- |
| Windows | `dynacopy-*.zip`, `dynacopy-*.exe` (NSIS) | CLI, GUI, integration tools, `dynacopy_shell.dll`, docs; optional PATH and Start Menu shortcuts |
| Linux | `dynacopy-*.tar.gz`, `dynacopy_*.deb` | CLI, GUI, integration tools, headers, static libraries, docs; DEB dependencies resolved with `dpkg-shlibdeps` |
| macOS | `dynacopy-*.tar.gz` | CLI, GUI, integration tools, docs |

Build packages locally on Linux:

```bash
cd build
cpack -G TGZ
cpack -G DEB
```

Windows:

```powershell
cd build
cpack -C Release -G ZIP
cpack -C Release -G NSIS
```

The tag-driven workflow in `.github/workflows/release.yml` builds Windows
(MSVC, static runtime), Linux (GCC, static libstdc++/libgcc) and macOS
(AppleClang) packages, computes `SHA256SUMS.txt`, and publishes a GitHub
Release. Push a version tag such as `v0.7.0`, or run the workflow manually and
provide the tag.

---

## Modes and safety

| Mode | What it does |
| --- | --- |
| default copy | Copy every source entry; overwrite by default |
| `--sync` / `--update` | Skip destination files with equal size and same-or-newer mtime |
| `--mirror` | Sync, then delete destination extras that are not filtered out |
| `--move` | Delete source files and empty source directories after successful copies |
| `--verify` | Compare xxHash64 of source and destination; delete a bad destination |
| `--dry-run` | Plan and report without creating or deleting anything |
| `--collision rename` | Keep both files: `name (1).ext`, `name (2).ext`, ... |
| `--collision newer` | Overwrite only when the source is newer |
| `--speed-limit 10M` | Token-bucket throttle; adjustable live in the GUI |

### Conflict and space policies

| `--collision` | Behavior |
| --- | --- |
| `overwrite` (default) | Replace the destination file |
| `skip` | Keep the destination file (`--no-overwrite` is an alias) |
| `newer` | Overwrite only when the source mtime is newer |
| `rename` | Copy alongside as `name (1).ext` |
| `cancel` | Abort the whole transfer at the first conflict |
| `ask` | GUI only: pause and show the *File Exists* dialog |

Before copying, DynaCopy sums the bytes to transfer and compares them with the
free space on the destination volume (`GetDiskFreeSpaceExW` on Windows,
`statvfs` on POSIX). The CLI fails with the required and available figures
unless `--skip-space-check` is passed; the GUI shows *Continue Anyway*,
*Recheck* and *Cancel*. Dry runs never perform the check.

Safety defaults include preserve-timestamps, platform-appropriate symlink
handling, retryable transient errors, and no deletion of source data until a
copy (and optional verification) succeeds.

---

## Architecture

```text
include/dynacopy/          Public libdynacopy headers
src/core/                  Buffer pool, thread pool, scheduler, coordinator,
                           hashing, filters, retry policy, collision resolver,
                           bandwidth throttler, INI config and profiles
src/platform/win32/        Win32 PAL: long paths, UTF-16, unbuffered fast path
src/platform/posix/        POSIX PAL: Linux/macOS, copy_file_range/clonefile
src/gui/                   SDL2 + Dear ImGui front end and headless view model
src/integration/           Launchers, clipboard parsers/readers, installer,
                           Windows COM extension, Windows/POSIX agents
benchmarks/                Reproducible cross-platform benchmark runner
tests/                     CTest unit and integration suite
```

The public engine is `libdynacopy`; the CLI, GUI and integration tools all link
the same coordinator and platform layer.

---

## Testing & CI

```bash
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The suite covers the PAL, aligned buffer pool, thread pool, retry policy,
symlink handling, fast paths, control hooks, hash verification, filters,
sync/mirror/move modes, GUI view model, multi-source batches, clipboard parsing,
integration manager behavior and a CLI smoke test. Milestone 7 adds config
round-trip and profile mapping, disk-space detection and refusal, every
collision policy (including simulated *Ask* with *Apply to all*), throttler rate
and cancellation behavior, and live queue add/remove through `GuiController`.

CI runs GCC, Clang and ASan+UBSan on Linux, MSVC on Windows, and AppleClang on
macOS. Release CI adds static-runtime packaging and checksum generation.

---

## Roadmap

- [x] M1 — Foundation, PAL, aligned buffer pool, parallel engine
- [x] M2 — Adaptive fast paths, retry policy, hardened CLI
- [x] M3 — Robocopy parity modes, verification, filters
- [x] M4 — Interactive GUI dashboard
- [x] M5 — Native OS integration and clipboard agents
- [x] M6 — Benchmarks, CPack packaging, automated releases
- [x] M7 — Control dashboard, hardware profiles, collision dialog,
  disk-space check, live speed limiter and editable queue
- [ ] Later — further performance tuning and platform polish

## License

DynaCopy is free software: you can redistribute it and/or modify it under the
terms of the **GNU General Public License v3.0 or later**. See [`LICENSE`](LICENSE).
