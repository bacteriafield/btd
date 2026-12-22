#include "../../includes/sack.h"

#include "../../includes/evr.h"
#include "../../includes/sha256.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define SYSTEM_CACHE "/var/cache/libdnf5"
// dnf5 would download metadata before using such a cache.
static const char STALE[] = "repository cache needs a refresh";

// Maps a file read-only. dnf5 replaces cache files by renaming new ones over
// them, so the mapping never changes under btd; it stays until btd exits.
static const uint8_t *map_file(const char *path, size_t *len) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd < 0) {
        return NULL;
    }
    void *p = MAP_FAILED;
    if (fstat(fd, &st) == 0 && st.st_size > 0) {
        *len = (size_t)st.st_size;
        p = mmap(NULL, *len, PROT_READ, MAP_PRIVATE | MAP_POPULATE, fd, 0);
    }
    close(fd);
    return p == MAP_FAILED ? NULL : p;
}

static bool later(struct timespec a, struct timespec b) {
    return a.tv_sec != b.tv_sec ? a.tv_sec > b.tv_sec : a.tv_nsec > b.tv_nsec;
}

// The metadata age is the primary file's: dnf5 touches it whenever it finds
// the cache still matches the repository.
static bool primary_mtime(const char *dir, struct timespec *mtime) {
    char *repodata = xasprintf("%s/repodata", dir);
    DIR *d = opendir(repodata);
    free(repodata);
    int found = 0;
    for (struct dirent *e; d && (e = readdir(d));) {
        struct stat st;
        if (strstr(e->d_name, "primary.xml") && fstatat(dirfd(d), e->d_name, &st, 0) == 0) {
            *mtime = st.st_mtim;
            found++;
        }
    }
    if (d) {
        closedir(d);
    }
    return found == 1;
}

// Checks that a repository cache directory is one dnf5 would use as is (not
// expired, made from the current repomd.xml) and parses its solv file.
static err_t open_cache(const char *dir, const struct repoconf *r, int64_t expire, bool check_age,
                        struct solv **out) {
    size_t len;
    char *repomd = read_file(xasprintf("%s/repodata/repomd.xml", dir), &len);
    if (!repomd) {
        return STALE;
    }
    if (strstr(repomd, "type=\"modules\"")) { // needs module filtering
        return ERR_UNSUPPORTED;
    }
    struct stat st;
    if (stat(xasprintf("%s/attrs/expired", dir), &st) == 0) { // dnf clean expire-cache
        return STALE;
    }
    struct timespec now, primary;
    clock_gettime(CLOCK_REALTIME, &now);
    if (!primary_mtime(dir, &primary) || (expire >= 0 && now.tv_sec - primary.tv_sec >= expire) ||
        (check_age && stat(r->file, &st) == 0 && later(st.st_mtim, primary))) {
        return STALE;
    }

    const uint8_t *data = map_file(xasprintf("%s/solv/%s.solv", dir, r->id), &len);
    if (!data) {
        return STALE;
    }
    err_t err = solv_parse(data, len, out);
    if (err) {
        return err;
    }
    // dnf5 stores in the solv file the checksum of the repomd.xml it was
    // made from: "\0dnf", "\0001.0", a library version (8 bytes), then the
    // SHA-256 of "H000" and repomd.xml.
    struct sha256 h;
    uint8_t sum[SHA256_SIZE];
    sha256_init(&h);
    sha256_add(&h, "H000", 4);
    sha256_add(&h, repomd, strlen(repomd));
    sha256_final(&h, sum);
    free(repomd);
    const struct solv *f = *out;
    if (f->userdata_len != 48 || memcmp(f->userdata, "\0dnf\0001.0", 8) != 0 ||
        memcmp(f->userdata + 16, sum, SHA256_SIZE) != 0) {
        return STALE;
    }
    return NULL;
}

struct loader {
    const struct dnfconf *conf;
    struct repo *repo;
    pthread_t thread;
    err_t err;
    bool stale;
};

