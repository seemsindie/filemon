#define FILEMON_IMPLEMENTATION
#include "filemon.h"
#include <stdio.h>
#include <signal.h>

static volatile sig_atomic_t running = 1;

/* Signal handlers only set a flag; fm_wake() is not a signal-handler API. */
static void stop(int signal_number)
{
    (void)signal_number;
    running = 0;
}

static const char *event_name(fm_event_type type)
{
    switch (type)
    {
    case FM_EVENT_CREATED:
        return "created";
    case FM_EVENT_REMOVED:
        return "removed";
    case FM_EVENT_MODIFIED:
        return "modified";
    case FM_EVENT_RENAMED:
        return "renamed";
    case FM_EVENT_RESCAN_REQUIRED:
        return "rescan-required";
    case FM_EVENT_WATCH_LOST:
        return "watch-lost";
    case FM_EVENT_ERROR:
        return "error";
    default:
        return "unknown";
    }
}

int main(int argc, char **argv)
{
    fm_context *ctx = NULL;
    fm_watch_desc desc = {NULL, 0, FM_BACKEND_AUTO, NULL};
    fm_watch_id id = 0;
    fm_result result;
    int i, exit_status = 0;
    for (i = 1; i < argc; ++i)
    {
        if (!strcmp(argv[i], "--recursive"))
            desc.flags = FM_WATCH_RECURSIVE;
        else if (!strcmp(argv[i], "--backend") && i + 1 < argc)
        {
            const char *backend = argv[++i];
            if (!strcmp(backend, "auto"))
                desc.backend = FM_BACKEND_AUTO;
            else if (!strcmp(backend, "poll"))
                desc.backend = FM_BACKEND_POLL;
            else if (!strcmp(backend, "inotify"))
                desc.backend = FM_BACKEND_INOTIFY;
            else if (!strcmp(backend, "windows"))
                desc.backend = FM_BACKEND_WINDOWS;
            else if (!strcmp(backend, "fsevents"))
                desc.backend = FM_BACKEND_FSEVENTS;
            else
                goto usage;
        }
        else if (argv[i][0] != '-' && !desc.path)
            desc.path = argv[i];
        else
            goto usage;
    }
    if (!desc.path)
        goto usage;
    result = fm_create(NULL, &ctx);
    if (result == FM_OK)
        result = fm_watch(ctx, &desc, &id);
    if (result != FM_OK)
    {
        fprintf(stderr, "filemon: %s\n", fm_result_string(result));
        fm_destroy(ctx);
        return 1;
    }
    printf("Watching %s using %s; Ctrl-C to stop.\n", desc.path,
           fm_watch_backend(ctx, id) == FM_BACKEND_INOTIFY    ? "inotify"
           : fm_watch_backend(ctx, id) == FM_BACKEND_WINDOWS  ? "Windows notifications"
           : fm_watch_backend(ctx, id) == FM_BACKEND_FSEVENTS ? "FSEvents"
                                                              : "stat polling");
    signal(SIGINT, stop);
    signal(SIGTERM, stop);
    while (running)
    {
        const fm_event *events;
        size_t count, index;
        result = fm_read(ctx, 250, &events, &count);
        if (result != FM_OK)
        {
            fprintf(stderr, "%s\n", fm_result_string(result));
            exit_status = 1;
            break;
        }
        for (index = 0; index < count; ++index)
        {
            const fm_event *event = &events[index];
            printf("%-16s %s", event_name(event->type),
                   event->path ? event->path : "(entire watch)");
            if (event->old_path)
                printf(" <- %s", event->old_path);
            if (event->error != FM_OK)
                printf(" [%s; OS error %lld]", fm_result_string(event->error),
                       (long long)event->native_error);
            puts("");
            if (event->type == FM_EVENT_WATCH_LOST)
            {
                running = 0;
                exit_status = 1;
            }
        }
        fflush(stdout);
    }
    fm_destroy(ctx);
    return exit_status;
usage:
    fprintf(stderr, "Usage: %s [--backend auto|inotify|windows|fsevents|poll] [--recursive] PATH\n",
            argv[0]);
    return 2;
}
