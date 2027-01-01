#include "../../includes/internal.h"

#include "../../includes/deps.h"

#include <stdlib.h>
#include <sys/stat.h>
#include <sys/utsname.h>

#include <solv/bitmap.h>
#include <solv/evr.h>
#include <solv/queue.h>
#include <solv/solver.h>
#include <solv/transaction.h>

// The plan would not be a clean one: libdnf5 has to say why.
#define NOT_CLEAN "not a plain transaction"

// Why a package is installed, from the weakest reason to the strongest.
enum reason { NONE, CLEAN, WEAK, DEPENDENCY, EXTERNAL, GROUP, USER };

// What the configuration says about solving.
struct options {
    bool best, weak_deps, clean_deps, protect_kernel, exclude_from_weak;
    uint32_t installonly_limit;
    strvec installonly, protected;
};

struct planner {
    struct sack *sack;
    enum dnf_action action;
    const strvec *specs;
    struct options opts;
    struct solv **files; // the installed packages, then the repositories

    struct universe u;
    Pool *pool;
    Queue job;
    Solver *solver;
    Transaction *trans;
    Map protected;
    Id kernel; // the running one, 0 when it is not a package

    struct map reasons, groups; // from dnf5's state files
};

// ---- Configuration ----

static err_t read_options(const struct dnfconf *c, struct options *o) {
    const struct {
        const char *name;
        bool def;
        bool *value;
    } known[] = {
        {"best", true, &o->best},
        {"install_weak_deps", true, &o->weak_deps},
        {"clean_requirements_on_remove", true, &o->clean_deps},
        {"protect_running_kernel", true, &o->protect_kernel},
        {"exclude_from_weak_autodetect", true, &o->exclude_from_weak},
    };
    for (size_t i = 0; i < COUNT(known); i++) {
        err_t err = parse_bool(map_str(&c->main, known[i].name), known[i].def, known[i].value);
        if (err) {
            return err;
        }
    }
    // These change which solution is right: only the usual values are
    // modelled.
    static const struct {
        const char *name;
        bool value;
    } fixed[] = {{"obsoletes", true},        {"allow_vendor_change", true}, {"allow_downgrade", true},
                 {"skip_broken", false},     {"skip_unavailable", false},   {"strict", true},
                 {"module_obsoletes", false}};
    for (size_t i = 0; i < COUNT(fixed); i++) {
        bool value;
        err_t err = parse_bool(map_str(&c->main, fixed[i].name), fixed[i].value, &value);
        if (err || value != fixed[i].value) {
            return ERR_UNSUPPORTED;
        }
    }
    const char *multilib = map_str(&c->main, "multilib_policy"),
               *limit = map_str(&c->main, "installonly_limit");
    if ((*multilib && !streq(multilib, "best")) || *map_str(&c->main, "exclude_from_weak")) {
        return ERR_UNSUPPORTED;
    }
    o->installonly_limit = 3;
    if (*limit) {
        char *end;
        unsigned long n = strtoul(limit, &end, 10);
        if (*end || n > 1000) {
            return ERR_UNSUPPORTED;
        }
        o->installonly_limit = (uint32_t)n;
    }
    static char *const installonly[] = {"kernel",
                                        "kernel-PAE",
                                        "installonlypkg(kernel)",
                                        "installonlypkg(kernel-module)",
                                        "installonlypkg(vm)",
                                        "multiversion(kernel)"};
    static char *const protected[] = {"dnf5", "glob:/etc/dnf/protected.d/*.conf"};
    o->installonly =
        dnfconf_list(c, "installonlypkgs", &(strvec){(char **)installonly, COUNT(installonly), 0});
    o->protected = dnfconf_list(c, "protected_packages", &(strvec){(char **)protected, COUNT(protected), 0});
    for (size_t i = 0; i < o->protected.n; i++) {
        if (strpbrk(o->protected.v[i], "*?[:")) {
            return ERR_UNSUPPORTED;
        }
    }
    return NULL;
}