// Finds a usable cache of a repository: the user's own first, then the
// system one, as dnf5 does (it clones a fresh system cache). root only uses
// the system one.
static void *load_repo(void *arg) {
    struct loader *l = arg;
    const struct repoconf *r = l->repo->conf;
    char *name;
    int64_t expire;
    bool check_age;
    if ((l->err = dnfconf_cache_name(l->conf, r, &name)) || (l->err = dnfconf_expire(l->conf, r, &expire)) ||
        (l->err = parse_bool(map_str(&l->conf->main, "check_config_file_age"), true, &check_age))) {
        return NULL;
    }
    l->err = STALE;
    if (geteuid() != 0) {
        const char *cache = getenv("XDG_CACHE_HOME"), *home = getenv("HOME");
        char *dir = cache && *cache ? xasprintf("%s/libdnf5/%s", cache, name)
                                    : xasprintf("%s/.cache/libdnf5/%s", home ? home : "", name);
        l->err = open_cache(dir, r, expire, check_age, &l->repo->file);
    }
    if (l->err) {
        l->err = open_cache(xasprintf(SYSTEM_CACHE "/%s", name), r, expire, check_age, &l->repo->file);
    }
    if (l->err) {
        l->stale = l->err == STALE;
        l->err = errf("%s: %s", r->id, l->err);
    }
    return NULL;
}

err_t sack_open(struct sack *s) {
    err_t err = rpmdb_open(RPMDB_PATH, &s->db);
    return err ? err : dnfconf_load(s->db, &s->conf);
}

err_t sack_load(struct sack *s) {
    err_t err = sack_open(s);
    if (err || (err = dnfconf_check(&s->conf))) {
        return err;
    }
    for (size_t i = 0; i < s->conf.repos.n; i++) {
        if (s->conf.repos.v[i].enabled) {
            vec_push(&s->repos, (struct repo){.conf = &s->conf.repos.v[i]});
        }
    }
    struct loader *loaders = xcalloc(s->repos.n, sizeof(*loaders));
    for (size_t i = 0; i < s->repos.n; i++) {
        struct loader *l = &loaders[i];
        *l = (struct loader){.conf = &s->conf, .repo = &s->repos.v[i]};
        if (pthread_create(&l->thread, NULL, load_repo, l) != 0) {
            load_repo(l);
            l->thread = 0;
        }
    }
    s->stale = true;
    for (size_t i = 0; i < s->repos.n; i++) {
        if (loaders[i].thread) {
            pthread_join(loaders[i].thread, NULL);
        }
        err = err ? err : loaders[i].err;
        s->stale &= !loaders[i].err || loaders[i].stale;
    }
    s->stale &= err != NULL;
    free(loaders);
    return err;
}

// ---- Package attributes ----

static const char *or_empty(const char *s) {
    return s ? s : "";
}

const char *pkg_name(struct pkg p) {
    return p.rpm ? p.rpm->name : solv_str(p.repo->file, p.s->name);
}

const char *pkg_evr(struct pkg p) {
    return p.rpm ? p.rpm->evr : solv_str(p.repo->file, p.s->evr);
}

const char *pkg_arch(struct pkg p) {
    return p.rpm ? p.rpm->arch : solv_str(p.repo->file, p.s->arch);
}

const char *pkg_vendor(struct pkg p) {
    return p.rpm ? p.rpm->vendor : solv_str(p.repo->file, p.s->vendor);
}

const char *pkg_summary(struct pkg p) {
    return p.rpm ? or_empty(p.rpm->summary) : solv_lookup_str(p.repo->file, p.s, ATTR_SUMMARY);
}

const char *pkg_description(struct pkg p) {
    return p.rpm ? or_empty(p.rpm->description) : solv_lookup_str(p.repo->file, p.s, ATTR_DESCRIPTION);
}

const char *pkg_url(struct pkg p) {
    return p.rpm ? or_empty(p.rpm->url) : solv_lookup_str(p.repo->file, p.s, ATTR_URL);
}

const char *pkg_license(struct pkg p) {
    return p.rpm ? or_empty(p.rpm->license) : solv_lookup_str(p.repo->file, p.s, ATTR_LICENSE);
}

uint64_t pkg_install_size(struct pkg p) {
    return p.rpm ? p.rpm->size : solv_lookup_num(p.repo->file, p.s, ATTR_INSTALLSIZE);
}

