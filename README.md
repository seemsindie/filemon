# filemon.h

[![CI](https://github.com/seemsindie/filemon/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/seemsindie/filemon/actions/workflows/ci.yml)

Single-header C99 file watching, also usable from C++11. MIT licensed, with no
third-party dependencies. **v0.2.0 is experimental.**

- Native Linux **inotify**, Windows directory notifications, and macOS **FSEvents**,
  plus independent metadata polling, selectable per watch.
- Files, directories, recursive trees, and overlapping watches.
- Pull batches or synchronous callbacks. macOS uses an internal dispatch queue
  for native invalidation; application callbacks stay on the calling thread.
- Explicit rescan and watch-loss notifications.

## Integrate

Copy `filemon.h` and the license into your project. In exactly one `.c` or `.cpp`:

```c
#define FILEMON_IMPLEMENTATION
#include "filemon.h"
```

Everywhere else, just `#include "filemon.h"`. On POSIX, compile the implementation with
`-D_XOPEN_SOURCE=700` (or an equivalent feature-test environment exposing POSIX.1-2008).
C++ clients can link an implementation compiled as C. Declaration-only includes
need no POSIX feature macros. Linux needs no additional libraries; older POSIX
systems may require `-lrt` for `clock_gettime`. macOS builds also require `-D_DARWIN_C_SOURCE` to expose the Darwin filesystem
interfaces; native builds link
`-framework CoreServices -framework CoreFoundation`. Windows uses system libraries
and UTF-8 paths; MSVC builds use `/std:c11` for C and `/std:c++14` for C++.
The implementation remains C99/C++11 source compatible.

```c
/* watch.c */
#define FILEMON_IMPLEMENTATION
#include "filemon.h"
#include <stdio.h>

int main(int argc, char **argv)
{
    fm_context *ctx = NULL;
    fm_watch_desc desc = {0};
    fm_watch_id watch;
    fm_result result;
    if (argc != 2)
        return 1;
    desc.path = argv[1];             /* Must already exist. */
    desc.flags = FM_WATCH_RECURSIVE; /* Directories only; use 0 for a file. */
    desc.backend = FM_BACKEND_AUTO;
    result = fm_create(NULL, &ctx);
    if (result == FM_OK)
        result = fm_watch(ctx, &desc, &watch);
    while (result == FM_OK)
    {
        const fm_event *events;
        size_t count, i;
        result = fm_read(ctx, 1000, &events, &count);
        if (result != FM_OK)
            break;
        for (i = 0; i < count; ++i)
        {
            const fm_event *e = &events[i];
            if (e->type == FM_EVENT_RESCAN_REQUIRED)
            {
                puts("Refresh your cached state for this watch.");
            }
            else if (e->type == FM_EVENT_WATCH_LOST)
            {
                result = e->error;
            }
            else if (e->type == FM_EVENT_ERROR)
            {
                fprintf(stderr, "watch: %s\n", fm_result_string(e->error));
            }
            else
            {
                printf("%d: %s\n", (int)e->type, e->path ? e->path : "");
            }
        }
    }
    if (result != FM_OK)
        fprintf(stderr, "%s\n", fm_result_string(result));
    fm_destroy(ctx);
    return result != FM_OK;
}
```

```sh
cc -std=c99 -D_XOPEN_SOURCE=700 watch.c -o watch
./watch ./assets
```

For callbacks, replace `fm_read` and its event loop with
`fm_dispatch(ctx, 1000, on_event, user)`, where
`on_event` has signature `void(const fm_event *, void *)`.
See [the pull example](examples/watch.c) and [callback example](examples/callbacks.c)
for Ctrl-C shutdown and error handling.

## Backend selection

| Backend | Implementation | Behavior |
|---|---|---|
| `FM_BACKEND_AUTO` | All three platforms | Native backend first; polling fallback |
| `FM_BACKEND_INOTIFY` | Linux | Kernel notifications; best-effort paired renames |
| `FM_BACKEND_WINDOWS` | Windows | Overlapped directory notifications with an I/O completion port |
| `FM_BACKEND_FSEVENTS` | macOS | FSEvents-triggered snapshot reconciliation |
| `FM_BACKEND_POLL` | POSIX and Windows | Periodic metadata snapshots |
| kqueue, event ports | Reserved, unavailable | Returns `FM_ERR_UNSUPPORTED` |

Native and polling watches can coexist in one context. `fm_backend_available()`
reports compiled support; `fm_watch_backend()` reports a watch's selected backend.
AUTO falls back only when the native backend is unavailable or reports an
unsupported operation, not on permissions or resource exhaustion. Native events
may miss remote filesystem changes; use polling explicitly for those cases.

The CI matrix runs backend runtime tests on Linux x64 (GCC and Clang), Windows
x64 (MSVC and clang-cl), and macOS ARM64 (Apple Clang). The badge above reports the
latest `main` run. Validation is limited to these configurations; other operating
system versions, architectures, and filesystems are not covered by this matrix.

Zero-initialize configuration structures. `fm_create(NULL, &ctx)` defaults to a
250 ms polling/root-validation interval and space for 4,096 ordinary events per
batch. Override these with `fm_config.poll_interval_ms` and `queue_capacity`.
Control events are allowed beyond that ordinary-event limit.

## Event contract

- `fm_read` returns a borrowed batch, including strings, valid until the next
  read/dispatch or destruction. Adding/removing watches preserves the batch.
  Copy anything you need longer. Removing a watch discards its undelivered events.
- Timeout `0` does not wait; `-1` waits indefinitely. Positive timeouts bound waiting,
  not filesystem work or callbacks. Timeout/wake may return an empty batch with
  `FM_OK`; already collected events can still be returned when a wake occurs.
- Calls belong to one owner thread, except `fm_wake`, which interrupts a wait
  from another thread. Join that thread before destruction. Multiple wake requests
  may coalesce; callers must not depend on one event batch per wake.
  Do not call `fm_wake` from a signal handler.
- Callbacks run on the caller's thread. Mutating or reading the same context from
  a callback returns `FM_ERR_BUSY`; destroy it only after dispatch returns.
- Directory paths are relative to the registered directory; `""` means the root
  itself. Single-file events use the basename. Control events have `path == NULL`.
  Filenames preserve native POSIX bytes; they are not necessarily UTF-8. Windows
  inputs and event paths use UTF-8, with `/` separators in event paths. Long paths
  are converted to extended UTF-16 paths internally. Unrepresentable names report
  an error and rescan requirement rather than returning corrupt paths.
- The initial target is resolved to an absolute path. Recursive scans do not
  follow symlinked subdirectories or Windows directory reparse points/junctions. A file watch survives deletion, recreation, and
  atomic replacement at that pathname while its parent directory remains available.
- Registration establishes a baseline without reporting existing entries as new.
  A directory's loss/move/replacement, or loss of a file watch's parent, deactivates
  that watch and emits `FM_EVENT_WATCH_LOST`. Its ID remains valid for removal and
  backend queries; remove and register again to restart it.
- Events are hints, not a transaction log. Duplicate/coalesced events are normal;
  modification can include metadata changes and does not mean a writer has finished.
  No event ordering across watches or identical sequences across backends is promised.
- inotify pairs rename cookies for up to 50 ms across reads. Unpaired moves become
  removal/creation. Directory topology changes can trigger a rescan signal while
  recursive registrations are reconciled. Windows pairs consecutive old/new rename
  records and expires unmatched old names after 50 ms. Polling and FSEvents
  reconciliation report renames as removal/creation; no pairing is invented.
- FSEvents callbacks only mark synchronized per-watch dirty/rescan flags and wake
  the reader. Reads reconcile dirty snapshots on the owner thread. This bounds
  internal notification storage by the number of watches and keeps custom
  allocators on the owner thread. Idle trees are not scanned periodically by this
  backend, except for root validation. Bursts can coalesce; short-lived entries can
  be missed between snapshots. Stream teardown drains callbacks before freeing
  watch memory.
- Polling compares identity, type, size, timestamps, permissions and ownership,
  ignoring access time. It can miss short-lived files and metadata-invisible edits.
  Scans are not atomic snapshots. Failed scans retain the previous baseline and
  report errors rather than fabricating deletions.

After `FM_EVENT_RESCAN_REQUIRED`, refresh your application's state for that watch.
The library repairs its internal native registrations but does not reconstruct
lost history. Rescan flags survive event-buffer exhaustion. Failed native repair
emits watch loss with an error. After an allocation-related read failure, retrying
can deliver pending rescan/error signals once memory is available.

## Build and test

```sh
make
./build/watch --backend inotify --recursive ./assets
./build/watch --backend poll --recursive ./assets
make test
make sanitize
make valgrind
make BUILD=build/clang CC=clang CXX=clang++ examples test
```

The Makefile honors compiler, flags and linker variables. `make test` covers both
backends, each backend alone, C/C++ inclusion and linkage, real filesystem changes,
and deterministic recovery/allocation failures. Tests use pthreads for cross-thread
wake verification; the library itself does not require pthreads.

Define `FILEMON_NO_INOTIFY`, `FILEMON_NO_WINDOWS`, `FILEMON_NO_FSEVENTS`, or
`FILEMON_NO_POLL` when compiling the implementation to exclude the named backend.
FSEvents reconciliation remains available when periodic polling is excluded. To override allocation, define all of `FILEMON_MALLOC`,
`FILEMON_REALLOC`, and `FILEMON_FREE` with standard allocator semantics. The temporary
buffer returned by POSIX `realpath` is allocated/freed by libc.

BSD native backends, public background-worker APIs, filtering, debouncing, content
hashing, and symlink traversal remain deferred. v0.2 does not promise a stable ABI
or lossless filesystem history.


## Cross-platform builds and CI

CMake 3.20+ provides the common build and test entry point:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --config Debug --parallel
ctest --test-dir build -C Debug --output-on-failure
```

On Windows, run these commands in a Visual Studio developer terminal with the
C++ desktop workload installed. CMake supplies platform definitions and libraries.
Both examples are built in C and C++, and tests check C, C++, and mixed linkage.
The common contract suite runs every available backend in combined, polling-only,
and native-only builds. POSIX also runs the existing recovery/fault-injection suite.

```sh
cmake -S . -B build/sanitize -DFILEMON_SANITIZE=ON -DCMAKE_BUILD_TYPE=Debug
cmake --build build/sanitize --parallel
ctest --test-dir build/sanitize --output-on-failure
make format-check docs-check
```

Sanitizers require GCC or Clang on POSIX. Formatting is pinned to clang-format
23.1.5. Make remains available on POSIX; CMake is the Windows build interface.

The GitHub Actions workflow runs on pushes to `main`, pull requests to
`main`, and manual runs. Its matrix covers Linux x64 GCC/Clang, macOS ARM64 Apple
Clang, and Windows x64 MSVC/clang-cl. It also runs POSIX sanitizers, Linux Valgrind,
formatting, documentation checks, and workflow validation. Successful main builds
upload examples, the single header, README, and license for 14 days. No release
tags or GitHub Releases are created automatically.

The public repository is [seemsindie/filemon](https://github.com/seemsindie/filemon).
Open [Actions](https://github.com/seemsindie/filemon/actions/workflows/ci.yml) for
per-platform results, failure diagnostics, and downloadable example artifacts.
A successful run validates the tested configuration; it is not a stable-v1 guarantee.
