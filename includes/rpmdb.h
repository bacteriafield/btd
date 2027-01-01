// The installed packages, read straight from the rpmdb.
//
// rpm keeps one row per package in the Packages table, holding the package's
// header blob, plus index tables (Name, Providename, ...) that map a key to
// the header number (hnum) of the packages that have it.
#pragma once

#include "sqlite.h"

// Where Fedora keeps the rpmdb.
#define RPMDB_PATH "/usr/lib/sysimage/rpm/rpmdb.sqlite"

// Dependency flags in rpm headers: the version comparison bits.
enum {
    RPM_LESS = 1 << 1,
    RPM_GREATER = 1 << 2,
    RPM_EQUAL = 1 << 3,
};
// And which scripts need it: those run on installing, or on removing. Old
// packages only say that one does.
enum {
    RPM_FOR_SCRIPTS = 1 << 6,
    RPM_FOR_INSTALL = 1 << 9 | 1 << 10,
    RPM_FOR_REMOVAL = 1 << 11 | 1 << 12,
};

struct rpmdep {
    const char *name, *version;
    uint32_t flags;
};
typedef vec(struct rpmdep) rpmdeps;

enum rpm_dep {
    DEP_PROVIDES,
    DEP_REQUIRES,
    DEP_RECOMMENDS,
    DEP_SUGGESTS,
    DEP_SUPPLEMENTS,
    DEP_ENHANCES,
    DEP_CONFLICTS,
    DEP_OBSOLETES,
    DEP_COUNT,
};

// What to read of a package besides its name, version and arch: less means
// fewer pages of the database to go through.
enum rpm_fields {
    RPM_BASIC = 0,
    RPM_TEXT = 1 << 0, // summary, description, url...
    RPM_DEPS = 1 << 1, // dependencies
    RPM_CHANGELOG = 1 << 2,
    RPM_FILES = 1 << 3, // the file list
};

struct rpmpkg {
    uint32_t hnum; // its row in the Packages table
    const char *name, *version, *release, *arch, *vendor;
    uint32_t epoch;  // 0 when the package has none
    const char *evr; // "[epoch:]version-release", no epoch when 0
    uint64_t size;   // installed size in bytes
    uint64_t install_time, build_time;
    const char *source; // the source rpm's file name

    const char *summary, *description, *url, *license, *group, *packager;

    rpmdeps deps[DEP_COUNT];

    // The files: a base name and the index of its directory, "/usr/bin/".
    strvec dirs;
    vec(struct rpmfile {
        uint32_t dir;
        const char *base;
    }) files;

    vec(struct changelog {
        uint64_t time;
        const char *author, *text;
    }) changelogs;
};
typedef vec(struct rpmpkg *) rpmpkgs;

struct rpmdb;

err_t rpmdb_open(const char *path, struct rpmdb **out);
void rpmdb_close(struct rpmdb *db); // packages already read stay valid

// Adds the header numbers of the packages with a key in an index table
// (Name, Providename, ...) for which match returns true.
err_t rpmdb_find(struct rpmdb *db, const char *table, bool (*match)(void *arg, const char *key), void *arg,
                 u32vec *hnums);
err_t rpmdb_find_key(struct rpmdb *db, const char *table, const char *key, u32vec *hnums);

err_t rpmdb_package(struct rpmdb *db, uint32_t hnum, enum rpm_fields fields, struct rpmpkg **out);
// Every installed package, in header number order, without the signing keys
// rpm stores as gpg-pubkey packages.
err_t rpmdb_all(struct rpmdb *db, enum rpm_fields fields, rpmpkgs *out);

// Finds the packages that own each of paths: owners maps a path to a u32vec
// of header numbers.
err_t rpmdb_file_owners(struct rpmdb *db, const strvec *paths, struct map *owners);

// "name-[epoch:]version-release.arch"
char *rpmpkg_nevra(const struct rpmpkg *p);
