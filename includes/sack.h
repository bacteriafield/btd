// Answers package queries from the same data dnf5 uses, without loading its
// library: the enabled repositories from dnf5's own solv cache and the
// installed packages from the rpmdb.
//
// dnf5 spends most of a query starting up, loading plugins, checking every
// repository and loading all of them into memory before it looks at a single
// package. btd only reads the files, in parallel, and only decodes the
// attributes of the packages a query matches.
//
// This path is only taken when it sees what dnf5 would: every enabled
// repository has a valid, unexpired cache, and the configuration uses nothing
// btd does not model (excludes, modules, versionlock...). Otherwise loading
// fails, and the caller runs dnf5, which also refreshes the cache for the
// next time.
#pragma once

#include "dnfconf.h"
#include "solv.h"

struct repo {
    const struct repoconf *conf;
    struct solv *file;
};

// A package: available in a repository, or installed when repo is NULL.
struct pkg {
    const struct repo *repo;
    const struct solvable *s;
    const struct rpmpkg *rpm;
};
typedef vec(struct pkg) pkgs;

struct sack {
    struct rpmdb *db;
    struct dnfconf conf;
    vec(struct repo) repos; // the enabled ones
    struct map from_repo;   // installed NEVRA -> the repository it came from
    bool has_from_repo;
    bool stale; // loading failed only because a cache is missing or old
};

// Reads the configuration and opens the rpmdb.
err_t sack_open(struct sack *s);
// Reads the cache of every enabled repository too.
err_t sack_load(struct sack *s);

const char *pkg_name(struct pkg p);
const char *pkg_evr(struct pkg p); // "[epoch:]version-release", no epoch when 0
const char *pkg_arch(struct pkg p);
const char *pkg_vendor(struct pkg p);
const char *pkg_summary(struct pkg p);
const char *pkg_description(struct pkg p);
const char *pkg_url(struct pkg p);
const char *pkg_license(struct pkg p);
const char *pkg_source(struct pkg p); // the source rpm's file name
uint64_t pkg_install_size(struct pkg p);
uint64_t pkg_download_size(struct pkg p); // 0 when installed
// The id of its repository; for an installed package, the one dnf5 recorded
// it was installed from, or "<unknown>".
const char *pkg_repo(struct sack *s, struct pkg p);
char *pkg_nevra(struct pkg p); // name-[epoch:]version-release.arch
bool pkg_is_source(struct pkg p);
int pkg_cmp(const struct pkg *a, const struct pkg *b); // by name, evr, arch
void pkgs_sort(pkgs *list);

// Calls fn with every package of the enabled repositories but source ones,
// until it returns false.
void sack_each(const struct sack *s, bool (*fn)(void *arg, struct pkg p), void *arg);
err_t sack_installed(struct sack *s, enum rpm_fields fields, pkgs *out);

// The packages whose name contains one of terms (a glob when it has glob
// characters) in any case, in their latest version, one per name, sorted by
// name.
void sack_search(const struct sack *s, const strvec *terms, pkgs *out);

// Whether an enabled repository has a package that spec is about: its name,
// with a version or an arch or not, or a capability such as pkgconfig(gtk4).
// Comparisons and globs are not supported.
err_t sack_provided(const struct sack *s, const char *spec, bool *provided);

// What list and info show.
enum show {
    SHOW_ALL, // installed packages, and available ones that are newer
    SHOW_INSTALLED,
    SHOW_AVAILABLE,
    SHOW_UPGRADES,
};

struct listing {
    pkgs installed, available;
    strvec unmatched;   // specs that matched no package, sorted
    pkgs all_installed; // every installed package matching the specs, even
                        // when only available ones are shown
};

// Resolves package specs like dnf5 list and info: package names, possibly
// globs with * and ?, matched case-insensitively; none means every package.
// Other spec forms (name-version, name.arch, file paths...) are not
// supported.
err_t sack_list(struct sack *s, const strvec *specs, enum show show, enum rpm_fields fields,
                struct listing *out);

// The available packages that obsolete installed ones, as (new, old) pairs
// one after the other.
err_t sack_obsoletes(struct sack *s, const pkgs *installed, pkgs *out);

// Checks whether installing names would change nothing, and gives the
// installed packages dnf5 then reports as already installed. That is the
// case when every name is an installed package, best is off (with it on,
// they would be upgraded), and dnf5 recorded why each one is installed (it
// adopts the others as user-installed, which is a change).
err_t sack_already_installed(struct sack *s, const strvec *names, pkgs *out);
