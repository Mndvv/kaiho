#include <app.h>
#include <lk/debug.h>

static void lk_main(const struct app_descriptor *app, void *args) {
    printf("HELLO FROM CUSTOM LK\n");
    // TODO: destroy console and free resources
}

APP_START(shell)
.entry = lk_main,
APP_END
