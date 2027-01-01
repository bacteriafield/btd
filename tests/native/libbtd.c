// Entry points for the tests of libbtd.
#include "../../includes/internal.h"
#include "../../includes/preview.h"

#include <stdlib.h>

err_t ut_installed(const char *rpmdb_path, const char *cache_dir, char **out);
err_t ut_plan(int action, const char *specs, char **out);
bool ut_plan_same(const char *a, const char *b);

// Every installed package as "name|evr|arch|requires", one per line.
err_t ut_installed(const char *rpmdb_path, const char *cache_dir, char **out) {
    struct solv *f;
    err_t err = installed_load(rpmdb_path, cache_dir, &f);
    if (err) {
        return err;
    }
    struct strbuf b = {0};
    u32vec deps = {0};
    for (uint32_t i = 0; i < f->npkgs; i++) {
        const struct solvable *s = &f->pkgs[i];
        solv_lookup_deps(f, s, ATTR_REQUIRES, &deps);
        sb_addf(&b, "%s|%s|%s|%zu\n", solv_str(f, s->name), solv_str(f, s->evr), solv_str(f, s->arch),
                deps.n);
    }
    *out = sb_str(&b);
    return NULL;
}

// A plan as "change reason name arch evr repo", one package per line, for
// specs separated by spaces.
err_t ut_plan(int action, const char *specs, char **out) {
    static struct sack sack;
    static bool loaded;
    err_t err = loaded ? NULL : sack_load(&sack);
    loaded = !err;
    strvec names = split(specs, " ");
    struct dnf_plan plan;
    if (err || (err = btd_planner()->plan(&sack, (enum dnf_action)action, &names, &plan))) {
        return err;
    }
    struct strbuf b = {0};
    for (size_t i = 0; i < plan.n; i++) {
        const struct dnf_item *it = &plan.items[i];
        sb_addf(&b, "%d %d %s %s %s %s\n", it->change, it->reason, it->name, it->arch, it->evr, it->repo);
    }
    *out = sb_str(&b);
    return NULL;
}

// Words "change:reason:name:evr", or "<name:evr" for what the one before
// replaces.
static struct dnf_plan parse_plan(const char *text) {
    vec(struct dnf_item) items = {0}, replaced = {0};
    strvec words = split(text, " ");
    for (size_t i = 0; i < words.n; i++) {
        bool old = *words.v[i] == '<';
        strvec f = split(words.v[i] + old, ":");
        struct dnf_item item = {
            .name = f.v[old ? 0 : 2], .evr = f.v[old ? 1 : 3], .arch = "noarch", .repo = "r"};
        if (old) {
            vec_push(&replaced, item);
            items.v[items.n - 1].nreplaces++;
        } else {
            item.change = (enum dnf_change)atoi(f.v[0]);
            item.reason = (enum dnf_reason)atoi(f.v[1]);
            item.replaces = replaced.n;
            vec_push(&items, item);
        }
    }
    return (struct dnf_plan){.items = items.v, .n = items.n, .replaced = replaced.v, .nreplaced = replaced.n};
}

bool ut_plan_same(const char *a, const char *b) {
    struct dnf_plan x = parse_plan(a), y = parse_plan(b);
    return plan_same(&x, &y);
}
