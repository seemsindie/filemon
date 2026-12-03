/* Shared public-contract tests. Platform helpers perform filesystem operations;
 * every assertion below runs against each backend available in this build. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
static long budget = -1;
static size_t live;

static void *allocate(size_t n)
{
    void *p;
    if (!budget)
        return NULL;
    if (budget > 0)
        --budget;
    p = malloc(n);
    if (p)
        ++live;
    return p;
}

static void *resize(void *old, size_t n)
{
    int fresh = old == NULL;
    void *p;
    if (!budget)
        return NULL;
    if (budget > 0)
        --budget;
    p = realloc(old, n);
    if (p && fresh)
        ++live;
    return p;
}

static void release(void *p)
{
    if (p)
    {
        assert(live);
        --live;
        free(p);
    }
}

#define FILEMON_MALLOC allocate
#define FILEMON_REALLOC resize
#define FILEMON_FREE release
#define FILEMON_IMPLEMENTATION
#include "filemon.h"
#ifndef _WIN32
#include <pthread.h>
#endif
#define CHECK(x)                                                                                   \
    do                                                                                             \
    {                                                                                              \
        if (!(x))                                                                                  \
        {                                                                                          \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x);                                \
            abort();                                                                               \
        }                                                                                          \
    } while (0)
static char root[2048];
static fm_context *context;

static char *full_path(const char *relative)
{
    size_t n = strlen(root) + strlen(relative) + 2;
    char *p = (char *)malloc(n);
    CHECK(p);
    snprintf(p, n, "%s/%s", root, relative);
    return p;
}

static uint64_t milliseconds(void)
{
#ifdef _WIN32
    return GetTickCount64();
#else
    struct timespec t;
    CHECK(clock_gettime(CLOCK_MONOTONIC, &t) == 0);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
#endif
}

static void make_root(void)
{
#ifdef _WIN32
    wchar_t temp[MAX_PATH], unique[MAX_PATH];
    char *utf8;
    CHECK(GetTempPathW(MAX_PATH, temp));
    CHECK(GetTempFileNameW(temp, L"fmn", 0, unique));
    CHECK(DeleteFileW(unique));
    CHECK(CreateDirectoryW(unique, NULL));
    utf8 = fm__win_utf8(unique, -1);
    CHECK(utf8);
    CHECK(strlen(utf8) < sizeof(root));
    strcpy(root, utf8);
    release(utf8);
#else
    strcpy(root, "/tmp/filemon-contract-XXXXXX");
    CHECK(mkdtemp(root));
#endif
}

static void directory(const char *name, int remove_it)
{
    char *p = full_path(name);
#ifdef _WIN32
    wchar_t *wide = fm__win_absolute(p);
    CHECK(wide);
    CHECK(remove_it ? RemoveDirectoryW(wide) : CreateDirectoryW(wide, NULL));
    release(wide);
#else
    CHECK((remove_it ? rmdir(p) : mkdir(p, 0700)) == 0);
#endif
    free(p);
}

static void put(const char *name, const char *text)
{
    char *p = full_path(name);
#ifdef _WIN32
    wchar_t *wide = fm__win_absolute(p);
    HANDLE h;
    DWORD written;
    CHECK(wide);
    h = CreateFileW(wide, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(h != INVALID_HANDLE_VALUE);
    CHECK(WriteFile(h, text, (DWORD)strlen(text), &written, NULL));
    CHECK(written == strlen(text));
    CHECK(CloseHandle(h));
    release(wide);
#else
    FILE *f = fopen(p, "wb");
    CHECK(f);
    CHECK(fwrite(text, 1, strlen(text), f) == strlen(text));
    CHECK(fclose(f) == 0);
#endif
    free(p);
}

static void erase(const char *name)
{
    char *p = full_path(name);
#ifdef _WIN32
    wchar_t *wide = fm__win_absolute(p);
    CHECK(wide);
    CHECK(DeleteFileW(wide));
    release(wide);
#else
    CHECK(unlink(p) == 0);
#endif
    free(p);
}

static void move_file(const char *from, const char *to)
{
    char *a = full_path(from), *b = full_path(to);
#ifdef _WIN32
    wchar_t *wa = fm__win_absolute(a), *wb = fm__win_absolute(b);
    CHECK(wa && wb);
    CHECK(MoveFileExW(wa, wb, MOVEFILE_REPLACE_EXISTING));
    release(wa);
    release(wb);
#else
    CHECK(rename(a, b) == 0);
#endif
    free(a);
    free(b);
}

static fm_watch_id watch(const char *path, uint32_t flags, fm_backend backend)
{
    fm_watch_desc d = {0};
    fm_watch_id id;
    fm_result result;
    d.path = path;
    d.flags = flags;
    d.backend = backend;
    d.user = context;
    result = fm_watch(context, &d, &id);
    if (result != FM_OK)
        fprintf(stderr, "watch backend=%d path=%s: %s\n", backend, path, fm_result_string(result));
    CHECK(result == FM_OK);
    CHECK(id);
    CHECK(fm_watch_backend(context, id) == backend);
    return id;
}

static int await_event(fm_watch_id id, const char *name, fm_event_type kind)
{
    uint64_t end = milliseconds() + 5000;
    while (milliseconds() < end)
    {
        const fm_event *events;
        size_t count, i;
        CHECK(fm_read(context, 50, &events, &count) == FM_OK);
        for (i = 0; i < count; ++i)
            if (events[i].watch == id && events[i].type == kind &&
                (!name ? !events[i].path : events[i].path && !strcmp(events[i].path, name)))
            {
                CHECK(events[i].watch_user == context);
                return 1;
            }
    }
    fprintf(stderr, "Missing watch=%llu kind=%d path=%s\n", (unsigned long long)id, kind,
            name ? name : "(control)");
    return 0;
}

static void drain(void)
{
    const fm_event *events;
    size_t count;
    uint64_t until = milliseconds() + 120;
    while (milliseconds() < until)
        CHECK(fm_read(context, 20, &events, &count) == FM_OK);
}

static int callbacks;

static void on_event(const fm_event *e, void *user)
{
    const fm_event *events;
    size_t count;
    CHECK(user == context);
    CHECK(e->watch_user == context);
    CHECK(fm_read(context, 0, &events, &count) == FM_ERR_BUSY);
    CHECK(fm_unwatch(context, e->watch) == FM_ERR_BUSY);
    ++callbacks;
}
#ifdef _WIN32
static DWORD WINAPI wake_thread(void *p)
{
    Sleep(30);
    CHECK(fm_wake((fm_context *)p) == FM_OK);
    return 0;
}
#else
static void *wake_thread(void *p)
{
    struct timespec t = {0, 30000000};
    nanosleep(&t, NULL);
    CHECK(fm_wake((fm_context *)p) == FM_OK);
    return NULL;
}
#endif
static void check_wake(void)
{
    const fm_event *events;
    size_t count;
#ifdef _WIN32
    HANDLE thread = CreateThread(NULL, 0, wake_thread, context, 0, NULL);
    CHECK(thread);
#else
    pthread_t thread;
    CHECK(!pthread_create(&thread, NULL, wake_thread, context));
#endif
    CHECK(fm_read(context, -1, &events, &count) == FM_OK);
#ifdef _WIN32
    CHECK(WaitForSingleObject(thread, 5000) == WAIT_OBJECT_0);
    CloseHandle(thread);
#else
    CHECK(!pthread_join(thread, NULL));
#endif
    CHECK(fm_wake(context) == FM_OK);
    CHECK(fm_read(context, -1, &events, &count) == FM_OK);
}

static void run(fm_backend backend)
{
    fm_config config = {10, 4096};
    fm_watch_id id, other;
    char *path;
    uint64_t end;
    const fm_event *events;
    size_t count;
    make_root();
    CHECK(fm_create(&config, &context) == FM_OK);
    CHECK(fm_read(context, -2, &events, &count) == FM_ERR_INVALID_ARGUMENT);
    CHECK(fm_backend_available(FM_BACKEND_AUTO));
    check_wake();
    put("existing", "baseline");
    id = watch(root, FM_WATCH_RECURSIVE, backend);
    CHECK(fm_read(context, 0, &events, &count) == FM_OK);
    CHECK(count == 0);
    put("hello", "a");
    CHECK(await_event(id, "hello", FM_EVENT_CREATED));
    drain();
    put("hello", "a longer string");
    CHECK(await_event(id, "hello", FM_EVENT_MODIFIED));
    drain();
    move_file("hello", "renamed");
    CHECK(await_event(id, "renamed",
                      backend == FM_BACKEND_INOTIFY || backend == FM_BACKEND_WINDOWS
                          ? FM_EVENT_RENAMED
                          : FM_EVENT_CREATED));
    drain();
    erase("renamed");
    CHECK(await_event(id, "renamed", FM_EVENT_REMOVED));
    drain();
    directory("sub", 0);
    drain();
    put("sub/child", "nested");
    CHECK(await_event(id, "sub/child", FM_EVENT_CREATED));
    drain();
    put("unicode-\xc3\xa9-\xe6\x96\x87", "unicode");
    CHECK(await_event(id, "unicode-\xc3\xa9-\xe6\x96\x87", FM_EVENT_CREATED));
    drain();
    other = watch(root, 0, backend);
    CHECK(fm_unwatch(context, id) == FM_OK);
    drain();
    put("after-unwatch", "still watched");
    CHECK(await_event(other, "after-unwatch", FM_EVENT_CREATED));
    drain();
    callbacks = 0;
    put("callback", "cb");
    end = milliseconds() + 5000;
    while (!callbacks && milliseconds() < end)
        CHECK(fm_dispatch(context, 50, on_event, context) == FM_OK);
    CHECK(callbacks);
    drain();
    CHECK(fm_unwatch(context, other) == FM_OK);
    drain();
    path = full_path("existing");
    id = watch(path, 0, backend);
    free(path);
    erase("existing");
    CHECK(await_event(id, "existing", FM_EVENT_REMOVED));
    drain();
    put("existing", "recreated");
    CHECK(await_event(id, "existing", FM_EVENT_CREATED));
    drain();
    put("replacement", "replacement");
    drain();
    move_file("replacement", "existing");
    CHECK(await_event(id, "existing", FM_EVENT_CREATED));
    drain();
    CHECK(fm_unwatch(context, id) == FM_OK);
    drain();
    /* Delivered strings must survive unwatch and a new registration. */
    id = watch(root, 0, backend);
    put("borrowed", "b");
    end = milliseconds() + 5000;
    for (;;)
    {
        size_t i;
        const char *borrowed = NULL;
        CHECK(fm_read(context, 50, &events, &count) == FM_OK);
        for (i = 0; i < count; ++i)
            if (events[i].path && !strcmp(events[i].path, "borrowed"))
                borrowed = events[i].path;
        if (borrowed)
        {
            CHECK(fm_unwatch(context, id) == FM_OK);
            id = watch(root, 0, backend);
            CHECK(!strcmp(borrowed, "borrowed"));
            break;
        }
        CHECK(milliseconds() < end);
    }
    CHECK(fm_unwatch(context, id) == FM_OK);
    drain();
    erase("borrowed");
    erase("existing");
    erase("after-unwatch");
    erase("callback");
    erase("unicode-\xc3\xa9-\xe6\x96\x87");
    erase("sub/child");
    directory("sub", 1);
    id = watch(root, 0, backend);
    directory("", 1);
    CHECK(await_event(id, NULL, FM_EVENT_WATCH_LOST));
    CHECK(fm_watch_backend(context, id) == backend);
    CHECK(fm_unwatch(context, id) == FM_OK);
    fm_destroy(context);
    CHECK(live == 0);
}

