#include "../../includes/internal.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <unistd.h>

#define KINDS (ATTR_OBSOLETES - ATTR_PROVIDES + 1)
#define KIND(attr) ((attr) - ATTR_PROVIDES)

// Lists of packages by name: those of string id i are
// pkgs[start[i]..start[i + 1]].
struct index {
    uint32_t *start, *pkgs;
};

// What is known about a name of a file.
enum {
    NAME_WANTED = 1,  // a dependency in the pool is about it
    NAME_VISITED = 2, // the packages providing it are in the pool
};

// The dependencies of some packages of a file, by kind, and where each
// package's start.
struct deps {
    u32vec ids[KINDS];
    uint32_t *at[KINDS];
};

// A file, and what is worked out about it before looking for what the
// transaction can reach. Until then, only its own thread writes to it.
struct side {
    struct solv *f;
    struct deps deps;
    struct index provides, obsoletes;
    u32vec supplementers; // the packages that supplement others
    strvec paths;         // those its dependencies name

    uint32_t *hashes; // of every string
    // The names in either index, by hash.
    struct slot {
        uint32_t hash;
        solv_id id; // 0 when free
    } *table;
    uint32_t mask;

    uint8_t *names; // per string: the NAME_ flags of those in the indexes
    uint8_t *seen;  // per string and relation: how want_dep went through it
    bool *in;       // per package: goes into the pool
    Id *ids;        // per string and relation: its id in the pool
};

// A run of packages and one of strings of a file, read on any thread.
struct slice {
    struct side *side;
    uint32_t from, to;
    uint32_t str_from, str_to;
    const strvec *paths; // those to find the owners of
    struct deps deps;
    vec(struct owner { uint32_t path, pkg; }) owners;
};
#define SLICE 4096
typedef vec(struct slice) slices;

struct build {
    struct side *sides;
    size_t n;
    vec(struct origin) queue; // the packages in the pool, and not looked at yet from `next` on
    size_t next;
    strvec paths;
    struct map path_index; // path -> its index in paths, plus one
    u32vec *owners;        // per path: pairs of a side and a package
};

// Eight bytes at a time: the names of a repository are megabytes.
static uint32_t hash_str(const char *s) {
    uint64_t h = 0x9e3779b97f4a7c15u, word;
    size_t n = strlen(s);
    for (; n >= 8; s += 8, n -= 8) {
        memcpy(&word, s, 8);
        h = (h ^ word) * 0xff51afd7ed558ccdu;
        h ^= h >> 32;
    }
    word = n;
    memcpy((char *)&word + 1, s, n); // at most 7
    h = (h ^ word) * 0xff51afd7ed558ccdu;
    return (uint32_t)(h ^ h >> 32);
}

// ---- Threads ----

struct crew {
    void (*fn)(void *item);
    char *items;
    size_t n, size;
    atomic_size_t next;
};

static void *work(void *arg) {
    struct crew *crew = arg;
    for (size_t i; (i = atomic_fetch_add(&crew->next, 1)) < crew->n;) {
        crew->fn(crew->items + i * crew->size);
    }
    return NULL;
}

// Calls fn with each of n items, on as many threads as there are processors.
// This thread works too, so it gets done even when no other can be started.
static void each_item(void *items, size_t n, size_t size, void (*fn)(void *item)) {
    struct crew crew = {.fn = fn, .items = items, .n = n, .size = size};
    pthread_t threads[16];
    size_t started = 0;
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    while (started < COUNT(threads) && (long)started + 1 < cpus && started + 1 < n &&
           pthread_create(&threads[started], NULL, work, &crew) == 0) {
        started++;
    }
    work(&crew);
    for (size_t i = 0; i < started; i++) {
        pthread_join(threads[i], NULL);
    }
}

// ---- Reading the files ----

static void prepare_side(void *item) {
    struct side *side = item;
    const struct solv *f = side->f;
    solv_share(side->f);
    // Paths in dependencies are strings like any other.
    for (uint32_t id = 1; id < f->numid; id++) {
        const char *s = solv_str(f, id);
        if (*s == '/' && s[1]) {
            vec_push(&side->paths, (char *)s);
        }
    }
}

