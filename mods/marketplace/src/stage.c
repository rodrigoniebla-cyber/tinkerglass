// The next version's tree: every file of the installed version that stays, the new release's
// files, its release.json as the host writes it (source, tag, ids and digest), and the index,
// menu and settings regenerated the way host/core/src/plan.ts writes them — the same file the
// host's install stages, which tgd's commit verifies.
//
// A mod that stays keeps its installed menu lines and settings block verbatim: the host generated
// them from the same manifest the installed release.json carries, and the core modules' own
// wording (core/menu/mod.json's labels) is not on the device to regenerate. The new release's
// lines come from its manifest.
// SPDX-License-Identifier: AGPL-3.0-or-later
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "mp.h"

/* ---- files ------------------------------------------------------------------------------------ */

static int add_file(mp_files *fs, const mp_file *f) {
    if (fs->n == fs->cap) {
        int cap = fs->cap ? fs->cap * 2 : 64;
        mp_file *nf = realloc(fs->f, (size_t)cap * sizeof *nf);
        if (!nf) return -1;
        fs->f = nf;
        fs->cap = cap;
    }
    fs->f[fs->n++] = *f;
    return 0;
}

static void free_files(mp_files *fs) {
    free(fs->f);
    memset(fs, 0, sizeof *fs);
}

/* plan.ts sorts with localeCompare: '_' < '-' < '.' < '/' < digits < letters, lowercase before
 * uppercase. The order is what makes the id tgd checks (the same id a host install gets), so it
 * is reproduced here. */
static int char_key(unsigned char c) {
    if (c == '_') return 0;
    if (c == '-') return 1;
    if (c == '.') return 2;
    if (c == '/') return 3;
    if (isdigit(c)) return 4 + (c - '0');
    int lower = tolower(c);
    return 20 + (lower - 'a') * 2 + (c == lower ? 0 : 1);
}

static int path_cmp(const void *a, const void *b) {
    const unsigned char *p = (const unsigned char *)((const mp_file *)a)->path;
    const unsigned char *q = (const unsigned char *)((const mp_file *)b)->path;
    while (*p && *q) {
        int k = char_key(*p) - char_key(*q);
        if (k) return k;
        p++;
        q++;
    }
    return *p ? 1 : *q ? -1 : 0;
}

/* Copy `src` to the stage's files/<rel>. */
static int stage_copy(const char *src, const char *stage, const char *rel, int mode) {
    char dst[MP_PATH], dir[MP_PATH];
    snprintf(dst, sizeof dst, "%s/files/%s", stage, rel);
    snprintf(dir, sizeof dir, "%s", dst);
    *strrchr(dir, '/') = 0;
    if (mp_mkdirs(dir, 0755) < 0) return -1;
    return mp_copy(src, dst, mode);
}

/* ---- the installed index, as file records ------------------------------------------------------ */

typedef struct {
    char version[64], id[8], sdk[64], rc[MP_PATH];
    mp_file *f;
    int n, cap;
} old_t;

static int old_add(old_t *t, const mp_file *f) {
    if (t->n == t->cap) {
        int cap = t->cap ? t->cap * 2 : 128;
        mp_file *nf = realloc(t->f, (size_t)cap * sizeof *nf);
        if (!nf) return -1;
        t->f = nf;
        t->cap = cap;
    }
    t->f[t->n++] = *f;
    return 0;
}

