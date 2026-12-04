/*
 * font_engine — swap the glyph atlas the goggles' UI draws from.
 *
 * STATUS v0.1.1: data-side loader is wired.
 *
 *   - Reads the chosen font name from config ("stock" / "mono" / "sans" /
 *     "classic"); the enum is defined in mod.json.
 *   - For a non-stock choice, mmaps the matching atlas file from the data
 *     slot (data/font_engine/<name>.atlas) read-only. Falls back to stock
 *     with a warning if the file is missing or empty.
 *   - Re-mmaps when config or the data folder changes (TG_CHANGED_*).
 *   - Exposes the mapped region through `fe_current_atlas()` for the
 *     interposer v0.2 will add; stock interposition is still not wired
 *     because the lookup function is unknown until font_probe runs on
 *     hardware (see docs/next-session.md).
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tg.h"

TG_MOD("font_engine");

static const tg_host *H;

/* The current atlas. Guarded by `g_lock` because load_atlas() runs on the
 * loader's watcher thread (on config/data changes) while the render-side
 * reader runs on a UI thread. */
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static char            g_font[32];
static const void     *g_atlas;        /* mmap'd, or NULL for stock */
static size_t          g_atlas_size;
static int             g_atlas_fd = -1;

/* Public getter the v0.2 interposer will call once we know which function
 * to hook. Returns a const pointer + size; NULL means "use the stock
 * atlas". The caller must hold its read briefly — we don't take a
 * reference, we just hand out the current pointer. */
__attribute__((visibility("default")))
const void *fe_current_atlas(size_t *out_size) {
    pthread_mutex_lock(&g_lock);
    const void *p = g_atlas;
    size_t s = g_atlas_size;
    pthread_mutex_unlock(&g_lock);
    if (out_size) *out_size = s;
    return p;
}

static void unload_locked(void) {
    if (g_atlas) {
        munmap((void *)g_atlas, g_atlas_size);
        g_atlas = NULL;
        g_atlas_size = 0;
    }
    if (g_atlas_fd >= 0) {
        close(g_atlas_fd);
        g_atlas_fd = -1;
    }
}

/* Lock held. Returns 0 on success (stock also counts), -1 on an error we
 * logged. A missing file for a non-stock choice is a soft fallback: we
 * log a warning, treat it as stock, and return 0. */
static int load_locked(const char *name) {
    unload_locked();
    if (!name || !name[0] || strcmp(name, "stock") == 0) {
        TG_LOG(H, TG_INFO, "atlas: stock (passthrough)");
        return 0;
    }
    char dir[256];
    int n = H->path(TG_PATH_KIND_DATA, NULL, dir, sizeof dir);
    if (n <= 0) {
        TG_LOG(H, TG_WARN, "atlas: cannot resolve data dir; falling back to stock");
        return 0;
    }
    char path[320];
    int plen = snprintf(path, sizeof path, "%s/%s.atlas", dir, name);
    if (plen < 0 || plen >= (int)sizeof path) {
        TG_LOG(H, TG_WARN, "atlas: path too long for '%s'", name);
        return 0;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        TG_LOG(H, TG_WARN, "atlas: %s not found (%s); falling back to stock", path, strerror(errno));
        return 0;
    }
    struct stat st;
    if (fstat(fd, &st) < 0 || st.st_size <= 0) {
        TG_LOG(H, TG_WARN, "atlas: %s has no size; falling back to stock", path);
        close(fd);
        return 0;
    }
    /* 4 MiB cap: an atlas is KB-order; anything bigger is a mistake. */
    if (st.st_size > (off_t)(4 * 1024 * 1024)) {
        TG_LOG(H, TG_WARN, "atlas: %s is %lld bytes (> 4 MiB cap); falling back to stock",
               path, (long long)st.st_size);
        close(fd);
        return 0;
    }
    void *p = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (p == MAP_FAILED) {
        TG_LOG(H, TG_WARN, "atlas: mmap %s failed (%s); falling back to stock",
               path, strerror(errno));
        close(fd);
        return 0;
    }
    g_atlas = p;
    g_atlas_size = (size_t)st.st_size;
    g_atlas_fd = fd;
    TG_LOG(H, TG_INFO, "atlas: %s loaded, %zu bytes mapped read-only", path, g_atlas_size);
    return 0;
}

static void reload(void) {
    char v[sizeof g_font];
    int n = H->cfg_get(NULL, "font", v, sizeof v);
    pthread_mutex_lock(&g_lock);
    if (n <= 0) strcpy(g_font, "stock");
    else {
        v[sizeof v - 1] = 0;
        strcpy(g_font, v);
    }
    load_locked(g_font);
    pthread_mutex_unlock(&g_lock);
}

static void on_select(void *ctx) {
    (void)ctx;
    /* The menu tap only logs; the user changes the font value through the
     * settings page, which lands as a TG_CHANGED_CONFIG notice. */
    pthread_mutex_lock(&g_lock);
    size_t sz = g_atlas_size;
    const char *name = g_font;
    pthread_mutex_unlock(&g_lock);
    TG_LOG(H, TG_INFO, "menu select: font=%s (atlas=%zu bytes)", name, sz);
}

/* Called by the loader on a few-hundred-ms debounce after the user picks
 * a different font in the settings screen or uploads a new fonts bundle. */
__attribute__((visibility("default")))
void tg_mod_changed(int what) {
    if (what & (TG_CHANGED_CONFIG | TG_CHANGED_DATA)) reload();
}

__attribute__((visibility("default")))
int tg_mod_init(const tg_host *host) {
    H = host;
    reload();

    const tg_menu_api *menu = H->service_get(TG_SERVICE_MENU, TG_MENU_VERSION);
    if (menu) {
        tg_menu_item it = {
            .id = "font_engine.select",
            .label = "Font Engine",
            .subtitle = "Choose the OSD font",
            .on_select = on_select,
            .priority = 840,
        };
        menu->add(&it);
    }
    TG_LOG(H, TG_INFO, "ready (font=%s, atlas=%s)",
           g_font, g_atlas ? "loaded" : "stock");
    return 0;
}
