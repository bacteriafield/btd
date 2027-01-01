#include "../../includes/deps.h"

#include "../../includes/dnfconf.h"
#include "../../includes/evr.h"
#include "../../includes/solv.h"

#include <errno.h>
#include <stdlib.h>

// Package ids in the graph start at 2. Id 1 stands for the system itself,
// which provides the rpmlib() capabilities no installed package provides.
// Negative ids are negated literals in normalized rich dependencies.
#define SYSTEM_ID 1
#define ID(index) ((int)(index) + 2)
#define INDEX(id) ((uint32_t)(id) - 2)

typedef vec(int) ids;

struct dep {
    const char *name;
    const char *evr; // for version comparisons, without a "0:" epoch
    int flags;
    const struct dep *lhs, *rhs;
    // The packages providing it, sorted, worked out once: equal plain
    // dependencies are the same struct.
    ids providers;
    bool resolved;
};
typedef vec(struct dep *) deplist;

struct node {
    deplist provides, requires, recommends, supplements;
};

struct depgraph {
    vec(struct node) nodes;
    struct map interned; // "name flags evr" -> struct dep
    struct map by_name;  // capability name -> ids of the packages providing it
    struct map owners;   // path -> ids of the packages owning it
};

// ---- Lists of ids ----

static int cmp_int(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    return x < y ? -1 : x > y;
}

static void ids_sort_uniq(ids *l) {
    if (l->n < 2) {
        return;
    }
    qsort(l->v, l->n, sizeof(int), cmp_int);
    size_t kept = 1;
    for (size_t i = 1; i < l->n; i++) {
        if (l->v[i] != l->v[kept - 1]) {
            l->v[kept++] = l->v[i];
        }
    }
    l->n = kept;
}

static bool ids_has(const ids *sorted, int id) {
    return sorted->n && bsearch(&id, sorted->v, sorted->n, sizeof(int), cmp_int);
}

static void ids_add(ids *to, const ids *from) {
    for (size_t i = 0; i < from->n; i++) {
        vec_push(to, from->v[i]);
    }
}

static ids *map_ids(struct map *m, const char *key) {
    union mapval *v = map_put(m, key);
    if (!v->p) {
        v->p = xcalloc(1, sizeof(ids));
    }
    return v->p;
}

// ---- Dependencies ----

static const char *skip_zero_epoch(const char *evr) {
    return evr[0] == '0' && evr[1] == ':' && evr[2] ? evr + 2 : evr;
}

// The one struct for a plain or versioned dependency.
static struct dep *dep_plain(struct depgraph *g, const char *name, int flags, const char *evr) {
    char *key = xasprintf("%s %d %s", name, flags, evr);
    union mapval *v = map_put(&g->interned, key);
    if (v->p) {
        free(key);
        return v->p;
    }
    struct dep *d = xcalloc(1, sizeof(*d));
    *d = (struct dep){.name = xstrdup(name), .evr = xstrdup(evr), .flags = flags};
    v->p = d;
    return d;
}

static struct dep *dep_join(int op, const struct dep *lhs, const struct dep *rhs) {
    struct dep *d = xcalloc(1, sizeof(*d));
    *d = (struct dep){.name = "", .evr = "", .flags = op, .lhs = lhs, .rhs = rhs};
    return d;
}

static const struct {
    const char *word;
    int op;
} rich_ops[] = {
    {"and", REL_AND},   {"or", REL_OR},     {"if", REL_COND},         {"unless", REL_UNLESS},
    {"else", REL_ELSE}, {"with", REL_WITH}, {"without", REL_WITHOUT},
};

// The length of the name at the start of p: up to a space, a comma, or a
// parenthesis it did not open.
static size_t word_len(const char *p) {
    int depth = 0;
    size_t i = 0;
    for (; p[i] && p[i] != ' ' && p[i] != ','; i++) {
        if (p[i] == '(') {
            depth++;
        } else if (p[i] == ')' && depth-- == 0) {
            break;
        }
    }
    return i;
}

