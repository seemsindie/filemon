/* filemon.h v0.2.0 - MIT License, Copyright (c) 2026 Filemon contributors.
 * Define FILEMON_IMPLEMENTATION in exactly one C99/C++11 translation unit.
 * POSIX implementation requires -D_XOPEN_SOURCE=700. See README.md and LICENSE.
 */
#ifndef FILEMON_H_INCLUDED
#define FILEMON_H_INCLUDED

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/**
 * @brief Opaque owner of watches and event batches.
 *
 * Operations on a context belong to one owner thread, except fm_wake().
 * Release the context with fm_destroy(). macOS collects native notifications on an
 * internal dispatch queue; application callbacks always run on the owner thread.
 */
typedef struct fm_context fm_context;

/** @brief Context-local watch identifier; zero is invalid. IDs are never reused. */
typedef uint64_t fm_watch_id;

/** @brief Result of a filemon operation. */
typedef enum fm_result
{
    FM_OK = 0,               /**< Operation succeeded. */
    FM_ERR_INVALID_ARGUMENT, /**< An argument is NULL, out of range, or otherwise invalid. */
    FM_ERR_NOT_FOUND,        /**< The requested path or watch was not found. */
    FM_ERR_PERMISSION,       /**< Access to a required resource was denied. */
    FM_ERR_UNSUPPORTED,      /**< The backend or operation is unavailable. */
    FM_ERR_LIMIT,            /**< A resource or identifier limit was reached. */
    FM_ERR_NO_MEMORY,        /**< Memory allocation failed. */
    FM_ERR_BUSY,             /**< The context is already reading or dispatching events. */
    FM_ERR_IO                /**< An otherwise unmapped operating-system error occurred. */
} fm_result;

/** @brief Backend preference for a watch; availability depends on the build and filesystem. */
typedef enum fm_backend
{
    FM_BACKEND_AUTO = 0,   /**< Prefer the platform native backend, with polling fallback. */
    FM_BACKEND_POLL,       /**< Compare filesystem metadata snapshots. */
    FM_BACKEND_INOTIFY,    /**< Use Linux inotify notifications. */
    FM_BACKEND_WINDOWS,    /**< Windows directory notifications. */
    FM_BACKEND_FSEVENTS,   /**< macOS FSEvents with snapshot reconciliation. */
    FM_BACKEND_KQUEUE,     /**< Reserved; currently unavailable. */
    FM_BACKEND_EVENT_PORTS /**< Reserved; currently unavailable. */
} fm_backend;

/** @brief Change hint or control notification delivered by a watch. */
typedef enum fm_event_type
{
    FM_EVENT_CREATED,         /**< An entry appeared. */
    FM_EVENT_REMOVED,         /**< An entry disappeared. */
    FM_EVENT_MODIFIED,        /**< Content or metadata may have changed. */
    FM_EVENT_RENAMED,         /**< A paired rename; old_path names the previous location. */
    FM_EVENT_RESCAN_REQUIRED, /**< Refresh application state; event history may be incomplete. */
    FM_EVENT_WATCH_LOST,      /**< The watch became inactive; remove and register it again. */
    FM_EVENT_ERROR            /**< A watch operation failed; inspect error and native_error. */
} fm_event_type;

/** @brief Entry kind, when the backend can determine it. */
typedef enum fm_entry_type
{
    FM_ENTRY_UNKNOWN = 0, /**< Kind is unknown or not applicable to this event. */
    FM_ENTRY_FILE,        /**< Regular file. */
    FM_ENTRY_DIRECTORY,   /**< Directory. */
    FM_ENTRY_SYMLINK      /**< Symbolic link. */
} fm_entry_type;

enum
{
    /** Include subdirectories without following directory symlinks. */
    FM_WATCH_RECURSIVE = 1u << 0
};

/** @brief Context configuration; zero-initialize to select defaults. */
typedef struct fm_config
{
    uint32_t poll_interval_ms; /**< Poll/root-validation interval in ms; 0 selects 250. */
    uint32_t queue_capacity;   /**< Ordinary batch limit; 0 selects 4096. Controls are extra. */
} fm_config;

/** @brief Watch registration options; zero-initialize before assigning fields. */
typedef struct fm_watch_desc
{
    const char *path;   /**< Existing file/directory path; resolved and copied. */
    uint32_t flags;     /**< Zero or FM_WATCH_RECURSIVE (directories only). */
    fm_backend backend; /**< Backend preference; AUTO selects the platform native backend. */
    void *user;         /**< Borrowed pointer returned as watch_user; never freed by filemon. */
} fm_watch_desc;

/**
 * @brief Borrowed event from a read or dispatch batch.
 *
 * Events and their strings live until the next read/dispatch or context destruction.
 * Adding or removing watches preserves the delivered batch. Copy data needed longer.
 * Events are hints: duplicates, coalescing and concurrent filesystem changes are possible.
 * Paths preserve native POSIX bytes; Windows paths use UTF-8 with / separators. For directory
 * watches, paths are relative to the watched directory and "" denotes the root.
 * File watches use the file basename. Control events have NULL paths.
 */
typedef struct fm_event
{
    fm_watch_id watch;        /**< Watch that produced the event. */
    fm_event_type type;       /**< Change or control notification kind. */
    fm_entry_type entry_type; /**< Entry kind, or FM_ENTRY_UNKNOWN when unavailable. */
    const char *path;         /**< Relative path or file basename; NULL for control events. */
    const char *old_path;     /**< Previous path for a paired rename; otherwise NULL. */
    void *watch_user;         /**< Borrowed user pointer supplied when registering the watch. */
    fm_result error;          /**< Error for FM_EVENT_ERROR/FM_EVENT_WATCH_LOST; otherwise FM_OK. */
    int64_t native_error;     /**< OS error for error/watch-loss events; otherwise zero. */
} fm_event;

/**
 * @brief Receive an event synchronously on the thread calling fm_dispatch().
 *
 * @param[in] event Borrowed event with the lifetime documented by fm_event.
 * @param[in] user Borrowed pointer passed to fm_dispatch(), distinct from event->watch_user.
 *
 * Do not destroy the context from this callback. Calls to fm_watch(), fm_unwatch(),
 * fm_read() or fm_dispatch() on the same context return FM_ERR_BUSY for valid arguments.
 */
typedef void (*fm_event_fn)(const fm_event *event, void *user);

/**
 * @brief Create a file-watching context.
 *
 * @param[in] config Configuration, or NULL to use defaults; not retained.
 * @param[out] out Required output pointer; receives the context, or NULL on failure.
 * @return FM_OK on success, or an error code.
 *
 * Release the context with fm_destroy().
 */
fm_result fm_create(const fm_config *config, fm_context **out);

/**
 * @brief Destroy a context, its watches and its event batches.
 *
 * @param[in] ctx Context to destroy, or NULL.
 *
 * Do not call from an event callback or concurrently with any operation on this context.
 * All threads calling fm_wake() must finish before destruction.
 * User pointers supplied by the application are never freed.
 */
void fm_destroy(fm_context *ctx);

/**
 * @brief Register an existing regular file or directory for change notifications.
 *
 * @param[in] ctx Context that will own the watch.
 * @param[in] desc Required registration options; the structure and path are not retained.
 * @param[out] out Required output pointer; receives the watch ID, or zero on failure.
 * @return FM_OK on success, or an error code; FM_ERR_BUSY during a callback on this context.
 *
 * Registration establishes a baseline without reporting existing entries as new.
 * IDs are never reused within a context. AUTO falls back to polling only when the
 * native backend is unavailable or reports an unsupported operation.
 * A file watch survives deletion/recreation while its parent directory remains available.
 * Adding a watch preserves the previously delivered batch.
 */
fm_result fm_watch(fm_context *ctx, const fm_watch_desc *desc, fm_watch_id *out);

/**
 * @brief Remove an active or inactive watch and discard its undelivered events.
 *
 * @param[in] ctx Context that owns the watch.
 * @param[in] watch Nonzero identifier returned by fm_watch().
 * @return FM_OK on success, FM_ERR_NOT_FOUND for an unknown nonzero ID,
 *         FM_ERR_INVALID_ARGUMENT for NULL ctx or a zero ID, or FM_ERR_BUSY during dispatch.
 *
 * Removing a watch preserves the previously delivered batch and does not free its user pointer.
 */
fm_result fm_unwatch(fm_context *ctx, fm_watch_id watch);

/**
 * @brief Read one batch of change hints and control notifications.
 *
 * @param[in] ctx Context to read from.
 * @param[in] timeout_ms Maximum wait in milliseconds; 0 does not wait, -1 waits indefinitely.
 *                      Other negative values are invalid.
 * @param[out] events Required output pointer; receives a borrowed array, or NULL for an empty
 * batch.
 * @param[out] count Required output pointer; receives the number of events.
 * @return FM_OK on success, including a timeout or wake; otherwise an error code.
 *         Errors set any supplied outputs to NULL and zero.
 *
 * The batch and its strings live until the next read/dispatch or context destruction.
 * Watch additions/removals preserve that lifetime. A timeout or wake may yield an empty
 * batch; already collected events can still be returned. The timeout bounds waiting,
 * not filesystem scanning. Events may be duplicated or coalesced, and do not form an
 * atomic filesystem snapshot. Calls during a callback on this context return FM_ERR_BUSY.
 */
fm_result fm_read(fm_context *ctx, int timeout_ms, const fm_event **events, size_t *count);

/**
 * @brief Read one batch and invoke a callback for each event on the calling thread.
 *
 * @param[in] ctx Context to read from.
 * @param[in] timeout_ms Wait limit with the same meaning as in fm_read(); excludes callback time.
 * @param[in] callback Required event handler.
 * @param[in] user Borrowed pointer passed unchanged to each callback; may be NULL.
 * @return FM_OK on success, including an empty batch, or an error code from reading/validation.
 *
 * Event lifetimes and timeout behavior follow fm_read(). During callbacks, watch, unwatch,
 * read and dispatch on this context return FM_ERR_BUSY for valid arguments. Do not destroy
 * the context from a callback.
 */
fm_result fm_dispatch(fm_context *ctx, int timeout_ms, fm_event_fn callback, void *user);

/**
 * @brief Interrupt a read/dispatch wait, including one that has not started yet.
 *
 * @param[in] ctx Live context to wake.
 * @return FM_OK when the wake is queued or coalesced with a pending wake, or an error code.
 *
 * This is the only context operation callable concurrently with other operations.
 * The context must outlive all wake calls. Multiple wakes may coalesce.
 * Do not call from a signal handler.
 */
fm_result fm_wake(fm_context *ctx);

/**
 * @brief Query the backend selected for a registered watch.
 *
 * @param[in] ctx Context that owns the watch.
 * @param[in] watch Watch identifier.
 * @return The selected backend, or FM_BACKEND_AUTO for NULL ctx or an invalid ID.
 *
 * Inactive watches retain their backend until removed with fm_unwatch().
 */
fm_backend fm_watch_backend(const fm_context *ctx, fm_watch_id watch);

/**
 * @brief Query whether a backend is compiled into the library.
 *
 * @param[in] backend Backend to query; AUTO checks whether any usable backend was compiled in.
 * @return Nonzero if compiled in, or zero if unavailable or invalid.
 *
 * Availability does not guarantee support for a particular filesystem or permission to watch it.
 */
int fm_backend_available(fm_backend backend);

/**
 * @brief Describe a result code with a human-readable message.
 *
 * @param[in] result Result code to describe.
 * @return A static string, or "unknown error" for an unrecognized code. Do not free it.
 */
const char *fm_result_string(fm_result result);
#ifdef __cplusplus
}
#endif
#endif /* FILEMON_H_INCLUDED */