static void add_dep(void *arg, enum solv_attr attr, solv_id id) {
    struct slice *slice = arg;
    if (id < slice->side->f->numid + slice->side->f->numrel) {
        vec_push(&slice->deps.ids[KIND(attr)], id);
    }
}

static void add_owner(void *arg, size_t path, uint32_t pkg) {
    struct slice *slice = arg;
    vec_push(&slice->owners, (struct owner){(uint32_t)path, pkg});
}

static void read_slice(void *item) {
    struct slice *slice = item;
    const struct solv *f = slice->side->f;
    for (int k = 0; k < KINDS; k++) {
        slice->deps.at[k] = xmalloc((slice->to - slice->from + (size_t)1) * sizeof(uint32_t));
    }
    for (uint32_t i = slice->from; i < slice->to; i++) {
        struct solvable *s = &f->pkgs[i];
        solv_id *fields[] = {&s->name, &s->arch, &s->evr, &s->vendor};
        for (size_t j = 0; j < COUNT(fields); j++) {
            *fields[j] = *fields[j] < f->numid ? *fields[j] : 0;
        }
        for (int k = 0; k < KINDS; k++) {
            slice->deps.at[k][i - slice->from] = (uint32_t)slice->deps.ids[k].n;
        }
        solv_each_dep(f, s, add_dep, slice);
    }
    for (uint32_t id = slice->str_from; id < slice->str_to; id++) {
        slice->side->hashes[id] = hash_str(solv_str(f, id));
    }
    solv_find_paths(f, slice->paths, slice->from, slice->to, add_owner, slice);
}

// Puts the dependencies of a file's slices together. They are in order.
static void join_slices(struct side *side, const slices *all) {
    for (int k = 0; k < KINDS; k++) {
        size_t n = 0, done = 0;
        for (size_t i = 0; i < all->n; i++) {
            n += all->v[i].side == side ? all->v[i].deps.ids[k].n : 0;
        }
        uint32_t *ids = xmalloc((n + 1) * sizeof(*ids));
        uint32_t *at = xmalloc((side->f->npkgs + (size_t)1) * sizeof(*at));
        for (size_t i = 0; i < all->n; i++) {
            const struct slice *slice = &all->v[i];
            if (slice->side != side) {
                continue;
            }
            for (uint32_t pkg = slice->from; pkg < slice->to; pkg++) {
                at[pkg] = (uint32_t)done + slice->deps.at[k][pkg - slice->from];
            }
            if (slice->deps.ids[k].n) {
                memcpy(ids + done, slice->deps.ids[k].v, slice->deps.ids[k].n * sizeof(*ids));
            }
            done += slice->deps.ids[k].n;
        }
        at[side->f->npkgs] = (uint32_t)done;
        side->deps.ids[k].v = ids;
        side->deps.ids[k].n = n;
        side->deps.at[k] = at;
    }
}

// The name a dependency that is not a rich one is about; 0 for those.
static solv_id plain_name(const struct solv *f, solv_id id) {
    for (const struct solv_rel *rel; (rel = solv_rel(f, id)); id = rel->name) {
        if (rel->flags > 7) {
            return 0;
        }
    }
    return id;
}

// Indexes the packages by the names of one kind of dependency, and by their
// own name when own is set.
static struct index make_index(const struct side *side, enum solv_attr attr, bool own) {
    const struct solv *f = side->f;
    const uint32_t *at = side->deps.at[KIND(attr)], *deps = side->deps.ids[KIND(attr)].v;
    struct index index = {.start = xcalloc((size_t)f->numid + 2, sizeof(uint32_t))};
    uint32_t *names = xmalloc((at[f->npkgs] + (size_t)1) * sizeof(*names));
    for (uint32_t i = 0; i < at[f->npkgs]; i++) {
        names[i] = plain_name(f, deps[i]);
        index.start[names[i] + 2]++;
    }
    for (uint32_t i = 0; own && i < f->npkgs; i++) {
        index.start[f->pkgs[i].name + 2]++;
    }
    for (uint32_t i = 2; i <= f->numid + 1; i++) {
        index.start[i] += index.start[i - 1];
    }
    index.pkgs = xmalloc((index.start[f->numid + 1] + (size_t)1) * sizeof(uint32_t));
    for (uint32_t i = 0; i < f->npkgs; i++) { // start[id + 1] moves on to where id + 1 starts
        if (own) {
            index.pkgs[index.start[f->pkgs[i].name + 1]++] = i;
        }
        for (uint32_t d = at[i]; d < at[i + 1]; d++) {
            index.pkgs[index.start[names[d] + 1]++] = i;
        }
    }
    free(names);
    return index;
}