uint64_t pkg_download_size(struct pkg p) {
    return p.rpm ? 0 : solv_lookup_num(p.repo->file, p.s, ATTR_DOWNLOADSIZE);
}

// The cache stores the source rpm's name in pieces; a flag instead of a name
// or a version means "same as the package's".
const char *pkg_source(struct pkg p) {
    if (p.rpm) {
        return p.rpm->source;
    }
    const struct solv *f = p.repo->file;
    const char *name =
        solv_lookup_void(f, p.s, ATTR_SOURCENAME) ? pkg_name(p) : solv_lookup_str(f, p.s, ATTR_SOURCENAME);
    const char *arch = solv_lookup_str(f, p.s, ATTR_SOURCEARCH);
    if (!*name || (!streq(arch, "src") && !streq(arch, "nosrc"))) {
        return name;
    }
    const char *evr = solv_lookup_void(f, p.s, ATTR_SOURCEEVR) ? evr_no_epoch(pkg_evr(p))
                                                               : solv_lookup_str(f, p.s, ATTR_SOURCEEVR);
    return xasprintf("%s%s%s.%s.rpm", name, *evr ? "-" : "", evr, arch);
}

const char *pkg_repo(struct sack *s, struct pkg p) {
    if (!p.rpm) {
        return p.repo->conf->id;
    }
    if (!s->has_from_repo) {
        s->has_from_repo = true;
        state_read("nevras.toml", "from_repo", &s->from_repo); // without it, all are unknown
    }
    char *nevra = pkg_nevra(p);
    const char *repo = map_str(&s->from_repo, nevra);
    free(nevra);
    return *repo ? repo : "<unknown>";
}

char *pkg_nevra(struct pkg p) {
    return xasprintf("%s-%s.%s", pkg_name(p), pkg_evr(p), pkg_arch(p));
}

bool pkg_is_source(struct pkg p) {
    const char *arch = pkg_arch(p);
    return streq(arch, "src") || streq(arch, "nosrc");
}

int pkg_cmp(const struct pkg *a, const struct pkg *b) {
    int c = strcmp(pkg_name(*a), pkg_name(*b));
    c = c ? c : evr_cmp(pkg_evr(*a), pkg_evr(*b));
    return c ? c : strcmp(pkg_arch(*a), pkg_arch(*b));
}

// Packages that compare equal (the same one in two repositories) keep their
// order: the arrays hold them in repository order, and so do addresses.
static int cmp_pkg(const void *a, const void *b) {
    const struct pkg *x = a, *y = b;
    int c = pkg_cmp(x, y);
    if (c || x->rpm || y->rpm) {
        return c;
    }
    return x->repo != y->repo ? (x->repo < y->repo ? -1 : 1) : x->s < y->s ? -1 : x->s > y->s;
}

void pkgs_sort(pkgs *list) {
    if (list->n > 1) {
        qsort(list->v, list->n, sizeof(*list->v), cmp_pkg);
    }
}

// ---- Queries ----

void sack_each(const struct sack *s, bool (*fn)(void *arg, struct pkg p), void *arg) {
    for (size_t r = 0; r < s->repos.n; r++) {
        const struct repo *repo = &s->repos.v[r];
        for (uint32_t i = 0; i < repo->file->npkgs; i++) {
            struct pkg p = {.repo = repo, .s = &repo->file->pkgs[i]};
            if (!pkg_is_source(p) && !fn(arg, p)) {
                return;
            }
        }
    }
}

err_t sack_installed(struct sack *s, enum rpm_fields fields, pkgs *out) {
    rpmpkgs all = {0};
    err_t err = rpmdb_all(s->db, fields, &all);
    for (size_t i = 0; !err && i < all.n; i++) {
        vec_push(out, (struct pkg){.rpm = all.v[i]});
    }
    free(all.v);
    return err;
}

struct search {
    const strvec *patterns; // plain terms, or "*term*" globs
    const char *basearch;
    struct map best; // name -> index in out, plus 1
    pkgs *out;
};

static int arch_rank(const char *arch, const char *basearch) {
    return streq(arch, basearch) ? 0 : streq(arch, "noarch") ? 1 : 2;
}