// ---- The packages ----

static const char *id_str(const struct planner *p, Id id) {
    return pool_id2str(p->pool, id);
}

static bool is_installed(const struct planner *p, Id id) {
    return pool_id2solvable(p->pool, id)->repo == p->pool->installed;
}

// Runs the loop's body with every package in the pool, or every installed
// one, the first ones in it.
#define each_package(p, id) for (Id id = 2; id < (p)->pool->nsolvables; id++)
#define each_installed(p, id) for (Id id = 2; id < (p)->pool->nsolvables && is_installed(p, id); id++)

static enum reason recorded_reason(const struct planner *p, Id id) {
    static const struct {
        const char *name;
        enum reason reason;
    } names[] = {{"Dependency", DEPENDENCY}, {"User", USER},   {"Clean", CLEAN},
                 {"Weak Dependency", WEAK},  {"Group", GROUP}, {"External User", EXTERNAL}};
    const Solvable *s = pool_id2solvable(p->pool, id);
    char *na = xasprintf("%s.%s", id_str(p, s->name), id_str(p, s->arch));
    const char *text = map_str(&p->reasons, na);
    enum reason reason = NONE;
    for (size_t i = 0; i < COUNT(names); i++) {
        reason = streq(names[i].name, text) ? names[i].reason : reason;
    }
    na[strcspn(na, ".")] = '\0'; // as libdnf5 cuts it, also in python3.14
    if (reason < GROUP && map_get(&p->groups, na)) {
        reason = GROUP;
    }
    free(na);
    return reason == NONE ? EXTERNAL : reason;
}

// The reason recorded for the installed package with the same name and arch.
static enum reason reason_before(const struct planner *p, Id id) {
    const Solvable *s = pool_id2solvable(p->pool, id);
    each_installed(p, other) {
        const Solvable *o = pool_id2solvable(p->pool, other);
        if (o->name == s->name && o->arch == s->arch) {
            return recorded_reason(p, other);
        }
    }
    return NONE;
}

static err_t load_files(struct planner *p, bool available) {
    size_t n = available ? p->sack->repos.n : 0;
    p->files = xcalloc(n + 1, sizeof(*p->files));
    err_t err = installed_load(RPMDB_PATH, installed_cache_dir(), &p->files[0]);
    if (err) {
        return err;
    }
    // In the order libdnf5 loads them, by id.
    const struct repo **sorted = xcalloc(n + 1, sizeof(*sorted));
    for (size_t i = 0; i < n; i++) {
        size_t at = i;
        for (; at && strcmp(sorted[at - 1]->conf->id, p->sack->repos.v[i].conf->id) > 0; at--) {
            sorted[at] = sorted[at - 1];
        }
        sorted[at] = &p->sack->repos.v[i];
    }
    for (size_t i = 0; i < n; i++) {
        p->files[i + 1] = sorted[i]->file;
    }

    struct utsname uts;
    strvec paths = {0};
    if (p->opts.protect_kernel && uname(&uts) == 0) {
        vec_push(&paths, xasprintf("/boot/vmlinuz-%s", uts.release));
        vec_push(&paths, xasprintf("/lib/modules/%s", uts.release));
    }
    struct scope scope = {.files = p->files,
                          .nfiles = n + 1,
                          .names = p->specs,
                          .provides = &p->opts.installonly,
                          .paths = &paths};
    universe_build(&scope, map_str(&p->sack->conf.vars, "arch"), &p->u);
    p->pool = p->u.pool;
    for (size_t i = 0; i < n; i++) {
        const char *cost = map_str(&sorted[i]->conf->opts, "cost");
        p->u.repos[i + 1]->priority = -sorted[i]->conf->priority;
        p->u.repos[i + 1]->subpriority = -(*cost ? atoi(cost) : 1000);
        p->u.repos[i + 1]->appdata = (void *)sorted[i];
    }
    free(sorted);
    return NULL;
}

// ---- What to ask the solver ----