static uint32_t index_count(const struct index *index, solv_id id) {
    return index->start[id + 1] - index->start[id];
}

static void make_table(struct side *side) {
    uint32_t n = 0;
    for (uint32_t id = 1; id < side->f->numid; id++) {
        n += index_count(&side->provides, id) || index_count(&side->obsoletes, id);
    }
    side->mask = 15;
    while (side->mask / 2 < n) {
        side->mask = side->mask * 2 + 1;
    }
    side->table = xcalloc((size_t)side->mask + 1, sizeof(*side->table));
    for (uint32_t id = 1; id < side->f->numid; id++) {
        if (index_count(&side->provides, id) || index_count(&side->obsoletes, id)) {
            uint32_t hash = side->hashes[id], i = hash & side->mask;
            while (side->table[i].id) {
                i = (i + 1) & side->mask;
            }
            side->table[i] = (struct slot){hash, id};
        }
    }
}

// The id of a name in a file, 0 when none of its packages has it.
static solv_id find_name(const struct side *side, const char *name, uint32_t hash) {
    for (uint32_t i = hash & side->mask; side->table[i].id; i = (i + 1) & side->mask) {
        if (side->table[i].hash == hash && streq(solv_str(side->f, side->table[i].id), name)) {
            return side->table[i].id;
        }
    }
    return 0;
}

struct indexing {
    struct side *side;
    const slices *slices;
};

static void index_side(void *item) {
    const struct indexing *job = item;
    struct side *side = job->side;
    const struct solv *f = side->f;
    join_slices(side, job->slices);
    side->provides = make_index(side, ATTR_PROVIDES, true);
    side->obsoletes = make_index(side, ATTR_OBSOLETES, false);
    make_table(side);
    const uint32_t *supplements = side->deps.at[KIND(ATTR_SUPPLEMENTS)];
    for (uint32_t i = 0; i < f->npkgs; i++) {
        if (supplements[i + 1] > supplements[i]) {
            vec_push(&side->supplementers, i);
        }
    }
    side->names = xcalloc(f->numid, 1);
    side->seen = xcalloc((size_t)f->numid + f->numrel, 1);
    side->in = xcalloc((size_t)f->npkgs + 1, sizeof(bool));
    side->ids = xcalloc((size_t)f->numid + f->numrel, sizeof(Id));
}

static void add_paths(struct build *b, const strvec *paths) {
    for (size_t i = 0; i < paths->n; i++) {
        union mapval *known = map_put(&b->path_index, paths->v[i]);
        if (!known->u) {
            vec_push(&b->paths, paths->v[i]);
            known->u = b->paths.n;
        }
    }
}

