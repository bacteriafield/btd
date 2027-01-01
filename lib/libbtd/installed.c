#include "../../includes/internal.h"

#include "../../includes/deps.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include <solv/repo_write.h>

#define CACHE_FILE "installed.solv"
#define MAX_CACHE (256u << 20) // no rpmdb makes one this big

// What identifies the contents of an rpmdb, stored in the cache made from
// it. Sqlite increases the counter in the file's header with every change.
struct key {
    char format[16]; // changes when what is cached does
    uint64_t dev, ino, size, sec, nsec;
    uint8_t counter[8];
};
#define FORMAT "btd installed 4"

static bool read_key(const char *path, struct key *key) {
    memset(key, 0, sizeof(*key)); // it is compared as bytes
    memcpy(key->format, FORMAT, sizeof(FORMAT));
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    bool ok = fd >= 0 && fstat(fd, &st) == 0 && pread(fd, key->counter, 4, 24) == 4;
    if (ok) {
        key->dev = st.st_dev;
        key->ino = st.st_ino;
        key->size = (uint64_t)st.st_size;
        key->sec = (uint64_t)st.st_mtim.tv_sec;
        key->nsec = (uint64_t)st.st_mtim.tv_nsec;
    }
    if (fd >= 0) {
        close(fd);
    }
    return ok;
}

const char *installed_cache_dir(void) {
    if (geteuid() == 0) {
        return "/var/cache/btd";
    }
    const char *cache = getenv("XDG_CACHE_HOME"), *home = getenv("HOME");
    if (cache && *cache == '/') {
        return xasprintf("%s/btd", cache);
    }
    return home && *home == '/' ? xasprintf("%s/.cache/btd", home) : NULL;
}

// Reads the cache, if it is a file only this user could have written. It is
// copied to memory: a mapped file could still change, or shrink, under btd.
static uint8_t *read_cache(const char *path, size_t *len) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        return NULL;
    }
    struct stat st;
    uint8_t *data = NULL;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == geteuid() &&
        !(st.st_mode & (S_IWGRP | S_IWOTH)) && st.st_size > 0 && st.st_size < MAX_CACHE) {
        size_t size = (size_t)st.st_size, done = 0;
        data = xmalloc(size);
        for (ssize_t n; done < size && (n = read(fd, data + done, size - done)) != 0;) {
            if (n < 0 && errno != EINTR) {
                break;
            }
            done += n > 0 ? (size_t)n : 0;
        }
        *len = size;
        if (done < size) {
            free(data);
            data = NULL;
        }
    }
    close(fd);
    return data;
}

// Writes the cache so that it is either there whole or not at all.
static void write_cache(const char *dir, const char *data, size_t len) {
    if (!make_dirs(dir, 0755)) {
        return;
    }
    char *temp = xasprintf("%s/." CACHE_FILE ".XXXXXX", dir);
    int fd = mkostemp(temp, O_CLOEXEC); // only this user can read and write it
    if (fd < 0) {
        free(temp);
        return;
    }
    size_t done = 0;
    for (ssize_t n; done < len && ((n = write(fd, data + done, len - done)) >= 0 || errno == EINTR);) {
        done += n > 0 ? (size_t)n : 0;
    }
    char *path = xasprintf("%s/" CACHE_FILE, dir);
    bool ok = done == len && fdatasync(fd) == 0;
    if (close(fd) != 0 || !ok || rename(temp, path) != 0) {
        unlink(temp);
    }
    free(path);
    free(temp);
}

static Id dep_id(Pool *pool, const struct dep *d) {
    const char *name, *evr;
    const struct dep *lhs, *rhs;
    int flags = dep_parts(d, &name, &evr, &lhs, &rhs);
    if (flags > 7) {
        Id left = dep_id(pool, lhs);
        return pool_rel2id(pool, left, dep_id(pool, rhs), flags, 1);
    }
    Id id = pool_str2id(pool, name, 1);
    return flags ? pool_rel2id(pool, id, pool_str2id(pool, evr, 1), flags, 1) : id;
}

// Marks what only the scripts that installed a package needed: the solver
// lets that be removed. As in libsolv, other scripts needing it too is what
// counts, not a plain requirement next to it.
static void mark_install_only(Repodata *data, Id pkg, struct depgraph *deps, const rpmdeps *requires) {
    Queue only, removal;
    queue_init(&only);
    queue_init(&removal);
    for (size_t i = 0; i < requires->n; i++) {
        const struct rpmdep *d = &requires->v[i];
        const struct dep *dep =
            d->flags & (RPM_FOR_INSTALL | RPM_FOR_REMOVAL) && !has_prefix(d->name, "rpmlib(")
                ? dep_from_rpm(deps, d, DEP_REQUIRES)
                : NULL;
        if (dep) {
            queue_pushunique(d->flags & RPM_FOR_REMOVAL ? &removal : &only, dep_id(data->repo->pool, dep));
        }
    }
    for (int i = 0; i < only.count; i++) {
        bool needed = false;
        for (int k = 0; k < removal.count; k++) {
            needed |= removal.elements[k] == only.elements[i];
        }
        if (!needed) {
            repodata_add_idarray(data, pkg, SOLVABLE_PREREQ_IGNOREINST, only.elements[i]);
        }
    }
    queue_free(&only);
    queue_free(&removal);
}