static void mark_protected(struct planner *p) {
    map_init(&p->protected, p->pool->nsolvables);
    each_package(p, id) {
        if (strvec_has(&p->opts.protected, id_str(p, pool_id2solvable(p->pool, id)->name))) {
            MAPSET(&p->protected, id);
        }
    }
    each_installed(p, id) {
        if (!p->kernel && MAPTST(&p->u.owners, id)) {
            p->kernel = id;
        }
    }
}

// Adds the packages that obsolete one of those in a map to it.
static void add_obsoleters(const struct planner *p, Map *set, const Map *obsoleted) {
    Pool *pool = p->pool;
    Map found;
    map_init(&found, pool->nsolvables);
    each_package(p, id) {
        const Solvable *s = pool_id2solvable(pool, id);
        for (const Id *dep = s->obsoletes ? s->repo->idarraydata + s->obsoletes : NULL; dep && *dep; dep++) {
            Id other, pp;
            FOR_PROVIDES(other, pp, *dep) {
                if (MAPTST(obsoleted, other) && pool_match_nevr(pool, pool_id2solvable(pool, other), *dep)) {
                    MAPSET(&found, id);
                }
            }
        }
    }
    map_or(set, &found);
    map_free(&found);
}

static Id one_of(const struct planner *p, const Map *set) {
    Queue q;
    queue_init(&q);
    each_package(p, id) {
        if (MAPTST(set, id)) {
            queue_push(&q, id);
        }
    }
    Id what = pool_queuetowhatprovides(p->pool, &q);
    queue_free(&q);
    return what;
}

// Installing one of the packages with a name, or what obsoletes its latest
// version in the preferred repository.
static err_t want_install(struct planner *p, const char *spec) {
    Pool *pool = p->pool;
    Id name = pool_str2id(pool, spec, 0);
    Map set, latest;
    map_init(&set, pool->nsolvables);
    map_init(&latest, pool->nsolvables);
    const Solvable *top = NULL;
    each_package(p, id) {
        const Solvable *s = pool_id2solvable(pool, id);
        if (!name || s->name != name) {
            continue;
        }
        if (is_installed(p, id)) { // libdnf5 says so, and may upgrade it
            return "already installed";
        }
        MAPSET(&set, id);
        int c = !top ? 1 : s->repo->priority - top->repo->priority;
        c = c ? c : pool_evrcmp(pool, s->evr, top->evr, EVRCMP_COMPARE);
        if (c > 0) {
            map_empty(&latest);
            top = s;
        }
        if (c >= 0) {
            MAPSET(&latest, id);
        }
    }
    if (!top) {
        return "not the name of a package";
    }
    add_obsoleters(p, &set, &latest);
    queue_push2(&p->job,
                SOLVER_INSTALL | SOLVER_SOLVABLE_ONE_OF | SOLVER_SETARCH | SOLVER_SETEVR |
                    (p->opts.best ? SOLVER_FORCEBEST : 0),
                one_of(p, &set));
    map_free(&set);
    map_free(&latest);
    return NULL;
}

static err_t want_remove(struct planner *p, const char *spec) {
    Id name = pool_str2id(p->pool, spec, 0);
    bool found = false;
    each_installed(p, id) {
        if (name && pool_id2solvable(p->pool, id)->name == name) {
            queue_push2(&p->job, SOLVER_ERASE | SOLVER_SOLVABLE | (p->opts.clean_deps ? SOLVER_CLEANDEPS : 0),
                        id);
            found = true;
        }
    }
    return found ? NULL : "not the name of an installed package";
}

static void want_upgrade(struct planner *p) {
    Map all;
    map_init(&all, p->pool->nsolvables);
    map_setall(&all);
    queue_push2(&p->job,
                SOLVER_UPDATE | SOLVER_SOLVABLE_ONE_OF | SOLVER_SETARCH | SOLVER_SETEVR | SOLVER_TARGETED |
                    (p->opts.best ? SOLVER_FORCEBEST : 0),
                one_of(p, &all));
    map_free(&all);
}