static void read_sides(struct build *b, const struct scope *scope) {
    each_item(b->sides, b->n, sizeof(*b->sides), prepare_side);
    for (size_t i = 0; i < b->n; i++) {
        add_paths(b, &b->sides[i].paths);
    }
    add_paths(b, scope->paths);

    slices all = {0};
    for (size_t i = 0; i < b->n; i++) {
        struct side *side = &b->sides[i];
        uint32_t pkgs_n = side->f->npkgs, strs = side->f->numid, n = pkgs_n / SLICE + 1;
        side->hashes = xmalloc(strs * sizeof(*side->hashes));
        for (uint32_t s = 0; s < n; s++) {
            vec_push(&all, (struct slice){.side = side,
                                          .from = (uint32_t)((uint64_t)pkgs_n * s / n),
                                          .to = (uint32_t)((uint64_t)pkgs_n * (s + 1) / n),
                                          .str_from = (uint32_t)((uint64_t)strs * s / n),
                                          .str_to = (uint32_t)((uint64_t)strs * (s + 1) / n),
                                          .paths = &b->paths});
        }
    }
    each_item(all.v, all.n, sizeof(*all.v), read_slice);

    struct indexing *jobs = xcalloc(b->n, sizeof(*jobs));
    for (size_t i = 0; i < b->n; i++) {
        jobs[i] = (struct indexing){&b->sides[i], &all};
    }
    each_item(jobs, b->n, sizeof(*jobs), index_side);
    free(jobs);

    b->owners = xcalloc(b->paths.n + 1, sizeof(*b->owners));
    for (size_t i = 0; i < all.n; i++) {
        struct slice *slice = &all.v[i];
        for (size_t o = 0; o < slice->owners.n; o++) {
            u32vec *owners = &b->owners[slice->owners.v[o].path];
            vec_push(owners, (uint32_t)(slice->side - b->sides));
            vec_push(owners, slice->owners.v[o].pkg);
        }
        for (int k = 0; k < KINDS; k++) {
            free(slice->deps.ids[k].v);
            free(slice->deps.at[k]);
        }
        free(slice->owners.v);
    }
    free(all.v);
}

// ---- What the transaction can reach ----

static void add_pkg(struct build *b, size_t side, uint32_t pkg) {
    const struct solv *f = b->sides[side].f;
    bool *in = &b->sides[side].in[pkg];
    if (!*in) {
        const char *arch = solv_str(f, f->pkgs[pkg].arch);
        *in = true;
        if (!streq(arch, "src") && !streq(arch, "nosrc")) {
            vec_push(&b->queue, (struct origin){(uint32_t)side, pkg});
        }
    }
}

// Adds the packages that provide a name, or only notes that something
// depends on it.
static void want_name(struct build *b, const char *name, uint32_t hash, uint8_t how) {
    for (size_t i = 0; i < b->n; i++) {
        struct side *side = &b->sides[i];
        solv_id id = find_name(side, name, hash);
        if (!id || (side->names[id] & how) == how) {
            continue;
        }
        side->names[id] |= how;
        for (uint32_t p = side->provides.start[id]; how & NAME_VISITED && p < side->provides.start[id + 1];
             p++) {
            add_pkg(b, i, side->provides.pkgs[p]);
        }
    }
    const union mapval *path = *name == '/' && how & NAME_VISITED ? map_get(&b->path_index, name) : NULL;
    if (path) {
        u32vec *owners = &b->owners[path->u - 1];
        for (size_t i = 0; i < owners->n; i += 2) {
            add_pkg(b, owners->v[i], owners->v[i + 1]);
        }
    }
}

// Wants every name in a dependency.
static void want_dep(struct build *b, struct side *side, solv_id id, uint8_t how) {
    if ((side->seen[id] & how) == how) {
        return;
    }
    side->seen[id] |= how;
    const struct solv_rel *rel = solv_rel(side->f, id);
    if (!rel) {
        want_name(b, solv_str(side->f, id), side->hashes[id], how);
        return;
    }
    want_dep(b, side, rel->name, how);
    if (rel->flags > 7) {
        want_dep(b, side, rel->evr, how);
    }
}

// Adds what can take the place of the packages with a name: others with the
// same name, and those that obsolete it.
static void want_successors(struct build *b, const char *name) {
    uint32_t hash = hash_str(name);
    want_name(b, name, hash, NAME_WANTED | NAME_VISITED);
    for (size_t i = 0; i < b->n; i++) {
        const struct index *index = &b->sides[i].obsoletes;
        solv_id id = find_name(&b->sides[i], name, hash);
        for (uint32_t p = id ? index->start[id] : 0; id && p < index->start[id + 1]; p++) {
            add_pkg(b, i, index->pkgs[p]);
        }
    }
}

