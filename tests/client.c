/* Declaration-only inclusion needs no platform headers or feature-test macros. */
#include <stdio.h>
#include "filemon.h"
#include "filemon.h"

int main(void)
{
    fm_context *ctx = NULL;
    const fm_event *events = NULL;
    size_t count = 0;
    if (fm_create(NULL, &ctx) != FM_OK)
        return 1;
    if (fm_read(ctx, 0, &events, &count) != FM_OK || count != 0)
        return 2;
    fm_destroy(ctx);
    return 0;
}