// The relation behind a dependency, NULL when it is only a name. (libsolv's
// macros for this mix signed and unsigned ids.)
static const Reldep *relation(const struct planner *p, Id dep) {
    return (uint32_t)dep & 0x80000000u ? &p->pool->rels[(uint32_t)dep ^ 0x80000000u] : NULL;
}

static bool is_rich(const struct planner *p, Id dep) {
    const Reldep *rel = relation(p, dep);
    return rel && rel->flags > 7;
}

static bool has_installed_provider(const struct planner *p, Id dep) {
    Pool *pool = p->pool;
    Id id, pp;
    FOR_PROVIDES(id, pp, dep) {
        if (is_installed(p, id)) {
            return true;
        }
    }
    return false;
}

// What the installed packages recommend, or supplements them, and is not
// installed was left out on purpose at some point: it does not come along
// with something else now.
static void exclude_from_weak(struct planner *p) {
    Pool *pool = p->pool;
    Map excluded, names;
    map_init(&excluded, pool->nsolvables);
    map_init(&names, pool->ss.nstrings);
    each_installed(p, id) {
        const Solvable *s = pool_id2solvable(pool, id);
        MAPSET(&names, s->name);
        for (const Id *dep = s->recommends ? s->repo->idarraydata + s->recommends : NULL; dep && *dep;
             dep++) {
            if (is_rich(p, *dep)) {
                continue;
            }
            const Reldep *rel = relation(p, *dep);
            Id any = rel ? rel->name : *dep; // whatever the version
            if (!has_installed_provider(p, any)) {
                Id other, pp;
                FOR_PROVIDES(other, pp, any) {
                    MAPSET(&excluded, other);
                }
            }
        }
    }
    each_package(p, id) {
        const Solvable *s = pool_id2solvable(pool, id);
        if (is_installed(p, id) || MAPTST(&names, s->name)) {
            continue;
        }
        for (const Id *dep = s->supplements ? s->repo->idarraydata + s->supplements : NULL; dep && *dep;
             dep++) {
            if (!is_rich(p, *dep) && has_installed_provider(p, *dep)) {
                MAPSET(&excluded, id);
            }
        }
    }
    each_package(p, id) {
        if (MAPTST(&excluded, id)) {
            queue_push2(&p->job, SOLVER_EXCLUDEFROMWEAK | SOLVER_SOLVABLE, id);
        }
    }
    map_free(&excluded);
    map_free(&names);
}

// Lets the solver remove any installed package but those that have to stay.
static void allow_uninstall(struct planner *p) {
    each_installed(p, id) {
        if (!MAPTST(&p->protected, id) && id != p->kernel) {
            queue_push2(&p->job, SOLVER_ALLOWUNINSTALL | SOLVER_SOLVABLE, id);
        }
    }
}

static err_t make_jobs(struct planner *p) {
    queue_init(&p->job);
    queue_prealloc(&p->job, p->pool->nsolvables);
    err_t err = NULL;
    for (size_t i = 0; i < p->specs->n && !err; i++) {
        err = p->action == DNF_INSTALL ? want_install(p, p->specs->v[i]) : want_remove(p, p->specs->v[i]);
    }
    if (err) {
        return err;
    }
    if (p->action == DNF_UPGRADE) {
        want_upgrade(p);
    }
    for (size_t i = 0; i < p->opts.installonly.n; i++) {
        queue_push2(&p->job, SOLVER_MULTIVERSION | SOLVER_SOLVABLE_PROVIDES,
                    pool_str2id(p->pool, p->opts.installonly.v[i], 1));
    }
    if (p->opts.exclude_from_weak) {
        exclude_from_weak(p);
    }
    // Protected packages are kept whatever they were installed for, and
    // those installed on purpose are not cleaned up.
    each_package(p, id) {
        if (MAPTST(&p->protected, id)) {
            queue_push2(&p->job, SOLVER_USERINSTALLED | SOLVER_SOLVABLE, id);
        }
    }
    if (p->action == DNF_REMOVE) { // takes along what needs the package
        allow_uninstall(p);
    }
    if (p->action == DNF_REMOVE && p->opts.clean_deps) {
        each_installed(p, id) {
            if (recorded_reason(p, id) > DEPENDENCY) {
                queue_push2(&p->job, SOLVER_USERINSTALLED | SOLVER_SOLVABLE, id);
            }
        }
    }
    return NULL;
}

