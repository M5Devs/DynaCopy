# DynaCopy

**DynaCopy** is an ultra-fast, cross-platform, open-source file tree copier
written in modern C++17. It is a lightweight alternative to Robocopy with no
heavy external dependencies and native I/O on every platform.

Licensed under the **GNU General Public License v3.0** (see `LICENSE`).

> **Status: Milestone 2 (adaptive copy engine).** The native PAL, aligned
> buffer pool, thread pool, platform fast paths, retry policy, symlink
> policies, pause/resume/cancel control and cross-platform CI are in place.

---

## Highlights

- **Native platform abstraction layer (PAL)** — no `std::filesystem` in the
  scanning or copy hot paths.
  - **Win32:** `FindFirstFileExW`, `CreateFileW`, `ReadFile`, `WriteFile`,
    `SetFileTime`, `CreateDirectoryW`, automatic `\\?\` / `\\?\UNC\`
    long-path handling, UTF-8 ⇄ UTF-16 conversion, reparse-point parsing for
    symlinks.
  - **POSIX:** `opendir`/`readdir`/`lstat`, `open`/`read`/`write`,
    `utimensat`, `mkdir`, `readlink`/`symlink`, `posix_fallocate` (with
    `ftruncate` fallback).
- **Adaptive fast paths** (used for files ≥ 4 MiB by default):

  | Platform | Fast path | Automatic fallback |
  | --- | --- | --- |
  | Linux | `copy_file_range` in bounded 4 MiB chunks | `pread`/`pwrite` loop |
  | macOS | `clonefile` (APFS) / `fcopyfile` | `pread`/`pwrite` loop |
  | Windows | `FILE_FLAG_NO_BUFFERING \| FILE_FLAG_OVERLAPPED` with 4096-byte aligned buffers | buffered `ReadFile`/`WriteFile` |

  Odd-sized files are handled exactly: the aligned prefix is copied with the
  fast path and the sub-sector tail is finished with buffered I/O, then the
  destination is truncated to the exact byte count.
- **Retry policy** — `--retries N` / `--wait MS` for transient errors
  (`EBUSY`, `ETXTBSY`, `EAGAIN`, `ERROR_SHARING_VIOLATION`,
  `ERROR_LOCK_VIOLATION`, `ERROR_BUSY`, …). Waits observe pause/cancel and
  progress from failed attempts is rolled back.
- **Symlink policies** — `skip`, `preserve` (recreate the link) or `follow`
  (copy the target's contents). Safe defaults: preserve on POSIX, skip on
  Windows. Dereference mode uses ancestor-based cycle detection so directory
  loops terminate without skipping legitimate duplicate links.
- **Engine control hooks** — thread-safe `pause()`, `resume()` and `cancel()`
  plus a `ProgressSnapshot` (current file, bytes, totals, B/s, active workers,
  state) and a `ProgressCallback` for future GUI front ends. Progress
  accounting uses atomics; the hot I/O path never takes a progress lock.
- **Parallel copy engine** — a fixed thread pool drains per-file tasks through
  a 4096-byte aligned, reusable buffer pool.
- **Cross-platform CI** — GitHub Actions builds and tests on Linux (GCC and
  Clang, Release and ASan/UBSan), Windows (MSVC Release, `/W4 /WX`) and macOS
  (AppleClang Release).

## Repository layout

```
include/dynacopy/      Public headers for libdynacopy
  types.h              FileType, DirEntry, Error, FileTimes, SymlinkPolicy
  platform.h           PAL interface (DirReader, FileHandle, pal::copy_file)
  buffer_pool.h        AlignedBufferPool with RAII Block leases
  thread_pool.h        ThreadPool + task queue
  retry.h              RetryPolicy and interruptible wait helpers
  coordinator.h        CopyOptions, CopyStats, CopyCoordinator, progress
  dynacopy.h           Umbrella header
src/core/              Copy engine
  buffer_pool.cpp
  thread_pool.cpp
  retry.cpp
  coordinator.cpp
src/platform/
  win32/win32_fs.cpp   Win32 PAL implementation
  posix/posix_fs.cpp   POSIX PAL implementation
src/cli/main.cpp       dynacopy executable
tests/                 Unit + integration tests (CTest)
.github/workflows/     CI matrix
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

Warnings are always strict: `-Wall -Wextra -Wpedantic` on GCC/Clang and
`/W4 /permissive-` on MSVC.

## Usage

```sh
# Copy a tree using all available cores
dynacopy /path/to/source /path/to/destination

# Pin worker count, retry transient sharing errors, shorten the backoff
dynacopy src dst --threads 8 --retries 5 --wait 250

# Symlink handling: skip | preserve | follow
dynacopy src dst --symlinks skip
dynacopy src dst --symlinks preserve
dynacopy src dst --symlinks follow

# Skip timestamp restoration, print only the summary
dynacopy src dst --no-preserve-times --quiet

# Skip files that already exist at the destination
dynacopy src dst --no-overwrite

# Paths that begin with '-' can be passed after a '--' terminator
dynacopy -- -source -destination
```

Example summary:

```
Copied 5 files, 2 links, 47.8 MiB in 0.033 s (1450.9 MiB/s)
Directories: 3  Skipped: 0  Failed: 0  State: completed
```

Exit codes: `0` success, `1` one or more files failed, `2` usage error,
`130` cancelled by `SIGINT`/`SIGTERM` (or Ctrl+C on Windows).

`Ctrl+C` sets a flag in the signal handler; a lightweight watcher translates it
into `CopyCoordinator::cancel()`, so the engine stops between chunks, removes
partial files and exits cleanly.

## Copy behaviour

