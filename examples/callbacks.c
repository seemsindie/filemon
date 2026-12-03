#define FILEMON_IMPLEMENTATION
#include "filemon.h"
#include <signal.h>
#include <stdio.h>

static volatile sig_atomic_t running = 1;

/* Signal handlers only set a flag; fm_wake() is not a signal-handler API. */
static void stop(int number)
{
    (void)number;
    running = 0;
}

/* Runs on the dispatching thread; leave context mutation and destruction to main. */
static void on_event(const fm_event *event, void *user)
{
    (void)user;
    if (event->type == FM_EVENT_RESCAN_REQUIRED)
    {
        puts("Refresh application state for the watched tree.");
    }
    else if (event->type == FM_EVENT_WATCH_LOST)
    {
        puts("Watch lost; register it again after the path is restored.");
        running = 0;
    }
    else if (event->type == FM_EVENT_ERROR)
    {
        fprintf(stderr, "Watch error: %s\n", fm_result_string(event->error));
    }
    else
    {
        printf("event %d: %s\n", (int)event->type, event->path ? event->path : "");
    }
}

int main(int argc, char **argv)
{
    fm_context *ctx = NULL;
    fm_watch_desc desc = {NULL, 0, FM_BACKEND_AUTO, NULL};
    fm_watch_id id;
    fm_result result;
    if (argc != 2)
    {
        fprintf(stderr, "Usage: %s DIRECTORY\n", argv[0]);
        return 2;
    }
    desc.path = argv[1];
    desc.flags = FM_WATCH_RECURSIVE;
    result = fm_create(NULL, &ctx);
    if (result == FM_OK)
        result = fm_watch(ctx, &desc, &id);
    signal(SIGINT, stop);
    signal(SIGTERM, stop);
    while (result == FM_OK && running)
        result = fm_dispatch(ctx, 250, on_event, NULL);
    if (result != FM_OK)
        fprintf(stderr, "%s\n", fm_result_string(result));
    fm_destroy(ctx);
    return result != FM_OK;
}