static const char *skip_spaces(const char *p) {
    return p + strspn(p, " ");
}

// Parses one operand chain, moving *s past it. chain is the operator of the
// chain being continued (0 at an opening parenthesis): "a and b and c" is
// fine, mixing operators needs parentheses, except "if/unless ... else".
static struct dep *parse_chain(struct depgraph *g, const char **s, int chain) {
    const char *p = *s;
    if (!chain && *p++ != '(') {
        return NULL;
    }
    p = skip_spaces(p);
    struct dep *d;
    if (*p == '(') {
        if (!(d = parse_chain(g, &p, 0))) {
            return NULL;
        }
    } else {
        size_t n = word_len(p);
        if (!n) {
            return NULL;
        }
        char *name = xstrndup(p, n), *evr = "";
        int flags = 0;
        for (p = skip_spaces(p + n); *p && strchr("<=>", *p); p++) {
            flags |= *p == '<' ? REL_LT : *p == '=' ? REL_EQ : REL_GT;
        }
        if (flags) {
            p = skip_spaces(p);
            if (!(n = word_len(p))) {
                return NULL;
            }
            evr = xstrndup(p, n);
            p += n;
        }
        d = dep_plain(g, name, flags, skip_zero_epoch(evr));
        free(name);
    }
    p = skip_spaces(p);
    if (*p == ')') {
        *s = p + 1;
        return d;
    }
    size_t n = strcspn(p, " ");
    int op = 0;
    for (size_t i = 0; i < COUNT(rich_ops); i++) {
        if (strlen(rich_ops[i].word) == n && strncmp(rich_ops[i].word, p, n) == 0) {
            op = rich_ops[i].op;
        }
    }
    bool else_part = op == REL_ELSE && (chain == REL_COND || chain == REL_UNLESS);
    if (!op || (chain && op != chain && !else_part)) {
        return NULL;
    }
    p += n;
    struct dep *rhs = parse_chain(g, &p, op);
    if (!rhs) {
        return NULL;
    }
    *s = p;
    return dep_join(op, d, rhs);
}

const struct dep *dep_parse_rich(struct depgraph *g, const char *s) {
    struct dep *d = parse_chain(g, &s, 0);
    return d && !*s ? d : NULL;
}

char *dep_str(const struct dep *d) {
    if (d->flags < REL_AND) {
        return d->flags ? xasprintf("%s %s%s%s %s", d->name, d->flags & REL_LT ? "<" : "",
                                    d->flags & REL_GT ? ">" : "", d->flags & REL_EQ ? "=" : "", d->evr)
                        : xstrdup(d->name);
    }
    const char *op = "?";
    for (size_t i = 0; i < COUNT(rich_ops); i++) {
        if (rich_ops[i].op == d->flags) {
            op = rich_ops[i].word;
        }
    }
    return d->lhs ? xasprintf("(%s %s %s)", dep_str(d->lhs), op, dep_str(d->rhs)) : xstrdup("(none)");
}

// Converts a dependency read from an rpm header: versions lose a zero epoch,
// and an unversioned "(...)" is a rich dependency. Rich dependencies that do
// not parse are dropped (NULL), as dnf5 ignores them.
static struct dep *from_rpm(struct depgraph *g, const struct rpmdep *r) {
    int flags = (r->flags & RPM_LESS ? REL_LT : 0) | (r->flags & RPM_EQUAL ? REL_EQ : 0) |
                (r->flags & RPM_GREATER ? REL_GT : 0);
    if (!flags && *r->name == '(') {
        return (struct dep *)dep_parse_rich(g, r->name);
    }
    return dep_plain(g, r->name, flags, flags ? skip_zero_epoch(r->version) : "");
}

