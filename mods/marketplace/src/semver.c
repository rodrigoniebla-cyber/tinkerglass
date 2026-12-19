// SemVer versions and the range forms the mod manifests and the proxy's catalog use: `^1.2.0`,
// `~1.2.3`, `>=0.3.0 <1.0.0`, `^0.5.0 || ^0.6.0`, a bare version, `*`. A pre-release only matches a
// range that names one of its own version, as node-semver (which the host checks with) has it.
// SPDX-License-Identifier: AGPL-3.0-or-later
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#include "mp.h"

/* Parse a non-negative integer with overflow check; host's supported range fits in 32 bits.
 * Returns -1 on syntax error or overflow. */
static int digits(const char **p) {
    long long v = 0;
    const char *s = *p;
    while (isdigit((unsigned char)*s)) {
        v = v * 10 + (*s - '0');
        if (v > INT_MAX) return -1;  /* overflow: reject instead of truncating */
        s++;
    }
    if (s == *p) return -1;
    *p = s;
    return (int)v;
}

int mp_ver_parse(const char *s, mp_ver *v) {
    memset(v, 0, sizeof *v);
    if (!s || !isdigit((unsigned char)*s)) return -1;
    const char *p = s;
    if ((v->major = digits(&p)) < 0) return -1;
    v->minor = v->patch = 0;
    if (*p == '.') {
        p++;
        if ((v->minor = digits(&p)) < 0) return -1;
        if (*p == '.') {
            p++;
            if ((v->patch = digits(&p)) < 0) return -1;
        }
    }
    if (*p == '-') {
        p++;
        size_t n = 0;
        while (*p && *p != '+' && n < sizeof v->pre - 1) v->pre[n++] = *p++;
        v->pre[n] = 0;
        if (!n) return -1;
    }
    if (*p == '+') {
        p++;
        if (!*p) return -1;
        while (*p) p++;
    }
    return *p ? -1 : 0;
}

/* A pre-release's identifiers: numeric ones compare as numbers and sort below words. */
static int pre_cmp(const char *a, const char *b) {
    while (*a && *b) {
        const char *ea = a, *eb = b;
        while (*ea && *ea != '.') ea++;
        while (*eb && *eb != '.') eb++;
        size_t la = (size_t)(ea - a), lb = (size_t)(eb - b);
        int na = la > 0, nb = lb > 0;
        for (size_t i = 0; i < la; i++) if (!isdigit((unsigned char)a[i])) na = 0;
        for (size_t i = 0; i < lb; i++) if (!isdigit((unsigned char)b[i])) nb = 0;
        if (na && nb) {
            long x = strtol(a, NULL, 10), y = strtol(b, NULL, 10);
            if (x != y) return x < y ? -1 : 1;
        } else if (na != nb) {
            return na ? -1 : 1;
        } else {
            size_t n = la < lb ? la : lb;
            int c = strncmp(a, b, n);
            if (c) return c < 0 ? -1 : 1;
            if (la != lb) return la < lb ? -1 : 1;
        }
        a = *ea ? ea + 1 : ea;
        b = *eb ? eb + 1 : eb;
    }
    if (*a) return 1;
    if (*b) return -1;
    return 0;
}

int mp_ver_cmp(const mp_ver *a, const mp_ver *b) {
    if (a->major != b->major) return a->major < b->major ? -1 : 1;
    if (a->minor != b->minor) return a->minor < b->minor ? -1 : 1;
    if (a->patch != b->patch) return a->patch < b->patch ? -1 : 1;
    if (!a->pre[0] && !b->pre[0]) return 0;
    if (!a->pre[0]) return 1;
    if (!b->pre[0]) return -1;
    return pre_cmp(a->pre, b->pre);
}

typedef struct {
    int op;          /* 0 =, 1 >, 2 >=, 3 <, 4 <=, 5 ^, 6 ~ */
    mp_ver v;
} cmp_t;