// ---- Solving ----

static bool solve(const struct planner *p, Solver *solver, Queue *job) {
    static const int flags[] = {
        SOLVER_FLAG_KEEP_ORPHANS,           SOLVER_FLAG_BEST_OBEY_POLICY, SOLVER_FLAG_YUM_OBSOLETES,
        SOLVER_FLAG_URPM_REORDER,           SOLVER_FLAG_ALLOW_DOWNGRADE,  SOLVER_FLAG_ALLOW_VENDORCHANGE,
        SOLVER_FLAG_DUP_ALLOW_VENDORCHANGE, SOLVER_FLAG_FOCUS_NEW,
    };
    for (size_t i = 0; i < COUNT(flags); i++) {
        solver_set_flag(solver, flags[i], 1);
    }
    solver_set_flag(solver, SOLVER_FLAG_IGNORE_RECOMMENDED, !p->opts.weak_deps);
    return solver_solve(solver, job) == 0;
}

// Whether s needs the running kernel: a module built for it, say.
static bool needs_kernel(const struct planner *p, const Solvable *s) {
    Pool *pool = p->pool;
    for (const Id *dep = s->requires ? s->repo->idarraydata + s->requires : NULL; dep && *dep; dep++) {
        Id id, pp;
        FOR_PROVIDES(id, pp, *dep) {
            if (id == p->kernel) {
                return true;
            }
        }
    }
    return false;
}

// How much a version of an install-only package deserves to stay: new ones,
// then those of the running kernel, then by version.
static int keep_rank(const struct planner *p, Id id) {
    const Solvable *s = pool_id2solvable(p->pool, id);
    if (!is_installed(p, id)) {
        return 3;
    }
    if (p->kernel && (id == p->kernel || needs_kernel(p, s))) {
        return 2;
    }
    return p->kernel && s->evr == pool_id2solvable(p->pool, p->kernel)->evr;
}

// The version to keep first, first.
static int cmp_keep(const void *a, const void *b, void *arg) {
    const struct planner *p = arg;
    Id x = *(const Id *)a, y = *(const Id *)b;
    const Solvable *sx = pool_id2solvable(p->pool, x), *sy = pool_id2solvable(p->pool, y);
    if (sx->name != sy->name) {
        return sx->name < sy->name ? -1 : 1;
    }
    int c = keep_rank(p, y) - keep_rank(p, x);
    c = c ? c : pool_evrcmp(p->pool, sy->evr, sx->evr, EVRCMP_COMPARE);
    return c ? c : x - y;
}

