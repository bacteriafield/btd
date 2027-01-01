#include "../../includes/preview.h"

#include "../../includes/cli.h"
#include "../../includes/libbtd.h"

#include <stdlib.h>

static const struct btd_planner *load_planner(const struct settings *s) {
    const struct btd_planner *(*get)(void) = NULL;
    void *symbol = load_symbol(s, "libbtd.so", BTD_PLANNER_SYMBOL);
    if (!symbol) {
        return NULL;
    }
    memcpy(&get, &symbol, sizeof(get));
    const struct btd_planner *planner = get();
    if (planner->version != BTD_PLANNER_VERSION) {
        debugf(s, "libbtd.so is of another version of btd");
        return NULL;
    }
    return planner;
}

bool preview_plan(const struct settings *s, enum dnf_action action, const strvec *specs,
                  struct dnf_plan *out) {
    if (action != DNF_INSTALL && action != DNF_REMOVE && action != DNF_UPGRADE) {
        return false;
    }
    const struct btd_planner *planner = load_planner(s);
    if (!planner) {
        return false;
    }
    struct sack installed = {0}, *sack = &installed;
    err_t err = NULL;
    if (action == DNF_REMOVE) {
        err = sack_open(sack);
    } else if (!(sack = native_sack(s))) {
        return false; // it said why
    }
    if (err || (err = planner->plan(sack, action, specs, out))) {
        debugf(s, "waiting for libdnf5's plan: %s", err);
        return false;
    }
    debugf(s, "libbtd planned %zu changes", out->n);
    return out->n > 0;
}

static int cmp_item(const void *a, const void *b) {
    const struct dnf_item *x = *(const struct dnf_item *const *)a, *y = *(const struct dnf_item *const *)b;
    int c = strcmp(x->name, y->name);
    c = c ? c : strcmp(x->arch, y->arch);
    c = c ? c : strcmp(x->evr, y->evr);
    return c ? c : strcmp(x->repo, y->repo);
}

static const struct dnf_item **sorted_items(const struct dnf_item *items, size_t n) {
    const struct dnf_item **sorted = xcalloc(n + 1, sizeof(*sorted));
    for (size_t i = 0; i < n; i++) {
        sorted[i] = &items[i];
    }
    if (n) {
        qsort(sorted, n, sizeof(*sorted), cmp_item);
    }
    return sorted;
}

static bool same_items(const struct dnf_plan *a, const struct dnf_item *in_a, size_t na,
                       const struct dnf_plan *b, const struct dnf_item *in_b, size_t nb) {
    if (na != nb || !na) { // replaced packages replace nothing themselves
        return na == nb;
    }
    const struct dnf_item **x = sorted_items(in_a, na), **y = sorted_items(in_b, nb);
    bool same = true;
    for (size_t i = 0; i < na && same; i++) {
        same = cmp_item(&x[i], &y[i]) == 0 && x[i]->change == y[i]->change && x[i]->reason == y[i]->reason &&
               same_items(a, a->replaced + x[i]->replaces, x[i]->nreplaces, b, b->replaced + y[i]->replaces,
                          y[i]->nreplaces);
    }
    free(x);
    free(y);
    return same;
}

bool plan_same(const struct dnf_plan *a, const struct dnf_plan *b) {
    return !a->failed && !b->failed && !a->problems.n && !b->problems.n && !a->ngroups && !b->ngroups &&
           !a->nskipped && !b->nskipped && same_items(a, a->items, a->n, b, b->items, b->n);
}