static void allocation_rollback(fm_backend backend)
{
    long i;
    int succeeded = 0;
    make_root();
    CHECK(fm_create(NULL, &context) == FM_OK);
    for (i = 0; i < 256; ++i)
    {
        fm_watch_desc d = {0};
        fm_watch_id id = 99;
        fm_result r;
        size_t baseline = live;
        d.path = root;
        d.backend = backend;
        budget = i;
        r = fm_watch(context, &d, &id);
        budget = -1;
        if (r == FM_OK)
        {
            CHECK(fm_unwatch(context, id) == FM_OK);
            drain();
            succeeded = 1;
        }
        else
        {
            CHECK(r == FM_ERR_NO_MEMORY);
            CHECK(!id);
        }
        CHECK(live == baseline);
        if (succeeded)
            break;
    }
    CHECK(succeeded);
    fm_destroy(context);
    directory("", 1);
    CHECK(live == 0);
}

static void case_and_symlinks(fm_backend backend)
{
    fm_config config = {10, 4096};
    fm_watch_id id;
    char *lower, *upper, *link;
    int case_sensitive, linked = 0;
    uint64_t until;
    make_root();
    put("CaseFile", "one");
    lower = full_path("casefile");
    upper = full_path("CaseFile");
    link = full_path("loop");
#ifdef _WIN32
    {
        wchar_t *wl = fm__win_absolute(lower), *wr = fm__win_absolute(root),
                *wk = fm__win_absolute(link);
        DWORD error;
        CHECK(wl && wr && wk);
        case_sensitive = GetFileAttributesW(wl) == INVALID_FILE_ATTRIBUTES;
        linked = CreateSymbolicLinkW(wk, wr, SYMBOLIC_LINK_FLAG_DIRECTORY | 2) != 0;
        error = GetLastError();
        if (!linked && error == ERROR_INVALID_PARAMETER)
        {
            linked = CreateSymbolicLinkW(wk, wr, SYMBOLIC_LINK_FLAG_DIRECTORY) != 0;
            error = GetLastError();
        }
        if (!linked)
        {
            CHECK(error == ERROR_PRIVILEGE_NOT_HELD || error == ERROR_NOT_SUPPORTED ||
                  error == ERROR_INVALID_FUNCTION);
            puts("SKIP: Windows directory symlink creation requires privilege/filesystem support");
        }
        release(wl);
        release(wr);
        release(wk);
    }
#else
    {
        struct stat st;
        case_sensitive = stat(lower, &st) != 0;
    }
    CHECK(symlink(root, link) == 0);
    linked = 1;
#endif
    if (case_sensitive)
        put("casefile", "distinct");
    CHECK(fm_create(&config, &context) == FM_OK);
    id = watch(root, FM_WATCH_RECURSIVE, backend);
    put(case_sensitive ? "casefile" : "CaseFile", "longer modification");
    CHECK(await_event(id, case_sensitive ? "casefile" : "CaseFile", FM_EVENT_MODIFIED));
    drain();
    put("target", "cycle must not be followed");
    until = milliseconds() + 500;
    while (milliseconds() < until)
    {
        const fm_event *events;
        size_t count, i;
        CHECK(fm_read(context, 20, &events, &count) == FM_OK);
        for (i = 0; i < count; ++i)
            CHECK(!events[i].path || strncmp(events[i].path, "loop/", 5));
    }
    fm_destroy(context);
    CHECK(live == 0);
    if (linked)
    {
#ifdef _WIN32
        directory("loop", 1);
#else
        CHECK(unlink(link) == 0);
#endif
    }
    erase("target");
    erase("CaseFile");
    if (case_sensitive)
        erase("casefile");
    directory("", 1);
    free(lower);
    free(upper);
    free(link);
}