// Rewrites old SUSE-style supplements the way dnf5 reads them: modalias(),
// filesystem() and language() become dependencies nothing provides, and
// packageand(a:b) becomes "a and b".
static const struct dep *fix_supplement(struct depgraph *g, const struct dep *d) {
    switch (d->flags) {
    case 0:
        break;
    case REL_AND:
    case REL_OR:
    case REL_COND:
    case REL_UNLESS:
    case REL_ELSE:
        return dep_join(d->flags, fix_supplement(g, d->lhs), fix_supplement(g, d->rhs));
    default:
        return d;
    }
    size_t n = strlen(d->name);
    bool closed = n && d->name[n - 1] == ')';
    if (closed &&
        ((has_prefix(d->name, "modalias(") && n > 10) || (has_prefix(d->name, "filesystem(") && n > 12) ||
         (has_prefix(d->name, "language(") && n > 10 && d->name[9] != ';'))) {
        return dep_join(REL_NAMESPACE, NULL, NULL);
    }
    if (has_prefix(d->name, "packageand(") && n > 12) {
        char *names = xstrndup(d->name + 11, n - 12);
        strvec parts = split(names, ":");
        const struct dep *all = NULL;
        for (size_t i = 0; i < parts.n; i++) {
            const struct dep *part = dep_plain(g, parts.v[i], 0, "");
            all = all ? dep_join(REL_AND, all, part) : part;
        }
        free(names);
        return all ? all : d;
    }
    return d;
}

// ---- The graph ----

struct depgraph *depgraph_new(void) {
    return xcalloc(1, sizeof(struct depgraph));
}

const struct dep *dep_from_rpm(struct depgraph *g, const struct rpmdep *r, enum rpm_dep kind) {
    const struct dep *d = from_rpm(g, r);
    return d && kind == DEP_SUPPLEMENTS ? fix_supplement(g, d) : d;
}

int dep_parts(const struct dep *d, const char **name, const char **evr, const struct dep **lhs,
              const struct dep **rhs) {
    *name = d->name;
    *evr = d->evr;
    *lhs = d->lhs;
    *rhs = d->rhs;
    return d->flags;
}

static deplist convert(struct depgraph *g, const rpmdeps *in) {
    deplist out = {0};
    for (size_t i = 0; i < in->n; i++) {
        struct dep *d = from_rpm(g, &in->v[i]);
        if (d) {
            vec_push(&out, d);
        }
    }
    return out;
}

err_t depgraph_add(struct depgraph *g, const struct rpmpkg *p, uint32_t *index) {
    struct node node = {
        .provides = convert(g, &p->deps[DEP_PROVIDES]),
        .requires = convert(g, &p->deps[DEP_REQUIRES]),
        .recommends = convert(g, &p->deps[DEP_RECOMMENDS]),
        .supplements = convert(g, &p->deps[DEP_SUPPLEMENTS]),
    };
    for (size_t i = 0; i < node.supplements.n; i++) {
        node.supplements.v[i] = (struct dep *)fix_supplement(g, node.supplements.v[i]);
    }
    // Every package also provides its own "name = evr".
    vec_push(&node.provides, dep_plain(g, p->name, REL_EQ, p->evr));

    *index = (uint32_t)g->nodes.n;
    vec_push(&g->nodes, node);
    for (size_t i = 0; i < node.provides.n; i++) {
        const struct dep *d = node.provides.v[i];
        // A "pkg:/path" provide (a SUSE convention) adds a supplement that
        // depends on the installed packages in a way btd does not model.
        const char *colon = strchr(d->name, ':');
        if (!d->flags && colon && colon > d->name && colon[1] == '/') {
            return ERR_UNSUPPORTED;
        }
        ids *list = map_ids(&g->by_name, d->name);
        if (!list->n || list->v[list->n - 1] != ID(*index)) {
            vec_push(list, ID(*index));
        }
    }
    return NULL;
}

static void collect_files(const struct dep *d, strvec *files) {
    if (d->flags >= REL_AND) {
        if (d->lhs) {
            collect_files(d->lhs, files);
            collect_files(d->rhs, files);
        }
    } else if (*d->name == '/') {
        vec_push(files, (char *)d->name);
    }
}

