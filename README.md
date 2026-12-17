# DynaCopy

**DynaCopy** is an ultra-fast, cross-platform, open-source file tree copier
written in modern C++17. It is a lightweight alternative to Robocopy with no
heavy external dependencies and native I/O on every platform.

Licensed under the **GNU General Public License v3.0** (see `LICENSE`).

> **Status: Milestone 5 (native shell integration).** The native PAL, aligned
> buffer pool, thread pool, platform fast paths, retry policy, symlink policies,
> pause/resume/cancel control, xxHash64 verification, sync/mirror/move modes,
> glob filtering, dry-run planning, cross-platform CI and the interactive
> `dynacopy-gui` dashboard are in place. Milestone 5 adds multi-source batch
> launches, per-user Windows Explorer / Linux file-manager / macOS Services
> integration, and an opt-in clipboard agent (`dynacopy-agent`) that can paste
> with DynaCopy when the user presses Ctrl+V in Explorer or uses the Linux
> shortcut helper.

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
  plus a `ProgressSnapshot` (current file and per-file progress, bytes, totals,
  B/s, active workers, skipped/failed/deleted/verified counters, state), a
  `ProgressCallback`, and an optional `CopyEventCallback` for per-file GUI logs.
  Progress accounting uses atomics; the hot I/O path never takes a progress
  lock.
- **Native shell integration** — `dynacopy-integrate` installs/removes a pure
  COM `IShellExtInit`/`IContextMenu` Explorer extension (`dynacopy_shell.dll`)
  plus a Send To shortcut on Windows; KDE/Dolphin service menus, Nautilus,
  Nemo and Caja scripts, a Thunar custom-action snippet and optional shell
  helpers on Linux; and Finder Services/AppleScript launchers on macOS. The
  optional `dynacopy-agent` reads `CF_HDROP` + `CFSTR_PREFERREDDROPEFFECT`
  (Ctrl+C vs Ctrl+X) on Windows and uses a documented clipboard watcher /
  `dynacopy-paste-active` shortcut on Linux. No explorer.exe injection.
- **Multi-source batch launches** — `libdynacopy`, `dynacopy-gui` and the shell
  launchers accept a list of selected paths and preserve each top-level
  folder/file name in the destination, the standard file-manager copy pattern.
- **Interactive GUI** — optional `dynacopy-gui` built with SDL2 + Dear ImGui
  (OpenGL2 backend) and driven by the same `libdynacopy` coordinator. Source and
  destination cards support typing, native/lightweight folder pickers and
  drag-and-drop. The collapsible options panel exposes every M3 mode and flag;
  the dashboard has overall and current-file progress, a rolling 60-second
  MiB/s graph, ETA and live counters; Start/Pause/Resume/Cancel map directly to
  the engine control API; the log drawer receives copied/skipped/failed/
  verified/retry/mirror events in real time.
- **Parallel copy engine** — a fixed thread pool drains per-file tasks through
  a 4096-byte aligned, reusable buffer pool.
- **Fast verification** — in-tree, dependency-free xxHash64 hashes the source
  and destination after each copy. `--verify` turns a mismatch into a copy
  failure and removes the bad destination.
- **Sync and mirror** — `--sync` / `--update` skip files whose destination has
  the same size and an equal-or-newer mtime. `--mirror` implies sync and
  deletes destination extras while protecting excluded/include-filtered paths.
- **Move** — `--move` deletes each source file only after its copy (and optional
  verification) succeeds, then removes empty source directories.
- **Glob filters and dry-run** — repeatable `--exclude` / `--include` patterns
  (`*`, `?`, `**`, `dir/`) and `--dry-run`, which performs the full scan and
  plan without creating, modifying or deleting anything.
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
  hash.h               XxHash64, hash_file, verify_files
  filter.h             GlobMatcher and include/exclude PathFilter
  coordinator.h        CopyOptions, CopyStats, CopyCoordinator, progress/events
  gui_model.h          Headless TransferViewModel + GuiController + launch args
  clipboard.h          Clipboard file-list parser / native reader
  integration.h        Shell installer, uninstaller and status API
  dynacopy.h           Umbrella header