// Install-only packages (kernels) pile up to a limit. When installing one
// goes over it, asks for the oldest to go; returns whether it did.
static bool limit_installonly(struct planner *p) {
    Pool *pool = p->pool;
    Map seen;
    map_init(&seen, pool->nsolvables);
    vec(Id) present = {0};
    bool changed = false;
    for (size_t i = 0; i < p->opts.installonly.n && p->opts.installonly_limit; i++) {
        Id id, pp;
        FOR_PROVIDES(id, pp, pool_str2id(pool, p->opts.installonly.v[i], 1)) {
            if (!MAPTST(&seen, id) && solver_get_decisionlevel(p->solver, id) > 0) {
                vec_push(&present, id);
            }
            MAPSET(&seen, id);
        }
    }
    if (present.n) {
        qsort_r(present.v, present.n, sizeof(*present.v), cmp_keep, p);
    }
    for (size_t first = 0, end; first < present.n; first = end) {
        Id name = pool_id2solvable(pool, present.v[first])->name;
        for (end = first; end < present.n && pool_id2solvable(pool, present.v[end])->name == name;) {
            end++;
        }
        // New ones are sorted first.
        if (end - first <= p->opts.installonly_limit || is_installed(p, present.v[first])) {
            continue;
        }
        changed = true;
        for (size_t i = first; i < end; i++) {
            bool keep = i - first < p->opts.installonly_limit;
            queue_push2(&p->job, (keep ? SOLVER_INSTALL : SOLVER_ERASE) | SOLVER_SOLVABLE, present.v[i]);
        }
        each_package(p, id) { // no other version instead
            if (MAPTST(&seen, id) && pool_id2solvable(pool, id)->name == name && !is_installed(p, id) &&
                solver_get_decisionlevel(p->solver, id) <= 0) {
                queue_push2(&p->job, SOLVER_ERASE | SOLVER_SOLVABLE, id);
            }
        }
    }
    map_free(&seen);
    free(present.v);
    return changed;
}

// Whether the solution has the latest version there is of everything it was
// asked to install or update. Then asking for the best cannot fail.
static bool is_latest(const struct planner *p) {
    Pool *pool = p->pool;
    Id *latest = xcalloc((size_t)pool->ss.nstrings, sizeof(Id)); // by name: the version installed after
    bool ok = true;
    each_package(p, id) {
        const Solvable *s = pool_id2solvable(pool, id);
        if (solver_get_decisionlevel(p->solver, id) > 0) {
            Id *evr = &latest[s->name];
            *evr = !*evr || pool_evrcmp(pool, s->evr, *evr, EVRCMP_COMPARE) > 0 ? s->evr : *evr;
        }
    }
    each_package(p, id) {
        Solvable *s = pool_id2solvable(pool, id);
        bool asked = p->action == DNF_UPGRADE || strvec_has(p->specs, id_str(p, s->name));
        // One that is gone, or never came, was obsoleted by another.
        if (asked && pool_installable(pool, s) && (latest[s->name] || p->action == DNF_INSTALL)) {
            ok &= latest[s->name] && pool_evrcmp(pool, s->evr, latest[s->name], EVRCMP_COMPARE) <= 0;
        }
        if (is_installed(p, id) && !latest[s->name]) {
            ok = false;
        }
    }
    free(latest);
    return ok;
}

static err_t find_solution(struct planner *p) {
    p->solver = solver_create(p->pool);
    if (!solve(p, p->solver, &p->job)) {
        return NOT_CLEAN;
    }
    if (!p->opts.best && p->action != DNF_REMOVE && !is_latest(p)) {
        // Without best, problems with the latest versions are only reported:
        // libdnf5 finds them by asking for the best.
        Queue strict;
        queue_init_clone(&strict, &p->job);
        for (int i = 0; i < strict.count; i += 2) {
            strict.elements[i] |= SOLVER_FORCEBEST;
        }
        Solver *solver = solver_create(p->pool);
        bool clean = solve(p, solver, &strict);
        solver_free(solver);
        queue_free(&strict);
        if (!clean) {
            return NOT_CLEAN;
        }
    }
    if (limit_installonly(p)) {
        allow_uninstall(p); // what depends on the old kernels
        if (!solve(p, p->solver, &p->job)) {
            return NOT_CLEAN;
        }
    }
    p->trans = solver_create_transaction(p->solver);
    return NULL;
}

// ---- The plan ----