strvec depgraph_files(const struct depgraph *g) {
    strvec files = {0};
    for (size_t i = 0; i < g->nodes.n; i++) {
        const deplist *lists[] = {&g->nodes.v[i].requires, &g->nodes.v[i].recommends,
                                  &g->nodes.v[i].supplements};
        for (size_t l = 0; l < COUNT(lists); l++) {
            for (size_t d = 0; d < lists[l]->n; d++) {
                collect_files(lists[l]->v[d], &files);
            }
        }
    }
    strvec_sort(&files);
    strvec_uniq(&files);
    return files;
}

void depgraph_own(struct depgraph *g, const char *path, uint32_t index) {
    vec_push(map_ids(&g->owners, path), ID(index));
}

static const ids *providers(struct depgraph *g, const struct dep *d);

// The best case of a rich dependency: the packages providing either side
// (an "if" assumes its condition).
static ids rich_providers(struct depgraph *g, const struct dep *d) {
    ids out = {0};
    switch (d->flags) {
    case REL_AND:
    case REL_OR:
        ids_add(&out, providers(g, d->lhs));
        ids_add(&out, providers(g, d->rhs));
        break;
    case REL_COND:
    case REL_UNLESS:
        ids_add(&out, providers(g, d->lhs));
        if (d->rhs->flags == REL_ELSE) {
            ids_add(&out, providers(g, d->rhs->rhs));
        }
        break;
    case REL_WITH:
    case REL_WITHOUT: {
        const ids *lhs = providers(g, d->lhs), *rhs = providers(g, d->rhs);
        for (size_t i = 0; i < lhs->n; i++) {
            if (ids_has(rhs, lhs->v[i]) == (d->flags == REL_WITH)) {
                vec_push(&out, lhs->v[i]);
            }
        }
        break;
    }
    default: // namespaces and a stray "else": nothing provides them
        break;
    }
    ids_sort_uniq(&out);
    return out;
}

// Whether package id has a provide satisfying the versioned dependency d; an
// unversioned provide of the name matches any version.
static bool provides_version(const struct depgraph *g, int id, const struct dep *d) {
    const deplist *provides = &g->nodes.v[INDEX(id)].provides;
    for (size_t i = 0; i < provides->n; i++) {
        const struct dep *p = provides->v[i];
        if (streq(p->name, d->name) && (!p->flags || evr_match(p->flags, p->evr, d->flags, d->evr))) {
            return true;
        }
    }
    return false;
}

// The ids of the packages providing d, sorted.
static const ids *providers(struct depgraph *g, const struct dep *dep) {
    struct dep *d = (struct dep *)dep; // only the cached answer changes
    if (d->resolved) {
        return &d->providers;
    }
    d->resolved = true;
    if (d->flags >= REL_AND) {
        d->providers = rich_providers(g, d);
        return &d->providers;
    }
    const union mapval *named = map_get(&g->by_name, d->name);
    const ids *list = named ? named->p : &(ids){0};
    for (size_t i = 0; i < list->n; i++) {
        if (!d->flags || provides_version(g, list->v[i], d)) {
            vec_push(&d->providers, list->v[i]);
        }
    }
    if (*d->name == '/' && !d->flags && (named = map_get(&g->owners, d->name))) {
        ids_add(&d->providers, named->p);
        ids_sort_uniq(&d->providers);
    }
    if (!d->providers.n && d->flags && has_prefix(d->name, "rpmlib(")) {
        vec_push(&d->providers, SYSTEM_ID);
    }
    return &d->providers;
}

// ---- Rich dependencies as clauses ----

// A normalized rich dependency. In CNF, every block needs one of its
// literals; in DNF, one block needs all of its literals. A negative literal
// means "not installed".
struct norm {
    enum { NEVER, ALWAYS, BLOCKS } kind;
    vec(ids) blocks;
};

