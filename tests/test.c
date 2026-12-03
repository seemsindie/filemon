#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <pthread.h>

/* Every internal allocation is checked, including failed realloc ownership. */
static long allocation_budget = -1;
static size_t allocations_live;

static int deny_allocation(void)
{
    if (allocation_budget == 0)
        return 1;
    if (allocation_budget > 0)
        --allocation_budget;
    return 0;
}

static void *test_malloc(size_t size)
{
    void *p;
    if (deny_allocation())
        return NULL;
    p = malloc(size);
    if (p)
        ++allocations_live;
    return p;
}

static void *test_realloc(void *old, size_t size)
{
    int was_null = old == NULL;
    void *p;
    if (deny_allocation())
        return NULL;
    p = realloc(old, size);
    if (p && was_null)
        ++allocations_live;
    return p;
}

static void test_free(void *p)
{
    if (p)
    {
        assert(allocations_live > 0);
        --allocations_live;
        free(p);
    }
}

#define FILEMON_MALLOC test_malloc
#define FILEMON_REALLOC test_realloc
#define FILEMON_FREE test_free
#define FILEMON_IMPLEMENTATION
#define FILEMON_TESTING
#include "filemon.h"

#define CHECK(condition)                                                                           \
    do                                                                                             \
    {                                                                                              \
        if (!(condition))                                                                          \
        {                                                                                          \
            fprintf(stderr, "%s:%d: %s (errno=%d)\n", __FILE__, __LINE__, #condition, errno);      \
            abort();                                                                               \
        }                                                                                          \
    } while (0)

typedef struct record
{
    fm_event event;
    struct record *next;
} record;

typedef struct fixture
{
    char temp[64], root[128];
    fm_context *ctx;
    fm_watch_id id;
    fm_backend backend;
    record *log;
} fixture;

static char *path_join(const char *root, const char *path)
{
    size_t size = strlen(root) + strlen(path) + 2;
    char *joined = (char *)malloc(size);
    CHECK(joined != NULL);
    CHECK(snprintf(joined, size, "%s/%s", root, path) > 0);
    return joined;
}

static void remove_tree(const char *path)
{
    struct stat st;
    if (lstat(path, &st) < 0)
    {
        CHECK(errno == ENOENT);
        return;
    }
    if (S_ISDIR(st.st_mode))
    {
        DIR *dir = opendir(path);
        struct dirent *entry;
        CHECK(dir != NULL);
        while ((entry = readdir(dir)) != NULL)
        {
            char *child;
            if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
                continue;
            child = path_join(path, entry->d_name);
            remove_tree(child);
            free(child);
        }
        CHECK(closedir(dir) == 0);
        CHECK(rmdir(path) == 0);
    }
    else
        CHECK(unlink(path) == 0);
}

static void forget(fixture *f)
{
    while (f->log)
    {
        record *r = f->log;
        f->log = r->next;
        free((void *)r->event.path);
        free((void *)r->event.old_path);
        free(r);
    }
}

static void remember(fixture *f, const fm_event *event)
{
    record *r = (record *)malloc(sizeof(*r));
    CHECK(r != NULL);
    r->event = *event;
    r->event.path = event->path ? strdup(event->path) : NULL;
    r->event.old_path = event->old_path ? strdup(event->old_path) : NULL;
    CHECK(!event->path || r->event.path);
    CHECK(!event->old_path || r->event.old_path);
    r->next = f->log;
    f->log = r;
}

static void pump(fixture *f, int timeout)
{
    const fm_event *events;
    size_t count, i;
    fm_result result = fm_read(f->ctx, timeout, &events, &count);
    if (result != FM_OK)
        fprintf(stderr, "read: %s\n", fm_result_string(result));
    CHECK(result == FM_OK);
    for (i = 0; i < count; ++i)
        remember(f, &events[i]);
}

static record *find_event(fixture *f, fm_watch_id id, const char *path, int type)
{
    record *r;
    for (r = f->log; r; r = r->next)
    {
        if (r->event.watch != id || (type >= 0 && (int)r->event.type != type))
            continue;
        if (!path ? !r->event.path : r->event.path && !strcmp(path, r->event.path))
            return r;
    }
    return NULL;
}

static record *await_event(fixture *f, fm_watch_id id, const char *path, int type)
{
    int64_t end = fm__now() + 3000;
    record *r;
    while (!(r = find_event(f, id, path, type)) && fm__now() < end)
        pump(f, 20);
    if (!r)
    {
        record *it;
        fprintf(stderr, "missing backend=%d watch=%llu type=%d path=%s\n", (int)f->backend,
                (unsigned long long)id, type, path ? path : "(control)");
        for (it = f->log; it; it = it->next)
            fprintf(stderr, "  got watch=%llu type=%d path=%s\n",
                    (unsigned long long)it->event.watch, (int)it->event.type,
                    it->event.path ? it->event.path : "(control)");
    }
    CHECK(r != NULL);
    return r;
}

static void settle(fixture *f)
{
    int64_t end = fm__now() + 70; /* Covers the documented rename pairing deadline. */
    while (fm__now() < end)
        pump(f, 10);
    forget(f);
}

static void init(fixture *f, fm_backend backend, uint32_t capacity)
{
    fm_config config = {10, capacity};
    memset(f, 0, sizeof(*f));
    f->backend = backend;
    strcpy(f->temp, "/tmp/filemon-test-XXXXXX");
    CHECK(mkdtemp(f->temp) != NULL);
    CHECK(snprintf(f->root, sizeof(f->root), "%s/root", f->temp) > 0);
    CHECK(mkdir(f->root, 0700) == 0);
    CHECK(fm_create(&config, &f->ctx) == FM_OK);
}

static fm_watch_id add(fixture *f, const char *path, uint32_t flags, fm_backend backend)
{
    fm_watch_desc desc = {0};
    fm_watch_id id = 0;
    desc.path = path;
    desc.flags = flags;
    desc.backend = backend;
    desc.user = f;
    CHECK(fm_watch(f->ctx, &desc, &id) == FM_OK);
    CHECK(id != 0);
    CHECK(fm_watch_backend(f->ctx, id) == backend);
    return id;
}

static void done(fixture *f)
{
    fm_destroy(f->ctx);
    forget(f);
    remove_tree(f->temp);
    CHECK(allocations_live == 0);
}

static void put(fixture *f, const char *relative, const char *text)
{
    char *p = path_join(f->root, relative);
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    size_t size = strlen(text);
    CHECK(fd >= 0);
    CHECK(write(fd, text, size) == (ssize_t)size);
    CHECK(close(fd) == 0);
    free(p);
}

static void directory(fixture *f, const char *relative)
{
    char *p = path_join(f->root, relative);
    CHECK(mkdir(p, 0700) == 0);
    free(p);
}

static void erase(fixture *f, const char *relative)
{
    char *p = path_join(f->root, relative);
    CHECK(unlink(p) == 0);
    free(p);
}

static void move_path(fixture *f, const char *from, const char *to)
{
    char *a = path_join(f->root, from), *b = path_join(f->root, to);
    CHECK(rename(a, b) == 0);
    free(a);
    free(b);
}

static void test_basic(fm_backend backend)
{
    fixture f;
    record *r;
    init(&f, backend, 0);
    put(&f, "existing", "before baseline");
    f.id = add(&f, f.root, 0, backend);
    pump(&f, 30);
    CHECK(!f.log);
    put(&f, "hello world", "hello");
    r = await_event(&f, f.id, "hello world", FM_EVENT_CREATED);
    CHECK(r->event.watch_user == &f);
    settle(&f);
    put(&f, "hello world", "longer modification");
    await_event(&f, f.id, "hello world", FM_EVENT_MODIFIED);
    settle(&f);
    put(&f, "hello world", "");
    await_event(&f, f.id, "hello world", FM_EVENT_MODIFIED);
    settle(&f);
    move_path(&f, "hello world", "renamed");
    if (backend == FM_BACKEND_INOTIFY)
    {
        r = await_event(&f, f.id, "renamed", FM_EVENT_RENAMED);
        CHECK(r->event.old_path && !strcmp(r->event.old_path, "hello world"));
    }
    else
    {
        await_event(&f, f.id, "hello world", FM_EVENT_REMOVED);
        await_event(&f, f.id, "renamed", FM_EVENT_CREATED);
    }
    settle(&f);
    erase(&f, "renamed");
    await_event(&f, f.id, "renamed", FM_EVENT_REMOVED);
    done(&f);
}

static void test_file(fm_backend backend)
{
    fixture f;
    char *path;
    init(&f, backend, 0);
    put(&f, "config.json", "old");
    path = path_join(f.root, "config.json");
    f.id = add(&f, path, 0, backend);
    free(path);
    put(&f, "unrelated", "ignore me");
    pump(&f, 30);
    CHECK(!f.log);
    put(&f, "temporary", "replacement");
    move_path(&f, "temporary", "config.json");
    await_event(&f, f.id, "config.json", FM_EVENT_CREATED);
    settle(&f);
    put(&f, "config.json", "replacement edited again");
    await_event(&f, f.id, "config.json", FM_EVENT_MODIFIED);
    settle(&f);
    erase(&f, "config.json");
    await_event(&f, f.id, "config.json", FM_EVENT_REMOVED);
    settle(&f);
    put(&f, "config.json", "back");
    await_event(&f, f.id, "config.json", FM_EVENT_CREATED);
    CHECK(!find_event(&f, f.id, NULL, FM_EVENT_WATCH_LOST));
    done(&f);
}

static void test_recursion(fm_backend backend)
{
    fixture f;
    fm_watch_id shallow;
    char *outside, *inside;
    init(&f, backend, 0);
    directory(&f, "sub");
    directory(&f, "sub/deep");
    f.id = add(&f, f.root, FM_WATCH_RECURSIVE, backend);
    shallow = add(&f, f.root, 0, backend);
    put(&f, "sub/deep/a", "one");
    await_event(&f, f.id, "sub/deep/a", FM_EVENT_CREATED);
    CHECK(!find_event(&f, shallow, "sub/deep/a", -1));
    settle(&f);
    directory(&f, "new");
    await_event(&f, f.id, "new", FM_EVENT_CREATED);
    settle(&f);
    put(&f, "new/b", "two");
    await_event(&f, f.id, "new/b", FM_EVENT_CREATED);
    settle(&f);
    move_path(&f, "new", "moved");
    await_event(&f, f.id, "moved",
                backend == FM_BACKEND_INOTIFY ? FM_EVENT_RENAMED : FM_EVENT_CREATED);
    settle(&f);
    put(&f, "moved/b", "three longer");
    await_event(&f, f.id, "moved/b", FM_EVENT_MODIFIED);
    settle(&f);
    inside = path_join(f.root, "moved");
    outside = path_join(f.temp, "outside");
    CHECK(rename(inside, outside) == 0);
    await_event(&f, f.id, "moved", FM_EVENT_REMOVED);
    settle(&f);
    {
        char *p = path_join(outside, "b");
        int fd = open(p, O_WRONLY | O_TRUNC);
        CHECK(fd >= 0);
        CHECK(close(fd) == 0);
        free(p);
    }
    pump(&f, 40);
    CHECK(!find_event(&f, f.id, "moved/b", FM_EVENT_MODIFIED));
    CHECK(rename(outside, inside) == 0);
    await_event(&f, f.id, "moved", FM_EVENT_CREATED);
    settle(&f);
    put(&f, "moved/b", "four");
    await_event(&f, f.id, "moved/b", FM_EVENT_MODIFIED);
    free(inside);
    free(outside);
    CHECK(fm_unwatch(f.ctx, shallow) == FM_OK);
    settle(&f);
    put(&f, "sub/remaining", "still monitored");
    await_event(&f, f.id, "sub/remaining", FM_EVENT_CREATED);
    done(&f);
}

static void test_overlap_lifetime(fm_backend backend)
{
    fixture f;
    fm_watch_id second;
    const fm_event *events;
    size_t count, i;
    const char *borrowed = NULL;
    int64_t end;
    init(&f, backend, 0);
    f.id = add(&f, f.root, 0, backend);
    second = add(&f, f.root, 0, backend);
    put(&f, "shared", "a");
    await_event(&f, f.id, "shared", FM_EVENT_CREATED);
    await_event(&f, second, "shared", FM_EVENT_CREATED);
    CHECK(fm_unwatch(f.ctx, f.id) == FM_OK);
    settle(&f);
    put(&f, "shared", "still alive");
    await_event(&f, second, "shared", FM_EVENT_MODIFIED);
    settle(&f);
    put(&f, "borrowed", "lifetime");
    end = fm__now() + 3000;
    while (!borrowed && fm__now() < end)
    {
        CHECK(fm_read(f.ctx, 20, &events, &count) == FM_OK);
        for (i = 0; i < count; ++i)
            if (events[i].path && !strcmp(events[i].path, "borrowed"))
                borrowed = events[i].path;
    }
    CHECK(borrowed != NULL);
    CHECK(fm_unwatch(f.ctx, second) == FM_OK);
    f.id = add(&f, f.root, 0, backend);
    CHECK(strcmp(borrowed, "borrowed") == 0);
    CHECK(f.id != second);
    done(&f);
}

static void test_names(fm_backend backend)
{
    fixture f;
    char relative[2048] = "";
    char segment[101];
    char *loop;
    int i;
    init(&f, backend, 0);
    memset(segment, 'x', 100);
    segment[100] = 0;
    for (i = 0; i < 8; ++i)
    {
        if (i)
            strcat(relative, "/");
        strcat(relative, segment);
        directory(&f, relative);
    }
    loop = path_join(f.root, "cycle");
    CHECK(symlink(f.root, loop) == 0);
    free(loop);
    f.id = add(&f, f.root, FM_WATCH_RECURSIVE, backend);
    strcat(relative, "/long-file");
    put(&f, relative, "long path");
    await_event(&f, f.id, relative, FM_EVENT_CREATED);
    settle(&f);
#if defined(__APPLE__)
    puts("SKIP: arbitrary non-UTF-8 filenames are not portable to APFS");
#else
    put(&f, "bytes-\xff-\xc3\xa9", "native bytes");
    await_event(&f, f.id, "bytes-\xff-\xc3\xa9", FM_EVENT_CREATED);
#endif
    done(&f);
}

static void test_root_loss(fm_backend backend)
{
    fixture f;
    char *moved, *parent, *nested;
    init(&f, backend, 0);
    directory(&f, "parent");
    directory(&f, "parent/nested");
    nested = path_join(f.root, "parent/nested");
    f.id = add(&f, nested, 0, backend);
    parent = path_join(f.root, "parent");
    moved = path_join(f.root, "renamed-parent");
    CHECK(rename(parent, moved) == 0);
    await_event(&f, f.id, NULL, FM_EVENT_WATCH_LOST);
    CHECK(fm_watch_backend(f.ctx, f.id) == backend);
    free(moved);
    free(parent);
    free(nested);
    done(&f);
    init(&f, backend, 0);
    put(&f, "file", "a");
    nested = path_join(f.root, "file");
    f.id = add(&f, nested, 0, backend);
    free(nested);
    erase(&f, "file");
    CHECK(rmdir(f.root) == 0);
    await_event(&f, f.id, NULL, FM_EVENT_WATCH_LOST);
    done(&f);
}

static void test_capacity(fm_backend backend)
{
    fixture f;
    int i;
    char name[32];
    init(&f, backend, 1);
    f.id = add(&f, f.root, 0, backend);
    for (i = 0; i < 8; ++i)
    {
        CHECK(snprintf(name, sizeof(name), "file-%d", i) > 0);
        put(&f, name, "x");
    }
    await_event(&f, f.id, NULL, FM_EVENT_RESCAN_REQUIRED);
    settle(&f);
    put(&f, "file-0", "longer after overflow");
    await_event(&f, f.id, "file-0", FM_EVENT_MODIFIED);
    done(&f);
}

static void callback(const fm_event *event, void *user)
{
    fixture *f = (fixture *)user;
    const fm_event *events;
    size_t count;
    fm_watch_id id = 1;
    fm_watch_desc desc = {0};
    desc.path = f->root;
    CHECK(fm_read(f->ctx, 0, &events, &count) == FM_ERR_BUSY);
    CHECK(fm_unwatch(f->ctx, f->id) == FM_ERR_BUSY);
    CHECK(fm_watch(f->ctx, &desc, &id) == FM_ERR_BUSY);
    CHECK(id == 0);
    CHECK(fm_dispatch(f->ctx, 0, callback, f) == FM_ERR_BUSY);
    remember(f, event);
}

static void test_callback(fm_backend backend)
{
    fixture f;
    int64_t end;
    init(&f, backend, 0);
    f.id = add(&f, f.root, 0, backend);
    put(&f, "callback", "a");
    end = fm__now() + 3000;
    while (!find_event(&f, f.id, "callback", FM_EVENT_CREATED) && fm__now() < end)
        CHECK(fm_dispatch(f.ctx, 20, callback, &f) == FM_OK);
    CHECK(find_event(&f, f.id, "callback", FM_EVENT_CREATED) != NULL);
    done(&f);
}

static void *wake_thread(void *ctx)
{
    struct timespec pause_time = {0, 20000000};
    nanosleep(&pause_time, NULL);
    CHECK(fm_wake((fm_context *)ctx) == FM_OK);
    return NULL;
}

static void test_waits(void)
{
    fm_context *ctx;
    const fm_event *events;
    size_t count;
    int64_t start;
    pthread_t thread;
    CHECK(fm_create(NULL, &ctx) == FM_OK);
    CHECK(fm_read(ctx, 0, &events, &count) == FM_OK);
    CHECK(!events && count == 0);
    start = fm__now();
    CHECK(fm_read(ctx, 25, &events, &count) == FM_OK);
    CHECK(fm__now() - start >= 20);
    CHECK(count == 0);
    CHECK(fm_wake(ctx) == FM_OK);
    CHECK(fm_wake(ctx) == FM_OK);
    CHECK(fm_read(ctx, -1, &events, &count) == FM_OK);
    CHECK(count == 0);
    CHECK(pthread_create(&thread, NULL, wake_thread, ctx) == 0);
    CHECK(fm_read(ctx, -1, &events, &count) == FM_OK);
    CHECK(count == 0);
    CHECK(pthread_join(thread, NULL) == 0);
    fm_destroy(ctx);
    CHECK(allocations_live == 0);
}

static void test_invalid(fm_backend backend)
{
    fixture f;
    fm_watch_desc desc = {0};
    fm_watch_id id = 42;
    const fm_event *events;
    size_t count;
    fm_context *ctx = (fm_context *)(uintptr_t)1;
    init(&f, backend, 0);
    desc.path = f.root;
    desc.backend = FM_BACKEND_WINDOWS;
    CHECK(fm_watch(f.ctx, &desc, &id) == FM_ERR_UNSUPPORTED);
    CHECK(id == 0);
    desc.backend = backend;
    desc.path = "/this-filemon-path-does-not-exist";
    CHECK(fm_watch(f.ctx, &desc, &id) == FM_ERR_NOT_FOUND);
    CHECK(id == 0);
    desc.path = f.root;
    desc.flags = 0x80000000u;
    CHECK(fm_watch(f.ctx, &desc, &id) == FM_ERR_INVALID_ARGUMENT);
    CHECK(fm_read(f.ctx, -2, &events, &count) == FM_ERR_INVALID_ARGUMENT);
    CHECK(fm_unwatch(f.ctx, 9000) == FM_ERR_NOT_FOUND);
    CHECK(fm_watch_backend(f.ctx, 9000) == FM_BACKEND_AUTO);
    allocation_budget = 0;
    CHECK(fm_create(NULL, &ctx) == FM_ERR_NO_MEMORY);
    CHECK(ctx == NULL);
    allocation_budget = -1;
    done(&f);
}

static void test_allocation_rollback(fm_backend backend)
{
    fixture f;
    fm_watch_desc desc = {0};
    int succeeded = 0;
    long budget;
    init(&f, backend, 0);
    directory(&f, "a");
    directory(&f, "a/b");
    put(&f, "a/b/file", "x");
    f.id = add(&f, f.root, FM_WATCH_RECURSIVE, backend);
    desc.path = f.root;
    desc.flags = FM_WATCH_RECURSIVE;
    desc.backend = backend;
    for (budget = 0; budget < 256; ++budget)
    {
        fm_watch_id id = 77;
        fm_result result;
        size_t baseline = allocations_live;
        allocation_budget = budget;
        result = fm_watch(f.ctx, &desc, &id);
        allocation_budget = -1;
        if (result == FM_OK)
        {
            CHECK(fm_unwatch(f.ctx, id) == FM_OK);
            succeeded = 1;
        }
        else
        {
            CHECK(result == FM_ERR_NO_MEMORY);
            CHECK(id == 0);
        }
        CHECK(allocations_live == baseline);
        if (succeeded)
            break;
    }
    CHECK(succeeded);
    put(&f, "a/b/after-failure", "valid");
    await_event(&f, f.id, "a/b/after-failure", FM_EVENT_CREATED);
    done(&f);
}

static void test_delivery_oom(fm_backend backend)
{
    fixture f;
    const fm_event *events;
    size_t count;
    fm_result result;
    init(&f, backend, 0);
    f.id = add(&f, f.root, 0, backend);
    put(&f, "oom", "x");
    /* Force backend work without depending on notification delivery timing. */
    fm__find(f.ctx, f.id)->next_scan = 0;
#ifdef FM__FSEVENTS
    if (backend == FM_BACKEND_FSEVENTS)
    {
        fm__watch *w = fm__find(f.ctx, f.id);
        pthread_mutex_lock(&w->notification_lock);
        w->notification_dirty = 1;
        pthread_mutex_unlock(&w->notification_lock);
    }
#endif
    allocation_budget = 0;
    result = fm_read(f.ctx, 0, &events, &count);
    allocation_budget = -1;
    CHECK(result == FM_ERR_NO_MEMORY);
    CHECK(events == NULL && count == 0);
    await_event(&f, f.id, NULL, FM_EVENT_RESCAN_REQUIRED);
    settle(&f);
    put(&f, "after-oom", "y");
    await_event(&f, f.id, "after-oom", FM_EVENT_CREATED);
    done(&f);
}

static void test_overflow(void)
{
    fixture f;
    if (!fm_backend_available(FM_BACKEND_INOTIFY))
    {
        fm__test_overflow(NULL);
        return;
    }
    init(&f, FM_BACKEND_INOTIFY, 0);
    directory(&f, "sub");
    f.id = add(&f, f.root, FM_WATCH_RECURSIVE, FM_BACKEND_INOTIFY);
    fm__test_overflow(f.ctx);
    await_event(&f, f.id, NULL, FM_EVENT_RESCAN_REQUIRED);
    settle(&f);
    put(&f, "sub/after-overflow", "valid");
    await_event(&f, f.id, "sub/after-overflow", FM_EVENT_CREATED);
    done(&f);
}

static void test_mixed(void)
{
    fixture f;
    fm_watch_id other;
    if (!fm_backend_available(FM_BACKEND_INOTIFY) || !fm_backend_available(FM_BACKEND_POLL))
        return;
    init(&f, FM_BACKEND_INOTIFY, 0);
    f.id = add(&f, f.root, 0, FM_BACKEND_INOTIFY);
    other = add(&f, f.root, 0, FM_BACKEND_POLL);
    put(&f, "both", "x");
    await_event(&f, f.id, "both", FM_EVENT_CREATED);
    await_event(&f, other, "both", FM_EVENT_CREATED);
    CHECK(fm_unwatch(f.ctx, f.id) == FM_OK);
    settle(&f);
    put(&f, "both", "poll still works");
    await_event(&f, other, "both", FM_EVENT_MODIFIED);
    done(&f);
}

static void test_scan_failure(void)
{
    fixture f;
    record *r;
    if (!fm_backend_available(FM_BACKEND_POLL))
        return;
    init(&f, FM_BACKEND_POLL, 0);
    put(&f, "kept", "original");
    f.id = add(&f, f.root, FM_WATCH_RECURSIVE, FM_BACKEND_POLL);
    fm__test_scan_error = EACCES;
    fm__find(f.ctx, f.id)->next_scan = 0;
    pump(&f, 0);
    r = find_event(&f, f.id, NULL, FM_EVENT_ERROR);
    CHECK(r && r->event.error == FM_ERR_PERMISSION && r->event.native_error == EACCES);
    CHECK(!find_event(&f, f.id, "kept", FM_EVENT_REMOVED));
    fm__test_scan_error = 0;
    settle(&f);
    put(&f, "kept", "changed after scan failure");
    await_event(&f, f.id, "kept", FM_EVENT_MODIFIED);
    done(&f);
}

static void test_registration_permission(fm_backend backend)
{
    fixture f;
    fm_watch_desc desc = {0};
    fm_watch_id id = 1;
    char *locked;
    init(&f, backend, 0);
    directory(&f, "locked");
    locked = path_join(f.root, "locked");
    CHECK(chmod(locked, 0000) == 0);
    desc.path = f.root;
    desc.flags = FM_WATCH_RECURSIVE;
    desc.backend = backend;
    if (geteuid() != 0)
    {
        CHECK(fm_watch(f.ctx, &desc, &id) == FM_ERR_PERMISSION);
        CHECK(id == 0);
    }
    CHECK(chmod(locked, 0700) == 0);
    free(locked);
    f.id = add(&f, f.root, FM_WATCH_RECURSIVE, backend);
    put(&f, "locked/after", "working");
    await_event(&f, f.id, "locked/after", FM_EVENT_CREATED);
    done(&f);
}

static void test_repair_failure(void)
{
#ifdef FM__INOTIFY
    fixture f;
    record *r;
    init(&f, FM_BACKEND_INOTIFY, 0);
    f.id = add(&f, f.root, 0, FM_BACKEND_INOTIFY);
    fm__test_registration_error = ENOSPC;
    fm__test_overflow(f.ctx);
    pump(&f, 0);
    r = find_event(&f, f.id, NULL, FM_EVENT_WATCH_LOST);
    CHECK(r && r->event.error == FM_ERR_LIMIT && r->event.native_error == ENOSPC);
    fm__test_registration_error = 0;
    CHECK(fm_unwatch(f.ctx, f.id) == FM_OK);
    f.id = add(&f, f.root, 0, FM_BACKEND_INOTIFY);
    put(&f, "new-watch", "working");
    await_event(&f, f.id, "new-watch", FM_EVENT_CREATED);
    done(&f);
#endif
}

static void test_split_rename(void)
{
#ifdef FM__INOTIFY
    fixture f;

    union
    {
        struct inotify_event align;
        unsigned char bytes[sizeof(struct inotify_event) + 16];
    } record_buffer;
    struct inotify_event *e = (struct inotify_event *)record_buffer.bytes;
    const fm_event *events;
    size_t count;
    init(&f, FM_BACKEND_INOTIFY, 0);
    f.id = add(&f, f.root, 0, FM_BACKEND_INOTIFY);
    memset(&record_buffer, 0, sizeof(record_buffer));
    e->wd = fm__find(f.ctx, f.id)->members->reg->wd;
    e->cookie = 4321;
    e->len = 16;
    e->mask = IN_MOVED_FROM;
    strcpy(e->name, "old");
    fm__native_event(f.ctx, e, fm__now());
    CHECK(fm_read(f.ctx, 0, &events, &count) == FM_OK && count == 0);
    e->mask = IN_MOVED_TO;
    strcpy(e->name, "new");
    fm__native_event(f.ctx, e, fm__now());
    CHECK(f.ctx->count == 1 && f.ctx->events[0].type == FM_EVENT_RENAMED);
    CHECK(!strcmp(f.ctx->events[0].path, "new") && !strcmp(f.ctx->events[0].old_path, "old"));
    done(&f);
#endif
}

static int fd_count(void)
{
#ifdef __linux__
    int count = 0;
    DIR *dir = opendir("/proc/self/fd");
    struct dirent *entry;
    CHECK(dir != NULL);
    while ((entry = readdir(dir)) != NULL)
        if (entry->d_name[0] != '.')
            ++count;
    closedir(dir);
    return count;
#else
    return 0;
#endif
}

int main(void)
{
    fm_backend backends[] = {FM_BACKEND_POLL, FM_BACKEND_INOTIFY, FM_BACKEND_FSEVENTS};
    size_t i;
    int initial_fds = fd_count();
    test_waits();
    test_overflow();
    test_mixed();
    test_scan_failure();
    test_repair_failure();
    test_split_rename();
    for (i = 0; i < sizeof(backends) / sizeof(backends[0]); ++i)
    {
        fm_backend backend = backends[i];
        if (!fm_backend_available(backend))
            continue;
        printf("Testing %s\n", backend == FM_BACKEND_POLL       ? "stat polling"
                               : backend == FM_BACKEND_FSEVENTS ? "FSEvents"
                                                                : "inotify");
        fflush(stdout);
        test_basic(backend);
        test_file(backend);
        test_recursion(backend);
        test_overlap_lifetime(backend);
        test_names(backend);
        test_root_loss(backend);
        test_capacity(backend);
        test_callback(backend);
        test_invalid(backend);
        test_allocation_rollback(backend);
        test_delivery_oom(backend);
        test_registration_permission(backend);
    }
    CHECK(fd_count() == initial_fds);
    CHECK(allocations_live == 0);
    puts("All tests passed.");
    return 0;
}