static int old_read(old_t *t, const mp_installed *in) {
    char *copy = strdup(in->index), *save = NULL;
    int header = 0;
    if (!copy) return -1;
    for (char *l = strtok_r(copy, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
        char *f[8];
        int k = 0;
        char *p = l;
        while (k < 8) {
            f[k++] = p;
            char *sp = strchr(p, ' ');
            if (!sp) break;
            *sp = 0;
            p = sp + 1;
        }
        if (!header) { header = 1; continue; }
        if (!strcmp(f[0], "version") && k == 2) snprintf(t->version, sizeof t->version, "%s", f[1]);
        else if (!strcmp(f[0], "id") && k == 2) snprintf(t->id, sizeof t->id, "%s", f[1]);
        else if (!strcmp(f[0], "sdk") && k == 2) snprintf(t->sdk, sizeof t->sdk, "%s", f[1]);
        else if ((!strcmp(f[0], "boot_rc") || !strcmp(f[0], "rc")) && k == 2) snprintf(t->rc, sizeof t->rc, "%s", f[1]);
        else if (!strcmp(f[0], "file") && k == 6) {
            mp_file e;
            memset(&e, 0, sizeof e);
            snprintf(e.path, sizeof e.path, "%s", f[1]);
            snprintf(e.mode, sizeof e.mode, "%s", f[2]);
            snprintf(e.label, sizeof e.label, "%s", f[3]);
            snprintf(e.sha, sizeof e.sha, "%s", f[4]);
            e.size = atoll(f[5]);
            if (old_add(t, &e) < 0) { free(copy); return -1; }
        }
    }
    free(copy);
    return t->version[0] && t->id[0] ? 0 : -1;
}

/* ---- the new release's menu lines and settings block, from its manifest ----------------------- */

static const char *jstr(const mp_jval *obj, const char *key) {
    const char *s = mp_json_str(obj, key);
    return s ? s : "";
}

/* plan.ts menuText: <id>.<i>\t<priority>\t<label>\t<subtitle>\t<icon>\t<run>\t<args>[\t<kind>\t<state>] */
static int new_menu(const mp_release *r, char (*lines)[1024], int *prios, int n, int max) {
    char err[MP_ERR];
    mp_jval *m = mp_json_parse(r->manifest, strlen(r->manifest), err, sizeof err);
    if (!m) return n;
    const mp_jval *menu = mp_json_get(m, "menu");
    for (int i = 0; menu && menu->t == MP_ARR && i < menu->n && n < max; i++) {
        const mp_jval *e = menu->items[i];
        const char *label = jstr(e, "label"), *run = jstr(e, "run");
        if (!*label || !*run) continue;
        int prio = mp_json_int(e, "priority", 500);
        char args[256] = "";
        const mp_jval *a = mp_json_get(e, "args");
        for (int k = 0; a && a->t == MP_ARR && k < a->n; k++) {
            if (a->items[k]->t != MP_STR) continue;
            size_t used = strlen(args);
            snprintf(args + used, sizeof args - used, "%s%s", used ? " " : "", a->items[k]->str);
        }
        /* normalize: replace newlines and tabs with space */
        char norm_label[256], norm_subtitle[128], norm_icon[64], norm_run[128], norm_args[256];
        const char *nl = jstr(e, "label");
        size_t nl_len = strlen(nl);
        for (size_t i = 0, o = 0; i < nl_len && o < sizeof norm_label - 1; i++) {
            char c = nl[i];
            if (c == '\n' || c == '\r' || c == '\t') c = ' ';
            norm_label[o++] = c;
        }
        norm_label[nl_len < sizeof norm_label ? nl_len : sizeof norm_label - 1] = 0;
        const char *ns = jstr(e, "subtitle");
        size_t ns_len = strlen(ns);
        for (size_t i = 0, o = 0; i < ns_len && o < sizeof norm_subtitle - 1; i++) {
            char c = ns[i];
            if (c == '\n' || c == '\r' || c == '\t') c = ' ';
            norm_subtitle[o++] = c;
        }
        norm_subtitle[ns_len < sizeof norm_subtitle ? ns_len : sizeof norm_subtitle - 1] = 0;
        const char *ni = jstr(e, "icon");
        size_t ni_len = strlen(ni);
        for (size_t i = 0, o = 0; i < ni_len && o < sizeof norm_icon - 1; i++) {
            char c = ni[i];
            if (c == '\n' || c == '\r' || c == '\t') c = ' ';
            norm_icon[o++] = c;
        }
        norm_icon[ni_len < sizeof norm_icon ? ni_len : sizeof norm_icon - 1] = 0;
        const char *nr = jstr(e, "run");
        size_t nr_len = strlen(nr);
        for (size_t i = 0, o = 0; i < nr_len && o < sizeof norm_run - 1; i++) {
            char c = nr[i];
            if (c == '\n' || c == '\r' || c == '\t') c = ' ';
            norm_run[o++] = c;
        }
        norm_run[nr_len < sizeof norm_run ? nr_len : sizeof norm_run - 1] = 0;
        const char *na = args;
        size_t na_len = strlen(na);
        for (size_t i = 0, o = 0; i < na_len && o < sizeof norm_args - 1; i++) {
            char c = na[i];
            if (c == '\n' || c == '\r' || c == '\t') c = ' ';
            norm_args[o++] = c;
        }
        norm_args[na_len < sizeof norm_args ? na_len : sizeof norm_args - 1] = 0;
        const char *nk = mp_json_str(e, "kind"), *ns2 = mp_json_str(e, "state");
        char norm_kind[64], norm_state[64];
        if (nk) {
            size_t nk_len = strlen(nk);
            for (size_t i = 0, o = 0; i < nk_len && o < sizeof norm_kind - 1; i++) {
                char c = nk[i];
                if (c == '\n' || c == '\r' || c == '\t') c = ' ';
                norm_kind[o++] = c;
            }
            norm_kind[nk_len < sizeof norm_kind ? nk_len : sizeof norm_kind - 1] = 0;
        } else norm_kind[0] = 0;
        if (ns2) {
            size_t ns2_len = strlen(ns2);
            for (size_t i = 0, o = 0; i < ns2_len && o < sizeof norm_state - 1; i++) {
                char c = ns2[i];
                if (c == '\n' || c == '\r' || c == '\t') c = ' ';
                norm_state[o++] = c;
            }
            norm_state[ns2_len < sizeof norm_state ? ns2_len : sizeof norm_state - 1] = 0;
        } else norm_state[0] = 0;

        char *w = lines[n];
        int k = snprintf(w, 1024, "%s.%d\t%d\t%s\t%s\t", r->id, i, prio, norm_label, norm_subtitle);
        if (*norm_icon) k += snprintf(w + k, 1024 - (size_t)k, "mods/%s/%s", r->id, norm_icon);
        k += snprintf(w + k, 1024 - (size_t)k, "\tmods/%s/bin/%s\t%s", r->id, norm_run, norm_args);
        if (norm_kind[0]) snprintf(w + k, 1024 - (size_t)k, "\t%s\t%s", norm_kind, norm_state);
        prios[n] = prio;
        n++;
    }
    mp_json_free(m);
    return n;
}

typedef struct {
    int prio, seq;
    char line[1024];
} menu_row;

static int row_cmp(const void *a, const void *b) {
    const menu_row *x = a, *y = b;
    if (x->prio != y->prio) return x->prio < y->prio ? -1 : 1;
    return x->seq - y->seq;
}

/* plan.ts settingsText: the block of one mod from its manifest. */
static void new_settings(const mp_release *r, FILE *f) {
    char err[MP_ERR];
    mp_jval *m = mp_json_parse(r->manifest, strlen(r->manifest), err, sizeof err);
    if (!m) return;
    const mp_jval *config = mp_json_get(m, "config"), *home = mp_json_get(m, "home"), *menu = mp_json_get(m, "menu");
    const mp_jval *page = mp_json_get(m, "page");
    int ord[32], nord = 0;
    for (int i = 0; menu && menu->t == MP_ARR && i < menu->n && nord < 32; i++) {
        const char *kind = mp_json_str(menu->items[i], "kind");
        if (kind && !strcmp(kind, "hidden")) continue;
        int prio = mp_json_int(menu->items[i], "priority", 500), k = nord++;
        while (k > 0 && mp_json_int(menu->items[ord[k - 1]], "priority", 500) > prio) { ord[k] = ord[k - 1]; k--; }
        ord[k] = i;
    }
    int nfields = config && config->t == MP_OBJ ? config->n : 0;
    if (!nfields && !home) { mp_json_free(m); return; }
    fprintf(f, "mod\t%s\t%s\n", r->id, jstr(m, "name"));
    if (home && home->t == MP_OBJ) {
        const char *first = nord ? jstr(menu->items[ord[0]], "label") : "";
        const char *status = mp_json_str(home, "status");
        fprintf(f, "home\t%s\t%d\t%s\t%s\t%s\t%s\t%s\n", r->id, mp_json_int(home, "order", 500), jstr(home, "glyph"),
                status ? status : TG_HOME_STATUS, *first ? first : jstr(m, "name"), jstr(home, "idle"), jstr(home, "hint"));
        const mp_jval *card = mp_json_get(home, "card");
        if (card && card->t == MP_BOOL && card->b) fprintf(f, "card\t%s\n", r->id);
        const char *footer = mp_json_str(home, "footer");
        if (footer) fprintf(f, "footer\t%s\t%s\n", r->id, footer);
        const mp_jval *pills = mp_json_get(home, "pills");
        if (pills && pills->t == MP_ARR && pills->n) {
            fprintf(f, "pills\t%s\t", r->id);
            for (int i = 0; i < pills->n; i++)
                fprintf(f, "%s%s", i ? "|" : "", pills->items[i]->t == MP_STR ? pills->items[i]->str : "");
            fprintf(f, "\n");
        }
        const mp_jval *logs = mp_json_get(home, "logs");
        for (int i = 0; logs && logs->t == MP_ARR && i < logs->n; i++)
            fprintf(f, "log\t%s\t%s\t%s\n", r->id, jstr(logs->items[i], "label"), jstr(logs->items[i], "file"));
        const mp_jval *st = page ? mp_json_get(page, "status") : NULL;
        if (st && st->t == MP_BOOL && st->b)
            fprintf(f, "page\t%s\t%s\t%s\n", r->id, page && mp_json_str(page, "idle") ? mp_json_str(page, "idle") : "",
                    page && mp_json_str(page, "hint") ? mp_json_str(page, "hint") : "");
    }
    for (int k = 0; k < nord; k++) {
        const mp_jval *e = menu->items[ord[k]];
        const char *pl = mp_json_str(e, "page_label");
        fprintf(f, "open\t%s\t%s.%d\t%s\n", r->id, r->id, ord[k], pl ? pl : jstr(e, "label"));
    }
    for (int i = 0; config && config->t == MP_OBJ && i < config->n; i++) {
        const char *key = config->keys[i], *type = mp_json_str(config->items[i], "type");
        const mp_jval *fld = config->items[i], *d = mp_json_get(fld, "default");
        const char *label = jstr(fld, "label");
        if (!type) continue;
        if (!strcmp(type, "bool")) fprintf(f, "bool\t%s\t%s\t%d\t%s\n", r->id, key, d && d->t == MP_BOOL && d->b ? 1 : 0, label);
        else if (!strcmp(type, "enum")) {
            const mp_jval *opts = mp_json_get(fld, "options");
            fprintf(f, "enum\t%s\t%s\t%s\t%s\t", r->id, key, jstr(fld, "default"), label);
            for (int k = 0; opts && opts->t == MP_ARR && k < opts->n; k++)
                fprintf(f, "%s%s", k ? "|" : "", opts->items[k]->t == MP_STR ? opts->items[k]->str : "");
            fprintf(f, "\n");
        } else if (!strcmp(type, "int")) {
            fprintf(f, "int\t%s\t%s\t%d\t%s\t%d|%d|%d", r->id, key, (int)mp_json_num(fld, "default", 0), label,
                    (int)mp_json_num(fld, "min", 0), (int)mp_json_num(fld, "max", 100), (int)mp_json_num(fld, "step", 1));
            const char *unit = mp_json_str(fld, "unit");
            if (unit) fprintf(f, "|%s", unit);
            fprintf(f, "\n");
        } else if (!strcmp(type, "string")) fprintf(f, "string\t%s\t%s\t%s\t%s\n", r->id, key, jstr(fld, "default"), label);
        else continue;
        const mp_jval *live = mp_json_get(fld, "live"), *secret = mp_json_get(fld, "secret");
        if (live && live->t == MP_BOOL && live->b) fprintf(f, "live\t%s\t%s\n", r->id, key);
        if (secret && secret->t == MP_BOOL && secret->b) fprintf(f, "secret\t%s\t%s\n", r->id, key);
        const mp_jval *when = mp_json_get(fld, "when");
        for (int k = 0; when && when->t == MP_OBJ && k < when->n; k++) {
            const mp_jval *want = when->items[k];
            fprintf(f, "when\t%s\t%s\t%s\t", r->id, key, when->keys[k]);
            int first = 1;
            for (int j = 0; j < (want->t == MP_ARR ? want->n : 1); j++) {
                const mp_jval *v = want->t == MP_ARR ? want->items[j] : want;
                /* the host writes an integer condition as the number it is (plan.ts) */
                if (v->t == MP_BOOL) fprintf(f, "%s%s", first ? "" : "|", v->b ? "1" : "0");
                else if (v->t == MP_NUM) fprintf(f, "%s%d", first ? "" : "|", (int)v->num);
                else if (v->t == MP_STR) fprintf(f, "%s%s", first ? "" : "|", v->str);
                else fprintf(f, "%s", first ? "" : "|");
                first = 0;
            }
            fprintf(f, "\n");
        }
    }
    mp_json_free(m);
}

/* A kept mod's block from the installed settings: its "mod\t<id>\t" line up to the next "mod\t". */
static void kept_block(const char *settings, const char *id, FILE *f) {
    char head[128];
    snprintf(head, sizeof head, "mod\t%s\t", id);
    const char *l = strstr(settings, head);
    if (!l || (l != settings && l[-1] != '\n')) return;
    const char *end = strstr(l + 1, "\nmod\t");
    size_t len = end ? (size_t)(end - l) + 1 : strlen(l);
    fwrite(l, 1, len, f);
}

/* ---- the stage --------------------------------------------------------------------------------- */

static int is_replaced(const char *id, const mp_release *rel, int nrel) {
    for (int k = 0; k < nrel; k++) if (!strcmp(id, rel[k].id)) return 1;
    return 0;
}

int mp_stage_build(const char *stage, const mp_installed *in, const mp_release *rel, int nrel,
                   char *dir, size_t dn, char *err, size_t en) {
    old_t old;
    memset(&old, 0, sizeof old);
    mp_files all = { 0 };
    char *old_menu = NULL, *old_settings = NULL;
    int rc = -1;

    if (old_read(&old, in) < 0) { snprintf(err, en, "the installed index is unreadable"); goto done; }
    if (mp_mkdirs(stage, 0755) < 0) { snprintf(err, en, "cannot create the stage: %s", strerror(errno)); goto done; }
    {
        char p[MP_PATH];
        snprintf(p, sizeof p, "%s/%s", in->root, TG_FILE_MENU);
        mp_read_alloc(p, &old_menu, NULL);
        snprintf(p, sizeof p, "%s/%s", in->root, TG_FILE_SETTINGS);
        mp_read_alloc(p, &old_settings, NULL);
    }

    /* the files that stay: the installed ones outside the replaced mods' directories.
     * menu and settings are always regenerated, so we skip copying them from the installed tree. */
    for (int i = 0; i < old.n; i++) {
        const mp_file *f = &old.f[i];
        int dropped = 0;
        if (!strcmp(f->path, "menu") || !strcmp(f->path, "settings")) continue;
        for (int k = 0; k < nrel; k++) {
            char prefix[96];
            snprintf(prefix, sizeof prefix, "mods/%s/", rel[k].id);
            if (!strncmp(f->path, prefix, strlen(prefix))) dropped = 1;
        }
        if (dropped) continue;
        char src[MP_PATH];
        snprintf(src, sizeof src, "%s/%s", in->root, f->path);
        if (stage_copy(src, stage, f->path, (int)strtol(f->mode, NULL, 8)) < 0) {
            snprintf(err, en, "cannot copy %s", f->path);
            goto done;
        }
        if (add_file(&all, f) < 0) { snprintf(err, en, "out of memory"); goto done; }
    }

    /* the new release in the stage: its files, panel, screenshots and release.json */
    for (int k = 0; k < nrel; k++) {
        const mp_release *r = &rel[k];
        for (int i = 0; i < r->files.n; i++) {
            char src[MP_PATH];
            snprintf(src, sizeof src, "%s/files/%s", r->dir, r->files.f[i].path);
            if (stage_copy(src, stage, r->files.f[i].path, (int)strtol(r->files.f[i].mode, NULL, 8)) < 0) {
                snprintf(err, en, "cannot write %s", r->files.f[i].path);
                goto done;
            }
            if (add_file(&all, &r->files.f[i]) < 0) { snprintf(err, en, "out of memory"); goto done; }
        }
        for (int i = 0; i < r->panel.n; i++) {
            mp_file f;
            memset(&f, 0, sizeof f);
            snprintf(f.path, sizeof f.path, "mods/%s/%s/%s", r->id, TG_FILE_MOD_PANEL, r->panel.f[i].path);
            snprintf(f.mode, sizeof f.mode, "%s", "0644");
            snprintf(f.label, sizeof f.label, "%s", "file");
            f.size = r->panel.f[i].size;
            snprintf(f.sha, sizeof f.sha, "%s", r->panel.f[i].sha);
            char src[MP_PATH];
            snprintf(src, sizeof src, "%s/panel/%s", r->dir, r->panel.f[i].path);
            if (stage_copy(src, stage, f.path, 0644) < 0) {
                snprintf(err, en, "cannot write the panel of %s", r->id);
                goto done;
            }
            if (add_file(&all, &f) < 0) { snprintf(err, en, "out of memory"); goto done; }
        }
        {
            char perr[MP_ERR] = "";
            mp_jval *m = mp_json_parse(r->manifest, strlen(r->manifest), perr, sizeof perr);
            const mp_jval *images = m ? mp_json_get(m, "images") : NULL;
            for (int i = 0; images && images->t == MP_ARR && i < images->n; i++) {
                if (images->items[i]->t != MP_STR) continue;
                mp_file f;
                memset(&f, 0, sizeof f);
                snprintf(f.path, sizeof f.path, "mods/%s/%s/%s", r->id, TG_FILE_MOD_IMAGES, images->items[i]->str);
                snprintf(f.mode, sizeof f.mode, "%s", "0644");
                snprintf(f.label, sizeof f.label, "%s", "file");
                char src[MP_PATH], dst[MP_PATH];
                snprintf(src, sizeof src, "%s/images/%s", r->dir, images->items[i]->str);
                snprintf(dst, sizeof dst, "%s/files/%s", stage, f.path);
                char d[MP_PATH];
                snprintf(d, sizeof d, "%s", dst);
                *strrchr(d, '/') = 0;
                if (mp_mkdirs(d, 0755) < 0 || mp_copy(src, dst, 0644) < 0 || mp_sha256_file(dst, f.sha, &f.size) < 0 ||
                    add_file(&all, &f) < 0) {
                    snprintf(err, en, "cannot write the screenshots of %s", r->id);
                    mp_json_free(m);
                    goto done;
                }
            }
            mp_json_free(m);
        }
        {
            char meta[66000];
            if (mp_release_meta(r, meta, sizeof meta) < 0) { snprintf(err, en, "the release of %s is too large", r->id); goto done; }
            mp_file f;
            memset(&f, 0, sizeof f);
            snprintf(f.path, sizeof f.path, "mods/%s/%s", r->id, TG_FILE_MOD_RELEASE);
            snprintf(f.mode, sizeof f.mode, "%s", "0644");
            snprintf(f.label, sizeof f.label, "%s", "file");
            f.size = (long long)strlen(meta);
            mp_sha256_hex(meta, strlen(meta), f.sha);
            char dst[MP_PATH], d[MP_PATH];
            snprintf(dst, sizeof dst, "%s/files/%s", stage, f.path);
            snprintf(d, sizeof d, "%s", dst);
            *strrchr(d, '/') = 0;
            if (mp_mkdirs(d, 0755) < 0 || mp_write(dst, meta, strlen(meta), 0644) < 0) {
                snprintf(err, en, "cannot write the release.json of %s", r->id);
                goto done;
            }
            if (add_file(&all, &f) < 0) { snprintf(err, en, "out of memory"); goto done; }
        }
    }
    /* the menu: the installed lines of the mods that stay, the new release's from its manifest,
     * all in priority order (a stable sort: the installed order breaks ties) */
    {
        menu_row rows[TG_LIMIT_MENU_ENTRIES * 4];
        int nrow = 0, cap = (int)(sizeof rows / sizeof rows[0]);
        for (const char *l = old_menu; l && *l && nrow < cap;) {
            const char *nl = strchr(l, '\n');
            size_t len = nl ? (size_t)(nl - l) : strlen(l);
            char line[1024];
            if (len < sizeof line) {
                memcpy(line, l, len);
                line[len] = 0;
                const char *tab = strchr(line, '\t');
                char id[64] = "";
                if (tab) {
                    /* the first field is <id>.<entry index>; a core id has dots of its own */
                    const char *dot = tab;
                    while (dot > line && dot[-1] != '.') dot--;
                    size_t il = dot > line ? (size_t)(dot - 1 - line) : 0;
                    if (il && il < sizeof id) snprintf(id, sizeof id, "%.*s", (int)il, line);
                }
                if (!is_replaced(id, rel, nrel)) {
                    snprintf(rows[nrow].line, sizeof rows[nrow].line, "%s", line);
                    rows[nrow].prio = tab ? atoi(tab + 1) : 500;
                    rows[nrow].seq = nrow;
                    nrow++;
                }
            }
            l = nl ? nl + 1 : NULL;
        }
        for (int k = 0; k < nrel; k++) {
            char lines[64][1024];
            int prios[64];
            int n = new_menu(&rel[k], lines, prios, 0, 64);
            for (int i = 0; i < n && nrow < cap; i++) {
                snprintf(rows[nrow].line, sizeof rows[nrow].line, "%s", lines[i]);
                rows[nrow].prio = prios[i];
                rows[nrow].seq = nrow;
                nrow++;
            }
        }
        if (nrow > TG_LIMIT_MENU_ENTRIES) { snprintf(err, en, "%d menu entries: the goggles' menu holds %d", nrow, TG_LIMIT_MENU_ENTRIES); goto done; }
        qsort(rows, (size_t)nrow, sizeof rows[0], row_cmp);
        char path[MP_PATH];
        snprintf(path, sizeof path, "%s/files/%s", stage, TG_FILE_MENU);
        FILE *f = fopen(path, "we");
        if (!f) { snprintf(err, en, "cannot write the stage's menu"); goto done; }
        for (int i = 0; i < nrow; i++) fprintf(f, "%s\n", rows[i].line);
        fclose(f);
        /* also at the stage root for human inspection and idxcheck */
        snprintf(path, sizeof path, "%s/%s", stage, TG_FILE_MENU);
        f = fopen(path, "we");
        if (!f) { snprintf(err, en, "cannot write the stage's menu"); goto done; }
        for (int i = 0; i < nrow; i++) fprintf(f, "%s\n", rows[i].line);
        fclose(f);
        /* add to staged file list so the index includes it */
        {
            mp_file mf;
            memset(&mf, 0, sizeof mf);
            snprintf(mf.path, sizeof mf.path, "%s", TG_FILE_MENU);
            snprintf(mf.mode, sizeof mf.mode, "%s", "0644");
            snprintf(mf.label, sizeof mf.label, "%s", "file");
            mp_sha256_file(path, mf.sha, &mf.size);
            if (add_file(&all, &mf) < 0) { snprintf(err, en, "out of memory"); goto done; }
        }
    }

    /* the settings: the installed blocks of the mods that stay, the new release's from its manifest */
    {
        char path[MP_PATH];
        snprintf(path, sizeof path, "%s/files/%s", stage, TG_FILE_SETTINGS);
        FILE *f = fopen(path, "we");
        if (!f) { snprintf(err, en, "cannot write the stage's settings"); goto done; }
        fprintf(f, "tinkerglass-settings\t1\n");
        for (int i = 0; i < in->nmods; i++) {
            const mp_mod *m = &in->mod[i];
            if (is_replaced(m->id, rel, nrel) || !old_settings) continue;
            kept_block(old_settings, m->id, f);
        }
        for (int k = 0; k < nrel; k++) new_settings(&rel[k], f);
        if (fclose(f) < 0) { snprintf(err, en, "cannot write the stage's settings"); goto done; }
        /* also at the stage root for human inspection and idxcheck */
        snprintf(path, sizeof path, "%s/%s", stage, TG_FILE_SETTINGS);
        f = fopen(path, "we");
        if (!f) { snprintf(err, en, "cannot write the stage's settings"); goto done; }
        fprintf(f, "tinkerglass-settings\t1\n");
        for (int i = 0; i < in->nmods; i++) {
            const mp_mod *m = &in->mod[i];
            if (is_replaced(m->id, rel, nrel) || !old_settings) continue;
            kept_block(old_settings, m->id, f);
        }
        for (int k = 0; k < nrel; k++) new_settings(&rel[k], f);
        if (fclose(f) < 0) { snprintf(err, en, "cannot write the stage's settings"); goto done; }
        /* add to staged file list so the index includes it */
        {
            mp_file mf;
            memset(&mf, 0, sizeof mf);
            snprintf(mf.path, sizeof mf.path, "%s", TG_FILE_SETTINGS);
            snprintf(mf.mode, sizeof mf.mode, "%s", "0644");
            snprintf(mf.label, sizeof mf.label, "%s", "file");
            mp_sha256_file(path, mf.sha, &mf.size);
            if (add_file(&all, &mf) < 0) { snprintf(err, en, "out of memory"); goto done; }
        }
    }

    if (all.n > TG_LIMIT_MAX_FILES) { snprintf(err, en, "%d files: the goggles hold %d", all.n, TG_LIMIT_MAX_FILES); goto done; }
    qsort(all.f, (size_t)all.n, sizeof *all.f, path_cmp);

    /* the index: tgd checks every file against it, and the id over its file list */
    {
        size_t cap = (size_t)all.n * (TG_LIMIT_MAX_PATH + 80) + 1;
        char *list = malloc(cap);
        if (!list) { snprintf(err, en, "out of memory"); goto done; }
        size_t used = 0;
        for (int i = 0; i < all.n; i++) used += (size_t)snprintf(list + used, cap - used, "%s %s\n", all.f[i].path, all.f[i].sha);
        char hex[65];
        mp_sha256_hex(list, used, hex);
        free(list);
        char id8[9];
        snprintf(id8, sizeof id8, "%.8s", hex);
        snprintf(dir, dn, "v%s-%s", old.version, id8);

        char path[MP_PATH];
        snprintf(path, sizeof path, "%s/%s", stage, TG_FILE_INDEX);
        FILE *f = fopen(path, "we");
        if (!f) { snprintf(err, en, "cannot write the stage's index"); goto done; }
        fprintf(f, "tinkerglass-index %d\nversion %s\nid %s\nsdk %s\n", TG_INDEX_FORMAT, old.version, id8, TG_SDK_VERSION);
        for (int i = 0; i < all.n; i++)
            fprintf(f, "file %s %s %s %s %lld\n", all.f[i].path, all.f[i].mode, all.f[i].label, all.f[i].sha, all.f[i].size);
        /* preload order (plan.ts): the loader, core.display and core.menu, then a preload mod by id */
        fprintf(f, "preload %s\n", TG_FILE_LOADER);
        static const char *const core_order[] = { "core/display.so", "core/menu.so" };
        for (int i = 0; i < 2; i++)
            for (int k = 0; k < all.n; k++) if (!strcmp(all.f[k].path, core_order[i])) fprintf(f, "preload %s\n", all.f[k].path);
        /* a mod's preload: mods/<id>/<id>.so with the "lib" label (only the preload gets it, release.c),
         * in id order. Taken from the staged files, so an updated mod is preloaded exactly when its new
         * release builds one (a mod that stays keeps its own, an updated one must not lose it: a replaced
         * mod is neither kept nor new below). */
        char pre_ids[MP_MAX_MODS + MP_MAX_TARGETS][64];
        int npre = 0;
        for (int i = 0; i < in->nmods && npre < MP_MAX_MODS + MP_MAX_TARGETS; i++) {
            const char *id = in->mod[i].id;
            if (!strncmp(id, "core.", 5)) continue;
            snprintf(pre_ids[npre++], 64, "%s", id);
        }
        for (int k = 0; k < nrel && npre < MP_MAX_MODS + MP_MAX_TARGETS; k++)
            if (!mp_installed_version(in, rel[k].id)) snprintf(pre_ids[npre++], 64, "%s", rel[k].id);
        for (int a = 1; a < npre; a++)
            for (int b = a; b > 0 && strcmp(pre_ids[b - 1], pre_ids[b]) > 0; b--) {
                char t[64];
                snprintf(t, sizeof t, "%s", pre_ids[b]);
                snprintf(pre_ids[b], 64, "%s", pre_ids[b - 1]);
                snprintf(pre_ids[b - 1], 64, "%s", t);
            }
        for (int i = 0; i < npre; i++) {
            char p[128];
            snprintf(p, sizeof p, "mods/%s/%s.so", pre_ids[i], pre_ids[i]);
            for (int k = 0; k < all.n; k++)
                if (!strcmp(all.f[k].path, p) && !strcmp(all.f[k].label, "lib")) { fprintf(f, "preload %s\n", p); break; }
        }
        /* mods: kept ones at the installed version, replaced ones at the plan's, new ones after */
        for (int i = 0; i < in->nmods; i++) {
            const mp_mod *m = &in->mod[i];
            const char *ver = m->version;
            for (int k = 0; k < nrel; k++) if (!strcmp(m->id, rel[k].id)) ver = rel[k].version;
            fprintf(f, "mod %s %s %s\n", m->id, ver, m->kind);
        }
        for (int k = 0; k < nrel; k++)
            if (!mp_installed_version(in, rel[k].id)) fprintf(f, "mod %s %s mod\n", rel[k].id, rel[k].version);
        /* every mod in the result, an updated one included: tgd makes its run/ and data/ dirs from here */
        for (int i = 0; i < in->nmods; i++)
            fprintf(f, "dir %s\n", !strncmp(in->mod[i].id, "core.", 5) ? in->mod[i].id + 5 : in->mod[i].id);
        for (int k = 0; k < nrel; k++)
            if (!mp_installed_version(in, rel[k].id)) fprintf(f, "dir %s\n", rel[k].id);
        if (old.rc[0]) fprintf(f, "boot_rc %s\n", old.rc);
        fclose(f);
    }
    rc = 0;
done:
    free_files(&all);
    free(old.f);
    free(old_menu);
    free(old_settings);
    return rc;
}