// Whether d needs normalizing: "and", "if" and "unless", or an "or" with one
// of those inside. A plain "or" is provided by the packages of either side.
static bool is_complex(const struct dep *d) {
    switch (d->flags) {
    case REL_AND:
    case REL_COND:
    case REL_UNLESS:
        return true;
    case REL_OR:
        return is_complex(d->lhs) || is_complex(d->rhs);
    default:
        return false;
    }
}

// Negating a normalized dependency also turns CNF into DNF and back.
static struct norm negate(struct norm in) {
    if (in.kind != BLOCKS) {
        return (struct norm){.kind = in.kind == NEVER ? ALWAYS : NEVER};
    }
    struct norm out = {.kind = BLOCKS};
    for (size_t i = 0; i < in.blocks.n; i++) {
        ids block = {0};
        for (size_t j = in.blocks.v[i].n; j-- > 0;) {
            vec_push(&block, -in.blocks.v[i].v[j]);
        }
        vec_push(&out.blocks, block);
    }
    return out;
}

static struct norm concat(struct norm a, struct norm b) {
    for (size_t i = 0; i < b.blocks.n; i++) {
        vec_push(&a.blocks, b.blocks.v[i]);
    }
    return a;
}

// Combines two block lists by the distributive law, merging every pair of
// blocks and dropping those holding both x and not x. No block left means
// never in DNF, always in CNF.
static struct norm distribute(struct norm a, struct norm b, bool dnf) {
    struct norm out = {.kind = BLOCKS};
    for (size_t i = 0; i < a.blocks.n; i++) {
        for (size_t j = 0; j < b.blocks.n; j++) {
            ids merged = {0};
            ids_add(&merged, &a.blocks.v[i]);
            ids_add(&merged, &b.blocks.v[j]);
            ids_sort_uniq(&merged);
            bool contradiction = false;
            for (size_t k = 0; k < merged.n && !contradiction; k++) {
                contradiction = ids_has(&merged, -merged.v[k]);
            }
            if (!contradiction) {
                vec_push(&out.blocks, merged);
            }
        }
    }
    if (!out.blocks.n) {
        out.kind = dnf ? NEVER : ALWAYS;
    }
    return out;
}

static struct norm any_of(struct norm a, struct norm b, bool dnf) {
    if (a.kind == ALWAYS || b.kind == ALWAYS) {
        return (struct norm){.kind = ALWAYS};
    }
    if (a.kind == NEVER || b.kind == NEVER) {
        return a.kind == NEVER ? b : a;
    }
    return dnf ? concat(a, b) : distribute(a, b, dnf);
}

static struct norm all_of(struct norm a, struct norm b, bool dnf) {
    if (a.kind == NEVER || b.kind == NEVER) {
        return (struct norm){.kind = NEVER};
    }
    if (a.kind == ALWAYS || b.kind == ALWAYS) {
        return a.kind == ALWAYS ? b : a;
    }
    return dnf ? distribute(a, b, dnf) : concat(a, b);
}

static struct norm normalize(struct depgraph *g, const struct dep *d, bool dnf) {
    if (is_complex(d)) {
        const struct dep *a = d->lhs, *b = d->rhs;
        const struct dep *c = NULL;
        if ((d->flags == REL_COND || d->flags == REL_UNLESS) && b->flags == REL_ELSE) {
            c = b->rhs;
            b = b->lhs;
        }
        switch (d->flags) {
        case REL_OR:
            return any_of(normalize(g, a, dnf), normalize(g, b, dnf), dnf);
        case REL_AND:
            return all_of(normalize(g, a, dnf), normalize(g, b, dnf), dnf);
        case REL_COND: { // a if b: a or not b; with else c: and (b or c)
            struct norm n = any_of(normalize(g, a, dnf), negate(normalize(g, b, !dnf)), dnf);
            return c ? all_of(n, any_of(normalize(g, b, dnf), normalize(g, c, dnf), dnf), dnf) : n;
        }
        default: { // a unless b: a and not b; with else c: or (b and c)
            struct norm n = all_of(normalize(g, a, dnf), negate(normalize(g, b, !dnf)), dnf);
            return c ? any_of(n, all_of(normalize(g, b, dnf), normalize(g, c, dnf), dnf), dnf) : n;
        }
        }
    }
    const ids *provs = providers(g, d);
    if (!provs->n) {
        return (struct norm){.kind = NEVER};
    }
    if (provs->v[0] == SYSTEM_ID) {
        return (struct norm){.kind = ALWAYS};
    }
    struct norm out = {.kind = BLOCKS};
    if (dnf) { // either provider alone does
        for (size_t i = 0; i < provs->n; i++) {
            ids one = {0};
            vec_push(&one, provs->v[i]);
            vec_push(&out.blocks, one);
        }
    } else { // one clause: any provider
        ids all = {0};
        ids_add(&all, provs);
        vec_push(&out.blocks, all);
    }
    return out;
}