static void add_package(Repo *repo, Repodata *data, struct depgraph *deps, const struct rpmpkg *p) {
    Pool *pool = repo->pool;
    Id id = repo_add_solvable(repo);
    Solvable *s = pool_id2solvable(pool, id);
    s->name = pool_str2id(pool, p->name, 1);
    s->evr = pool_str2id(pool, p->evr, 1);
    s->arch = pool_str2id(pool, p->arch, 1);
    s->vendor = *p->vendor ? pool_str2id(pool, p->vendor, 1) : 0;
    repodata_set_num(data, id, SOLVABLE_INSTALLSIZE, p->size);
    Offset *fields[DEP_COUNT] = {
        [DEP_PROVIDES] = &s->provides,       [DEP_REQUIRES] = &s->requires,
        [DEP_RECOMMENDS] = &s->recommends,   [DEP_SUGGESTS] = &s->suggests,
        [DEP_SUPPLEMENTS] = &s->supplements, [DEP_ENHANCES] = &s->enhances,
        [DEP_CONFLICTS] = &s->conflicts,     [DEP_OBSOLETES] = &s->obsoletes,
    };
    Queue ids, scripts;
    queue_init(&ids);
    queue_init(&scripts);
    for (int kind = 0; kind < DEP_COUNT; kind++) {
        queue_empty(&ids);
        for (size_t i = 0; i < p->deps[kind].n; i++) {
            const struct rpmdep *d = &p->deps[kind].v[i];
            if (has_prefix(d->name, "rpmlib(")) { // rpm's own features
                continue;
            }
            const struct dep *dep = dep_from_rpm(deps, d, kind);
            bool script =
                kind == DEP_REQUIRES && d->flags & (RPM_FOR_SCRIPTS | RPM_FOR_INSTALL | RPM_FOR_REMOVAL);
            if (dep) {
                queue_push(script ? &scripts : &ids, dep_id(pool, dep));
            }
        }
        // What scripts need goes after a marker, even when it is before it
        // too: the solver cleans up by that.
        if (kind == DEP_REQUIRES && scripts.count) {
            queue_push(&ids, SOLVABLE_PREREQMARKER);
            queue_insertn(&ids, ids.count, scripts.count, scripts.elements);
        }
        for (int i = 0; i < ids.count; i++) {
            *fields[kind] = repo_addid(repo, *fields[kind], ids.elements[i]);
        }
    }
    queue_free(&ids);
    queue_free(&scripts);
    mark_install_only(data, id, deps, &p->deps[DEP_REQUIRES]);
    Id *dirs = xcalloc(p->dirs.n + 1, sizeof(*dirs));
    for (size_t i = 0; i < p->dirs.n; i++) {
        dirs[i] = repodata_str2dir(data, p->dirs.v[i], 1);
    }
    for (size_t i = 0; i < p->files.n; i++) {
        repodata_add_dirstr(data, id, SOLVABLE_FILELIST, dirs[p->files.v[i].dir], p->files.v[i].base);
    }
    free(dirs);
}

// The .solv file of every installed package, in memory.
static err_t make_file(struct rpmdb *db, const struct key *key, char **data, size_t *len) {
    rpmpkgs all = {0};
    err_t err = rpmdb_all(db, RPM_DEPS | RPM_FILES, &all);
    if (err) {
        return err;
    }
    rpmpkgs_sort_installed(&all);
    Pool *pool = pool_create();
    pool_setdisttype(pool, DISTTYPE_RPM);
    Repo *repo = repo_create(pool, "@System");
    Repodata *attrs = repo_add_repodata(repo, 0);
    struct depgraph *deps = depgraph_new();
    for (size_t i = 0; i < all.n; i++) {
        add_package(repo, attrs, deps, all.v[i]);
    }
    repodata_internalize(attrs);
    FILE *out = open_memstream(data, len);
    Repowriter *writer = repowriter_create(repo);
    repowriter_set_userdata(writer, key, sizeof(*key));
    bool ok = out && repowriter_write(writer, out) == 0;
    repowriter_free(writer);
    pool_free(pool);
    return out && fclose(out) == 0 && ok ? NULL : "cannot write the installed packages";
}

err_t installed_load(const char *rpmdb_path, const char *cache_dir, struct solv **out) {
    // The key is read first: if the rpmdb changes from here on, the key read
    // at the end is another one. Opening fails while changes are still on
    // their way into the file, when its key says nothing.
    struct key key, after;
    bool known = read_key(rpmdb_path, &key);
    struct rpmdb *db;
    err_t err = rpmdb_open(rpmdb_path, &db);
    if (err) {
        return err;
    }
    size_t len;
    char *path = cache_dir && known ? xasprintf("%s/" CACHE_FILE, cache_dir) : NULL;
    uint8_t *cached = path ? read_cache(path, &len) : NULL;
    free(path);
    if (cached && !solv_parse(cached, len, out) && (*out)->userdata_len == sizeof(key) &&
        memcmp((*out)->userdata, &key, sizeof(key)) == 0) {
        rpmdb_close(db);
        return NULL;
    }
    char *data = NULL;
    err = make_file(db, &key, &data, &len);
    rpmdb_close(db);
    if (err || (err = solv_parse((const uint8_t *)data, len, out))) {
        return err;
    }
    // A change while it was being read could have been seen in part.
    if (cache_dir && known && read_key(rpmdb_path, &after) && memcmp(&key, &after, sizeof(key)) == 0) {
        write_cache(cache_dir, data, len);
    }
    return NULL;
}