src/core/              Copy engine
  buffer_pool.cpp
  thread_pool.cpp
  retry.cpp
  hash.cpp
  filter.cpp
  coordinator.cpp
src/platform/
  win32/win32_fs.cpp   Win32 PAL implementation
  posix/posix_fs.cpp   POSIX PAL implementation
src/cli/main.cpp       dynacopy executable
src/gui/               GUI model/controller + SDL2/ImGui front end
src/integration/       Installer, clipboard readers, launcher, paste helper,
                       POSIX clipboard watcher, Win32 Ctrl+V agent
  win32/shell_extension.cpp  Pure COM IShellExtInit/IContextMenu DLL
  win32/integration_win32.cpp Registry + Send To installer
  posix/integration_posix.cpp KDE/Nautilus/Nemo/Caja/Thunar + macOS Services
tests/                 Unit + integration tests (CTest)
.github/workflows/     CI matrix
```

## Building

Requirements: CMake ≥ 3.15 and a C++17 compiler. Ninja is recommended but not
required. The GUI additionally needs SDL2 and OpenGL headers; if system SDL2 is
not found CMake can fetch SDL2 and Dear ImGui via `FetchContent` (network
access required). A headless CLI-only build needs no GUI dependencies:

```sh
# Full build: CLI + GUI (system SDL2, or FetchContent fallback)
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

# Explicit headless / dependency-free build
cmake -S . -B build-headless -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DDYNACOPY_BUILD_GUI=OFF
```

On Debian/Ubuntu the GUI dependencies are `libsdl2-dev` and
`libgl1-mesa-dev`; on macOS `brew install sdl2`.

Useful CMake options:

| Option | Default | Purpose |
| --- | --- | --- |
| `DYNACOPY_BUILD_TESTS` | `ON` | Build the test suite. |
| `DYNACOPY_BUILD_GUI` | `ON` | Build `dynacopy-gui` (SDL2 + Dear ImGui). Set `OFF` for a dependency-free CLI build. |
| `DYNACOPY_GUI_FETCH_DEPS` | `ON` | Fetch SDL2/ImGui when system packages are unavailable. |
| `DYNACOPY_BUILD_INTEGRATION` | `ON` | Build `dynacopy-integrate`, `dynacopy-paste`, `dynacopy-agent` and the Windows COM shell DLL. |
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

# Incremental sync: skip files with equal size and same-or-newer mtime
dynacopy src dst --sync

# Mirror a tree, protecting build output and temp files
dynacopy src dst --mirror --exclude 'build/' --exclude '*.tmp'

# Copy only C++ sources, but preview the plan without touching the disk
dynacopy src dst --include '*.cpp' --include '*.h' --dry-run

# Verify every copy with xxHash64, then delete moved source files
dynacopy src dst --move --verify

# Paths that begin with '-' can be passed after a '--' terminator
dynacopy -- -source -destination

# Multi-source file-manager style launch: preserves src1/, src2/ and file.txt
dynacopy-gui --mode copy --auto-start --src /path/src1 /path/src2 /path/file.txt --dst /path/dst

# Clipboard helper and optional agent
dynacopy-paste --dst /path/dst
dynacopy-agent --once
```

Example summary:

```
Copied 5 files, 2 links, 47.8 MiB in 0.033 s (1450.9 MiB/s)
Directories: 3  Skipped: 0 (0 B)  Deleted: 0 files / 0 dirs  Verified: 5  Failed: 0  State: completed
```

With `--dry-run`, counters are planned counts and the summary is prefixed with
`Dry run:` / `Would ...`.

Exit codes: `0` success, `1` one or more files failed, `2` usage error,
`130` cancelled by `SIGINT`/`SIGTERM` (or Ctrl+C on Windows).

`Ctrl+C` sets a flag in the signal handler; a lightweight watcher translates it
into `CopyCoordinator::cancel()`, so the engine stops between chunks, removes
partial files and exits cleanly.

## Shell integration and clipboard agent

Install per-user integration with:

