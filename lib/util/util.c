#include "../../includes/util.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static void *checked(void *p) {
    if (!p) {
        fputs("btd: out of memory\n", stderr);
        abort();
    }
    return p;
}

void *xmalloc(size_t size) {
    return checked(malloc(size ? size : 1));
}

void *xcalloc(size_t n, size_t size) {
    return checked(calloc(n ? n : 1, size ? size : 1));
}

void *xrealloc(void *p, size_t n, size_t size) {
    return checked(reallocarray(p, n ? n : 1, size));
}

char *xstrdup(const char *s) {
    return checked(strdup(s));
}

char *xstrndup(const char *s, size_t n) {
    return checked(strndup(s, n));
}

static char *vformat(const char *fmt, va_list ap) {
    char *s = NULL;
    if (vasprintf(&s, fmt, ap) < 0) {
        s = NULL;
    }
    return checked(s);
}

char *xasprintf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char *s = vformat(fmt, ap);
    va_end(ap);
    return s;
}

err_t errf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char *s = vformat(fmt, ap);
    va_end(ap);
    return s;
}

void *vec_grow(void *v, size_t *cap, size_t size) {
    *cap = *cap ? *cap * 2 : 8;
    return xrealloc(v, *cap, size);
}

int cmp_str(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

bool strvec_has(const strvec *list, const char *s) {
    for (size_t i = 0; i < list->n; i++) {
        if (streq(list->v[i], s)) {
            return true;
        }
    }
    return false;
}

void strvec_sort(strvec *list) {
    if (list->n > 1) {
        qsort(list->v, list->n, sizeof(char *), cmp_str);
    }
}

void strvec_uniq(strvec *sorted) {
    size_t kept = 0;
    for (size_t i = 0; i < sorted->n; i++) {
        if (kept == 0 || !streq(sorted->v[kept - 1], sorted->v[i])) {
            sorted->v[kept++] = sorted->v[i];
        }
    }
    sorted->n = kept;
}

void sb_add(struct strbuf *b, const char *data, size_t n) {
    if (b->n + n + 1 > b->cap) {
        b->cap = (b->n + n + 1) * 2;
        b->s = xrealloc(b->s, b->cap, 1);
    }
    if (n) {
        memcpy(b->s + b->n, data, n);
    }
    b->n += n;
    b->s[b->n] = '\0';
}

void sb_adds(struct strbuf *b, const char *s) {
    sb_add(b, s, strlen(s));
}

void sb_addc(struct strbuf *b, char c) {
    sb_add(b, &c, 1);
}

void sb_addf(struct strbuf *b, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char *s = vformat(fmt, ap);
    va_end(ap);
    sb_adds(b, s);
    free(s);
}

char *sb_str(struct strbuf *b) {
    if (!b->s) {
        sb_add(b, "", 0);
    }
    return b->s;
}

// FNV-1a: short keys, no untrusted input worth attacking a one-shot
// process with.
static uint32_t hash_str(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) {
        h = (h ^ (uint8_t)*s) * 16777619u;
    }
    return h;
}

// Finds the slot of key, or the free slot where it belongs.
static struct mapslot *map_slot(const struct map *m, const char *key, uint32_t hash) {
    size_t i = hash & (m->cap - 1);
    while (m->slots[i].key && (m->slots[i].hash != hash || !streq(m->slots[i].key, key))) {
        i = (i + 1) & (m->cap - 1);
    }
    return &m->slots[i];
}

union mapval *map_get(const struct map *m, const char *key) {
    if (!m->cap) {
        return NULL;
    }
    struct mapslot *slot = map_slot(m, key, hash_str(key));
    return slot->key ? &slot->val : NULL;
}

