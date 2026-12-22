// Entry points for the tests of the SQLite reader and the rpmdb.
#include "../../includes/rpmdb.h"

err_t ut_sqlite_dump(const char *path, const char *table, char **out);
err_t ut_sqlite_get(const char *path, const char *table, int64_t rowid, char **out);
err_t ut_rpmdb_dump(char **out);
err_t ut_rpmdb_deps(const char *name, int kind, char **out);
err_t ut_rpmdb_owners(const char *path, char **out);

// Appends a row as "rowid|integer|text in hex" for its first two columns.
static bool dump_row(void *arg, struct row *row) {
    struct strbuf *b = arg;
    struct column cols[2];
    if (row_columns(row, cols, 2) < 2 || !row_need(row, cols[1].off + cols[1].len)) {
        return false;
    }
    sb_addf(b, "%jd|%jd|", (intmax_t)row->rowid, (intmax_t)cols[0].num);
    for (size_t i = 0; i < cols[1].len; i++) {
        sb_addf(b, "%02x", row->data[cols[1].off + i]);
    }
    sb_addc(b, '\n');
    return true;
}

err_t ut_sqlite_dump(const char *path, const char *table, char **out) {
    struct sqlite *db;
    err_t err = sqlite_open(path, &db);
    if (!err) {
        struct strbuf b = {0};
        err = sqlite_scan(db, sqlite_table(db, table), dump_row, &b);
        *out = sb_str(&b);
        sqlite_close(db);
    }
    return err;
}

err_t ut_sqlite_get(const char *path, const char *table, int64_t rowid, char **out) {
    struct sqlite *db;
    err_t err = sqlite_open(path, &db);
    if (!err) {
        struct row row;
        struct strbuf b = {0};
        err = sqlite_lookup(db, sqlite_table(db, table), rowid, &row);
        if (!err && !dump_row(&b, &row)) {
            err = "bad row";
        }
        *out = sb_str(&b);
        sqlite_close(db);
    }
    return err;
}

err_t ut_rpmdb_dump(char **out) {
    struct rpmdb *db;
    rpmpkgs pkgs = {0};
    struct strbuf b = {0};
    err_t err = rpmdb_open(RPMDB_PATH, &db);
    if (err || (err = rpmdb_all(db, RPM_TEXT, &pkgs))) {
        return err;
    }
    for (size_t i = 0; i < pkgs.n; i++) {
        const struct rpmpkg *p = pkgs.v[i];
        sb_addf(&b, "%s|%ju|%ju|%s|%s\n", rpmpkg_nevra(p), (uintmax_t)p->size, (uintmax_t)p->install_time,
                p->vendor, p->summary);
    }
    *out = sb_str(&b);
    rpmdb_close(db);
    return NULL;
}

err_t ut_rpmdb_deps(const char *name, int kind, char **out) {
    struct rpmdb *db;
    u32vec hnums = {0};
    struct rpmpkg *p;
    struct strbuf b = {0};
    err_t err = rpmdb_open(RPMDB_PATH, &db);
    if (err || (err = rpmdb_find_key(db, "Name", name, &hnums))) {
        return err;
    }
    if (!hnums.n || (err = rpmdb_package(db, hnums.v[0], RPM_DEPS, &p))) {
        return err ? err : "not installed";
    }
    for (size_t i = 0; i < p->deps[kind].n; i++) {
        sb_addf(&b, "%s %s\n", p->deps[kind].v[i].name, p->deps[kind].v[i].version);
    }
    *out = sb_str(&b);
    rpmdb_close(db);
    return NULL;
}

err_t ut_rpmdb_owners(const char *path, char **out) {
    struct rpmdb *db;
    strvec paths = {0};
    struct map owners = {0};
    struct strbuf b = {0};
    vec_push(&paths, (char *)path);
    err_t err = rpmdb_open(RPMDB_PATH, &db);
    if (err || (err = rpmdb_file_owners(db, &paths, &owners))) {
        return err;
    }
    const union mapval *v = map_get(&owners, path);
    const u32vec *hnums = v ? v->p : &(u32vec){0};
    for (size_t i = 0; i < hnums->n; i++) {
        struct rpmpkg *p;
        if ((err = rpmdb_package(db, hnums->v[i], RPM_BASIC, &p))) {
            return err;
        }
        sb_addf(&b, "%s\n", p->name);
    }
    *out = sb_str(&b);
    rpmdb_close(db);
    return NULL;
}