// Whether p beats cur as the one entry shown for a name: the higher version,
// then the system's architecture over noarch over others (multilib), then
// the higher priority repository.
static bool better(struct pkg p, struct pkg cur, const char *basearch) {
    int c = evr_cmp(pkg_evr(p), pkg_evr(cur));
    if (c) {
        return c > 0;
    }
    int a = arch_rank(pkg_arch(p), basearch), b = arch_rank(pkg_arch(cur), basearch);
    return a != b ? a < b : p.repo->conf->priority < cur.repo->conf->priority;
}

static bool is_glob(const char *s) {
    return strpbrk(s, "*?[") != NULL;
}

static bool search_pkg(void *arg, struct pkg p) {
    struct search *s = arg;
    const char *name = pkg_name(p);
    bool match = false;
    for (size_t i = 0; i < s->patterns->n && !match; i++) {
        const char *pattern = s->patterns->v[i];
        match =
            is_glob(pattern) ? fnmatch(pattern, name, FNM_CASEFOLD) == 0 : strcasestr(name, pattern) != NULL;
    }
    if (match) {
        union mapval *v = map_put(&s->best, name);
        if (!v->u) {
            vec_push(s->out, p);
            v->u = s->out->n;
        } else if (better(p, s->out->v[v->u - 1], s->basearch)) {
            s->out->v[v->u - 1] = p;
        }
    }
    return true;
}

void sack_search(const struct sack *s, const strvec *terms, pkgs *out) {
    strvec patterns = {0};
    for (size_t i = 0; i < terms->n; i++) {
        vec_push(&patterns, is_glob(terms->v[i]) ? xasprintf("*%s*", terms->v[i]) : terms->v[i]);
    }
    struct search search = {
        .patterns = &patterns, .basearch = map_str(&s->conf.vars, "basearch"), .out = out};
    sack_each(s, search_pkg, &search);
    pkgs_sort(out);
    free(search.best.slots);
}

struct provided {
    const char *spec;
    bool names_only, found;
    u32vec deps;
};

// Whether spec names a package: name, name.arch, name-version,
// name-version-release or name-version-release.arch, the version with or
// without its epoch.
static bool names_package(const char *spec, struct pkg p) {
    const char *name = pkg_name(p);
    size_t n = strlen(name);
    if (strncmp(spec, name, n) != 0) {
        return false;
    }
    const char *rest = spec + n, *arch = pkg_arch(p);
    if (!*rest || (*rest == '.' && streq(rest + 1, arch))) {
        return true;
    }
    if (*rest++ != '-') {
        return false;
    }
    rest += has_prefix(rest, "0:") ? 2 : 0; // the cache leaves out an epoch of 0
    const char *evr = pkg_evr(p), *vr = evr_no_epoch(evr);
    const char *forms[] = {evr, vr};
    for (size_t i = 0; i < COUNT(forms); i++) {
        size_t full = strlen(forms[i]), version = strcspn(forms[i], "-");
        if (strncmp(rest, forms[i], full) == 0 &&
            (!rest[full] || (rest[full] == '.' && streq(rest + full + 1, arch)))) {
            return true;
        }
        if (strlen(rest) == version && strncmp(rest, forms[i], version) == 0) {
            return true;
        }
    }
    return false;
}

static bool provided_pkg(void *arg, struct pkg p) {
    struct provided *want = arg;
    if (want->names_only) {
        want->found = names_package(want->spec, p);
        return !want->found;
    }
    solv_lookup_deps(p.repo->file, p.s, ATTR_PROVIDES, &want->deps);
    for (size_t i = 0; i < want->deps.n && !want->found; i++) {
        want->found = streq(solv_dep_name(p.repo->file, want->deps.v[i]), want->spec);
    }
    return !want->found;
}

err_t sack_provided(const struct sack *s, const char *spec, bool *provided) {
    if (!*spec || strpbrk(spec, "*?[] <>=")) {
        return ERR_UNSUPPORTED;
    }
    // Every package provides its own name: check names first, it is cheap.
    struct provided want = {.spec = spec, .names_only = true};
    sack_each(s, provided_pkg, &want);
    if (!want.found) {
        want.names_only = false;
        sack_each(s, provided_pkg, &want);
        free(want.deps.v);
    }
    *provided = want.found;
    return NULL;
}

