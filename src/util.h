// Small building blocks shared by every module: checked allocation, growable
// arrays, a string builder and a string-keyed hash map.
//
// btd answers one command and exits, so most data lives until the process
// ends and is not freed piece by piece. What is freed is what a loop would
// otherwise pile up.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define PRINTF(fmt, args) __attribute__((format(printf, fmt, args)))
#define COUNT(array) (sizeof(array) / sizeof((array)[0]))

// Allocation that never returns NULL: running out of memory ends btd.
void *xmalloc(size_t size);
void *xcalloc(size_t n, size_t size);
void *xrealloc(void *p, size_t n, size_t size);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);
char *xasprintf(const char *fmt, ...) PRINTF(1, 2);

// vec(T) is a growable array of T: v holds n items. Zero-initialize it.
#define vec(...)                                                                                             \
    struct {                                                                                                 \
        __VA_ARGS__ *v;                                                                                      \
        size_t n, cap;                                                                                       \
    }

// Appends an item and evaluates to a pointer to it.
#define vec_push(vec, ...)                                                                                   \
    ((vec)->n == (vec)->cap ? (void)((vec)->v = vec_grow((vec)->v, &(vec)->cap, sizeof(*(vec)->v)))          \
                            : (void)0,                                                                       \
     (vec)->v[(vec)->n] = (__VA_ARGS__), &(vec)->v[(vec)->n++])

void *vec_grow(void *v, size_t *cap, size_t size);

typedef vec(char *) strvec;
typedef vec(uint32_t) u32vec;

bool strvec_has(const strvec *list, const char *s);
void strvec_sort(strvec *list);
void strvec_uniq(strvec *sorted);
int cmp_str(const void *a, const void *b); // qsort comparator for char *

// A string being built; s is always NUL-terminated once something was added.
struct strbuf {
    char *s;
    size_t n, cap;
};

void sb_add(struct strbuf *b, const char *data, size_t n);
void sb_adds(struct strbuf *b, const char *s);
void sb_addc(struct strbuf *b, char c);
void sb_addf(struct strbuf *b, const char *fmt, ...) PRINTF(2, 3);
char *sb_str(struct strbuf *b); // the string, "" when nothing was added

// A hash map from strings to pointers or integers. Keys are not copied:
// they must outlive the map.
union mapval {
    void *p;
    const char *s;
    uintptr_t u;
};

struct mapslot {
    const char *key; // NULL when the slot is free
    uint32_t hash;
    union mapval val;
};

struct map {
    struct mapslot *slots;
    size_t n, cap; // cap is 0 or a power of two
};

// The value stored for key, or NULL when it is missing.
union mapval *map_get(const struct map *m, const char *key);
// The value stored for key, zeroed and added when it is missing.
union mapval *map_put(struct map *m, const char *key);
const char *map_str(const struct map *m, const char *key); // "" when missing

#define map_each(m, slot)                                                                                    \
    for (struct mapslot *slot = (m)->slots; slot < (m)->slots + (m)->cap; slot++)                            \
        if (slot->key)

// Strings.
bool has_prefix(const char *s, const char *prefix);
bool has_suffix(const char *s, const char *suffix);
char *trim(char *s); // cuts white space off both ends, in place
strvec split(const char *s, const char *separators);
char *join(char *const *items, size_t n, const char *separator);
static inline bool streq(const char *a, const char *b) {
    return strcmp(a, b) == 0;
}

// Reads a whole file, NUL-terminated; NULL with errno set on failure.
char *read_file(const char *path, size_t *size);
bool make_dirs(const char *path, unsigned mode);
bool in_path(const char *program); // whether an executable can be found
// The names of the regular files in dir ending in suffix, sorted; empty
// when dir cannot be read.
strvec list_files(const char *dir, const char *suffix);

// An error message, or NULL for success. Functions that can fail return
// one, so a caller can print it or use it as a reason to try another way.
typedef const char *err_t;
err_t errf(const char *fmt, ...) PRINTF(1, 2);