```sh
# Linux: KDE/Dolphin service menu, Nautilus/Nemo/Caja scripts, Thunar snippet
dynacopy-integrate install --make-default

# Optional dcp/dmv shell functions
dynacopy-integrate install --shell-aliases
dynacopy-integrate shell-aliases

# Opt-in clipboard agent (autostart entry / LaunchAgent)
dynacopy-integrate install --intercept-paste

# Windows: COM context menu + Send To shortcut (HKCU by default)
dynacopy-integrate install --make-default --intercept-paste

# Machine-wide Windows registration (needs elevation)
dynacopy-integrate install --system

dynacopy-integrate status
dynacopy-integrate uninstall
```

On Windows the context menu offers **Copy with DynaCopy...**,
**Move with DynaCopy...**, **DynaCopy Here**, **DynaMove Here** and
**Paste with DynaCopy**. The `dynacopy_shell.dll` extension is pure Win32/COM
(`IShellExtInit` + `IContextMenu`, `DllRegisterServer`, `DllUnregisterServer`);
it does not inject into Explorer. `dynacopy-agent` is a separate opt-in tray
process with a `WH_KEYBOARD_LL` hook: it only swallows Ctrl+V when the
foreground window is Explorer/Desktop and `CF_HDROP` is present, then launches
`dynacopy-gui` into the active folder. It reads
`CFSTR_PREFERREDDROPEFFECT` so Ctrl+X becomes a move and clears the clipboard
after a successful launch. Linux cannot portably hook the global keyboard, so
the agent watches the X11/Wayland clipboard (or you can bind
`dynacopy-paste-active --dst "$PWD"` to a desktop shortcut). `dynacopy-paste`
reads GNOME `x-special/gnome-copied-files`, KDE
`application/x-kde-cutselection`, `text/uri-list`, and Windows `CF_HDROP`.

## GUI

`dynacopy-gui [--src <paths...>] [--dst <directory>] [--mode copy|move|sync|mirror] [--auto-start]`
opens the interactive front end. The legacy positional form
`dynacopy-gui [source] [destination]` is still accepted. The source card accepts
one path per line and multiple drag-and-drop items; file-manager integrations
launch it with the selected batch and `--auto-start` when a destination is
already known. It links
against the same `libdynacopy` engine as the CLI; the headless
`TransferViewModel` / `GuiController` layer contains all state, formatting and
option mapping and is covered by CTest without a display.

Features:

- **Source and destination cards** with multi-line source entry (one path per
  line), add-folder buttons, native/lightweight folder pickers and drag-and-drop.
  Dropping onto the source card appends a source; dropping onto the destination
  card fills the destination. Batch launches preserve each selected top-level
  folder/file name.
- **Mode & Options** (collapsible): Standard copy, Sync, Mirror, Move; Verify
  (xxHash64), Preserve times, No overwrite, Dry run; thread/retry sliders;
  symlink policy; include/exclude glob editors.
- **Live dashboard**: overall progress, current-file progress/name, elapsed,
  ETA, current MiB/s, workers, and copied/skipped/failed/verified counters.
- **Rolling 60-second throughput graph** rendered directly with Dear ImGui draw
  lists (no plotting dependency).
- **Start / Pause / Resume / Cancel** wired to `CopyCoordinator`'s thread-safe
  control API.
- **Details / Log drawer** showing per-file copied, skipped, failed, verified,
  retry, moved and mirror-deleted events as they happen.

The GUI target is separate from `libdynacopy`; GUI dependencies never leak into
the CLI or library build. Third-party warning suppression is applied only to
the ImGui target, never to DynaCopy code.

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
- **Verification.** `--verify` hashes source and destination with in-tree
  xxHash64 after the copy. A mismatch is reported as a copy failure, the bad
  destination is removed, and `--move` will not delete the source.
- **Sync.** `--sync` / `--update` skips a file only when the destination is a
  regular file with exactly the same size and an mtime equal to or newer than
  the source. Skipped files count toward `files_skipped` and `bytes_skipped`.
- **Mirror.** `--mirror` implies sync and, after copying, removes destination
  files and directories that have no source counterpart. Paths matched by
  `--exclude` — and paths outside a non-empty `--include` whitelist — are
  preserved. Mirror refuses filesystem roots and destinations that contain the
  source.
- **Move.** `--move` deletes each source file only after its copy and optional
  verification succeed. Empty source directories are removed deepest-first;
  directories containing excluded, skipped or failed files remain.