// ---- Autoremove ----

// Adds to out the packages that package id needs to satisfy d.
static void needs(struct depgraph *g, int id, const struct dep *d, ids *out) {
    if (!is_complex(d)) {
        const ids *provs = providers(g, d);
        if (!ids_has(provs, id)) { // else the package satisfies it itself
            ids_add(out, provs);
        }
        return;
    }
    // Every clause the package does not satisfy itself keeps all of its
    // installed alternatives. A negated literal of an installed package
    // never satisfies a clause: only installed packages are in the graph.
    struct norm n = normalize(g, d, false);
    for (size_t i = 0; n.kind == BLOCKS && i < n.blocks.n; i++) {
        const ids *clause = &n.blocks.v[i];
        for (size_t j = 0; !ids_has(clause, id) && j < clause->n; j++) {
            if (clause->v[j] > 0) {
                vec_push(out, clause->v[j]);
            }
        }
    }
}

// Whether the kept packages can satisfy the supplement d. Conditionals always
// count as satisfiable.
static bool possible(struct depgraph *g, const struct dep *d, const bool *kept) {
    switch (d->flags) {
    case REL_COND:
    case REL_UNLESS:
        return true;
    case REL_AND:
        return possible(g, d->lhs, kept) && possible(g, d->rhs, kept);
    case REL_OR:
        return possible(g, d->lhs, kept) || possible(g, d->rhs, kept);
    default:
        break;
    }
    const ids *provs = providers(g, d);
    for (size_t i = 0; i < provs->n; i++) {
        if (provs->v[i] == SYSTEM_ID || kept[INDEX(provs->v[i])]) {
            return true;
        }
    }
    return false;
}

void depgraph_needed(struct depgraph *g, bool *needed) {
    ids queue = {0};
    for (uint32_t i = 0; i < g->nodes.n; i++) {
        if (needed[i]) {
            vec_push(&queue, ID(i));
        }
    }
    ids found = {0};
    for (size_t done = 0; done < queue.n;) {
        while (done < queue.n) {
            int id = queue.v[done++];
            const struct node *node = &g->nodes.v[INDEX(id)];
            found.n = 0;
            for (size_t i = 0; i < node->requires.n; i++) {
                needs(g, id, node->requires.v[i], &found);
            }
            for (size_t i = 0; i < node->recommends.n; i++) {
                needs(g, id, node->recommends.v[i], &found);
            }
            for (size_t i = 0; i < found.n; i++) {
                if (found.v[i] != SYSTEM_ID && !needed[INDEX(found.v[i])]) {
                    needed[INDEX(found.v[i])] = true;
                    vec_push(&queue, found.v[i]);
                }
            }
        }
        // Then keep the packages that supplement the kept ones, and follow
        // their dependencies too.
        for (uint32_t i = 0; i < g->nodes.n; i++) {
            const deplist *supplements = &g->nodes.v[i].supplements;
            for (size_t s = 0; s < supplements->n && !needed[i]; s++) {
                if (possible(g, supplements->v[s], needed)) {
                    needed[i] = true;
                    vec_push(&queue, ID(i));
                }
            }
        }
    }
    free(queue.v);
    free(found.v);
}

// ---- Leaves ----