static void follow(struct build *b) {
    static const enum solv_attr kinds[] = {ATTR_REQUIRES, ATTR_RECOMMENDS};
    for (; b->next < b->queue.n; b->next++) {
        struct origin o = b->queue.v[b->next];
        struct side *side = &b->sides[o.file];
        for (size_t k = 0; k < COUNT(kinds); k++) {
            const uint32_t *at = side->deps.at[KIND(kinds[k])];
            for (uint32_t d = at[o.pkg]; d < at[o.pkg + 1]; d++) {
                want_dep(b, side, side->deps.ids[KIND(kinds[k])].v[d], NAME_WANTED | NAME_VISITED);
            }
        }
        if (o.file == 0) {
            want_successors(b, solv_str(side->f, side->f->pkgs[o.pkg].name));
        }
    }
}

static bool provided(const struct build *b, const char *name) {
    uint32_t hash = hash_str(name);
    for (size_t i = 0; i < b->n; i++) {
        const struct side *side = &b->sides[i];
        solv_id id = find_name(side, name, hash);
        for (uint32_t p = id ? side->provides.start[id] : 0; id && p < side->provides.start[id + 1]; p++) {
            if (side->in[side->provides.pkgs[p]]) {
                return true;
            }
        }
    }
    const union mapval *path = *name == '/' ? map_get(&b->path_index, name) : NULL;
    const u32vec *owners = path ? &b->owners[path->u - 1] : &(u32vec){0};
    for (size_t i = 0; i < owners->n; i += 2) {
        if (b->sides[owners->v[i]].in[owners->v[i + 1]]) {
            return true;
        }
    }
    return false;
}

// Whether a package in the pool provides any part of a dependency.
static bool any_provided(const struct build *b, const struct solv *f, solv_id id, int depth) {
    const struct solv_rel *rel = solv_rel(f, id);
    if (!rel) {
        return id && provided(b, solv_str(f, id));
    }
    // Deeper than any real one: assume it is.
    return depth > 16 || any_provided(b, f, rel->name, depth + 1) ||
           (rel->flags > 7 && any_provided(b, f, rel->evr, depth + 1));
}

// Adds the packages that supplement those in the pool, and then what these
// bring, until there are no more.
static void follow_all(struct build *b) {
    for (size_t before = SIZE_MAX; before != b->queue.n;) {
        follow(b);
        before = b->queue.n;
        for (size_t i = 1; i < b->n; i++) { // the installed ones are all there
            const struct side *side = &b->sides[i];
            const uint32_t *at = side->deps.at[KIND(ATTR_SUPPLEMENTS)];
            for (size_t s = 0; s < side->supplementers.n; s++) {
                uint32_t pkg = side->supplementers.v[s];
                for (uint32_t d = at[pkg]; d < at[pkg + 1] && !side->in[pkg]; d++) {
                    if (any_provided(b, side->f, side->deps.ids[KIND(ATTR_SUPPLEMENTS)].v[d], 0)) {
                        add_pkg(b, i, pkg);
                    }
                }
            }
        }
    }
}

// ---- Filling the pool ----

static Id pool_id(Pool *pool, struct side *side, solv_id id) {
    Id *known = &side->ids[id];
    if (!*known) {
        const struct solv_rel *rel = solv_rel(side->f, id);
        if (rel) {
            Id name = pool_id(pool, side, rel->name), evr = pool_id(pool, side, rel->evr);
            *known = pool_rel2id(pool, name, evr, rel->flags, 1);
        } else {
            *known = pool_str2id(pool, solv_str(side->f, id), 1);
        }
    }
    return *known;
}

