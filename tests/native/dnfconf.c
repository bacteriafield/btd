// Entry points for the tests of dnf5's configuration.
#include "../../includes/dnfconf.h"

struct dnfconf *ut_conf_new(void);
void ut_conf_var(struct dnfconf *c, const char *name, const char *value);
err_t ut_ini_dump(const char *path, char **out);
err_t ut_cache_name(const struct dnfconf *c, const char *id, const char *option, const char *value,
                    char **out);

struct dnfconf *ut_conf_new(void) {
    return xcalloc(1, sizeof(struct dnfconf));
}

void ut_conf_var(struct dnfconf *c, const char *name, const char *value) {
    map_put(&c->vars, xstrdup(name))->s = xstrdup(value);
}

// A file's sections as "[section]key=value;", keys in map order.
err_t ut_ini_dump(const char *path, char **out) {
    sections secs = {0};
    struct strbuf b = {0};
    err_t err = ini_read(path, &secs);
    for (size_t i = 0; !err && i < secs.n; i++) {
        sb_addf(&b, "[%s]", secs.v[i].name);
        map_each(&secs.v[i].opts, slot) {
            sb_addf(&b, "%s=%s;", slot->key, slot->val.s);
        }
    }
    *out = sb_str(&b);
    return err;
}

err_t ut_cache_name(const struct dnfconf *c, const char *id, const char *option, const char *value,
                    char **out) {
    struct repoconf r = {.id = id};
    map_put(&r.opts, option)->s = value;
    return dnfconf_cache_name(c, &r, out);
}