static int parse_cmp(const char *s, size_t n, cmp_t *c) {
    char b[80];
    if (n >= sizeof b) return -1;
    memcpy(b, s, n);
    b[n] = 0;
    const char *p = b;
    if (!strcmp(b, "*") || !strcmp(b, "x") || !strcmp(b, "X") || !b[0]) {
        c->op = 2;
        mp_ver_parse("0.0.0", &c->v);
        return 0;
    }
    if (!strncmp(p, ">=", 2)) { c->op = 2; p += 2; }
    else if (!strncmp(p, "<=", 2)) { c->op = 4; p += 2; }
    else if (!strncmp(p, ">", 1)) { c->op = 1; p += 1; }
    else if (!strncmp(p, "<", 1)) { c->op = 3; p += 1; }
    else if (!strncmp(p, "=", 1)) { c->op = 0; p += 1; }
    else if (!strncmp(p, "^", 1)) { c->op = 5; p += 1; }
    else if (!strncmp(p, "~", 1)) { c->op = 6; p += 1; }
    else c->op = 0;
    if (mp_ver_parse(p, &c->v) < 0) return -1;
    return 0;
}

/* Whether one comparator holds, ignoring the pre-release rule. */
static int holds(const cmp_t *c, const mp_ver *v) {
    int d = mp_ver_cmp(v, &c->v);
    switch (c->op) {
    case 0: return d == 0;
    case 1: return d > 0;
    case 2: return d >= 0;
    case 3: return d < 0;
    case 4: return d <= 0;
    case 5: {   /* the leftmost non-zero part holds the major: exclusive upper bound excludes prereleases */
        mp_ver hi = c->v;
        hi.pre[0] = 0;
        if (c->v.major > 0) { hi.major = c->v.major + 1; hi.minor = hi.patch = 0; hi.pre[0] = '0'; hi.pre[1] = 0; }
        else if (c->v.minor > 0) { hi.minor = c->v.minor + 1; hi.patch = 0; hi.pre[0] = '0'; hi.pre[1] = 0; }
        else { hi.patch = c->v.patch + 1; hi.pre[0] = '0'; hi.pre[1] = 0; }
        return d >= 0 && mp_ver_cmp(v, &hi) < 0;
    }
    case 6: {   /* the minor holds: exclusive upper bound excludes prereleases */
        mp_ver hi = c->v;
        hi.pre[0] = 0;
        hi.minor = c->v.minor + 1;
        hi.patch = 0;
        hi.pre[0] = '0'; hi.pre[1] = 0;
        return d >= 0 && mp_ver_cmp(v, &hi) < 0;
    }
    }
    return 0;
}

int mp_satisfies(const char *version, const char *range) {
    mp_ver v;
    if (!range || !*range) return 1;
    if (mp_ver_parse(version, &v) < 0) return 0;
    const char *p = range;
    for (;;) {
        const char *or_end = strstr(p, "||");
        const char *end = or_end ? or_end : p + strlen(p);
        /* one AND set: comparators separated by spaces */
        cmp_t set[8];
        int n = 0, bad = 0, pre_ok = !v.pre[0];
        const char *s = p;
        while (s < end) {
            while (s < end && isspace((unsigned char)*s)) s++;
            if (s >= end) break;
            const char *e = s;
            while (e < end && !isspace((unsigned char)*e)) e++;
            if (n == 8 || parse_cmp(s, (size_t)(e - s), &set[n]) < 0) { bad = 1; break; }
            if (set[n].v.pre[0] && set[n].v.major == v.major && set[n].v.minor == v.minor && set[n].v.patch == v.patch)
                pre_ok = 1;
            n++;
            s = e;
        }
        if (!bad && pre_ok) {
            int all = n > 0;
            for (int i = 0; i < n; i++) if (!holds(&set[i], &v)) { all = 0; break; }
            if (all) return 1;
        }
        if (!or_end) return 0;
        p = or_end + 2;
    }
}