#if defined(FILEMON_IMPLEMENTATION) && !defined(FILEMON_IMPLEMENTED)
#define FILEMON_IMPLEMENTED
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#if defined(FILEMON_MALLOC) || defined(FILEMON_REALLOC) || defined(FILEMON_FREE)
#if !defined(FILEMON_MALLOC) || !defined(FILEMON_REALLOC) || !defined(FILEMON_FREE)
#error "Override all of FILEMON_MALLOC, FILEMON_REALLOC and FILEMON_FREE"
#endif
#else
#define FILEMON_MALLOC malloc
#define FILEMON_REALLOC realloc
#define FILEMON_FREE free
#endif

typedef struct fm__win_item
{
    char *path;
    DWORD attributes, volume;
    uint64_t size, modified, identity;
} fm__win_item;

typedef struct fm__win_snapshot
{
    fm__win_item *items;
    size_t count, capacity;
} fm__win_snapshot;

typedef struct fm__win_watch
{
    fm_watch_id id;
    wchar_t *base;
    char *name;
    uint32_t flags;
    void *user;
    fm_backend backend;
    int active, pending, rescan, lost, error_pending;
    fm_result error;
    DWORD native_error;
    uint64_t identity, next_scan;
    DWORD volume;
    HANDLE directory;
    OVERLAPPED overlapped;

    union
    {
        DWORD alignment;
        unsigned char bytes[32768];
    } buffer;

    char *rename_from;
    uint64_t rename_deadline;
    fm__win_snapshot snapshot;
    struct fm__win_watch *next;
} fm__win_watch;

struct fm_context
{
    HANDLE completion;
    fm__win_watch *watches;
    fm_watch_id next_id;
    fm_event *events;
    size_t count, capacity;
    uint32_t interval, queue_capacity;
    uint64_t next_check;
    int busy;
    fm_result fatal;
};

static fm_result fm__win_error(DWORD e)
{
    switch (e)
    {
    case ERROR_SUCCESS:
        return FM_OK;
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
        return FM_ERR_NOT_FOUND;
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION:
        return FM_ERR_PERMISSION;
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY:
        return FM_ERR_NO_MEMORY;
    case ERROR_INVALID_PARAMETER:
    case ERROR_NO_UNICODE_TRANSLATION:
        return FM_ERR_INVALID_ARGUMENT;
    case ERROR_NOT_SUPPORTED:
    case ERROR_INVALID_FUNCTION:
        return FM_ERR_UNSUPPORTED;
    case ERROR_TOO_MANY_OPEN_FILES:
    case ERROR_NOT_ENOUGH_QUOTA:
        return FM_ERR_LIMIT;
    default:
        return FM_ERR_IO;
    }
}

static char *fm__win_copy(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = (char *)FILEMON_MALLOC(n);
    if (p)
        memcpy(p, s, n);
    return p;
}

static char *fm__win_utf8(const wchar_t *s, int length)
{
    int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s, length, NULL, 0, NULL, NULL);
    char *p;
    if (!n)
        return NULL;
    p = (char *)FILEMON_MALLOC((size_t)n + 1);
    if (!p)
    {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s, length, p, n, NULL, NULL))
    {
        FILEMON_FREE(p);
        return NULL;
    }
    p[n] = 0;
    for (n = 0; p[n]; ++n)
        if (p[n] == '\\')
            p[n] = '/';
    return p;
}

static wchar_t *fm__win_wide(const char *s)
{
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    wchar_t *p;
    if (!n)
        return NULL;
    p = (wchar_t *)FILEMON_MALLOC((size_t)n * sizeof(*p));
    if (!p)
    {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, p, n))
    {
        FILEMON_FREE(p);
        return NULL;
    }
    for (n = 0; p[n]; ++n)
        if (p[n] == '/')
            p[n] = '\\';
    return p;
}