- **Per-file parallelism.** The scanning thread recreates the destination
  directory tree before dispatching files inside it. Workers copy independent
  files concurrently; directory timestamps are restored deepest-first after all
  files complete.
- **Small vs. large files.** Files below `fast_path_threshold` (4 MiB) use
  buffered I/O to avoid unbuffered setup overhead; larger files use the
  platform fast path when available.
- **Bounded fast-path chunks.** `copy_file_range` is called in 4 MiB chunks and
  unbuffered Windows I/O in ≤ 4 MiB chunks so progress, pause and cancel stay
  responsive.
- **Exact sizes.** The copy always reads to EOF rather than trusting the size
  observed during scanning, then truncates to the exact byte count. This also
  handles files that grow or shrink between scan and copy.
- **Retries.** Only transient errors are retried. Each attempt starts from a
  clean destination (partial files are removed), and bytes reported by a failed
  attempt are subtracted from the progress counters.
- **Symlinks.**
  - `skip`: links are counted and left out of the destination.
  - `preserve`: links are recreated with their raw targets. On Windows,
    creation is attempted with the unprivileged-create flag first; if the OS or
    policy rejects it the link is reported as skipped with a clear error.
  - `follow`: file links are copied as regular files, directory links are
    recursed into. An ancestor set of canonical paths prevents infinite loops.
- **Overwrite.** With `--no-overwrite` (API: `CopyOptions::overwrite = false`)
  existing destinations are skipped and counted.
- **Safety rails.** Copying a directory onto itself or into itself is rejected
  up front.

## Engine control API

```cpp
dynacopy::CopyCoordinator coordinator(options);
coordinator.set_progress_callback([](const dynacopy::ProgressSnapshot& s) {
    // Called from a reporter thread ~10x/second and once at the end.
    // s.state, s.current_file, s.bytes_copied, s.total_bytes,
    // s.bytes_per_second, s.active_workers, s.elapsed_seconds
});

coordinator.pause();   // workers block before their next chunk
coordinator.resume();
coordinator.cancel();  // copy_tree() returns false; state becomes Cancelled
```

`pause()` requested before `copy_tree()` starts the copy paused. `progress()`
can be polled from any thread; counters are atomics and only the current file
name takes a short mutex.

## Testing and CI

The CTest suite contains nine tests:

| Test | Covers |
| --- | --- |
| `test_buffer_pool` | alignment, reuse, concurrent leases, RAII release |
| `test_thread_pool` | task execution, idle draining, exception safety |
| `test_pal` | enumeration, path helpers, metadata, preallocation, symlink typing |
| `test_retry` | transient classification, retry counts, cancellation during wait |
| `test_fastpath` | 0/137/4096/4097/8 MiB/8 MiB+137 byte copies, fast + buffered, cancel cleanup |
| `test_control` | pause/resume/cancel states, progress callback, active cancel |
| `test_symlinks` | skip / preserve / follow, raw targets, directory cycle |
| `test_integration` | nested tree, empty/small/10 MB+ files, bytes, structure, mtimes, overwrite, forced fast path |
| `cli_smoke` | CLI copy, `--no-overwrite`, `--help`, `--version`, bad option handling |

The suite passes under AddressSanitizer + UndefinedBehaviorSanitizer (leak
detection on) and ThreadSanitizer, and builds warning-free with GCC, Clang and
MinGW-w64 (Win32 PAL cross-compile).

CI matrix (`.github/workflows/ci.yml`):

- `ubuntu-latest`: GCC Release, Clang Release, GCC ASan+UBSan.
- `windows-latest`: MSVC Release with `-DDYNACOPY_WERROR=ON`.
- `macos-latest`: AppleClang Release.

## Platform notes

- **Windows 7+**: paths longer than `MAX_PATH` work through automatic `\\?\`
  prefixing. `SetFileValidData` is attempted as a speed hint and ignored when
  the process lacks `SeManageVolumePrivilege`; `SetEndOfFile` still fixes the
  size. The unbuffered path falls back to buffered I/O on filesystems that
  reject `FILE_FLAG_NO_BUFFERING` or unaligned requests.
- **Linux**: `copy_file_range` is attempted first and falls back to
  `pread`/`pwrite` on `ENOSYS`, `EXDEV`, `EINVAL`, `EOPNOTSUPP`, `EPERM` or
  `EBADF` (old kernels, cross-filesystem copies, unsupported filesystems).
- **macOS**: `clonefile` is used only when the destination does not exist;
  `fcopyfile` is used when no control hooks are installed, otherwise the
  chunked loop keeps pause/cancel responsive. `posix_fallocate` is unavailable,
  so pre-allocation uses `ftruncate`.
- **BSD**: the POSIX buffered path and `ftruncate` pre-allocation are used.

## Design notes

- **Zero `std::filesystem`.** All enumeration and I/O go through the PAL.
- **RAII everywhere.** `FileHandle`, `DirReader`, `AlignedBufferPool::Block`,
  `std::thread` and the reporter join guard their native resources.
- **Reusable, aligned memory.** Blocks are allocated once per copy operation
  and recycled, keeping buffers page-aligned for unbuffered I/O.
- **Progress without a hot-path lock.** Byte counters, state and active-worker
  counts are atomics; the reporter thread samples them and computes speed.
- **Retry-aware progress.** A failed attempt's reported bytes are subtracted
  before the next attempt so totals stay accurate.

## Roadmap

- Resumable and restartable copies with a journal.
- Rich metadata (permissions, ACLs, alternate streams) and a mirror mode.
- Multi-threaded copy of single large files (strided ranges).
- A GUI front end built on the progress/control hooks.

## License

GNU General Public License v3.0 or later. See `LICENSE`.