// Tarjan's algorithm: finds the groups of packages that depend on each
// other.
struct scc {
    struct depgraph *g;
    ids *edges; // per package: the ones it depends on
    int *order; // when each was first visited, 0 for not yet
    int *low;   // the earliest one reachable from it on the stack
    int *group; // which group it ended up in, 0 for none yet
    int visited, groups;
    ids stack;
};

static void visit(struct scc *s, uint32_t i) {
    s->order[i] = s->low[i] = ++s->visited;
    vec_push(&s->stack, (int)i);
    for (size_t e = 0; e < s->edges[i].n; e++) {
        uint32_t j = INDEX(s->edges[i].v[e]);
        if (!s->order[j]) {
            visit(s, j);
        }
        if (!s->group[j] && s->low[j] < s->low[i]) {
            s->low[i] = s->low[j];
        }
    }
    if (s->low[i] == s->order[i]) {
        s->groups++;
        for (int j = -1; j != (int)i;) {
            j = s->stack.v[--s->stack.n];
            s->group[j] = s->groups;
        }
    }
}

void depgraph_leaves(struct depgraph *g, bool weak, void (*fn)(void *arg, const uint32_t *members, size_t n),
                     void *arg) {
    size_t n = g->nodes.n;
    struct scc s = {.g = g,
                    .edges = xcalloc(n, sizeof(ids)),
                    .order = xcalloc(n, sizeof(int)),
                    .low = xcalloc(n, sizeof(int)),
                    .group = xcalloc(n, sizeof(int))};
    for (uint32_t i = 0; i < n; i++) {
        const deplist *lists[] = {&g->nodes.v[i].requires, &g->nodes.v[i].recommends};
        for (size_t l = 0; l < (weak ? 2 : 1); l++) {
            for (size_t d = 0; d < lists[l]->n; d++) {
                const ids *provs = providers(g, lists[l]->v[d]);
                if (provs->n == 1 && provs->v[0] != SYSTEM_ID && provs->v[0] != ID(i)) {
                    vec_push(&s.edges[i], provs->v[0]);
                }
            }
        }
    }
    for (uint32_t i = 0; i < n; i++) {
        if (!s.order[i]) {
            visit(&s, i);
        }
    }
    bool *wanted = xcalloc((size_t)s.groups + 1, sizeof(bool));
    for (uint32_t i = 0; i < n; i++) {
        for (size_t e = 0; e < s.edges[i].n; e++) {
            int to = s.group[INDEX(s.edges[i].v[e])];
            wanted[to] |= to != s.group[i];
        }
    }
    u32vec *members = xcalloc((size_t)s.groups + 1, sizeof(u32vec));
    for (uint32_t i = 0; i < n; i++) {
        vec_push(&members[s.group[i]], i);
    }
    for (uint32_t i = 0; i < n; i++) { // each group at its first member
        const u32vec *group = &members[s.group[i]];
        if (!wanted[s.group[i]] && group->v[0] == i) {
            fn(arg, group->v, group->n);
        }
    }
}

// ---- The installed system ----

// libsolv numbers the installed packages by name, then by their number in
// the rpmdb (rpmids_sort_cmp in its ext/repo_rpmdb.c), and dnf5 prints them
// in that order. Version and arch take no part: an x86_64 package can come
// before or after its i686 twin, an older kernel after a newer one.
static int cmp_installed(const void *a, const void *b) {
    const struct rpmpkg *x = *(struct rpmpkg *const *)a, *y = *(struct rpmpkg *const *)b;
    int c = strcmp(x->name, y->name);
    return c ? c : (x->hnum > y->hnum) - (x->hnum < y->hnum);
}

void rpmpkgs_sort_installed(rpmpkgs *pkgs) {
    if (pkgs->n) {
        qsort(pkgs->v, pkgs->n, sizeof(*pkgs->v), cmp_installed);
    }
}