static void fill_deps(Pool *pool, struct side *side, uint32_t pkg, Solvable *s) {
    Offset *fields[KINDS] = {
        [KIND(ATTR_PROVIDES)] = &s->provides,       [KIND(ATTR_REQUIRES)] = &s->requires,
        [KIND(ATTR_RECOMMENDS)] = &s->recommends,   [KIND(ATTR_SUGGESTS)] = &s->suggests,
        [KIND(ATTR_SUPPLEMENTS)] = &s->supplements, [KIND(ATTR_ENHANCES)] = &s->enhances,
        [KIND(ATTR_CONFLICTS)] = &s->conflicts,     [KIND(ATTR_OBSOLETES)] = &s->obsoletes,
    };
    for (int k = 0; k < KINDS; k++) {
        for (uint32_t d = side->deps.at[k][pkg]; d < side->deps.at[k][pkg + 1]; d++) {
            solv_id id = side->deps.ids[k].v[d];
            // Most of what packages provide is never asked for.
            if (k == KIND(ATTR_PROVIDES)) {
                solv_id name = plain_name(side->f, id);
                if (!(side->names[name] & NAME_WANTED) && name != side->f->pkgs[pkg].name) {
                    continue;
                }
            }
            *fields[k] = repo_addid(s->repo, *fields[k], pool_id(pool, side, id));
        }
    }
}

static int cmp_origin(const void *a, const void *b) {
    const struct origin *x = a, *y = b;
    if (x->file != y->file) {
        return x->file < y->file ? -1 : 1;
    }
    return x->pkg < y->pkg ? -1 : x->pkg > y->pkg;
}

static void fill_pool(struct build *b, const struct scope *scope, struct universe *out) {
    // What the other dependencies ask for only matters when it is there.
    static const enum solv_attr kinds[] = {ATTR_SUGGESTS, ATTR_SUPPLEMENTS, ATTR_ENHANCES, ATTR_CONFLICTS,
                                           ATTR_OBSOLETES};
    for (size_t i = 0; i < b->queue.n; i++) {
        struct origin o = b->queue.v[i];
        struct side *side = &b->sides[o.file];
        for (size_t k = 0; k < COUNT(kinds); k++) {
            const uint32_t *at = side->deps.at[KIND(kinds[k])];
            for (uint32_t d = at[o.pkg]; d < at[o.pkg + 1]; d++) {
                want_dep(b, side, side->deps.ids[KIND(kinds[k])].v[d], NAME_WANTED);
            }
        }
    }

    // libsolv can decide by the order of the packages: it stays the one
    // they have in the files.
    if (b->queue.n) {
        qsort(b->queue.v, b->queue.n, sizeof(*b->queue.v), cmp_origin);
    }
    Pool *pool = out->pool;
    pool_presize_idhashes(pool, (unsigned)b->queue.n * 8, (unsigned)b->queue.n * 8);
    out->origins = xcalloc(b->queue.n + 2, sizeof(*out->origins)); // ids start at 2
    out->repos = xcalloc(b->n, sizeof(Repo *));
    size_t next = 0;
    for (size_t i = 0; i < b->n; i++) {
        struct side *side = &b->sides[i];
        size_t first = next;
        Repo *repo = out->repos[i] = repo_create(pool, "");
        while (next < b->queue.n && b->queue.v[next].file == i) {
            next++;
        }
        Id id = next > first ? repo_add_solvable_block(repo, (int)(next - first)) : 0;
        for (size_t q = first; q < next; q++, id++) {
            uint32_t pkg = b->queue.v[q].pkg;
            const struct solvable *from = &side->f->pkgs[pkg];
            Solvable *s = pool_id2solvable(pool, id);
            s->name = pool_id(pool, side, from->name);
            s->evr = pool_id(pool, side, from->evr);
            s->arch = pool_id(pool, side, from->arch);
            s->vendor = from->vendor ? pool_id(pool, side, from->vendor) : 0;
            fill_deps(pool, side, pkg, s);
            out->origins[id] = b->queue.v[q];
        }
    }
    pool_set_installed(pool, out->repos[0]);

    Repodata *data = repo_add_repodata(out->repos[0], 0);
    u32vec deps = {0};
    for (Id id = out->repos[0]->start; id < out->repos[0]->end; id++) {
        const struct solv *f = b->sides[0].f;
        const struct solvable *from = &f->pkgs[out->origins[id].pkg];
        size_t marked = solv_lookup_marked(f, from, ATTR_REQUIRES, &deps);
        if (marked < deps.n) { // again, with what scripts need set apart
            Solvable *s = pool_id2solvable(pool, id);
            s->requires = 0;
            for (size_t i = 0; i < deps.n; i++) {
                if (i == marked) {
                    s->requires = repo_addid(s->repo, s->requires, SOLVABLE_PREREQMARKER);
                }
                s->requires = repo_addid(s->repo, s->requires, pool_id(pool, &b->sides[0], deps.v[i]));
            }
        }
        solv_lookup_deps(f, from, ATTR_PREREQ_IGNOREINST, &deps);
        for (size_t i = 0; i < deps.n; i++) {
            repodata_add_idarray(data, id, SOLVABLE_PREREQ_IGNOREINST,
                                 pool_id(pool, &b->sides[0], deps.v[i]));
        }
    }
    repodata_internalize(data);
    free(deps.v);

    map_init(&out->owners, pool->nsolvables);
    u32vec *ids = xcalloc(b->n, sizeof(*ids)); // per side: the solvable of each package
    for (size_t i = 0; i < b->n; i++) {
        ids[i].v = xcalloc((size_t)b->sides[i].f->npkgs + 1, sizeof(uint32_t));
    }
    for (Id id = 2; id < pool->nsolvables; id++) {
        ids[out->origins[id].file].v[out->origins[id].pkg] = (uint32_t)id;
    }
    for (size_t p = 0; p < b->paths.n; p++) {
        Id path = pool_str2id(pool, b->paths.v[p], 0);
        bool asked = strvec_has(scope->paths, b->paths.v[p]);
        for (size_t i = 0; (path || asked) && i < b->owners[p].n; i += 2) {
            Id id = (Id)ids[b->owners[p].v[i]].v[b->owners[p].v[i + 1]];
            Solvable *s = id ? pool_id2solvable(pool, id) : NULL;
            if (s && path) {
                s->provides = repo_addid_dep(s->repo, s->provides, path, SOLVABLE_FILEMARKER);
            }
            if (s && asked) {
                MAPSET(&out->owners, id);
            }
        }
    }
    for (size_t i = 0; i < b->n; i++) {
        free(ids[i].v);
    }
    free(ids);
}

