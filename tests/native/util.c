// Entry points for the tests: macros and structs made callable from Python.
#include "../../includes/util.h"

struct map *ut_map_new(void);
void ut_map_set(struct map *m, const char *key, int value);
int ut_map_get(struct map *m, const char *key, int missing);
const char *ut_split_join(const char *text, const char *separators, const char *glue);

struct map *ut_map_new(void) {
    return xcalloc(1, sizeof(struct map));
}

void ut_map_set(struct map *m, const char *key, int value) {
    map_put(m, xstrdup(key))->u = (uintptr_t)value;
}

int ut_map_get(struct map *m, const char *key, int missing) {
    const union mapval *v = map_get(m, key);
    return v ? (int)v->u : missing;
}

const char *ut_split_join(const char *text, const char *separators, const char *glue) {
    strvec parts = split(text, separators);
    return join(parts.v, parts.n, glue);
}