static wchar_t *fm__win_absolute(const char *s)
{
    wchar_t *input = fm__win_wide(s), *full, *result;
    DWORD n;
    size_t length, prefix;
    if (!input)
        return NULL;
    n = GetFullPathNameW(input, 0, NULL, NULL);
    if (!n)
    {
        FILEMON_FREE(input);
        return NULL;
    }
    full = (wchar_t *)FILEMON_MALLOC(((size_t)n + 1) * sizeof(*full));
    if (!full)
    {
        FILEMON_FREE(input);
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    if (!GetFullPathNameW(input, n + 1, full, NULL))
    {
        FILEMON_FREE(input);
        FILEMON_FREE(full);
        return NULL;
    }
    FILEMON_FREE(input);
    length = wcslen(full);
    while (length > 3 && full[length - 1] == '\\')
        full[--length] = 0;
    if (!wcsncmp(full, L"\\\\?\\", 4))
        return full;
    prefix = full[0] == '\\' && full[1] == '\\' ? 6 : 4;
    result = (wchar_t *)FILEMON_MALLOC((length + prefix + 1) * sizeof(*result));
    if (!result)
    {
        FILEMON_FREE(full);
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    if (prefix == 6)
    {
        wcscpy(result, L"\\\\?\\UNC\\");
        wcscpy(result + 8, full + 2);
    }
    else
    {
        wcscpy(result, L"\\\\?\\");
        wcscpy(result + 4, full);
    }
    FILEMON_FREE(full);
    return result;
}

static wchar_t *fm__win_resolve(const char *path)
{
    wchar_t *absolute = fm__win_absolute(path), *resolved;
    HANDLE handle;
    DWORD n, saved;
    if (!absolute)
        return NULL;
    handle = CreateFileW(absolute, FILE_READ_ATTRIBUTES,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                         OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    saved = GetLastError();
    FILEMON_FREE(absolute);
    if (handle == INVALID_HANDLE_VALUE)
    {
        SetLastError(saved);
        return NULL;
    }
    n = GetFinalPathNameByHandleW(handle, NULL, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!n)
    {
        saved = GetLastError();
        CloseHandle(handle);
        SetLastError(saved);
        return NULL;
    }
    resolved = (wchar_t *)FILEMON_MALLOC(((size_t)n + 1) * sizeof(*resolved));
    if (!resolved)
    {
        CloseHandle(handle);
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    if (!GetFinalPathNameByHandleW(handle, resolved, n + 1, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS))
    {
        saved = GetLastError();
        CloseHandle(handle);
        FILEMON_FREE(resolved);
        SetLastError(saved);
        return NULL;
    }
    CloseHandle(handle);
    return resolved;
}

static wchar_t *fm__win_path(const wchar_t *base, const char *relative)
{
    wchar_t *tail = fm__win_wide(relative), *p;
    size_t a = wcslen(base), b;
    if (!tail)
        return NULL;
    b = wcslen(tail);
    p = (wchar_t *)FILEMON_MALLOC((a + b + 2) * sizeof(*p));
    if (p)
    {
        memcpy(p, base, a * sizeof(*p));
        if (b && a && base[a - 1] != '\\')
            p[a++] = '\\';
        memcpy(p + a, tail, (b + 1) * sizeof(*p));
    }
    else
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    FILEMON_FREE(tail);
    return p;
}

static int fm__win_stat(const wchar_t *path, fm__win_item *item)
{
    BY_HANDLE_FILE_INFORMATION info;
    HANDLE h = CreateFileW(
        path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    DWORD saved;
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    if (!GetFileInformationByHandle(h, &info))
    {
        saved = GetLastError();
        CloseHandle(h);
        SetLastError(saved);
        return -1;
    }
    CloseHandle(h);
    item->attributes = info.dwFileAttributes;
    item->volume = info.dwVolumeSerialNumber;
    item->size = ((uint64_t)info.nFileSizeHigh << 32) | info.nFileSizeLow;
    item->modified =
        ((uint64_t)info.ftLastWriteTime.dwHighDateTime << 32) | info.ftLastWriteTime.dwLowDateTime;
    item->identity = ((uint64_t)info.nFileIndexHigh << 32) | info.nFileIndexLow;
    return 0;
}

static fm_entry_type fm__win_type(DWORD attributes)
{
    if (attributes & FILE_ATTRIBUTE_REPARSE_POINT)
        return FM_ENTRY_SYMLINK;
    return attributes & FILE_ATTRIBUTE_DIRECTORY ? FM_ENTRY_DIRECTORY : FM_ENTRY_FILE;
}

static void fm__win_snapshot_free(fm__win_snapshot *s)
{
    size_t i;
    for (i = 0; i < s->count; ++i)
        FILEMON_FREE(s->items[i].path);
    FILEMON_FREE(s->items);
    memset(s, 0, sizeof(*s));
}
#ifndef FILEMON_NO_POLL
static int fm__win_scan(fm__win_watch *w, const char *relative, fm__win_snapshot *s)
{
    wchar_t *path = fm__win_path(w->base, relative);
    fm__win_item item;
    HANDLE find;
    WIN32_FIND_DATAW data;
    DWORD saved;
    wchar_t *pattern;
    if (!path)
        return -1;
    if (fm__win_stat(path, &item))
    {
        saved = GetLastError();
        FILEMON_FREE(path);
        if (w->name && (saved == ERROR_FILE_NOT_FOUND || saved == ERROR_PATH_NOT_FOUND))
            return 0;
        SetLastError(saved);
        return -1;
    }
    if (s->count == s->capacity)
    {
        size_t cap = s->capacity ? s->capacity * 2 : 32;
        fm__win_item *p;
        if (cap < s->capacity || cap > SIZE_MAX / sizeof(*p))
        {
            FILEMON_FREE(path);
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            return -1;
        }
        p = (fm__win_item *)FILEMON_REALLOC(s->items, cap * sizeof(*p));
        if (!p)
        {
            FILEMON_FREE(path);
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            return -1;
        }
        s->items = p;
        s->capacity = cap;
    }
    item.path = fm__win_copy(relative);
    if (!item.path)
    {
        FILEMON_FREE(path);
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return -1;
    }
    s->items[s->count++] = item;
    if (!(item.attributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (item.attributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        (relative[0] && !(w->flags & FM_WATCH_RECURSIVE)) || w->name)
    {
        FILEMON_FREE(path);
        return 0;
    }
    pattern = fm__win_path(path, "*");
    FILEMON_FREE(path);
    if (!pattern)
        return -1;
    find = FindFirstFileW(pattern, &data);
    saved = GetLastError();
    FILEMON_FREE(pattern);
    if (find == INVALID_HANDLE_VALUE)
    {
        if (saved == ERROR_FILE_NOT_FOUND)
            return 0;
        SetLastError(saved);
        return -1;
    }
    do
    {
        char *name, *child;
        size_t a, b;
        if (!wcscmp(data.cFileName, L".") || !wcscmp(data.cFileName, L".."))
            continue;
        name = fm__win_utf8(data.cFileName, -1);
        if (!name)
            goto fail;
        a = strlen(relative);
        b = strlen(name);
        child = (char *)FILEMON_MALLOC(a + b + 2);
        if (!child)
        {
            FILEMON_FREE(name);
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            goto fail;
        }
        memcpy(child, relative, a);
        if (a)
            child[a++] = '/';
        memcpy(child + a, name, b + 1);
        FILEMON_FREE(name);
        if (fm__win_scan(w, child, s))
        {
            FILEMON_FREE(child);
            goto fail;
        }
        FILEMON_FREE(child);
    } while (FindNextFileW(find, &data));
    saved = GetLastError();
    FindClose(find);
    if (saved != ERROR_NO_MORE_FILES)
    {
        SetLastError(saved);
        return -1;
    }
    return 0;
fail:
    saved = GetLastError();
    FindClose(find);
    SetLastError(saved);
    return -1;
}

static int fm__win_compare(const void *a, const void *b)
{
    return strcmp(((const fm__win_item *)a)->path, ((const fm__win_item *)b)->path);
}
#endif
static void fm__win_clear(fm_context *c)
{
    size_t i;
    for (i = 0; i < c->count; ++i)
    {
        FILEMON_FREE((void *)c->events[i].path);
        FILEMON_FREE((void *)c->events[i].old_path);
    }
    c->count = 0;
}

static int fm__win_emit(fm_context *c, fm__win_watch *w, fm_event_type type, const char *path,
                        const char *old, fm_entry_type kind)
{
    fm_event e;
    if (path && c->count >= c->queue_capacity)
    {
        w->rescan = 1;
        return 0;
    }
    memset(&e, 0, sizeof(e));
    e.watch = w->id;
    e.watch_user = w->user;
    e.type = type;
    e.entry_type = kind;
    if (type == FM_EVENT_ERROR || type == FM_EVENT_WATCH_LOST)
    {
        e.error = w->error;
        e.native_error = w->native_error;
    }
    if (path && !(e.path = fm__win_copy(path)))
        goto fail;
    if (old && !(e.old_path = fm__win_copy(old)))
        goto fail;
    if (c->count == c->capacity)
    {
        size_t cap = c->capacity ? c->capacity * 2 : 32;
        fm_event *p;
        if (cap < c->capacity || cap > SIZE_MAX / sizeof(*p))
            goto fail;
        p = (fm_event *)FILEMON_REALLOC(c->events, cap * sizeof(*p));
        if (!p)
            goto fail;
        c->events = p;
        c->capacity = cap;
    }
    c->events[c->count++] = e;
    return 1;
fail:
    FILEMON_FREE((void *)e.path);
    FILEMON_FREE((void *)e.old_path);
    w->rescan = 1;
    c->fatal = FM_ERR_NO_MEMORY;
    return -1;
}

static void fm__win_fault(fm__win_watch *w, DWORD error, int lost)
{
    w->error = fm__win_error(error);
    w->native_error = error;
    if (lost)
    {
        w->active = 0;
        w->lost = 1;
    }
    else
        w->error_pending = 1;
}
#ifndef FILEMON_NO_WINDOWS
static int fm__win_arm(fm__win_watch *w)
{
    memset(&w->overlapped, 0, sizeof(w->overlapped));
    if (!ReadDirectoryChangesW(w->directory, w->buffer.bytes, sizeof(w->buffer.bytes),
                               (w->flags & FM_WATCH_RECURSIVE) != 0,
                               FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                                   FILE_NOTIFY_CHANGE_ATTRIBUTES | FILE_NOTIFY_CHANGE_SIZE |
                                   FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_CREATION,
                               NULL, &w->overlapped, NULL))
        return -1;
    w->pending = 1;
    return 0;
}

/* Do not expose notifications beneath a directory reparse point. */
static int fm__win_accept(fm__win_watch *w, const char *path)
{
    char *copy = fm__win_copy(path), *p;
    int accept = 1;
    if (!copy)
        return -1;
    for (p = copy; *p; ++p)
        if (*p == '/')
        {
            wchar_t *wide;
            DWORD attr;
            *p = 0;
            wide = fm__win_path(w->base, copy);
            *p = '/';
            if (!wide)
            {
                accept = -1;
                break;
            }
            attr = GetFileAttributesW(wide);
            FILEMON_FREE(wide);
            if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_REPARSE_POINT))
            {
                accept = 0;
                break;
            }
        }
    FILEMON_FREE(copy);
    return accept;
}

static void fm__win_records(fm_context *c, fm__win_watch *w, DWORD bytes)
{
    DWORD offset = 0;
    if (!bytes)
    {
        w->rescan = 1;
        FILEMON_FREE(w->rename_from);
        w->rename_from = NULL;
        return;
    }
    while (offset < bytes)
    {
        FILE_NOTIFY_INFORMATION header;
        const FILE_NOTIFY_INFORMATION *r = &header;
        char *path;
        fm_entry_type kind = FM_ENTRY_UNKNOWN;
        wchar_t *wide;
        DWORD attr;
        int accepted;
        if (bytes - offset < offsetof(FILE_NOTIFY_INFORMATION, FileName))
        {
            w->rescan = 1;
            break;
        }
        /* Some providers pack records on WCHAR boundaries rather than DWORD
         * boundaries. Copy scalar fields before accessing an unaligned header. */
        memcpy(&header, w->buffer.bytes + offset, offsetof(FILE_NOTIFY_INFORMATION, FileName));
        if (r->FileNameLength % sizeof(wchar_t) ||
            r->FileNameLength > bytes - offset - offsetof(FILE_NOTIFY_INFORMATION, FileName))
        {
            w->rescan = 1;
            break;
        }
        path = fm__win_utf8((const wchar_t *)(w->buffer.bytes + offset +
                                              offsetof(FILE_NOTIFY_INFORMATION, FileName)),
                            (int)(r->FileNameLength / sizeof(wchar_t)));
        if (!path)
        {
            DWORD error = GetLastError();
            fm__win_fault(w, error, 0);
            if (error == ERROR_NOT_ENOUGH_MEMORY)
                c->fatal = FM_ERR_NO_MEMORY;
            w->rescan = 1;
            break;
        }
        accepted = fm__win_accept(w, path);
        if (accepted < 0)
        {
            FILEMON_FREE(path);
            c->fatal = FM_ERR_NO_MEMORY;
            w->rescan = 1;
            break;
        }
        wide = fm__win_path(w->base, path);
        if (wide)
        {
            attr = GetFileAttributesW(wide);
            if (attr != INVALID_FILE_ATTRIBUTES)
                kind = fm__win_type(attr);
            FILEMON_FREE(wide);
        }
        else
        {
            FILEMON_FREE(path);
            c->fatal = FM_ERR_NO_MEMORY;
            w->rescan = 1;
            break;
        }
        if (w->rename_from &&
            (r->Action != FILE_ACTION_RENAMED_NEW_NAME || GetTickCount64() > w->rename_deadline))
        {
            fm__win_emit(c, w, FM_EVENT_REMOVED, w->rename_from, NULL, FM_ENTRY_UNKNOWN);
            FILEMON_FREE(w->rename_from);
            w->rename_from = NULL;
        }
        if (accepted && (!w->name || !strcmp(w->name, path)))
        {
            if (r->Action == FILE_ACTION_RENAMED_OLD_NAME)
            {
                if (w->rename_from)
                    fm__win_emit(c, w, FM_EVENT_REMOVED, w->rename_from, NULL, FM_ENTRY_UNKNOWN);
                FILEMON_FREE(w->rename_from);
                w->rename_from = path;
                path = NULL;
                w->rename_deadline = GetTickCount64() + 50;
            }
            else if (r->Action == FILE_ACTION_RENAMED_NEW_NAME)
            {
                fm__win_emit(c, w, w->rename_from ? FM_EVENT_RENAMED : FM_EVENT_CREATED, path,
                             w->rename_from, kind);
                FILEMON_FREE(w->rename_from);
                w->rename_from = NULL;
            }
            else if (r->Action == FILE_ACTION_ADDED)
                fm__win_emit(c, w, FM_EVENT_CREATED, path, NULL, kind);
            else if (r->Action == FILE_ACTION_REMOVED)
                fm__win_emit(c, w, FM_EVENT_REMOVED, path, NULL, kind);
            else if (r->Action == FILE_ACTION_MODIFIED)
                fm__win_emit(c, w, FM_EVENT_MODIFIED, path, NULL, kind);
            else
                w->rescan = 1;
        }
        FILEMON_FREE(path);
        if (!r->NextEntryOffset)
            break;
        if (r->NextEntryOffset < offsetof(FILE_NOTIFY_INFORMATION, FileName) + r->FileNameLength ||
            r->NextEntryOffset % sizeof(wchar_t) || r->NextEntryOffset >= bytes - offset)
        {
            w->rescan = 1;
            break;
        }
        offset += r->NextEntryOffset;
    }
    if (w->rescan)
    {
        FILEMON_FREE(w->rename_from);
        w->rename_from = NULL;
    }
}
#endif
/* Completion records hold watch addresses. Removed watches are retired until
 * their cancellation completion is drained; no completed I/O can refer to freed memory. */
static int fm__win_complete(fm_context *c, DWORD timeout)
{
    DWORD bytes = 0, error;
    ULONG_PTR key = 0;
    OVERLAPPED *overlapped = NULL;
    BOOL ok = GetQueuedCompletionStatus(c->completion, &bytes, &key, &overlapped, timeout);
    error = ok ? ERROR_SUCCESS : GetLastError();
    if (!overlapped)
        return ok ? 1 : error == WAIT_TIMEOUT ? 0 : -1;
#ifndef FILEMON_NO_WINDOWS
    {
        fm__win_watch *w = (fm__win_watch *)key;
        w->pending = 0;
        if (!w->active)
            return 2;
        if (error == ERROR_NOTIFY_ENUM_DIR)
        {
            w->rescan = 1;
            FILEMON_FREE(w->rename_from);
            w->rename_from = NULL;
        }
        else if (error)
        {
            fm__win_fault(w, error, 1);
            return 2;
        }
        else
            fm__win_records(c, w, bytes);
        if (fm__win_arm(w))
            fm__win_fault(w, GetLastError(), 1);
    }
#else
    (void)key;
#endif
    return 2;
}

static void fm__win_free(fm__win_watch *w)
{
    if (w->directory != INVALID_HANDLE_VALUE)
        CloseHandle(w->directory);
    fm__win_snapshot_free(&w->snapshot);
    FILEMON_FREE(w->rename_from);
    FILEMON_FREE(w->base);
    FILEMON_FREE(w->name);
    FILEMON_FREE(w);
}

int fm_backend_available(fm_backend backend)
{
#ifndef FILEMON_NO_WINDOWS
    if (backend == FM_BACKEND_AUTO || backend == FM_BACKEND_WINDOWS)
        return 1;
#endif
#ifndef FILEMON_NO_POLL
    if (backend == FM_BACKEND_AUTO || backend == FM_BACKEND_POLL)
        return 1;
#endif
    (void)backend;
    return 0;
}

const char *fm_result_string(fm_result r)
{
    static const char *messages[] = {"success",
                                     "invalid argument",
                                     "not found",
                                     "permission denied",
                                     "unsupported backend or operation",
                                     "resource limit",
                                     "out of memory",
                                     "context is busy",
                                     "I/O error"};
    return (unsigned)r < sizeof(messages) / sizeof(messages[0]) ? messages[r] : "unknown error";
}

fm_result fm_create(const fm_config *config, fm_context **out)
{
    fm_context *c;
    if (!out)
        return FM_ERR_INVALID_ARGUMENT;
    *out = NULL;
    c = (fm_context *)FILEMON_MALLOC(sizeof(*c));
    if (!c)
        return FM_ERR_NO_MEMORY;
    memset(c, 0, sizeof(*c));
    c->next_id = 1;
    c->interval = config && config->poll_interval_ms ? config->poll_interval_ms : 250;
    c->queue_capacity = config && config->queue_capacity ? config->queue_capacity : 4096;
    c->completion = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 1);
    if (!c->completion)
    {
        fm_result r = fm__win_error(GetLastError());
        FILEMON_FREE(c);
        return r;
    }
    *out = c;
    return FM_OK;
}

void fm_destroy(fm_context *c)
{
    fm__win_watch *w;
    if (!c || c->busy)
        return;
    for (w = c->watches; w; w = w->next)
    {
        w->active = 0;
        if (w->pending)
            CancelIoEx(w->directory, &w->overlapped);
    }
    for (w = c->watches; w; w = w->next)
        while (w->pending)
            (void)fm__win_complete(c, INFINITE);
    while ((w = c->watches) != NULL)
    {
        c->watches = w->next;
        fm__win_free(w);
    }
    fm__win_clear(c);
    FILEMON_FREE(c->events);
    CloseHandle(c->completion);
    FILEMON_FREE(c);
}

fm_result fm_watch(fm_context *c, const fm_watch_desc *desc, fm_watch_id *out)
{
    fm__win_watch *w;
    fm__win_item info;
    fm_result result = FM_OK;
    if (out)
        *out = 0;
    if (!c || !desc || !out || !desc->path || !*desc->path ||
        (desc->flags & ~(uint32_t)FM_WATCH_RECURSIVE) || desc->backend < FM_BACKEND_AUTO ||
        desc->backend > FM_BACKEND_EVENT_PORTS)
        return FM_ERR_INVALID_ARGUMENT;
    if (c->busy)
        return FM_ERR_BUSY;
    if (!fm_backend_available(desc->backend))
        return FM_ERR_UNSUPPORTED;
    if (!c->next_id)
        return FM_ERR_LIMIT;
    w = (fm__win_watch *)FILEMON_MALLOC(sizeof(*w));
    if (!w)
        return FM_ERR_NO_MEMORY;
    memset(w, 0, sizeof(*w));
    w->directory = INVALID_HANDLE_VALUE;
    w->base = fm__win_resolve(desc->path);
    if (!w->base || fm__win_stat(w->base, &info))
    {
        result = fm__win_error(GetLastError());
        goto fail;
    }
    if (info.attributes & FILE_ATTRIBUTE_REPARSE_POINT)
    {
        result = FM_ERR_UNSUPPORTED;
        goto fail;
    }
    if (!(info.attributes & FILE_ATTRIBUTE_DIRECTORY))
    {
        wchar_t *slash;
        if (desc->flags)
        {
            result = FM_ERR_INVALID_ARGUMENT;
            goto fail;
        }
        slash = wcsrchr(w->base, '\\');
        if (!slash)
        {
            result = FM_ERR_INVALID_ARGUMENT;
            goto fail;
        }
        w->name = fm__win_utf8(slash + 1, -1);
        if (!w->name)
        {
            result = fm__win_error(GetLastError());
            goto fail;
        }
        /* Preserve the trailing separator of an extended drive root. */
        if (slash > w->base && slash[-1] == ':')
            slash[1] = 0;
        else
            *slash = 0;
        if (fm__win_stat(w->base, &info))
        {
            result = fm__win_error(GetLastError());
            goto fail;
        }
    }
    w->identity = info.identity;
    w->volume = info.volume;
    w->flags = desc->flags;
    w->user = desc->user;
    w->backend = desc->backend;
    if (w->backend == FM_BACKEND_AUTO)
    {
#ifndef FILEMON_NO_WINDOWS
        w->backend = FM_BACKEND_WINDOWS;
#else
        w->backend = FM_BACKEND_POLL;
#endif
    }
#ifndef FILEMON_NO_WINDOWS
    if (w->backend == FM_BACKEND_WINDOWS)
    {
        w->directory = CreateFileW(
            w->base, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            NULL, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        if (w->directory == INVALID_HANDLE_VALUE ||
            !CreateIoCompletionPort(w->directory, c->completion, (ULONG_PTR)w, 0) || fm__win_arm(w))
        {
            result = fm__win_error(GetLastError());
#ifndef FILEMON_NO_POLL
            if (result == FM_ERR_UNSUPPORTED && desc->backend == FM_BACKEND_AUTO)
            {
                if (w->directory != INVALID_HANDLE_VALUE)
                    CloseHandle(w->directory);
                w->directory = INVALID_HANDLE_VALUE;
                w->backend = FM_BACKEND_POLL;
            }
            else
#endif
                goto fail;
        }
    }
#endif
#ifndef FILEMON_NO_POLL
    if (w->backend == FM_BACKEND_POLL)
    {
        if (fm__win_scan(w, w->name ? w->name : "", &w->snapshot))
        {
            result = fm__win_error(GetLastError());
            goto fail;
        }
        if (w->snapshot.count > 1)
            qsort(w->snapshot.items, w->snapshot.count, sizeof(*w->snapshot.items),
                  fm__win_compare);
        w->next_scan = GetTickCount64() + c->interval;
    }
#endif
    w->active = 1;
    w->id = c->next_id++;
    w->next = c->watches;
    c->watches = w;
    *out = w->id;
    return FM_OK;
fail:
    fm__win_free(w);
    return result;
}

fm_result fm_unwatch(fm_context *c, fm_watch_id id)
{
    fm__win_watch *w;
    if (!c || !id)
        return FM_ERR_INVALID_ARGUMENT;
    if (c->busy)
        return FM_ERR_BUSY;
    for (w = c->watches; w && w->id != id; w = w->next)
    {
    }
    if (!w)
        return FM_ERR_NOT_FOUND;
    w->active = 0;
    w->id = 0;
    w->lost = w->error_pending = w->rescan = 0;
    if (w->pending)
        CancelIoEx(w->directory, &w->overlapped);
    /* Reclamation happens during the next read or destruction, preserving batches. */
    return FM_OK;
}

fm_backend fm_watch_backend(const fm_context *c, fm_watch_id id)
{
    fm__win_watch *w;
    if (c && id)
        for (w = c->watches; w; w = w->next)
            if (w->id == id)
                return w->backend;
    return FM_BACKEND_AUTO;
}

fm_result fm_wake(fm_context *c)
{
    if (!c)
        return FM_ERR_INVALID_ARGUMENT;
    return PostQueuedCompletionStatus(c->completion, 0, 0, NULL) ? FM_OK
                                                                 : fm__win_error(GetLastError());
}
#ifndef FILEMON_NO_POLL
static void fm__win_poll(fm_context *c, fm__win_watch *w)
{
    fm__win_snapshot s = {NULL, 0, 0};
    size_t i = 0, j = 0;
    if (fm__win_scan(w, w->name ? w->name : "", &s))
    {
        DWORD error = GetLastError();
        fm__win_fault(w, error, 0);
        if (error == ERROR_NO_UNICODE_TRANSLATION)
            w->rescan = 1;
        fm__win_snapshot_free(&s);
        return;
    }
    if (s.count > 1)
        qsort(s.items, s.count, sizeof(*s.items), fm__win_compare);
    while (i < w->snapshot.count || j < s.count)
    {
        fm__win_item *a = i < w->snapshot.count ? &w->snapshot.items[i] : NULL;
        fm__win_item *b = j < s.count ? &s.items[j] : NULL;
        int order = !a ? 1 : !b ? -1 : strcmp(a->path, b->path);
        if (order < 0)
        {
            fm__win_emit(c, w, FM_EVENT_REMOVED, a->path, NULL, fm__win_type(a->attributes));
            ++i;
        }
        else if (order > 0)
        {
            fm__win_emit(c, w, FM_EVENT_CREATED, b->path, NULL, fm__win_type(b->attributes));
            ++j;
        }
        else
        {
            if (a->identity != b->identity || a->volume != b->volume ||
                fm__win_type(a->attributes) != fm__win_type(b->attributes))
            {
                fm__win_emit(c, w, FM_EVENT_REMOVED, a->path, NULL, fm__win_type(a->attributes));
                fm__win_emit(c, w, FM_EVENT_CREATED, b->path, NULL, fm__win_type(b->attributes));
            }
            else if (a->size != b->size || a->modified != b->modified ||
                     a->attributes != b->attributes)
                fm__win_emit(c, w, FM_EVENT_MODIFIED, b->path, NULL, fm__win_type(b->attributes));
            ++i;
            ++j;
        }
    }
    fm__win_snapshot_free(&w->snapshot);
    w->snapshot = s;
}
#endif
fm_result fm_read(fm_context *c, int timeout_ms, const fm_event **events, size_t *count)
{
    uint64_t end;
    int woke = 0;
    if (events)
        *events = NULL;
    if (count)
        *count = 0;
    if (!c || !events || !count || timeout_ms < -1)
        return FM_ERR_INVALID_ARGUMENT;
    if (c->busy)
        return FM_ERR_BUSY;
    c->busy = 1;
    c->fatal = FM_OK;
    fm__win_clear(c);
    end = timeout_ms < 0 ? UINT64_MAX : GetTickCount64() + (uint64_t)timeout_ms;
    for (;;)
    {
        uint64_t now = GetTickCount64(), deadline = end;
        fm__win_watch **link, *w;
        int iteration, rc;
        for (iteration = 0; iteration < 64; ++iteration)
        {
            rc = fm__win_complete(c, 0);
            if (rc == 1)
                woke = 1;
            if (rc <= 0)
            {
                if (rc < 0)
                    c->fatal = fm__win_error(GetLastError());
                break;
            }
        }
        for (link = &c->watches; (w = *link) != NULL;)
        {
            if (!w->id && !w->pending)
            {
                *link = w->next;
                fm__win_free(w);
                continue;
            }
            link = &w->next;
            if (!w->id)
                continue;
            if (w->active && now >= c->next_check)
            {
                fm__win_item info;
                if (fm__win_stat(w->base, &info))
                {
                    DWORD e = GetLastError();
                    fm__win_fault(w, e, e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND);
                }
                else if (info.identity != w->identity || info.volume != w->volume ||
                         !(info.attributes & FILE_ATTRIBUTE_DIRECTORY))
                    fm__win_fault(w, ERROR_PATH_NOT_FOUND, 1);
            }
#ifndef FILEMON_NO_POLL
            if (w->active && w->backend == FM_BACKEND_POLL)
            {
                if (now >= w->next_scan)
                {
                    fm__win_poll(c, w);
                    w->next_scan = now + c->interval;
                }
                if (w->next_scan < deadline)
                    deadline = w->next_scan;
            }
#endif
            if (w->rename_from && w->active)
            {
                if (now >= w->rename_deadline)
                {
                    fm__win_emit(c, w, FM_EVENT_REMOVED, w->rename_from, NULL, FM_ENTRY_UNKNOWN);
                    FILEMON_FREE(w->rename_from);
                    w->rename_from = NULL;
                }
                else if (w->rename_deadline < deadline)
                    deadline = w->rename_deadline;
            }
            if (w->rescan &&
                fm__win_emit(c, w, FM_EVENT_RESCAN_REQUIRED, NULL, NULL, FM_ENTRY_UNKNOWN) > 0)
                w->rescan = 0;
            if (w->error_pending &&
                fm__win_emit(c, w, FM_EVENT_ERROR, NULL, NULL, FM_ENTRY_UNKNOWN) > 0)
                w->error_pending = 0;
            if (w->lost &&
                fm__win_emit(c, w, FM_EVENT_WATCH_LOST, NULL, NULL, FM_ENTRY_UNKNOWN) > 0)
                w->lost = 0;
        }
        if (now >= c->next_check)
            c->next_check = now + c->interval;
        if (c->next_check < deadline)
            deadline = c->next_check;
        if (c->fatal != FM_OK || c->count || woke || now >= end)
            break;
        now = GetTickCount64();
        rc = fm__win_complete(c, deadline <= now              ? 0
                                 : deadline - now >= INFINITE ? INFINITE - 1
                                                              : (DWORD)(deadline - now));
        if (rc == 1)
            woke = 1;
        if (rc < 0)
        {
            c->fatal = fm__win_error(GetLastError());
            break;
        }
    }
    c->busy = 0;
    if (c->fatal != FM_OK)
    {
        fm__win_watch *w;
        for (w = c->watches; w; w = w->next)
            if (w->active)
                w->rescan = 1;
        return c->fatal;
    }
    *events = c->count ? c->events : NULL;
    *count = c->count;
    return FM_OK;
}

fm_result fm_dispatch(fm_context *c, int timeout_ms, fm_event_fn callback, void *user)
{
    const fm_event *events;
    size_t count, i;
    fm_result r;
    if (!callback)
        return FM_ERR_INVALID_ARGUMENT;
    r = fm_read(c, timeout_ms, &events, &count);
    if (r != FM_OK)
        return r;
    c->busy = 1;
    for (i = 0; i < count; ++i)
        callback(&events[i], user);
    c->busy = 0;
    return FM_OK;
}

#else /* POSIX implementation */
#if defined(__APPLE__) && !defined(FILEMON_NO_FSEVENTS)
#define FM__FSEVENTS 1
#include <CoreServices/CoreServices.h>
#include <dispatch/dispatch.h>
#include <pthread.h>
#endif
#include <sys/types.h>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <time.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#if defined(__linux__) && !defined(FILEMON_NO_INOTIFY)
#define FM__INOTIFY 1
#include <sys/inotify.h>
#endif
#if defined(FILEMON_MALLOC) || defined(FILEMON_REALLOC) || defined(FILEMON_FREE)
#if !defined(FILEMON_MALLOC) || !defined(FILEMON_REALLOC) || !defined(FILEMON_FREE)
#error "Override all of FILEMON_MALLOC, FILEMON_REALLOC and FILEMON_FREE"
#endif
#else
#define FILEMON_MALLOC malloc
#define FILEMON_REALLOC realloc
#define FILEMON_FREE free
#endif

typedef struct fm__item
{
    char *path;
    struct stat st;
} fm__item;

typedef struct fm__snapshot
{
    fm__item *items;
    size_t count, capacity;
} fm__snapshot;
typedef struct fm__watch fm__watch;

typedef struct fm__ops
{
    fm_backend kind;
    fm_result (*init)(fm_context *);
    fm_result (*add)(fm_context *, fm__watch *);
    void (*remove)(fm_context *, fm__watch *);
    void (*collect)(fm_context *, int64_t);
    void (*recover)(fm_context *, fm__watch *);
    int64_t (*deadline)(fm_context *);
    void (*destroy)(fm_context *);
} fm__ops;
#ifdef FM__INOTIFY
typedef struct fm__reg
{
    int wd;
    size_t refs;
    struct fm__reg *next;
} fm__reg;

typedef struct fm__member
{
    fm__reg *reg;
    char *relative;
    struct fm__member *next;
} fm__member;

typedef struct fm__move
{
    uint32_t cookie;
    fm_watch_id watch;
    char *path;
    fm_entry_type type;
    int64_t expires;
    struct fm__move *next;
} fm__move;
#endif
struct fm__watch
{
    fm_watch_id id;
    char *base, *name;
    struct stat anchor;
    int is_file, active, rescan, lost, error_pending, rebuild;
    fm_result error;
    int native_error;
    uint32_t flags;
    void *user;
    const fm__ops *ops;
    fm__snapshot snapshot;
    int64_t next_scan;
#ifdef FM__INOTIFY
    fm__member *members;
#endif
#ifdef FM__FSEVENTS
    FSEventStreamRef stream;
    pthread_mutex_t notification_lock;
    int notification_dirty, notification_rescan, notification_lock_ready;
    fm_context *owner;
#endif
    fm__watch *next;
};

struct fm_context
{
    fm__watch *watches;
    fm_watch_id next_id;
    uint32_t interval, queue_capacity;
    int wake_pipe[2], busy;
#ifdef FM__FSEVENTS
    dispatch_queue_t notification_queue;
#endif
    int64_t next_check;
    fm_event *events;
    size_t count, capacity;
    fm_result fatal;
#ifdef FM__INOTIFY
    int inotify_fd, overflow;
    fm__reg *regs;
    fm__move *moves;
    size_t move_count;
#endif
};

#ifdef FILEMON_TESTING
static int fm__test_scan_error;
#ifdef FM__INOTIFY
static int fm__test_registration_error;
#endif
#endif

static fm_result fm__errno(int e)
{
    switch (e)
    {
    case ENOENT:
    case ENOTDIR:
        return FM_ERR_NOT_FOUND;
    case EACCES:
    case EPERM:
        return FM_ERR_PERMISSION;
    case ENOMEM:
        return FM_ERR_NO_MEMORY;
    case EMFILE:
    case ENFILE:
    case ENOSPC:
    case EOVERFLOW:
        return FM_ERR_LIMIT;
    case ENOSYS:
    case ENOTSUP:
        return FM_ERR_UNSUPPORTED;
    case EINVAL:
        return FM_ERR_INVALID_ARGUMENT;
    default:
        return FM_ERR_IO;
    }
}

static int64_t fm__now(void)
{
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t) != 0)
        return 0;
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static char *fm__copy(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = (char *)FILEMON_MALLOC(n);
    if (!p)
    {
        errno = ENOMEM;
        return NULL;
    }
    memcpy(p, s, n);
    return p;
}

static char *fm__join(const char *a, const char *b)
{
    size_t na = strlen(a), nb = strlen(b);
    int slash = na && nb && a[na - 1] != '/';
    char *p;
    if (na > SIZE_MAX - nb - 2)
    {
        errno = ENOMEM;
        return NULL;
    }
    p = (char *)FILEMON_MALLOC(na + nb + (size_t)slash + 1);
    if (!p)
    {
        errno = ENOMEM;
        return NULL;
    }
    memcpy(p, a, na);
    if (slash)
        p[na++] = '/';
    memcpy(p + na, b, nb + 1);
    return p;
}

static fm_entry_type fm__type(mode_t m)
{
    if (S_ISDIR(m))
        return FM_ENTRY_DIRECTORY;
    if (S_ISREG(m))
        return FM_ENTRY_FILE;
    if (S_ISLNK(m))
        return FM_ENTRY_SYMLINK;
    return FM_ENTRY_UNKNOWN;
}

static int fm__same(const struct stat *a, const struct stat *b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

#if !defined(FILEMON_NO_POLL) || defined(FM__FSEVENTS)
static int fm__changed(const struct stat *a, const struct stat *b)
{
#if defined(__APPLE__)
#define FM__MT st_mtimespec
#define FM__CT st_ctimespec
#else
#define FM__MT st_mtim
#define FM__CT st_ctim
#endif
    return a->st_mode != b->st_mode || a->st_uid != b->st_uid || a->st_gid != b->st_gid ||
           a->st_size != b->st_size || a->FM__MT.tv_sec != b->FM__MT.tv_sec ||
           a->FM__MT.tv_nsec != b->FM__MT.tv_nsec || a->FM__CT.tv_sec != b->FM__CT.tv_sec ||
           a->FM__CT.tv_nsec != b->FM__CT.tv_nsec;
#undef FM__MT
#undef FM__CT
}
#endif

static fm__watch *fm__find(const fm_context *c, fm_watch_id id)
{
    fm__watch *w;
    for (w = c->watches; w; w = w->next)
        if (w->id == id)
            return w;
    return NULL;
}

static void fm__snapshot_free(fm__snapshot *s)
{
    size_t i;
    for (i = 0; i < s->count; ++i)
        FILEMON_FREE(s->items[i].path);
    FILEMON_FREE(s->items);
    memset(s, 0, sizeof(*s));
}

static int fm__snapshot_add(fm__snapshot *s, const char *path, const struct stat *st)
{
    char *copy;
    if (s->count == s->capacity)
    {
        size_t cap = s->capacity ? s->capacity * 2 : 32;
        fm__item *p;
        if (cap < s->capacity || cap > SIZE_MAX / sizeof(*p))
        {
            errno = ENOMEM;
            return -1;
        }
        p = (fm__item *)FILEMON_REALLOC(s->items, cap * sizeof(*p));
        if (!p)
        {
            errno = ENOMEM;
            return -1;
        }
        s->items = p;
        s->capacity = cap;
    }
    copy = fm__copy(path);
    if (!copy)
        return -1;
    s->items[s->count].path = copy;
    s->items[s->count++].st = *st;
    return 0;
}

static void fm__clear_events(fm_context *c)
{
    size_t i;
    for (i = 0; i < c->count; ++i)
    {
        FILEMON_FREE((void *)c->events[i].path);
        FILEMON_FREE((void *)c->events[i].old_path);
    }
    c->count = 0;
}

static int fm__emit(fm_context *c, fm__watch *w, fm_event_type type, const char *path,
                    const char *old, fm_entry_type entry)
{
    fm_event e;
    int control = type >= FM_EVENT_RESCAN_REQUIRED;
    if (!control && c->count >= c->queue_capacity)
    {
        w->rescan = 1;
        return 0;
    }
    memset(&e, 0, sizeof(e));
    e.watch = w->id;
    e.type = type;
    e.entry_type = entry;
    e.watch_user = w->user;
    if (type == FM_EVENT_ERROR || type == FM_EVENT_WATCH_LOST)
    {
        e.error = w->error;
        e.native_error = w->native_error;
    }
    if (path)
    {
        e.path = fm__copy(path);
        if (!e.path)
            goto oom;
    }
    if (old)
    {
        e.old_path = fm__copy(old);
        if (!e.old_path)
            goto oom;
    }
    if (c->count == c->capacity)
    {
        size_t cap = c->capacity ? c->capacity * 2 : 32;
        fm_event *p;
        if (cap < c->capacity || cap > SIZE_MAX / sizeof(*p))
            goto oom;
        p = (fm_event *)FILEMON_REALLOC(c->events, cap * sizeof(*p));
        if (!p)
            goto oom;
        c->events = p;
        c->capacity = cap;
    }
    c->events[c->count++] = e;
    return 0;
oom:
    FILEMON_FREE((void *)e.path);
    FILEMON_FREE((void *)e.old_path);
    w->rescan = 1;
    c->fatal = FM_ERR_NO_MEMORY;
    return -1;
}

static void fm__error(fm__watch *w, int e)
{
    w->error = fm__errno(e);
    w->native_error = e;
    w->error_pending = 1;
}

static void fm__lose(fm_context *c, fm__watch *w, int e)
{
    if (!w->active)
        return;
    w->active = 0;
    w->lost = 1;
    w->error = fm__errno(e);
    w->native_error = e;
    w->ops->remove(c, w);
}

static int fm__controls(fm_context *c)
{
    fm__watch *w;
    for (w = c->watches; w; w = w->next)
    {
        if (w->rescan && fm__emit(c, w, FM_EVENT_RESCAN_REQUIRED, NULL, NULL, FM_ENTRY_UNKNOWN))
            return -1;
        if (w->error_pending && fm__emit(c, w, FM_EVENT_ERROR, NULL, NULL, FM_ENTRY_UNKNOWN))
            return -1;
        if (w->lost && fm__emit(c, w, FM_EVENT_WATCH_LOST, NULL, NULL, FM_ENTRY_UNKNOWN))
            return -1;
    }
    /* Clear only after the complete batch can be returned to the caller. */
    for (w = c->watches; w; w = w->next)
        w->rescan = w->error_pending = w->lost = 0;
    return 0;
}

static int fm__fd_flags(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
        return -1;
    flags = fcntl(fd, F_GETFD, 0);
    return flags < 0 ? -1 : fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
}

#ifdef FM__INOTIFY
static int fm__member_add(fm_context *c, const char *absolute, const char *relative,
                          fm__member **list)
{
    fm__member *m = (fm__member *)FILEMON_MALLOC(sizeof(*m));
    fm__reg *r;
    int wd;
    if (!m)
    {
        errno = ENOMEM;
        return -1;
    }
    m->relative = fm__copy(relative);
    if (!m->relative)
    {
        FILEMON_FREE(m);
        return -1;
    }
#ifdef FILEMON_TESTING
    if (fm__test_registration_error)
    {
        FILEMON_FREE(m->relative);
        FILEMON_FREE(m);
        errno = fm__test_registration_error;
        return -1;
    }
#endif
    wd = inotify_add_watch(c->inotify_fd, absolute,
                           IN_CREATE | IN_DELETE | IN_MODIFY | IN_ATTRIB | IN_MOVED_FROM |
                               IN_MOVED_TO | IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR |
                               IN_DONT_FOLLOW);
    if (wd < 0)
    {
        FILEMON_FREE(m->relative);
        FILEMON_FREE(m);
        return -1;
    }
    for (r = c->regs; r && r->wd != wd; r = r->next)
    {
    }
    if (!r)
    {
        r = (fm__reg *)FILEMON_MALLOC(sizeof(*r));
        if (!r)
        {
            inotify_rm_watch(c->inotify_fd, wd);
            FILEMON_FREE(m->relative);
            FILEMON_FREE(m);
            errno = ENOMEM;
            return -1;
        }
        r->wd = wd;
        r->refs = 0;
        r->next = c->regs;
        c->regs = r;
    }
    ++r->refs;
    m->reg = r;
    m->next = *list;
    *list = m;
    return 0;
}

static void fm__members_free(fm_context *c, fm__member *m)
{
    while (m)
    {
        fm__member *next = m->next;
        fm__reg *r = m->reg;
        if (--r->refs == 0)
        {
            fm__reg **link = &c->regs;
            while (*link != r)
                link = &(*link)->next;
            *link = r->next;
            if (c->inotify_fd >= 0)
                inotify_rm_watch(c->inotify_fd, r->wd);
            FILEMON_FREE(r);
        }
        FILEMON_FREE(m->relative);
        FILEMON_FREE(m);
        m = next;
    }
}
#endif

/* Common traversal. Register each directory before enumerating its children.
 * Snapshot == NULL collects directory registrations without retaining files. */
static int fm__walk(fm_context *c, fm__watch *w, const char *relative, fm__snapshot *snapshot,
                    void *members)
{
    char *absolute = fm__join(w->base, relative);
    DIR *dir = NULL;
    int fd = -1, saved = 0;
    struct stat st;
    struct dirent *entry;
    if (!absolute)
        return -1;
#ifdef FILEMON_TESTING
    if (fm__test_scan_error)
    {
        errno = fm__test_scan_error;
        goto fail;
    }
#endif
    fd = open(absolute, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        goto fail;
    if (fstat(fd, &st) < 0)
        goto fail;
    if (snapshot && fm__snapshot_add(snapshot, relative, &st) < 0)
        goto fail;
#ifdef FM__INOTIFY
    if (members && fm__member_add(c, absolute, relative, (fm__member **)members) < 0)
        goto fail;
#else
    (void)c;
    (void)members;
#endif
    dir = fdopendir(fd);
    if (!dir)
        goto fail;
    fd = -1;
    for (;;)
    {
        char *child;
        errno = 0;
        entry = readdir(dir);
        if (!entry)
        {
            if (errno)
                goto fail;
            break;
        }
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
            continue;
        if (fstatat(dirfd(dir), entry->d_name, &st, AT_SYMLINK_NOFOLLOW) < 0)
            goto fail;
        child = fm__join(relative, entry->d_name);
        if (!child)
            goto fail;
        if (S_ISDIR(st.st_mode) && (w->flags & FM_WATCH_RECURSIVE))
        {
            int rc = fm__walk(c, w, child, snapshot, members);
            FILEMON_FREE(child);
            if (rc < 0)
                goto fail;
        }
        else
        {
            int rc = snapshot ? fm__snapshot_add(snapshot, child, &st) : 0;
            FILEMON_FREE(child);
            if (rc < 0)
                goto fail;
        }
    }
    closedir(dir);
    FILEMON_FREE(absolute);
    return 0;
fail:
    saved = errno;
    if (dir)
        closedir(dir);
    if (fd >= 0)
        close(fd);
    FILEMON_FREE(absolute);
    errno = saved;
    return -1;
}

#if !defined(FILEMON_NO_POLL) || defined(FM__FSEVENTS)
static int fm__item_compare(const void *a, const void *b)
{
    return strcmp(((const fm__item *)a)->path, ((const fm__item *)b)->path);
}

static int fm__snapshot_take(fm_context *c, fm__watch *w, fm__snapshot *s)
{
    if (w->is_file)
    {
        struct stat st;
        char *path = fm__join(w->base, w->name);
        int rc, saved;
        if (!path)
            return -1;
        rc = lstat(path, &st);
        saved = errno;
        FILEMON_FREE(path);
        if (rc < 0)
        {
            errno = saved;
            return saved == ENOENT ? 0 : -1;
        }
        return fm__snapshot_add(s, w->name, &st);
    }
    if (fm__walk(c, w, "", s, NULL) < 0)
        return -1;
    if (s->count > 1)
        qsort(s->items, s->count, sizeof(*s->items), fm__item_compare);
    return 0;
}

#ifndef FILEMON_NO_POLL
static fm_result fm__poll_init(fm_context *c)
{
    (void)c;
    return FM_OK;
}

static fm_result fm__poll_add(fm_context *c, fm__watch *w)
{
    if (fm__snapshot_take(c, w, &w->snapshot) < 0)
        return fm__errno(errno);
    w->next_scan = fm__now() + c->interval;
    return FM_OK;
}

static void fm__poll_remove(fm_context *c, fm__watch *w)
{
    (void)c;
    fm__snapshot_free(&w->snapshot);
}

#endif
static void fm__poll_collect(fm_context *c, int64_t now)
{
    fm__watch *w;
    for (w = c->watches; w; w = w->next)
    {
        fm__snapshot s;
        size_t i = 0, j = 0;
        if (!w->active)
            continue;
#ifdef FM__FSEVENTS
        if (w->ops->kind == FM_BACKEND_FSEVENTS)
        {
            int dirty;
            pthread_mutex_lock(&w->notification_lock);
            dirty = w->notification_dirty;
            w->notification_dirty = 0;
            if (w->notification_rescan)
                w->rescan = 1;
            w->notification_rescan = 0;
            pthread_mutex_unlock(&w->notification_lock);
            if (!dirty)
                continue;
        }
        else
#endif
            if (w->ops->kind != FM_BACKEND_POLL || w->next_scan > now)
            continue;
        memset(&s, 0, sizeof(s));
        w->next_scan = now + c->interval;
        if (fm__snapshot_take(c, w, &s) < 0)
        {
            fm__error(w, errno);
#ifdef FM__FSEVENTS
            if (w->ops->kind == FM_BACKEND_FSEVENTS)
            {
                pthread_mutex_lock(&w->notification_lock);
                w->notification_dirty = 1;
                pthread_mutex_unlock(&w->notification_lock);
            }
#endif
            fm__snapshot_free(&s);
            continue;
        }
        while (i < w->snapshot.count || j < s.count)
        {
            fm__item *a = i < w->snapshot.count ? &w->snapshot.items[i] : NULL;
            fm__item *b = j < s.count ? &s.items[j] : NULL;
            int order = !a ? 1 : !b ? -1 : strcmp(a->path, b->path);
            if (order < 0)
            {
                fm__emit(c, w, FM_EVENT_REMOVED, a->path, NULL, fm__type(a->st.st_mode));
                ++i;
            }
            else if (order > 0)
            {
                fm__emit(c, w, FM_EVENT_CREATED, b->path, NULL, fm__type(b->st.st_mode));
                ++j;
            }
            else
            {
                if (!fm__same(&a->st, &b->st) ||
                    (a->st.st_mode & S_IFMT) != (b->st.st_mode & S_IFMT))
                {
                    fm__emit(c, w, FM_EVENT_REMOVED, a->path, NULL, fm__type(a->st.st_mode));
                    fm__emit(c, w, FM_EVENT_CREATED, b->path, NULL, fm__type(b->st.st_mode));
                }
                else if (fm__changed(&a->st, &b->st))
                {
                    fm__emit(c, w, FM_EVENT_MODIFIED, b->path, NULL, fm__type(b->st.st_mode));
                }
                ++i;
                ++j;
            }
        }
        fm__snapshot_free(&w->snapshot);
        w->snapshot = s;
    }
}

#ifndef FILEMON_NO_POLL
static void fm__poll_recover(fm_context *c, fm__watch *w)
{
    (void)c;
    (void)w;
}

static int64_t fm__poll_deadline(fm_context *c)
{
    int64_t deadline = INT64_MAX;
    fm__watch *w;
    for (w = c->watches; w; w = w->next)
        if (w->active && w->ops->kind == FM_BACKEND_POLL && w->next_scan < deadline)
            deadline = w->next_scan;
    return deadline;
}

static void fm__poll_destroy(fm_context *c)
{
    (void)c;
}

static const fm__ops fm__poll_ops = {FM_BACKEND_POLL,   fm__poll_init,    fm__poll_add,
                                     fm__poll_remove,   fm__poll_collect, fm__poll_recover,
                                     fm__poll_deadline, fm__poll_destroy};
#endif
#endif
#ifdef FM__INOTIFY
static fm_result fm__native_init(fm_context *c)
{
    if (c->inotify_fd >= 0)
        return FM_OK;
    c->inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    return c->inotify_fd < 0 ? fm__errno(errno) : FM_OK;
}

static fm_result fm__native_add(fm_context *c, fm__watch *w)
{
    fm__member *members = NULL;
    int rc =
        w->is_file ? fm__member_add(c, w->base, "", &members) : fm__walk(c, w, "", NULL, &members);
    if (rc < 0)
    {
        int saved = errno;
        fm__members_free(c, members);
        errno = saved;
        return fm__errno(saved);
    }
    fm__members_free(c, w->members);
    w->members = members;
    return FM_OK;
}

static void fm__moves_remove(fm_context *c, fm_watch_id id)
{
    fm__move **link = &c->moves;
    while (*link)
    {
        fm__move *m = *link;
        if (id && m->watch != id)
        {
            link = &m->next;
            continue;
        }
        *link = m->next;
        FILEMON_FREE(m->path);
        FILEMON_FREE(m);
        --c->move_count;
    }
}

static void fm__native_remove(fm_context *c, fm__watch *w)
{
    fm__members_free(c, w->members);
    w->members = NULL;
    fm__moves_remove(c, w->id);
}

static void fm__native_recover(fm_context *c, fm__watch *w)
{
    if (!w->active || !w->rebuild)
        return;
    w->rebuild = 0;
    w->rescan = 1;
    if (fm__native_add(c, w) != FM_OK)
        fm__lose(c, w, errno);
}

static void fm__overflow(fm_context *c)
{
    fm__watch *w;
    /* Closing first discards unread records and prevents descriptor reuse from
     * confusing the new registrations with IN_IGNORED from the old instance. */
    if (c->inotify_fd >= 0)
        close(c->inotify_fd);
    c->inotify_fd = -1;
    fm__moves_remove(c, 0);
    for (w = c->watches; w; w = w->next)
    {
        if (w->ops->kind != FM_BACKEND_INOTIFY)
            continue;
        fm__members_free(c, w->members);
        w->members = NULL;
        if (w->active)
        {
            w->rescan = 1;
            w->rebuild = 1;
        }
    }
    if (fm__native_init(c) != FM_OK)
    {
        int saved = errno;
        for (w = c->watches; w; w = w->next)
            if (w->ops->kind == FM_BACKEND_INOTIFY)
                fm__lose(c, w, saved);
    }
    c->overflow = 0;
}

static void fm__expire_moves(fm_context *c, int64_t now)
{
    fm__move **link = &c->moves;
    while (*link)
    {
        fm__move *m = *link;
        fm__watch *w;
        if (m->expires > now)
        {
            link = &m->next;
            continue;
        }
        w = fm__find(c, m->watch);
        if (w && w->active)
        {
            fm__emit(c, w, FM_EVENT_REMOVED, m->path, NULL, m->type);
            if (m->type == FM_ENTRY_DIRECTORY)
                w->rebuild = 1;
        }
        *link = m->next;
        FILEMON_FREE(m->path);
        FILEMON_FREE(m);
        --c->move_count;
    }
}

static int fm__under(const char *path, const char *prefix)
{
    size_t n = strlen(prefix);
    return !strncmp(path, prefix, n) && (path[n] == '/' || path[n] == '\0');
}

static void fm__native_event(fm_context *c, const struct inotify_event *e, int64_t now)
{
    fm__watch *w;
    if (e->mask & IN_Q_OVERFLOW)
    {
        c->overflow = 1;
        return;
    }
    for (w = c->watches; w; w = w->next)
    {
        fm__member *member;
        fm__move *pending;
        fm_entry_type type = (e->mask & IN_ISDIR) ? FM_ENTRY_DIRECTORY : FM_ENTRY_UNKNOWN;
        char *path;
        int suppressed = 0;
        if (!w->active || w->ops->kind != FM_BACKEND_INOTIFY || w->rebuild)
            continue;
        for (member = w->members; member && member->reg->wd != e->wd; member = member->next)
        {
        }
        if (!member)
            continue;
        if (e->mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_UNMOUNT | IN_IGNORED))
        {
            if (!member->relative[0])
                fm__lose(c, w, ENOENT);
            else
            {
                w->rebuild = 1;
                w->rescan = 1;
            }
            continue;
        }
        if (w->is_file && (!e->len || strcmp(e->name, w->name)))
            continue;
        path = fm__join(member->relative, e->len ? e->name : "");
        if (!path)
        {
            c->fatal = FM_ERR_NO_MEMORY;
            w->rescan = 1;
            continue;
        }
        /* A moved-out directory's inode remains watched until reconciliation.
         * Never leak its subsequent changes as if still inside this watch. */
        for (pending = c->moves; pending; pending = pending->next)
            if (pending->watch == w->id && pending->type == FM_ENTRY_DIRECTORY &&
                fm__under(path, pending->path))
            {
                suppressed = 1;
                break;
            }
        if (suppressed)
        {
            w->rescan = 1;
            FILEMON_FREE(path);
            continue;
        }
        if (!(e->mask & (IN_DELETE | IN_MOVED_FROM)))
        {
            char *absolute = fm__join(w->base, path);
            struct stat st;
            if (absolute)
            {
                if (lstat(absolute, &st) == 0)
                    type = fm__type(st.st_mode);
                FILEMON_FREE(absolute);
            }
            else
            {
                c->fatal = FM_ERR_NO_MEMORY;
                w->rescan = 1;
            }
        }
        if (e->mask & IN_MOVED_FROM)
        {
            fm__move *m =
                c->move_count < c->queue_capacity ? (fm__move *)FILEMON_MALLOC(sizeof(*m)) : NULL;
            if (!m)
            {
                w->rescan = 1;
                if (type == FM_ENTRY_DIRECTORY)
                    w->rebuild = 1;
            }
            else
            {
                m->cookie = e->cookie;
                m->watch = w->id;
                m->path = path;
                m->type = type;
                m->expires = now + 50;
                m->next = c->moves;
                c->moves = m;
                ++c->move_count;
                path = NULL;
            }
        }
        else if (e->mask & IN_MOVED_TO)
        {
            fm__move **link = &c->moves;
            while (*link && ((*link)->watch != w->id || (*link)->cookie != e->cookie))
                link = &(*link)->next;
            if (*link)
            {
                fm__move *m = *link;
                fm__emit(c, w, FM_EVENT_RENAMED, path, m->path, type);
                *link = m->next;
                FILEMON_FREE(m->path);
                FILEMON_FREE(m);
                --c->move_count;
            }
            else
                fm__emit(c, w, FM_EVENT_CREATED, path, NULL, type);
            if (e->mask & IN_ISDIR)
                w->rebuild = 1;
        }
        else if (e->mask & IN_CREATE)
        {
            fm__emit(c, w, FM_EVENT_CREATED, path, NULL, type);
            if (e->mask & IN_ISDIR)
                w->rebuild = 1;
        }
        else if (e->mask & IN_DELETE)
        {
            fm__emit(c, w, FM_EVENT_REMOVED, path, NULL, type);
            if (e->mask & IN_ISDIR)
                w->rebuild = 1;
        }
        else if (e->mask & (IN_MODIFY | IN_ATTRIB))
        {
            fm__emit(c, w, FM_EVENT_MODIFIED, path, NULL, type);
        }
        FILEMON_FREE(path);
    }
}

static void fm__native_collect(fm_context *c, int64_t now)
{
    unsigned iteration;
    if (c->overflow)
    {
        fm__overflow(c);
        return;
    }
    if (c->inotify_fd < 0)
        return;
    for (iteration = 0; iteration < 8; ++iteration)
    {
        union
        {
            struct inotify_event alignment;
            unsigned char bytes[65536];
        } buffer;

        ssize_t n = read(c->inotify_fd, buffer.bytes, sizeof(buffer.bytes));
        size_t offset = 0;
        if (n < 0)
        {
            if (errno == EINTR)
                continue;
            if (errno != EAGAIN && errno != EWOULDBLOCK)
                c->fatal = fm__errno(errno);
            break;
        }
        if (!n)
            break;
        while (offset + sizeof(struct inotify_event) <= (size_t)n)
        {
            const struct inotify_event *e = (const struct inotify_event *)(buffer.bytes + offset);
            size_t size = sizeof(*e) + e->len;
            if (size > (size_t)n - offset || (e->len && !memchr(e->name, 0, e->len)))
            {
                c->overflow = 1;
                break;
            }
            fm__native_event(c, e, now);
            if (c->overflow)
                break;
            offset += size;
        }
        if (c->overflow)
        {
            fm__overflow(c);
            break;
        }
        if (c->count >= c->queue_capacity || c->fatal != FM_OK)
            break;
    }
    fm__expire_moves(c, now);
}

static int64_t fm__native_deadline(fm_context *c)
{
    int64_t deadline = INT64_MAX;
    fm__move *m;
    for (m = c->moves; m; m = m->next)
        if (m->expires < deadline)
            deadline = m->expires;
    return deadline;
}

static void fm__native_destroy(fm_context *c)
{
    fm__moves_remove(c, 0);
    if (c->inotify_fd >= 0)
        close(c->inotify_fd);
}

static const fm__ops fm__native_ops = {FM_BACKEND_INOTIFY,  fm__native_init,    fm__native_add,
                                       fm__native_remove,   fm__native_collect, fm__native_recover,
                                       fm__native_deadline, fm__native_destroy};
#endif

#ifdef FM__FSEVENTS
/* FSEvents is a coalescing invalidation source. Reconcile snapshots on the owner
 * thread so callbacks never invoke custom allocators or change delivered batches. */
static void fm__mac_callback(ConstFSEventStreamRef stream, void *info, size_t count, void *paths,
                             const FSEventStreamEventFlags flags[],
                             const FSEventStreamEventId ids[])
{
    fm__watch *w = (fm__watch *)info;
    size_t i;
    (void)stream;
    (void)paths;
    (void)ids;
    pthread_mutex_lock(&w->notification_lock);
    w->notification_dirty = 1;
    for (i = 0; i < count; ++i)
        if (flags[i] &
            (kFSEventStreamEventFlagMustScanSubDirs | kFSEventStreamEventFlagUserDropped |
             kFSEventStreamEventFlagKernelDropped | kFSEventStreamEventFlagEventIdsWrapped))
            w->notification_rescan = 1;
    pthread_mutex_unlock(&w->notification_lock);
    (void)fm_wake(w->owner);
}

static void fm__mac_barrier(void *unused)
{
    (void)unused;
}

static fm_result fm__mac_init(fm_context *c)
{
    if (!c->notification_queue)
        c->notification_queue = dispatch_queue_create("filemon.events", DISPATCH_QUEUE_SERIAL);
    return c->notification_queue ? FM_OK : FM_ERR_NO_MEMORY;
}

static void fm__mac_remove(fm_context *c, fm__watch *w)
{
    if (w->stream)
    {
        FSEventStreamStop(w->stream);
        FSEventStreamInvalidate(w->stream);
        dispatch_sync_f(c->notification_queue, NULL, fm__mac_barrier);
        FSEventStreamRelease(w->stream);
        w->stream = NULL;
    }
    if (w->notification_lock_ready)
    {
        pthread_mutex_destroy(&w->notification_lock);
        w->notification_lock_ready = 0;
    }
    fm__snapshot_free(&w->snapshot);
}

static fm_result fm__mac_add(fm_context *c, fm__watch *w)
{
    CFStringRef path;
    CFArrayRef paths;
    FSEventStreamContext context = {0, NULL, NULL, NULL, NULL};
    if (pthread_mutex_init(&w->notification_lock, NULL))
        return FM_ERR_IO;
    w->notification_lock_ready = 1;
    w->owner = c;
    context.info = w;
    path = CFStringCreateWithFileSystemRepresentation(kCFAllocatorDefault, w->base);
    if (!path)
        return FM_ERR_INVALID_ARGUMENT;
    paths = CFArrayCreate(kCFAllocatorDefault, (const void **)&path, 1, &kCFTypeArrayCallBacks);
    CFRelease(path);
    if (!paths)
        return FM_ERR_NO_MEMORY;
    w->stream = FSEventStreamCreate(
        kCFAllocatorDefault, fm__mac_callback, &context, paths, kFSEventStreamEventIdSinceNow, 0.02,
        kFSEventStreamCreateFlagFileEvents | kFSEventStreamCreateFlagWatchRoot |
            kFSEventStreamCreateFlagNoDefer);
    CFRelease(paths);
    if (!w->stream)
        return FM_ERR_IO;
    FSEventStreamSetDispatchQueue(w->stream, c->notification_queue);
    if (!FSEventStreamStart(w->stream))
        return FM_ERR_IO;
    if (fm__snapshot_take(c, w, &w->snapshot) < 0)
        return fm__errno(errno);
    return FM_OK;
}

static void fm__mac_collect(fm_context *c, int64_t now)
{
    fm__poll_collect(c, now);
}

static void fm__mac_recover(fm_context *c, fm__watch *w)
{
    (void)c;
    (void)w;
}

static int64_t fm__mac_deadline(fm_context *c)
{
    (void)c;
    return INT64_MAX;
}

static void fm__mac_destroy(fm_context *c)
{
    if (c->notification_queue)
        dispatch_release(c->notification_queue);
}

static const fm__ops fm__mac_ops = {FM_BACKEND_FSEVENTS, fm__mac_init,    fm__mac_add,
                                    fm__mac_remove,      fm__mac_collect, fm__mac_recover,
                                    fm__mac_deadline,    fm__mac_destroy};
#endif

static const fm__ops *fm__backend(fm_backend backend)
{
#ifdef FM__INOTIFY
    if (backend == FM_BACKEND_AUTO || backend == FM_BACKEND_INOTIFY)
        return &fm__native_ops;
#endif
#ifdef FM__FSEVENTS
    if (backend == FM_BACKEND_AUTO || backend == FM_BACKEND_FSEVENTS)
        return &fm__mac_ops;
#endif
#ifndef FILEMON_NO_POLL
    if (backend == FM_BACKEND_AUTO || backend == FM_BACKEND_POLL)
        return &fm__poll_ops;
#endif
    (void)backend;
    return NULL;
}

int fm_backend_available(fm_backend backend)
{
    return fm__backend(backend) != NULL;
}

const char *fm_result_string(fm_result r)
{
    switch (r)
    {
    case FM_OK:
        return "success";
    case FM_ERR_INVALID_ARGUMENT:
        return "invalid argument";
    case FM_ERR_NOT_FOUND:
        return "not found";
    case FM_ERR_PERMISSION:
        return "permission denied";
    case FM_ERR_UNSUPPORTED:
        return "unsupported backend or operation";
    case FM_ERR_LIMIT:
        return "resource limit";
    case FM_ERR_NO_MEMORY:
        return "out of memory";
    case FM_ERR_BUSY:
        return "context is busy";
    case FM_ERR_IO:
        return "I/O error";
    default:
        return "unknown error";
    }
}

fm_result fm_create(const fm_config *config, fm_context **out)
{
    fm_context *c;
    if (!out)
        return FM_ERR_INVALID_ARGUMENT;

    *out = NULL;
    c = (fm_context *)FILEMON_MALLOC(sizeof(*c));

    if (!c)
        return FM_ERR_NO_MEMORY;

    memset(c, 0, sizeof(*c));
    c->wake_pipe[0] = c->wake_pipe[1] = -1;
#ifdef FM__INOTIFY
    c->inotify_fd = -1;
#endif
    c->interval = config && config->poll_interval_ms ? config->poll_interval_ms : 250;
    c->queue_capacity = config && config->queue_capacity ? config->queue_capacity : 4096;
    c->next_id = 1;
    c->next_check = fm__now() + c->interval;
    if (pipe(c->wake_pipe) < 0 || fm__fd_flags(c->wake_pipe[0]) < 0 ||
        fm__fd_flags(c->wake_pipe[1]) < 0)
    {
        fm_result result = fm__errno(errno);
        fm_destroy(c);
        return result;
    }
    *out = c;
    return FM_OK;
}

static void fm__watch_free(fm_context *c, fm__watch *w)
{
    if (w->ops)
        w->ops->remove(c, w);
    fm__snapshot_free(&w->snapshot);
    FILEMON_FREE(w->base);
    FILEMON_FREE(w->name);
    FILEMON_FREE(w);
}

void fm_destroy(fm_context *c)
{
    fm__watch *w;
    if (!c || c->busy)
        return;
    while ((w = c->watches) != NULL)
    {
        c->watches = w->next;
        fm__watch_free(c, w);
    }
#ifdef FM__INOTIFY
    fm__native_ops.destroy(c);
#endif
#ifndef FILEMON_NO_POLL
    fm__poll_ops.destroy(c);
#endif
#ifdef FM__FSEVENTS
    fm__mac_ops.destroy(c);
#endif
    if (c->wake_pipe[0] >= 0)
        close(c->wake_pipe[0]);
    if (c->wake_pipe[1] >= 0)
        close(c->wake_pipe[1]);
    fm__clear_events(c);
    FILEMON_FREE(c->events);
    FILEMON_FREE(c);
}

fm_result fm_watch(fm_context *c, const fm_watch_desc *desc, fm_watch_id *out)
{
    fm__watch *w;
    char *resolved, *slash;
    struct stat st;
    fm_result result;
    if (out)
        *out = 0;
    if (!c || !desc || !out || !desc->path || !desc->path[0] ||
        (desc->flags & ~(uint32_t)FM_WATCH_RECURSIVE) || desc->backend < FM_BACKEND_AUTO ||
        desc->backend > FM_BACKEND_EVENT_PORTS)
        return FM_ERR_INVALID_ARGUMENT;
    if (c->busy)
        return FM_ERR_BUSY;
    if (!fm__backend(desc->backend))
        return FM_ERR_UNSUPPORTED;
    if (!c->next_id)
        return FM_ERR_LIMIT;
    /* realpath's temporary allocation belongs to libc, not our allocator. */
    resolved = realpath(desc->path, NULL);
    if (!resolved)
        return fm__errno(errno);
    if (stat(resolved, &st) < 0)
    {
        result = fm__errno(errno);
        free(resolved);
        return result;
    }
    if ((!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode)) ||
        (!S_ISDIR(st.st_mode) && (desc->flags & FM_WATCH_RECURSIVE)))
    {
        free(resolved);
        return FM_ERR_INVALID_ARGUMENT;
    }
    w = (fm__watch *)FILEMON_MALLOC(sizeof(*w));
    if (!w)
    {
        free(resolved);
        return FM_ERR_NO_MEMORY;
    }
    memset(w, 0, sizeof(*w));
    w->id = c->next_id;
    w->flags = desc->flags;
    w->user = desc->user;
    w->is_file = !S_ISDIR(st.st_mode);
    w->ops = fm__backend(desc->backend);
    w->base = fm__copy(resolved);
    free(resolved);
    if (!w->base)
    {
        fm__watch_free(c, w);
        return FM_ERR_NO_MEMORY;
    }
    if (w->is_file)
    {
        slash = strrchr(w->base, '/');
        w->name = fm__copy(slash + 1);
        if (!w->name)
        {
            fm__watch_free(c, w);
            return FM_ERR_NO_MEMORY;
        }
        if (slash == w->base)
            slash[1] = 0;
        else
            *slash = 0;
    }
    if (stat(w->base, &w->anchor) < 0)
    {
        result = fm__errno(errno);
        fm__watch_free(c, w);
        return result;
    }
    result = w->ops->init(c);
    if (result == FM_OK)
        result = w->ops->add(c, w);
#ifndef FILEMON_NO_POLL
    if (result == FM_ERR_UNSUPPORTED && desc->backend == FM_BACKEND_AUTO &&
        w->ops->kind != FM_BACKEND_POLL)
    {
        w->ops->remove(c, w);
        w->ops = &fm__poll_ops;
        result = w->ops->init(c);
        if (result == FM_OK)
            result = w->ops->add(c, w);
    }
#endif
    if (result != FM_OK)
    {
        fm__watch_free(c, w);
        return result;
    }
    w->active = 1;
    w->next = c->watches;
    c->watches = w;
    ++c->next_id;
    *out = w->id;
    return FM_OK;
}

fm_result fm_unwatch(fm_context *c, fm_watch_id id)
{
    fm__watch **link, *w;
    if (!c || !id)
        return FM_ERR_INVALID_ARGUMENT;
    if (c->busy)
        return FM_ERR_BUSY;
    link = &c->watches;
    while (*link && (*link)->id != id)
        link = &(*link)->next;
    if (!*link)
        return FM_ERR_NOT_FOUND;
    w = *link;
    *link = w->next;
    fm__watch_free(c, w);
    return FM_OK;
}

fm_backend fm_watch_backend(const fm_context *c, fm_watch_id id)
{
    fm__watch *w = c ? fm__find(c, id) : NULL;
    return w ? w->ops->kind : FM_BACKEND_AUTO;
}

fm_result fm_wake(fm_context *c)
{
    char byte = 1;
    ssize_t n;
    if (!c)
        return FM_ERR_INVALID_ARGUMENT;
    do
    {
        n = write(c->wake_pipe[1], &byte, 1);
    } while (n < 0 && errno == EINTR);
    if (n == 1 || (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)))
        return FM_OK;
    return fm__errno(errno);
}

static void fm__validate_roots(fm_context *c, int64_t now)
{
    fm__watch *w;
    if (now < c->next_check)
        return;
    c->next_check = now + c->interval;
    for (w = c->watches; w; w = w->next)
    {
        struct stat st;
        int rc, saved;
        if (!w->active)
            continue;
        rc = stat(w->base, &st);
        saved = errno;
        if (rc < 0)
        {
            if (saved == ENOENT || saved == ENOTDIR)
                fm__lose(c, w, saved);
            else
                fm__error(w, saved);
        }
        else if (!S_ISDIR(st.st_mode) || !fm__same(&w->anchor, &st))
            fm__lose(c, w, ENOENT);
    }
}

fm_result fm_read(fm_context *c, int timeout_ms, const fm_event **events, size_t *count)
{
    int64_t end;
    if (events)
        *events = NULL;
    if (count)
        *count = 0;
    if (!c || !events || !count || timeout_ms < -1)
        return FM_ERR_INVALID_ARGUMENT;
    if (c->busy)
        return FM_ERR_BUSY;
    c->busy = 1;
    fm__clear_events(c);
    c->fatal = FM_OK;
    end = timeout_ms < 0 ? INT64_MAX : fm__now() + timeout_ms;
    for (;;)
    {
        int64_t now = fm__now(), deadline;
        struct pollfd fds[2];
        nfds_t nfds = 1;
        int wait_ms, ready;
        char bytes[128];
        ssize_t n;
        fm__watch *w;
        int woke = 0;
        do
        {
            n = read(c->wake_pipe[0], bytes, sizeof(bytes));
            if (n > 0)
                woke = 1;
        } while (n > 0 || (n < 0 && errno == EINTR));
        fm__validate_roots(c, now);
#ifdef FM__INOTIFY
        fm__native_ops.collect(c, now);
#endif
#if defined(FM__FSEVENTS)
        fm__mac_ops.collect(c, now);
#elif !defined(FILEMON_NO_POLL)
        fm__poll_ops.collect(c, now);
#endif
        for (w = c->watches; w; w = w->next)
            if (w->active)
                w->ops->recover(c, w);
        if (c->fatal != FM_OK)
            break;
        if (fm__controls(c) < 0)
            break;
        if (c->count || woke || now >= end)
            break;
        deadline = end < c->next_check ? end : c->next_check;
#ifndef FILEMON_NO_POLL
        {
            int64_t d = fm__poll_ops.deadline(c);
            if (d < deadline)
                deadline = d;
        }
#endif
#ifdef FM__INOTIFY
        {
            int64_t d = fm__native_ops.deadline(c);
            if (d < deadline)
                deadline = d;
        }
#endif
        now = fm__now();
        wait_ms = deadline <= now ? 0 : deadline - now > INT_MAX ? INT_MAX : (int)(deadline - now);
        memset(fds, 0, sizeof(fds));
        fds[0].fd = c->wake_pipe[0];
        fds[0].events = POLLIN;
#ifdef FM__INOTIFY
        if (c->inotify_fd >= 0)
        {
            fds[1].fd = c->inotify_fd;
            fds[1].events = POLLIN;
            nfds = 2;
        }
#endif
        ready = poll(fds, nfds, wait_ms);
        if (ready < 0 && errno != EINTR)
        {
            c->fatal = fm__errno(errno);
            break;
        }
        if (ready > 0 &&
            ((fds[0].revents | (nfds == 2 ? fds[1].revents : 0)) & (POLLERR | POLLHUP | POLLNVAL)))
        {
            c->fatal = FM_ERR_IO;
            break;
        }
    }
    c->busy = 0;
    if (c->fatal != FM_OK)
    {
        /* The batch was not delivered: make that loss explicit on retry. */
        fm__watch *w;
        for (w = c->watches; w; w = w->next)
            if (w->active)
                w->rescan = 1;
        return c->fatal;
    }
    *events = c->count ? c->events : NULL;
    *count = c->count;
    return FM_OK;
}

fm_result fm_dispatch(fm_context *c, int timeout_ms, fm_event_fn callback, void *user)
{
    const fm_event *events;
    size_t count, i;
    fm_result result;
    if (!callback)
        return FM_ERR_INVALID_ARGUMENT;
    result = fm_read(c, timeout_ms, &events, &count);
    if (result != FM_OK)
        return result;
    c->busy = 1;
    for (i = 0; i < count; ++i)
        callback(&events[i], user);
    c->busy = 0;
    return FM_OK;
}
#ifdef FILEMON_TESTING
/* Internal fault injection; no exported symbols or production API. */
static void fm__test_overflow(fm_context *c)
{
#ifdef FM__INOTIFY
    c->overflow = 1;
#else
    (void)c;
#endif
}
#endif
#endif /* platform */
#endif /* implementation */
