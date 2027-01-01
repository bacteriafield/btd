// What the parts of libbtd share.
#pragma once

#include "../../includes/libbtd.h"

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