err_t depgraph_load(struct rpmdb *db, struct depgraph **out, rpmpkgs *pkgs) {
    err_t err = rpmdb_all(db, RPM_DEPS, pkgs);
    if (err) {
        return err;
    }
    rpmpkgs_sort_installed(pkgs);
    struct depgraph *g = depgraph_new();
    uint32_t highest = 0;
    for (size_t i = 0; i < pkgs->n; i++) {
        uint32_t index;
        if ((err = depgraph_add(g, pkgs->v[i], &index))) {
            return err;
        }
        highest = pkgs->v[i]->hnum > highest ? pkgs->v[i]->hnum : highest;
    }
    // File dependencies (Requires: /bin/sh) are also provided by the
    // packages that own the file.
    uint32_t *index = xcalloc((size_t)highest + 1, sizeof(uint32_t)); // hnum -> index + 1
    for (size_t i = 0; i < pkgs->n; i++) {
        index[pkgs->v[i]->hnum] = (uint32_t)i + 1;
    }
    strvec files = depgraph_files(g);
    struct map owners = {0};
    if ((err = rpmdb_file_owners(db, &files, &owners))) {
        return err;
    }
    map_each(&owners, slot) {
        const u32vec *hnums = slot->val.p;
        for (size_t i = 0; i < hnums->n; i++) {
            if (hnums->v[i] <= highest && index[hnums->v[i]]) {
                depgraph_own(g, slot->key, index[hnums->v[i]] - 1);
            }
        }
    }
    free(index);
    *out = g;
    return NULL;
}

// The names of the packages installed with a comps group, from the package
// lists in dnf5's groups.toml: packages = ["vim-enhanced", "nano"]
err_t group_packages(struct map *names) {
    char *text = read_file(DNF_STATE_DIR "/groups.toml", NULL);
    if (!text) {
        return errno == ENOENT ? NULL : errf("groups.toml: %s", strerror(errno));
    }
    static const char open[] = "packages = [";
    for (char *p = text; (p = strstr(p, open));) {
        p += strlen(open);
        char *end = strchr(p, ']');
        if (!end) {
            return ERR_UNSUPPORTED;
        }
        *end = '\0';
        strsep(&p, "\""); // the quoted parts are every other one
        for (char *name; p && (name = strsep(&p, "\"")); strsep(&p, "\"")) {
            map_put(names, name)->u = 1;
        }
        p = end + 1;
    }
    return NULL;
}

err_t deps_unneeded(struct rpmdb *db, rpmpkgs *out) {
    struct depgraph *g;
    rpmpkgs pkgs = {0};
    struct map reasons = {0}, groups = {0};
    err_t err = depgraph_load(db, &g, &pkgs);
    if (err || (err = state_read("packages.toml", "reason", &reasons)) || (err = group_packages(&groups))) {
        return err;
    }

    // Everything but Dependency and Weak Dependency was installed on
    // purpose, and so was what came with a group or, having no reason at
    // all, was installed outside dnf5.
    static const char *const known[] = {"",           "None",          "Clean", "Weak Dependency",
                                        "Dependency", "External User", "Group", "User"};
    bool *needed = xcalloc(pkgs.n, sizeof(bool));
    for (size_t i = 0; i < pkgs.n; i++) {
        char *na = xasprintf("%s.%s", pkgs.v[i]->name, pkgs.v[i]->arch);
        const char *reason = map_str(&reasons, na);
        bool ok = false;
        for (size_t k = 0; k < COUNT(known); k++) {
            ok |= streq(known[k], reason);
        }
        if (!ok) { // dnf5 fails on reasons it does not know
            return ERR_UNSUPPORTED;
        }
        needed[i] = (!streq(reason, "Dependency") && !streq(reason, "Weak Dependency")) ||
                    map_get(&groups, pkgs.v[i]->name);
        free(na);
    }
    depgraph_needed(g, needed);
    for (size_t i = 0; i < pkgs.n; i++) {
        if (!needed[i]) {
            vec_push(out, pkgs.v[i]);
        }
    }
    free(needed);
    return NULL;
}
