// What the parts of libbtd share. Only for lib/libbtd/ and its tests: btd uses
// the interface in libbtd.h, and does not know libsolv.
#pragma once

#include "libbtd.h"

#include <solv/pool.h>
#include <solv/repo.h>

// ---- installed.c ----

// The installed packages as a parsed .solv file: from the cache when it is
// of this very rpmdb, else from the rpmdb, caching it for the next time.
// A cache that cannot be written is not an error.
err_t installed_load(const char *rpmdb_path, const char *cache_dir, struct solv **out);
// Where the cache goes: /var/cache/btd for root, the user's own otherwise;
// NULL when there is no place for it.
const char *installed_cache_dir(void);

// ---- universe.c ----

// What to build a pool from, and for.
struct scope {
    struct solv *const *files; // the installed packages, then the repositories
    size_t nfiles;
    const strvec *names;    // the packages asked for
    const strvec *provides; // capabilities the planner looks at
    const strvec *paths;    // files whose owners it needs to know
};

// Where a package in the pool comes from.
struct origin {
    uint32_t file, pkg;
};

struct universe {
    Pool *pool;             // with its index of provides made
    Repo **repos;           // one per file
    struct origin *origins; // by solvable id
    Map owners;             // the packages owning one of the scope's paths
};

// Fills a pool with every package the solver could look at: the installed
// ones, those asked for, and whatever can update, obsolete, satisfy or
// supplement one of them, and so on. Versions are not looked at, so it
// holds more than needed, never less.
void universe_build(const struct scope *scope, const char *arch, struct universe *out);