union mapval *map_put(struct map *m, const char *key) {
    if (m->n * 4 >= m->cap * 3) { // keep a quarter of the slots free
        struct map bigger = {.cap = m->cap ? m->cap * 2 : 16, .n = m->n};
        bigger.slots = xcalloc(bigger.cap, sizeof(*bigger.slots));
        map_each(m, slot) {
            *map_slot(&bigger, slot->key, slot->hash) = *slot;
        }
        free(m->slots);
        *m = bigger;
    }
    uint32_t hash = hash_str(key);
    struct mapslot *slot = map_slot(m, key, hash);
    if (!slot->key) {
        *slot = (struct mapslot){.key = key, .hash = hash};
        m->n++;
    }
    return &slot->val;
}

const char *map_str(const struct map *m, const char *key) {
    const union mapval *v = map_get(m, key);
    return v && v->s ? v->s : "";
}

bool has_prefix(const char *s, const char *prefix) {
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

bool has_suffix(const char *s, const char *suffix) {
    size_t n = strlen(s), m = strlen(suffix);
    return n >= m && streq(s + n - m, suffix);
}

char *trim(char *s) {
    while (isspace((unsigned char)*s)) {
        s++;
    }
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) {
        n--;
    }
    s[n] = '\0';
    return s;
}

strvec split(const char *s, const char *separators) {
    strvec out = {0};
    while (*(s += strspn(s, separators))) {
        size_t n = strcspn(s, separators);
        vec_push(&out, xstrndup(s, n));
        s += n;
    }
    return out;
}

char *join(char *const *items, size_t n, const char *separator) {
    struct strbuf b = {0};
    for (size_t i = 0; i < n; i++) {
        if (i) {
            sb_adds(&b, separator);
        }
        sb_adds(&b, items[i]);
    }
    return sb_str(&b);
}

char *read_file(const char *path, size_t *size) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return NULL;
    }
    struct strbuf b = {0};
    char chunk[65536];
    ssize_t n;
    while ((n = read(fd, chunk, sizeof(chunk))) > 0 || (n < 0 && errno == EINTR)) {
        if (n > 0) {
            sb_add(&b, chunk, (size_t)n);
        }
    }
    int saved = errno;
    close(fd);
    if (n < 0) {
        free(b.s);
        errno = saved;
        return NULL;
    }
    if (size) {
        *size = b.n;
    }
    return sb_str(&b);
}

bool make_dirs(const char *path, unsigned mode) {
    char *p = xstrdup(path);
    for (char *slash = p + 1; *slash; slash++) {
        if (*slash == '/') {
            *slash = '\0';
            if (mkdir(p, mode) != 0 && errno != EEXIST) {
                free(p);
                return false;
            }
            *slash = '/';
        }
    }
    bool ok = mkdir(p, mode) == 0 || errno == EEXIST;
    free(p);
    return ok;
}

bool in_path(const char *program) {
    if (!*program) {
        return false;
    }
    struct stat st;
    if (strchr(program, '/')) {
        return stat(program, &st) == 0 && S_ISREG(st.st_mode) && access(program, X_OK) == 0;
    }
    const char *path = getenv("PATH");
    strvec dirs = split(path ? path : "/usr/local/bin:/usr/bin:/bin", ":");
    bool found = false;
    for (size_t i = 0; i < dirs.n && !found; i++) {
        char *file = xasprintf("%s/%s", dirs.v[i], program);
        found = stat(file, &st) == 0 && S_ISREG(st.st_mode) && access(file, X_OK) == 0;
        free(file);
    }
    return found;
}

strvec list_files(const char *dir, const char *suffix) {
    strvec names = {0};
    DIR *d = opendir(dir);
    if (!d) {
        return names;
    }
    for (struct dirent *e; (e = readdir(d));) {
        // Links and directories are left out, as dnf5 does for its drop-ins.
        if (e->d_type == DT_REG && has_suffix(e->d_name, suffix) && !streq(e->d_name, suffix)) {
            vec_push(&names, xstrdup(e->d_name));
        }
    }
    closedir(d);
    strvec_sort(&names);
    return names;
}
