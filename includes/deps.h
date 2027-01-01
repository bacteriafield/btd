// The dependencies between installed packages: which ones nothing needs
// anymore (autoremove), and which ones nothing requires (leaves).
//
// A package is no longer needed when it cannot be reached from the packages
// installed on purpose by following, from every reached package:
//
//   - its Requires and Recommends, to every installed package that provides
//     them (a name, a versioned capability, or a file);
//   - rich dependencies such as "(a if b)" or "(a or b)", turned into lists
//     of alternatives first;
//
// and by adding, until nothing changes, every package whose Supplements can
// be satisfied by the reached packages (the reverse weak dependency langpacks
// and plugins use).
#pragma once

#include "rpmdb.h"

// A dependency: a plain capability name, a name with a version comparison
// (flags REL_GT, REL_EQ and REL_LT), or two dependencies joined by an
// operator (flags from REL_AND on; lhs and rhs).
struct dep;

struct depgraph;

struct depgraph *depgraph_new(void);
// Adds a package and returns its index. provides, requires... come from
// p->deps; ERR_UNSUPPORTED means it uses something btd does not model.
err_t depgraph_add(struct depgraph *g, const struct rpmpkg *p, uint32_t *index);
// The file paths the packages' dependencies name, sorted.
strvec depgraph_files(const struct depgraph *g);
// Says that package index owns a file.
void depgraph_own(struct depgraph *g, const char *path, uint32_t index);

// Sets needed[i] for every package reached from those it is already set for.
void depgraph_needed(struct depgraph *g, bool *needed);

// Groups of packages that no package outside the group requires, or
// recommends when weak is set: a single package, or several that depend on
// each other. A dependency that several installed packages satisfy counts for
// none of them, because any one could go. Calls fn with the members of each.
void depgraph_leaves(struct depgraph *g, bool weak, void (*fn)(void *arg, const uint32_t *members, size_t n),
                     void *arg);

// Parses a rich dependency such as "(a >= 1 or (b if c))"; NULL when it is
// malformed. A single dependency in parentheses is fine too.
const struct dep *dep_parse_rich(struct depgraph *g, const char *s);
char *dep_str(const struct dep *d);
// A dependency as an rpm header has it; NULL for a malformed rich one, which
// dnf5 ignores.
const struct dep *dep_from_rpm(struct depgraph *g, const struct rpmdep *r, enum rpm_dep kind);
// What a dependency is made of: returns its flags and gives either its name
// and evr, or its two sides.
int dep_parts(const struct dep *d, const char **name, const char **evr, const struct dep **lhs,
              const struct dep **rhs);

// Sorts installed packages in the order dnf5 prints them: by name, then by
// their number in the rpmdb, as libsolv numbers them.
void rpmpkgs_sort_installed(rpmpkgs *pkgs);
// Every installed package in a graph with its file owners, in that order.
err_t depgraph_load(struct rpmdb *db, struct depgraph **g, rpmpkgs *pkgs);
// The packages dnf5 autoremove would remove, sorted.
err_t deps_unneeded(struct rpmdb *db, rpmpkgs *out);
// The names of the packages installed with a comps group, as the keys of a
// map.
err_t group_packages(struct map *names);