static enum reason solved_reason(const struct planner *p, Id id) {
    Id info;
    int why = solver_describe_decision(p->solver, id, &info);
    if (why == SOLVER_REASON_UNIT_RULE || why == SOLVER_REASON_RESOLVE_JOB) {
        SolverRuleinfo rule = solver_ruleclass(p->solver, info);
        if (rule == SOLVER_RULE_JOB || rule == SOLVER_RULE_BEST) {
            return USER;
        }
    }
    if (why == SOLVER_REASON_CLEANDEPS_ERASE) {
        return CLEAN;
    }
    if (why == SOLVER_REASON_WEAKDEP) {
        return WEAK;
    }
    Queue cleaned;
    queue_init(&cleaned);
    solver_get_cleandeps(p->solver, &cleaned);
    bool clean = false;
    for (int i = 0; i < cleaned.count; i++) {
        clean |= cleaned.elements[i] == id;
    }
    queue_free(&cleaned);
    return clean ? CLEAN : DEPENDENCY;
}

static uint64_t package_size(const struct planner *p, Id id, enum solv_attr attr) {
    struct origin o = p->u.origins[id];
    return solv_lookup_num(p->files[o.file], &p->files[o.file]->pkgs[o.pkg], attr);
}

// Whether the package was downloaded before, and is still in the cache. This
// is only for showing how much is left to fetch: libdnf5 checks its
// contents.
static bool is_downloaded(const struct planner *p, Id id, uint64_t size) {
    const Solvable *s = pool_id2solvable(p->pool, id);
    const struct repo *repo = s->repo->appdata;
    const char *evr = id_str(p, s->evr), *colon = strchr(evr, ':');
    char *name;
    if (dnfconf_cache_name(&p->sack->conf, repo->conf, &name)) {
        return false;
    }
    char *path = xasprintf("/var/cache/libdnf5/%s/packages/%s-%s.%s.rpm", name, id_str(p, s->name),
                           colon ? colon + 1 : evr, id_str(p, s->arch));
    struct stat st;
    bool found = stat(path, &st) == 0 && (uint64_t)st.st_size == size;
    free(path);
    free(name);
    return found;
}

static struct dnf_item make_item(struct planner *p, Id id, enum dnf_change change, enum reason reason) {
    static const enum dnf_reason shown[] = {
        [NONE] = DNF_REASON_NONE,    [CLEAN] = DNF_REASON_CLEAN,           [WEAK] = DNF_REASON_WEAK,
        [USER] = DNF_REASON_USER,    [DEPENDENCY] = DNF_REASON_DEPENDENCY, [GROUP] = DNF_REASON_GROUP,
        [EXTERNAL] = DNF_REASON_USER};
    const Solvable *s = pool_id2solvable(p->pool, id);
    const char *evr = id_str(p, s->evr);
    struct dnf_item item = {.change = change,
                            .reason = shown[reason],
                            .name = xstrdup(id_str(p, s->name)),
                            .arch = xstrdup(id_str(p, s->arch)),
                            .evr = strchr(evr, ':') ? xstrdup(evr) : xasprintf("0:%s", evr),
                            .size = package_size(p, id, ATTR_INSTALLSIZE)};
    if (is_installed(p, id)) {
        struct rpmpkg rpm = {.name = item.name, .evr = evr, .arch = item.arch};
        item.repo = pkg_repo(p->sack, (struct pkg){.rpm = &rpm});
    } else {
        item.repo = ((const struct repo *)s->repo->appdata)->conf->id;
    }
    return item;
}

