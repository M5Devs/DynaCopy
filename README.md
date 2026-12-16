# DynaCopy

**DynaCopy** is an ultra-fast, cross-platform, open-source file tree copier
written in modern C++17. It is intended as a lightweight alternative to
Robocopy with no heavy external dependencies and native I/O on every platform.

Licensed under the **GNU General Public License v3.0** (see `LICENSE`).

> **Status: Milestone 1 (foundation).** The platform layer, aligned buffer
> pool, thread pool and a working parallel copy engine are in place. Direct /
> unbuffered I/O, resumable copies, rich metadata and a GUI are planned for
> later milestones.

---

## Milestone 1 features

- **Native platform abstraction layer (PAL)** — no `std::filesystem` anywhere
  in the scanning or copy hot paths.
  - **Win32:** `FindFirstFileExW`, `CreateFileW`, `ReadFile`, `WriteFile`,
    `SetFileTime`, `CreateDirectoryW`, with `\\?\` / `\\?\UNC\` long-path
    support and clean UTF-8 ⇄ UTF-16 conversion.
  - **POSIX:** `opendir`/`readdir`/`lstat`, `open`/`read`/`write`,
    `utimensat`, `mkdir`, `posix_fallocate` (with `ftruncate` fallback).
- **Streaming recursive directory enumeration** returning size, type
  (including symlink flag), read-only/hidden attributes and atime/mtime.
- **Aligned buffer pool** — reusable blocks aligned to 4096 bytes so a future
  Direct I/O (`O_DIRECT` / `FILE_FLAG_NO_BUFFERING`) milestone can reuse the
  same memory management unchanged.
- **Thread pool + task queue** — a fixed worker set drains file copy tasks
  concurrently and supports idle draining on shutdown.
- **Copy coordinator** — scans the source, recreates the destination tree,
  dispatches per-file tasks through the pool, restores file and directory
  timestamps, and aggregates statistics (files, bytes, directories, skips,
  failures, elapsed time, error list).
- **CLI** — `dynacopy <source> <destination> [--threads N]`.
- **Tests** — lightweight assertion framework plus CTest integration, covering
  the buffer pool, thread pool, PAL, an end-to-end 10 MB+ copy, overwrite
  semantics, timestamp preservation and CLI behaviour.

## Repository layout

```
include/dynacopy/      Public headers for libdynacopy
  types.h              FileType, DirEntry, Error, FileTimes
  platform.h           PAL interface (DirReader, FileHandle, path helpers)
  buffer_pool.h        AlignedBufferPool with RAII Block leases
  thread_pool.h        ThreadPool + task queue
  coordinator.h        CopyOptions, CopyStats, CopyCoordinator
  dynacopy.h           Umbrella header
src/core/              Scheduler / copy engine
  buffer_pool.cpp
  thread_pool.cpp
  coordinator.cpp
src/platform/
  win32/win32_fs.cpp   Win32 PAL implementation
  posix/posix_fs.cpp   POSIX PAL implementation
src/cli/main.cpp       dynacopy executable
tests/                 Unit + integration tests (CTest)
```

## Building

Requirements: CMake ≥ 3.15 and a C++17 compiler. Ninja is recommended but not
required.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Useful CMake options:

| Option | Default | Purpose |
| --- | --- | --- |
| `DYNACOPY_BUILD_TESTS` | `ON` | Build the test suite. |
| `DYNACOPY_WERROR` | `OFF` | Treat warnings as errors (`-Werror` / `/WX`). |
| `DYNACOPY_STATIC_RUNTIME` | `OFF` | Link the C/C++ runtime statically for portable binaries (`/MT`, `-static-libstdc++ -static-libgcc`). |

Warnings are always strict: `-Wall -Wextra -Wpedantic` on GCC/Clang and `/W4`
on MSVC.

## Usage

```sh
# Copy a tree using all available cores
./build/dynacopy /path/to/source /path/to/destination

# Pin the worker count and skip timestamp restoration
./build/dynacopy src dst --threads 8 --no-preserve-times
```

```
Copied 5 files, 47.8 MiB in 0.033 s (1450.9 MiB/s)
Directories: 3  Skipped: 0  Failed: 0
```

Exit codes: `0` success, `1` one or more files failed, `2` usage error.

## Design notes

- **Zero `std::filesystem`.** All enumeration and I/O go through the PAL, which
  calls the OS directly. This keeps behaviour predictable on old toolchains and
  leaves room for platform-specific fast paths.
- **RAII everywhere.** `FileHandle`, `DirReader` and `AlignedBufferPool::Block`
  own their native resources and release them on scope exit. The engine builds
  and runs clean under AddressSanitizer, UndefinedBehaviorSanitizer and
  ThreadSanitizer.
- **Reusable, aligned memory.** Blocks are allocated once per copy operation
  and recycled, avoiding per-file allocation churn and keeping buffers
  page-aligned for future unbuffered I/O.
- **Per-file parallelism.** Files are copied by independent workers; directory
  creation happens on the scanning thread before any file inside it is
  dispatched. Directory timestamps are restored deepest-first after all files
  complete.
- **Safety rails.** Copying a directory into itself (or onto itself) is
  rejected up front. Symbolic links are reported but skipped in M1 to avoid
  cycles; they are counted as skipped.

## Platform notes

- **Windows 7+**: paths longer than `MAX_PATH` work through automatic `\\?\`
  prefixing of fully-qualified paths. `SetFileValidData` is attempted as a
  speed hint and ignored when the process lacks `SeManageVolumePrivilege`.
- **Linux / BSD**: `posix_fallocate` pre-allocates when the filesystem supports
  it and silently degrades to `ftruncate` otherwise. `utimensat` preserves
  nanosecond timestamps where the filesystem allows it.
- **macOS**: `posix_fallocate` is unavailable, so pre-allocation uses
  `ftruncate`; enumeration and metadata use the same POSIX code paths.

## Roadmap

- Direct/unbuffered I/O using the existing aligned pool.
- Resumable and restartable copies with a journal.
- Rich metadata (permissions, ACLs, alternate streams) and a mirror mode.
- Multi-threaded copy of single large files (strided ranges).
- Progress reporting and a GUI front end.

## License

GNU General Public License v3.0 or later. See `LICENSE`.