static void long_paths(fm_backend backend)
{
    char relative[1024] = "", segment[81];
    int i;
    fm_watch_id id;
    make_root();
    memset(segment, 'p', 80);
    segment[80] = 0;
    for (i = 0; i < 5; ++i)
    {
        if (i)
            strcat(relative, "/");
        strcat(relative, segment);
        directory(relative, 0);
    }
    CHECK(fm_create(NULL, &context) == FM_OK);
    id = watch(root, FM_WATCH_RECURSIVE, backend);
    strcat(relative, "/long-file");
    put(relative, "long");
    CHECK(await_event(id, relative, FM_EVENT_CREATED));
    erase(relative);
    /* Destroy immediately with unread native events and pending overlapped I/O. */
    fm_destroy(context);
    CHECK(live == 0);
    *strrchr(relative, '/') = 0;
    for (i = 4; i >= 0; --i)
    {
        directory(relative, 1);
        if (i)
            *strrchr(relative, '/') = 0;
    }
    directory("", 1);
}

static void capacity_recovery(fm_backend backend)
{
    fm_config config = {10, 1};
    fm_watch_id id;
    int i;
    char name[32];
    make_root();
    CHECK(fm_create(&config, &context) == FM_OK);
    id = watch(root, 0, backend);
    for (i = 0; i < 12; ++i)
    {
        snprintf(name, sizeof(name), "burst-%d", i);
        put(name, "x");
    }
    CHECK(await_event(id, NULL, FM_EVENT_RESCAN_REQUIRED));
    drain();
    put("burst-0", "after overflow and recovery");
    CHECK(await_event(id, "burst-0", FM_EVENT_MODIFIED));
    fm_destroy(context);
    CHECK(live == 0);
    for (i = 0; i < 12; ++i)
    {
        snprintf(name, sizeof(name), "burst-%d", i);
        erase(name);
    }
    directory("", 1);
}
#if defined(_WIN32) && !defined(FILEMON_NO_WINDOWS)
static void native_records(void)
{
    fm__win_watch w;
    FILE_NOTIFY_INFORMATION *record;
    DWORD bytes;
    make_root();
    CHECK(fm_create(NULL, &context) == FM_OK);
    memset(&w, 0, sizeof(w));
    w.base = fm__win_absolute(root);
    CHECK(w.base);
    w.id = 1;
    w.active = 1;
    w.directory = INVALID_HANDLE_VALUE;
    record = (FILE_NOTIFY_INFORMATION *)w.buffer.bytes;
    memset(record, 0, sizeof(w.buffer));
    record->Action = FILE_ACTION_RENAMED_OLD_NAME;
    record->FileNameLength = 3 * sizeof(wchar_t);
    memcpy(record->FileName, L"old", record->FileNameLength);
    bytes = (DWORD)offsetof(FILE_NOTIFY_INFORMATION, FileName) + record->FileNameLength;
    fm__win_records(context, &w, bytes);
    CHECK(w.rename_from);
    CHECK(!context->count);
    record->Action = FILE_ACTION_RENAMED_NEW_NAME;
    memcpy(record->FileName, L"new", record->FileNameLength);
    fm__win_records(context, &w, bytes);
    CHECK(!w.rename_from);
    CHECK(context->count == 1);
    CHECK(context->events[0].type == FM_EVENT_RENAMED);
    CHECK(!strcmp(context->events[0].old_path, "old"));
    fm__win_clear(context);
    /* Packed provider records can have a WCHAR-aligned, non-DWORD offset. */
    record->Action = FILE_ACTION_RENAMED_OLD_NAME;
    record->NextEntryOffset = bytes;
    memcpy(record->FileName, L"old", record->FileNameLength);
    {
        FILE_NOTIFY_INFORMATION next;
        memset(&next, 0, sizeof(next));
        next.Action = FILE_ACTION_RENAMED_NEW_NAME;
        next.FileNameLength = 3 * sizeof(wchar_t);
        memcpy(w.buffer.bytes + bytes, &next, offsetof(FILE_NOTIFY_INFORMATION, FileName));
        memcpy(w.buffer.bytes + bytes + offsetof(FILE_NOTIFY_INFORMATION, FileName), L"new",
               next.FileNameLength);
    }
    fm__win_records(context, &w, bytes * 2);
    CHECK(!w.rescan && context->count == 1);
    CHECK(context->events[0].type == FM_EVENT_RENAMED);
    CHECK(!strcmp(context->events[0].path, "new"));
    CHECK(!strcmp(context->events[0].old_path, "old"));
    fm__win_clear(context);
    record->NextEntryOffset = 0;
    fm__win_records(context, &w, 0);
    CHECK(w.rescan);
    w.rescan = 0;
    record->FileNameLength = sizeof(w.buffer);
    fm__win_records(context, &w, bytes);
    CHECK(w.rescan);
    record->FileNameLength = 3 * sizeof(wchar_t);
    w.rescan = 0;
    budget = 0;
    fm__win_records(context, &w, bytes);
    budget = -1;
    CHECK(context->fatal == FM_ERR_NO_MEMORY);
    CHECK(w.rescan);
    release(w.base);
    release(w.rename_from);
    fm_destroy(context);
    directory("", 1);
    CHECK(!live);
}
#endif

