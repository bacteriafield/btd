// Entry points for the tests of the dependency graph.
#include "../../includes/deps.h"

#include <stdio.h>
#include <stdlib.h>

struct builder {
    struct depgraph *g;
    size_t n;
};

struct builder *ut_graph_new(void);
err_t ut_graph_add(struct builder *b, const char *name, const char *provides, const char *requires_,
                   const char *recommends, const char *supplements);
void ut_graph_own(struct builder *b, const char *path, uint32_t index);
const char *ut_graph_unneeded(struct builder *b, const char *user);
const char *ut_graph_leaves(struct builder *b);
const char *ut_parse_rich(const char *s);
const char *ut_sort_installed(const char *packages);
err_t ut_unneeded(char **out);

struct builder *ut_graph_new(void) {
    struct builder *b = xcalloc(1, sizeof(*b));
    b->g = depgraph_new();
    return b;
}

// One dependency per line: "name", "name >= version" or a rich one.
static rpmdeps parse_deps(const char *text) {
    rpmdeps out = {0};
    strvec lines = split(text, "\n");
    for (size_t i = 0; i < lines.n; i++) {
        struct rpmdep d = {.name = lines.v[i], .version = ""};
        strvec words = split(lines.v[i], " ");
        if (*lines.v[i] != '(' && words.n == 3) {
            d.name = words.v[0];
            d.version = words.v[2];
            d.flags = (strchr(words.v[1], '<') ? RPM_LESS : 0u) | (strchr(words.v[1], '=') ? RPM_EQUAL : 0u) |
                      (strchr(words.v[1], '>') ? RPM_GREATER : 0u);
        }
        vec_push(&out, d);
    }
    return out;
}

err_t ut_graph_add(struct builder *b, const char *name, const char *provides, const char *requires_,
                   const char *recommends, const char *supplements) {
    struct rpmpkg p = {.name = xstrdup(name), .version = "1", .release = "1", .arch = "noarch", .evr = "1-1"};
    p.deps[DEP_PROVIDES] = parse_deps(provides);
    p.deps[DEP_REQUIRES] = parse_deps(requires_);
    p.deps[DEP_RECOMMENDS] = parse_deps(recommends);
    p.deps[DEP_SUPPLEMENTS] = parse_deps(supplements);
    uint32_t index;
    b->n++;
    return depgraph_add(b->g, &p, &index);
}

void ut_graph_own(struct builder *b, const char *path, uint32_t index) {
    depgraph_own(b->g, xstrdup(path), index);
}

// user has a '1' for every package installed on purpose, in order; the
// answer has a '1' for every unneeded one.
const char *ut_graph_unneeded(struct builder *b, const char *user) {
    bool *needed = xcalloc(b->n, sizeof(bool));
    for (size_t i = 0; i < b->n; i++) {
        needed[i] = user[i] == '1';
    }
    depgraph_needed(b->g, needed);
    struct strbuf out = {0};
    for (size_t i = 0; i < b->n; i++) {
        sb_addc(&out, needed[i] ? '0' : '1');
    }
    return sb_str(&out);
}

static void add_group(void *arg, const uint32_t *members, size_t n) {
    struct strbuf *out = arg;
    for (size_t i = 0; i < n; i++) {
        sb_addf(out, i ? "+%u" : "%u", members[i]);
    }
    sb_addc(out, ' ');
}

const char *ut_graph_leaves(struct builder *b) {
    struct strbuf out = {0};
    depgraph_leaves(b->g, true, add_group, &out);
    return sb_str(&out);
}

const char *ut_parse_rich(const char *s) {
    const struct dep *d = dep_parse_rich(depgraph_new(), s);
    return d ? dep_str(d) : "";
}

// packages: words "name:evr:arch:hnum"; the answer: the same words, sorted
// as installed packages are.
const char *ut_sort_installed(const char *packages) {
    strvec words = split(packages, " ");
    rpmpkgs pkgs = {0};
    for (size_t i = 0; i < words.n; i++) {
        strvec f = split(words.v[i], ":");
        struct rpmpkg *p = xcalloc(1, sizeof(*p));
        *p = (struct rpmpkg){.name = f.v[0], .evr = f.v[1], .arch = f.v[2], .hnum = (uint32_t)atol(f.v[3])};
        vec_push(&pkgs, p);
    }
    rpmpkgs_sort_installed(&pkgs);
    struct strbuf out = {0};
    for (size_t i = 0; i < pkgs.n; i++) {
        const struct rpmpkg *p = pkgs.v[i];
        sb_addf(&out, "%s%s:%s:%s:%u", i ? " " : "", p->name, p->evr, p->arch, p->hnum);
    }
    return sb_str(&out);
}

err_t ut_unneeded(char **out) {
    struct rpmdb *db;
    rpmpkgs pkgs = {0};
    struct strbuf b = {0};
    err_t err = rpmdb_open(RPMDB_PATH, &db);
    if (err || (err = deps_unneeded(db, &pkgs))) {
        return err;
    }
    for (size_t i = 0; i < pkgs.n; i++) {
        sb_addf(&b, "%s\n", rpmpkg_nevra(pkgs.v[i]));
    }
    *out = sb_str(&b);
    return NULL;
}