// ---- list and info ----

struct matcher {
    const strvec *specs;
    bool *matched; // per spec
};

static bool match_name(void *arg, const char *name) {
    const struct matcher *m = arg;
    bool found = m->specs->n == 0;
    for (size_t i = 0; i < m->specs->n; i++) {
        const char *spec = m->specs->v[i];
        if (strpbrk(spec, "*?") ? fnmatch(spec, name, FNM_CASEFOLD) == 0 : strcasecmp(spec, name) == 0) {
            m->matched[i] = found = true;
        }
    }
    return found;
}

struct candidates {
    struct matcher *matcher;
    pkgs list;
};

static bool add_candidate(void *arg, struct pkg p) {
    struct candidates *c = arg;
    if (match_name(c->matcher, pkg_name(p))) {
        vec_push(&c->list, p);
    }
    return true;
}

// The best known package of each name and arch.
static union mapval *by_na(struct map *m, struct pkg p, struct strbuf *key) {
    key->n = 0;
    sb_addf(key, "%s.%s", pkg_name(p), pkg_arch(p));
    union mapval *v = map_get(m, key->s);
    return v ? v : map_put(m, xstrdup(key->s));
}

// Filters the available packages like dnf5: keep the highest priority
// repositories, then the latest version, per name and arch; then, unless
// every available package is wanted, drop those not newer than the installed
// package of the same name and arch.
static void latest(const pkgs *candidates, const pkgs *installed, enum show show, pkgs *out) {
    struct map best = {0}, current = {0};
    struct strbuf key = {0};
    for (size_t i = 0; i < candidates->n; i++) {
        struct pkg p = candidates->v[i];
        union mapval *v = by_na(&best, p, &key);
        const struct pkg *b = v->u ? &candidates->v[v->u - 1] : NULL;
        int prio = p.repo->conf->priority;
        if (!b || prio < b->repo->conf->priority ||
            (prio == b->repo->conf->priority && evr_cmp(pkg_evr(p), pkg_evr(*b)) > 0)) {
            v->u = i + 1;
        }
    }
    for (size_t i = 0; i < installed->n; i++) {
        union mapval *v = by_na(&current, installed->v[i], &key);
        if (!v->u || evr_cmp(pkg_evr(installed->v[i]), pkg_evr(installed->v[v->u - 1])) > 0) {
            v->u = i + 1;
        }
    }
    for (size_t i = 0; i < candidates->n; i++) {
        struct pkg p = candidates->v[i], b = candidates->v[by_na(&best, p, &key)->u - 1];
        if (p.repo->conf->priority != b.repo->conf->priority || evr_cmp(pkg_evr(p), pkg_evr(b)) != 0) {
            continue;
        }
        size_t have = by_na(&current, p, &key)->u;
        bool newer = !have || evr_cmp(pkg_evr(p), pkg_evr(installed->v[have - 1])) > 0;
        if (show == SHOW_AVAILABLE || (newer && (have || show != SHOW_UPGRADES))) {
            vec_push(out, p);
        }
    }
    free(key.s);
}

