/* afv_sync_self_test for an engine that has no self-test calls yet (vita/CMakeLists.txt adds this file when
 * src/core/engine.c defines none): each engine check says so, and fails. */
#include <stdio.h>

#include "errors.h"
#include "selftest.h"

int afv_sync_self_test(AfvArena *a, int step, const char *tls_host, const AfvSyncUi *ui, char *line, size_t cap)
{
    (void)a;
    (void)step;
    (void)tls_host;
    (void)ui;
    snprintf(line, cap, "This build's engine has no self-test for it yet.");
    return AFV_E_NO_ENGINE;
}