static err_t make_plan(struct planner *p, struct dnf_plan *out) {
    const int mode = SOLVER_TRANSACTION_SHOW_OBSOLETES | SOLVER_TRANSACTION_CHANGE_IS_REINSTALL |
                     SOLVER_TRANSACTION_SHOW_ACTIVE | SOLVER_TRANSACTION_SHOW_ALL;
    vec(struct dnf_item) items = {0}, replaced = {0};
    Map gone; // replaced packages already counted
    map_init(&gone, p->pool->nsolvables);
    memset(out, 0, sizeof(*out));
    for (int i = 0; i < p->trans->steps.count; i++) {
        Id id = p->trans->steps.elements[i];
        enum dnf_change change;
        switch (transaction_type(p->trans, id, mode)) {
        case SOLVER_TRANSACTION_INSTALL:
        case SOLVER_TRANSACTION_OBSOLETES:
            change = DNF_CHANGE_INSTALL;
            break;
        case SOLVER_TRANSACTION_UPGRADE:
            change = DNF_CHANGE_UPGRADE;
            break;
        case SOLVER_TRANSACTION_DOWNGRADE:
            change = DNF_CHANGE_DOWNGRADE;
            break;
        case SOLVER_TRANSACTION_REINSTALL:
            change = DNF_CHANGE_REINSTALL;
            break;
        case SOLVER_TRANSACTION_ERASE:
            change = DNF_CHANGE_REMOVE;
            break;
        default: // listed with what replaces it
            continue;
        }
        if (change == DNF_CHANGE_REMOVE) {
            if (MAPTST(&p->protected, id) || id == p->kernel) {
                return NOT_CLEAN;
            }
            vec_push(&items, make_item(p, id, change, solved_reason(p, id)));
            out->removed += items.v[items.n - 1].size;
            continue;
        }
        enum reason before = reason_before(p, id), reason = before;
        if (change == DNF_CHANGE_INSTALL && before != EXTERNAL) {
            enum reason now = solved_reason(p, id);
            reason = now > before ? now : before;
        }
        Queue old;
        queue_init(&old);
        transaction_all_obs_pkgs(p->trans, id, &old);
        size_t first = replaced.n;
        for (int o = 0; o < old.count; o++) {
            if (old.elements[o] == p->kernel) {
                return NOT_CLEAN;
            }
            enum reason was = recorded_reason(p, old.elements[o]);
            reason = was > reason ? was : reason;
            vec_push(&replaced, make_item(p, old.elements[o], DNF_CHANGE_REPLACED, NONE));
            if (!MAPTST(&gone, old.elements[o])) {
                MAPSET(&gone, old.elements[o]);
                out->removed += replaced.v[replaced.n - 1].size;
            }
        }
        queue_free(&old);
        struct dnf_item *item = vec_push(&items, make_item(p, id, change, reason));
        item->replaces = first;
        item->nreplaces = replaced.n - first;
        uint64_t size = package_size(p, id, ATTR_DOWNLOADSIZE);
        out->added += item->size;
        out->inbound += size;
        out->download += is_downloaded(p, id, size) ? 0 : size;
    }
    map_free(&gone);
    out->items = items.v;
    out->n = items.n;
    out->replaced = replaced.v;
    out->nreplaced = replaced.n;
    return NULL;
}

static err_t plan(struct sack *sack, enum dnf_action action, const strvec *specs, struct dnf_plan *out) {
    struct planner p = {.sack = sack, .action = action, .specs = specs};
    if (action == DNF_UPGRADE ? specs->n != 0
                              : (action != DNF_INSTALL && action != DNF_REMOVE) || !specs->n) {
        return "not an action libbtd plans";
    }
    for (size_t i = 0; i < specs->n; i++) {
        if (strpbrk(specs->v[i], "*?[]()/@<>= \t")) {
            return "not the name of a package";
        }
    }
    err_t err = dnfconf_check(&sack->conf);
    if (err || (err = read_options(&sack->conf, &p.opts)) ||
        (err = state_read("packages.toml", "reason", &p.reasons)) || (err = group_packages(&p.groups)) ||
        (err = load_files(&p, action != DNF_REMOVE))) {
        return err;
    }
    mark_protected(&p);
    if (!(err = make_jobs(&p)) && !(err = find_solution(&p))) {
        err = make_plan(&p, out);
    }
    if (p.trans) {
        transaction_free(p.trans);
    }
    if (p.solver) {
        solver_free(p.solver);
    }
    queue_free(&p.job);
    map_free(&p.protected);
    map_free(&p.u.owners);
    free(p.u.origins);
    free(p.u.repos);
    pool_free(p.pool);
    return err;
}

const struct btd_planner *btd_planner(void) {
    static const struct btd_planner planner = {.version = BTD_PLANNER_VERSION, .plan = plan};
    return &planner;
}