#ifdef FM__FSEVENTS
static void mac_recovery(void)
{
    fm_watch_id id;
    fm__watch *w;
    FSEventStreamEventFlags flags =
        kFSEventStreamEventFlagMustScanSubDirs | kFSEventStreamEventFlagUserDropped;
    FSEventStreamEventId event_id = 1;
    const fm_event *events;
    size_t count, i;
    int saw_error = 0;
    make_root();
    CHECK(fm_create(NULL, &context) == FM_OK);
    id = watch(root, 0, FM_BACKEND_FSEVENTS);
    w = context->watches;
    fm__mac_callback(NULL, w, 1, NULL, &flags, &event_id);
    CHECK(await_event(id, NULL, FM_EVENT_RESCAN_REQUIRED));
    drain();
    put("retry", "allocation failure must preserve pending reconciliation");
    flags = kFSEventStreamEventFlagItemCreated;
    fm__mac_callback(NULL, w, 1, NULL, &flags, &event_id);
    budget = 0;
    CHECK(fm_read(context, 0, &events, &count) == FM_OK);
    budget = -1;
    for (i = 0; i < count; ++i)
        if (events[i].type == FM_EVENT_ERROR && events[i].error == FM_ERR_NO_MEMORY)
            saw_error = 1;
    CHECK(saw_error);
    CHECK(await_event(id, "retry", FM_EVENT_CREATED));
    fm_destroy(context);
    erase("retry");
    directory("", 1);
    CHECK(!live);
}
#endif

int main(void)
{
    fm_backend backends[] = {FM_BACKEND_POLL, FM_BACKEND_INOTIFY, FM_BACKEND_WINDOWS,
                             FM_BACKEND_FSEVENTS};
    size_t i;
    fm_context *c = (fm_context *)1;
    budget = 0;
    CHECK(fm_create(NULL, &c) == FM_ERR_NO_MEMORY);
    CHECK(!c);
    budget = -1;
    for (i = 0; i < sizeof(backends) / sizeof(backends[0]); ++i)
        if (fm_backend_available(backends[i]))
        {
            printf("Contract backend %d\n", backends[i]);
            fflush(stdout);
            run(backends[i]);
            allocation_rollback(backends[i]);
            long_paths(backends[i]);
            case_and_symlinks(backends[i]);
            capacity_recovery(backends[i]);
        }
#if defined(_WIN32) && !defined(FILEMON_NO_WINDOWS)
    native_records();
#endif
#ifdef FM__FSEVENTS
    mac_recovery();
#endif
    puts("Public contract passed.");
    return 0;
}