- **Filters.** `*` matches within a path component, `?` matches one character,
  `**` crosses directory boundaries, and a trailing `/` matches a directory
  and its subtree. Patterns without `/` match any path component, so
  `--exclude '*.tmp'` and `--exclude 'node_modules/'` work at any depth.
  Excludes win over includes; a non-empty include list is a whitelist.
- **Dry run.** `--dry-run` performs validation, scanning, filtering, sync and
  mirror diffing, and reports planned copy/delete/directory counts without
  creating, modifying or deleting anything. Stats in dry-run are planned
  counts.
- **Safety rails.** Copying a directory onto itself or into itself is rejected
  up front. Mirror additionally rejects filesystem roots and destinations that
  contain the source.

## Engine control API

```cpp
dynacopy::CopyOptions options;
options.threads = 8;
options.verify = true;
options.sync = true;
options.mirror = false;
options.move = false;
options.dry_run = false;
options.excludes = {"node_modules/", "*.tmp"};
options.includes = {};  // non-empty = whitelist

dynacopy::CopyCoordinator coordinator(options);
coordinator.set_progress_callback([](const dynacopy::ProgressSnapshot& s) {
    // Called from a reporter thread ~10x/second and once at the end.
    // s.state, s.current_file, s.current_file_bytes, s.current_file_size,
    // s.bytes_copied, s.total_bytes, s.bytes_skipped, s.files_copied,
    // s.files_total, s.files_skipped, s.files_failed, s.files_deleted,
    // s.files_verified, s.bytes_per_second, s.active_workers,
    // s.elapsed_seconds
});

options.event_callback = [](const dynacopy::CopyEvent& event) {
    // Called from scanning/worker threads; keep it thread-safe and fast.
    // event.type: Copied, Skipped, Failed, Verified, Deleted, Moved, Retry, Error
};

coordinator.pause();   // workers block before their next chunk
coordinator.resume();
coordinator.cancel();  // copy_tree() returns false; state becomes Cancelled
```

`CopyStats` exposes the final counters, including `files_deleted`,
`dirs_deleted`, `files_verified`, `bytes_skipped`, `files_total` and
`bytes_total`, plus the collected error messages. `CopyOptions::event_callback`
provides fine-grained events for GUI log drawers.

`pause()` requested before `copy_tree()` starts the copy paused. `progress()`
can be polled from any thread; counters are atomics and only the current file
name takes a short mutex.

## Testing and CI

The CTest suite contains thirteen tests:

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
| `test_hash` | xxHash64 known vectors, streaming chunk boundaries, file hashing, mismatch detection |
| `test_filters` | `*`, `?`, `**`, directory patterns, include/exclude precedence, mirror protection |
| `test_modes` | verify integration, sync skip/update/resize, mirror pruning and exclusions, move, dry-run |
| `test_view_model` | GUI settings-to-options mapping, 60s speed ring buffer, ETA/progress, state transitions, log truncation, headless controller copy |
| `cli_smoke` | CLI copy, `--no-overwrite`, `--help`, `--version`, bad option handling |

The suite passes under AddressSanitizer + UndefinedBehaviorSanitizer (leak
detection on) and builds warning-free with GCC, Clang and MinGW-w64 (Win32 PAL
cross-compile). The container used for local verification cannot start
ThreadSanitizer (`unexpected memory mapping`), so CI uses ASan+UBSan as the
sanitizer gate.

CI matrix (`.github/workflows/ci.yml`):

- `ubuntu-latest`: GCC Release, Clang Release, GCC ASan+UBSan; installs
  `libsdl2-dev`/`libgl1-mesa-dev` and verifies `dynacopy-gui` is built.
- `windows-latest`: MSVC Release with `-DDYNACOPY_WERROR=ON`; fetches SDL2 and
  Dear ImGui and verifies `dynacopy-gui.exe`.
- `macos-latest`: AppleClang Release; installs SDL2 via Homebrew and verifies
  `dynacopy-gui`.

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
- Rich metadata (permissions, ACLs, alternate streams).
- Multi-threaded copy of single large files (strided ranges).
- GUI polish: native file (not just folder) source selection, themes, and
  persisted settings.

## License

GNU General Public License v3.0 or later. See `LICENSE`.
