// SPDX-License-Identifier: AGPL-3.0-or-later
/*
 * dronecast_liveview: trigger for DJI's LiveView state machine.
 *
 * dlopens libWorkModeLiveview.so and resolves C entry points from a candidate
 * table. The symbol names below are UNVERIFIED: confirm them with
 * `nm -D --defined-only libWorkModeLiveview.so` on device (docs/liveview-tap.md).
 * If no C-callable start symbol resolves, liveview_start returns -ENOSYS; the
 * C++ constructor path (std::shared_ptr<dji::MsPublicResource>) is not called
 * from C.
 *
 * The library is deliberately never dlclose()d: LiveView keeps running after
 * stop-calls and unmapping DJI code under a live state machine is unsafe.
 */
#include <dlfcn.h>
#include <errno.h>
#include <string.h>

#include "bridge.h"
#include "dronecast_liveview.h"

typedef int (*liveview_fn_t)(void);

/* UNVERIFIED candidate C entry points: confirm with nm -D on device. */
static const char *const k_start_candidates[] = {
    "liveview_start",
    "startLiveview",
    "liveview_on",
    "zv900_sm_app_liveview_on",
    NULL
};
static const char *const k_stop_candidates[] = {
    "liveview_stop",
    "stopLiveview",
    "liveview_off",
    "zv900_sm_app_liveview_off",
    NULL
};

static void *g_lib_handle;
static liveview_fn_t g_start_fn;
static liveview_fn_t g_stop_fn;

static liveview_fn_t resolve_first(void *handle, const char *const *names) {
    for (int i = 0; names[i]; i++) {
        void *p = dlsym(handle, names[i]);
        if (p) {
            liveview_fn_t f;
            memcpy(&f, &p, sizeof f);
            return f;
        }
    }
    return NULL;
}

int liveview_start(void) {
    if (!g_lib_handle) {
        g_lib_handle = dlopen("libWorkModeLiveview.so", RTLD_NOW | RTLD_GLOBAL);
        if (!g_lib_handle) {
            vlog("dronecast: dlopen libWorkModeLiveview.so: %s", dlerror());
            return -ENOSYS;
        }
    }
    g_start_fn = resolve_first(g_lib_handle, k_start_candidates);
    g_stop_fn = resolve_first(g_lib_handle, k_stop_candidates);
    if (!g_start_fn) {
        vlog("dronecast: no C entry point, see docs/liveview-tap.md");
        return -ENOSYS;
    }
    int rc = g_start_fn();
    if (rc != 0) vlog("dronecast: liveview start returned %d", rc);
    return rc;
}

int liveview_stop(void) {
    int rc = 0;
    if (g_stop_fn) {
        rc = g_stop_fn();
        if (rc != 0) vlog("dronecast: liveview stop returned %d", rc);
    }
    g_start_fn = NULL;
    g_stop_fn = NULL;
    return rc;
}