static void free_side(struct side *side) {
    for (int k = 0; k < KINDS; k++) {
        free(side->deps.ids[k].v);
        free(side->deps.at[k]);
    }
    free(side->provides.start);
    free(side->provides.pkgs);
    free(side->obsoletes.start);
    free(side->obsoletes.pkgs);
    free(side->supplementers.v);
    free(side->hashes);
    free(side->table);
    free(side->paths.v);
    free(side->names);
    free(side->seen);
    free(side->in);
    free(side->ids);
}

void universe_build(const struct scope *scope, const char *arch, struct universe *out) {
    struct build b = {.sides = xcalloc(scope->nfiles, sizeof(*b.sides)), .n = scope->nfiles};
    for (size_t i = 0; i < b.n; i++) {
        b.sides[i].f = scope->files[i];
    }
    read_sides(&b, scope);

    for (uint32_t i = 0; i < b.sides[0].f->npkgs; i++) {
        add_pkg(&b, 0, i);
    }
    for (size_t i = 0; i < scope->names->n; i++) {
        want_successors(&b, scope->names->v[i]);
    }
    for (size_t i = 0; i < scope->provides->n; i++) {
        want_name(&b, scope->provides->v[i], hash_str(scope->provides->v[i]), NAME_WANTED);
    }
    follow_all(&b);

    out->pool = pool_create();
    pool_setdisttype(out->pool, DISTTYPE_RPM);
    pool_setarch(out->pool, arch);
    // As in libdnf5: a package can be installed for several architectures.
    pool_set_flag(out->pool, POOL_FLAG_IMPLICITOBSOLETEUSESCOLORS, 1);
    fill_pool(&b, scope, out);
    pool_createwhatprovides(out->pool);

    for (size_t i = 0; i < b.n; i++) {
        free_side(&b.sides[i]);
    }
    for (size_t i = 0; i < b.paths.n; i++) {
        free(b.owners[i].v);
    }
    free(b.owners);
    free(b.paths.v);
    free(b.path_index.slots);
    free(b.queue.v);
    free(b.sides);
}