err_t sack_list(struct sack *s, const strvec *specs, enum show show, enum rpm_fields fields,
                struct listing *out) {
    for (size_t i = 0; i < specs->n; i++) {
        // dnf5 tries name.arch and [epoch:]name-version-release.arch forms
        // before the plain name; those need a dot or a colon.
        if (!*specs->v[i] || strpbrk(specs->v[i], ".:/[]\\ \t")) {
            return ERR_UNSUPPORTED;
        }
    }
    struct matcher m = {.specs = specs, .matched = xcalloc(specs->n, sizeof(bool))};
    err_t err;
    if (!specs->n) {
        err = sack_installed(s, fields, &out->all_installed);
    } else {
        u32vec hnums = {0};
        err = rpmdb_find(s->db, "Name", match_name, &m, &hnums);
        for (size_t i = 0; !err && i < hnums.n; i++) {
            struct rpmpkg *p;
            err = rpmdb_package(s->db, hnums.v[i], fields, &p);
            if (!err && !streq(p->name, "gpg-pubkey")) { // a signing key, not a package
                vec_push(&out->all_installed, (struct pkg){.rpm = p});
            }
        }
    }
    if (err) {
        return err;
    }

    struct candidates c = {.matcher = &m};
    if (show != SHOW_INSTALLED) {
        sack_each(s, add_candidate, &c);
        latest(&c.list, &out->all_installed, show, &out->available);
        free(c.list.v);
    }
    if (show == SHOW_ALL || show == SHOW_INSTALLED) {
        for (size_t i = 0; i < out->all_installed.n; i++) {
            vec_push(&out->installed, out->all_installed.v[i]);
        }
    }
    for (size_t i = 0; i < specs->n; i++) {
        if (!m.matched[i]) {
            // When the name matches nothing, dnf5 goes on to name-version
            // forms and globs over whole NEVRAs.
            if (strpbrk(specs->v[i], "-*?")) {
                return ERR_UNSUPPORTED;
            }
            vec_push(&out->unmatched, specs->v[i]);
        }
    }
    free(m.matched);
    strvec_sort(&out->unmatched);
    strvec_uniq(&out->unmatched);
    pkgs_sort(&out->installed);
    pkgs_sort(&out->available);
    return NULL;
}

struct obsoleters {
    const struct map *installed; // name -> pkg
    u32vec deps;
    pkgs *out;
};

static bool add_obsoleter(void *arg, struct pkg p) {
    struct obsoleters *o = arg;
    const struct solv *f = p.repo->file;
    solv_lookup_deps(f, p.s, ATTR_OBSOLETES, &o->deps);
    for (size_t i = 0; i < o->deps.n; i++) {
        const union mapval *v = map_get(o->installed, solv_dep_name(f, o->deps.v[i]));
        if (!v || streq(pkg_name(p), pkg_name(*(const struct pkg *)v->p))) {
            continue;
        }
        const struct pkg *old = v->p;
        const struct solv_rel *rel = solv_rel(f, o->deps.v[i]);
        if (!rel || evr_match(REL_EQ, pkg_evr(*old), rel->flags, solv_str(f, rel->evr))) {
            vec_push(o->out, p);
            vec_push(o->out, *old);
        }
    }
    return true;
}

err_t sack_obsoletes(struct sack *s, const pkgs *installed, pkgs *out) {
    struct map names = {0};
    for (size_t i = 0; i < installed->n; i++) {
        map_put(&names, pkg_name(installed->v[i]))->p = &installed->v[i];
    }
    struct obsoleters o = {.installed = &names, .out = out};
    sack_each(s, add_obsoleter, &o);
    free(o.deps.v);
    free(names.slots);
    return NULL;
}

err_t sack_already_installed(struct sack *s, const strvec *names, pkgs *out) {
    bool best;
    struct map reasons = {0};
    err_t err = parse_bool(map_str(&s->conf.main, "best"), true, &best);
    if (err || best) {
        return ERR_UNSUPPORTED;
    }
    if ((err = state_read("packages.toml", "reason", &reasons))) {
        return err;
    }
    for (size_t i = 0; i < names->n; i++) {
        // Only plain names: dnf5 reads specs with a dot or colon as
        // name.arch or a NEVRA first, and handles globs, paths and rich
        // dependencies differently.
        u32vec hnums = {0};
        if (!*names->v[i] || strpbrk(names->v[i], ".:/*?[]()<>=, \t")) {
            return ERR_UNSUPPORTED;
        }
        if ((err = rpmdb_find_key(s->db, "Name", names->v[i], &hnums))) {
            return err;
        }
        if (!hnums.n) { // not installed: a real install
            return ERR_UNSUPPORTED;
        }
        for (size_t h = 0; h < hnums.n; h++) {
            struct rpmpkg *p;
            if ((err = rpmdb_package(s->db, hnums.v[h], RPM_BASIC, &p))) {
                return err;
            }
            if (!*map_str(&reasons, xasprintf("%s.%s", p->name, p->arch))) {
                return ERR_UNSUPPORTED;
            }
            vec_push(out, (struct pkg){.rpm = p});
        }
    }
    return NULL;
}
