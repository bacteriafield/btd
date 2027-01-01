#include "../../includes/rpmdb.h"

#include <stdlib.h>

#define CORRUPT "rpmdb: corrupt package header"

struct rpmdb {
    struct sqlite *sql;
    uint32_t packages; // the root page of the Packages table
};

// The header tags btd reads: the number rpm gives each package attribute,
// and which fields need it.
enum tag {
    TAG_NAME,
    TAG_VERSION,
    TAG_RELEASE,
    TAG_EPOCH,
    TAG_SUMMARY,
    TAG_DESCRIPTION,
    TAG_BUILDTIME,
    TAG_INSTALLTIME,
    TAG_SIZE,
    TAG_VENDOR,
    TAG_LICENSE,
    TAG_PACKAGER,
    TAG_GROUP,
    TAG_URL,
    TAG_ARCH,
    TAG_SOURCERPM,
    TAG_LONGSIZE,
    TAG_BASENAMES,
    TAG_DIRNAMES,
    TAG_DIRINDEXES,
    TAG_CHANGELOG_TIME,
    TAG_CHANGELOG_NAME,
    TAG_CHANGELOG_TEXT,
    // Dependencies: a name, version and flags tag for each kind.
    TAG_PROVIDE,
    TAG_REQUIRE = TAG_PROVIDE + 3,
    TAG_CONFLICT = TAG_REQUIRE + 3,
    TAG_OBSOLETE = TAG_CONFLICT + 3,
    TAG_RECOMMEND = TAG_OBSOLETE + 3,
    TAG_SUGGEST = TAG_RECOMMEND + 3,
    TAG_SUPPLEMENT = TAG_SUGGEST + 3,
    TAG_ENHANCE = TAG_SUPPLEMENT + 3,
    TAG_OLD_SUGGEST = TAG_ENHANCE + 3,
    TAG_OLD_ENHANCE = TAG_OLD_SUGGEST + 3,
    TAG_COUNT = TAG_OLD_ENHANCE + 3,
};

static const struct {
    uint32_t number;
    int fields; // 0: always read
} tags[TAG_COUNT] = {
    [TAG_NAME] = {1000, 0},
    [TAG_VERSION] = {1001, 0},
    [TAG_RELEASE] = {1002, 0},
    [TAG_EPOCH] = {1003, 0},
    [TAG_SUMMARY] = {1004, RPM_TEXT},
    [TAG_DESCRIPTION] = {1005, RPM_TEXT},
    [TAG_BUILDTIME] = {1006, 0},
    [TAG_INSTALLTIME] = {1008, 0},
    [TAG_SIZE] = {1009, 0},
    [TAG_VENDOR] = {1011, 0},
    [TAG_LICENSE] = {1014, RPM_TEXT},
    [TAG_PACKAGER] = {1015, RPM_TEXT},
    [TAG_GROUP] = {1016, RPM_TEXT},
    [TAG_URL] = {1020, RPM_TEXT},
    [TAG_ARCH] = {1022, 0},
    [TAG_SOURCERPM] = {1044, 0},
    [TAG_LONGSIZE] = {5009, 0},
    [TAG_BASENAMES] = {1117, RPM_FILES},
    [TAG_DIRNAMES] = {1118, RPM_FILES},
    [TAG_DIRINDEXES] = {1116, RPM_FILES},
    [TAG_CHANGELOG_TIME] = {1080, RPM_CHANGELOG},
    [TAG_CHANGELOG_NAME] = {1081, RPM_CHANGELOG},
    [TAG_CHANGELOG_TEXT] = {1082, RPM_CHANGELOG},
    [TAG_PROVIDE] = {1047, RPM_DEPS},
    [TAG_PROVIDE + 1] = {1113, RPM_DEPS},
    [TAG_PROVIDE + 2] = {1112, RPM_DEPS},
    [TAG_REQUIRE] = {1049, RPM_DEPS},
    [TAG_REQUIRE + 1] = {1050, RPM_DEPS},
    [TAG_REQUIRE + 2] = {1048, RPM_DEPS},
    [TAG_CONFLICT] = {1054, RPM_DEPS},
    [TAG_CONFLICT + 1] = {1055, RPM_DEPS},
    [TAG_CONFLICT + 2] = {1053, RPM_DEPS},
    [TAG_OBSOLETE] = {1090, RPM_DEPS},
    [TAG_OBSOLETE + 1] = {1115, RPM_DEPS},
    [TAG_OBSOLETE + 2] = {1114, RPM_DEPS},
    [TAG_RECOMMEND] = {5046, RPM_DEPS},
    [TAG_RECOMMEND + 1] = {5047, RPM_DEPS},
    [TAG_RECOMMEND + 2] = {5048, RPM_DEPS},
    [TAG_SUGGEST] = {5049, RPM_DEPS},
    [TAG_SUGGEST + 1] = {5050, RPM_DEPS},
    [TAG_SUGGEST + 2] = {5051, RPM_DEPS},
    [TAG_SUPPLEMENT] = {5052, RPM_DEPS},
    [TAG_SUPPLEMENT + 1] = {5053, RPM_DEPS},
    [TAG_SUPPLEMENT + 2] = {5054, RPM_DEPS},
    [TAG_ENHANCE] = {5055, RPM_DEPS},
    [TAG_ENHANCE + 1] = {5056, RPM_DEPS},
    [TAG_ENHANCE + 2] = {5057, RPM_DEPS},
    [TAG_OLD_SUGGEST] = {1156, RPM_DEPS},
    [TAG_OLD_SUGGEST + 1] = {1157, RPM_DEPS},
    [TAG_OLD_SUGGEST + 2] = {1158, RPM_DEPS},
    [TAG_OLD_ENHANCE] = {1159, RPM_DEPS},
    [TAG_OLD_ENHANCE + 1] = {1160, RPM_DEPS},
    [TAG_OLD_ENHANCE + 2] = {1161, RPM_DEPS},
};

// Old packages mark strong weak dependencies with this flag.
#define RPM_STRONG (1u << 27)

// Header data types.
enum {
    TYPE_INT8 = 2,
    TYPE_INT16 = 3,
    TYPE_INT32 = 4,
    TYPE_INT64 = 5,
    TYPE_STRING = 6,
    TYPE_STRING_ARRAY = 8,
    TYPE_I18NSTRING = 9,
};

// A header is an entry count and a data size, then 16-byte index entries
// (tag, type, offset, count), then the data they point into.
struct entry {
    uint32_t type, off, end, count; // end: where the next tag's data starts
};

struct header {
    struct entry entry[TAG_COUNT]; // type 0 when the package has no such tag
    const uint8_t *data;
};

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

// Reads the header in a Packages row (its columns are the hnum, stored as
// NULL because it is the rowid, then the blob), only as far as the last tag
// the fields need.
static bool read_header(struct row *row, int fields, struct header *h) {
    struct column cols[2];
    if (row_columns(row, cols, 2) < 2 || cols[1].len < 8 || !row_need(row, cols[1].off + 8)) {
        return false;
    }
    size_t blob = cols[1].off;
    uint32_t entries = be32(row->data + blob), size = be32(row->data + blob + 4);
    if (entries > cols[1].len / 16 || size > cols[1].len || 8 + 16 * (size_t)entries + size > cols[1].len) {
        return false;
    }
    size_t index = blob + 8, data = index + 16 * (size_t)entries;
    if (!row_need(row, data)) {
        return false;
    }

    memset(h, 0, sizeof(*h));
    uint32_t last = 0;
    for (uint32_t i = 0; i < entries; i++) {
        const uint8_t *e = row->data + index + 16 * (size_t)i;
        uint32_t number = be32(e);
        for (int t = 0; t < TAG_COUNT; t++) {
            if (tags[t].number != number || (tags[t].fields && !(tags[t].fields & fields))) {
                continue;
            }
            struct entry found = {
                .type = be32(e + 4), .off = be32(e + 8), .end = size, .count = be32(e + 12)};
            if (found.off > size) {
                return false;
            }
            for (uint32_t j = 0; j < entries; j++) {
                uint32_t off = be32(row->data + index + 16 * (size_t)j + 8);
                if (off > found.off && off < found.end) {
                    found.end = off;
                }
            }
            h->entry[t] = found;
            if (found.end > last) {
                last = found.end;
            }
        }
    }
    if (!row_need(row, data + last)) {
        return false;
    }
    h->data = row->data + data;
    return true;
}

// The strings of a tag, pointing into the header; i18n strings hold one
// translation per locale, the first being the original.
static strvec hdr_strs(const struct header *h, enum tag tag) {
    strvec out = {0};
    const struct entry *e = &h->entry[tag];
    if (e->type != TYPE_STRING && e->type != TYPE_STRING_ARRAY && e->type != TYPE_I18NSTRING) {
        return out;
    }
    const char *p = (const char *)h->data + e->off, *end = (const char *)h->data + e->end;
    for (uint32_t i = 0; i < e->count; i++) {
        const char *nul = memchr(p, 0, (size_t)(end - p));
        if (!nul) {
            break;
        }
        vec_push(&out, (char *)p);
        p = nul + 1;
    }
    return out;
}

static const char *hdr_str(const struct header *h, enum tag tag) {
    const struct entry *e = &h->entry[tag];
    if (e->type != TYPE_STRING && e->type != TYPE_STRING_ARRAY && e->type != TYPE_I18NSTRING) {
        return "";
    }
    const char *p = (const char *)h->data + e->off;
    return memchr(p, 0, e->end - e->off) ? xstrdup(p) : "";
}

// Value i of an integer tag of any width.
static bool hdr_num(const struct header *h, enum tag tag, uint32_t i, uint64_t *v) {
    const struct entry *e = &h->entry[tag];
    if (e->type < TYPE_INT8 || e->type > TYPE_INT64 || i >= e->count) {
        return false;
    }
    size_t width = (size_t)1 << (e->type - TYPE_INT8), off = e->off + width * i;
    if (off + width > e->end) {
        return false;
    }
    *v = 0;
    for (size_t b = 0; b < width; b++) {
        *v = *v << 8 | h->data[off + b];
    }
    return true;
}

// Reads a dependency triple of tags. A header whose three arrays differ in
// length is treated as having none. The strings are copied into one block.
static rpmdeps hdr_deps(const struct header *h, enum tag tag, uint32_t need) {
    rpmdeps out = {0};
    strvec names = hdr_strs(h, tag), versions = hdr_strs(h, tag + 1);
    if (names.n && names.n == versions.n && names.n == h->entry[tag + 2].count) {
        const struct entry *n = &h->entry[tag], *v = &h->entry[tag + 1];
        char *name = xmalloc(n->end - n->off), *version = xmalloc(v->end - v->off);
        memcpy(name, h->data + n->off, n->end - n->off);
        memcpy(version, h->data + v->off, v->end - v->off);
        for (size_t i = 0; i < names.n; i++) {
            uint64_t flags = 0;
            hdr_num(h, tag + 2, (uint32_t)i, &flags);
            if (need && !(flags & need)) {
                continue;
            }
            struct rpmdep d = {.name = name + (names.v[i] - names.v[0]),
                               .version = version + (versions.v[i] - versions.v[0]),
                               .flags = (uint32_t)flags};
            vec_push(&out, d);
        }
    }
    free(names.v);
    free(versions.v);
    return out;
}

static struct rpmpkg *read_package(uint32_t hnum, const struct header *h, int fields) {
    struct rpmpkg *p = xcalloc(1, sizeof(*p));
    uint64_t n;
    p->hnum = hnum;
    p->name = hdr_str(h, TAG_NAME);
    p->version = hdr_str(h, TAG_VERSION);
    p->release = hdr_str(h, TAG_RELEASE);
    p->arch = hdr_str(h, TAG_ARCH);
    p->vendor = hdr_str(h, TAG_VENDOR);
    p->source = hdr_str(h, TAG_SOURCERPM);
    p->epoch = hdr_num(h, TAG_EPOCH, 0, &n) ? (uint32_t)n : 0;
    p->evr = p->epoch ? xasprintf("%u:%s-%s", p->epoch, p->version, p->release)
                      : xasprintf("%s-%s", p->version, p->release);
    // Packages of 4 GiB and more have the 64-bit tag instead.
    p->size = hdr_num(h, TAG_SIZE, 0, &n) || hdr_num(h, TAG_LONGSIZE, 0, &n) ? n : 0;
    p->install_time = hdr_num(h, TAG_INSTALLTIME, 0, &n) ? n : 0;
    p->build_time = hdr_num(h, TAG_BUILDTIME, 0, &n) ? n : 0;

    if (fields & RPM_TEXT) {
        p->summary = hdr_str(h, TAG_SUMMARY);
        p->description = hdr_str(h, TAG_DESCRIPTION);
        p->url = hdr_str(h, TAG_URL);
        p->license = hdr_str(h, TAG_LICENSE);
        p->group = hdr_str(h, TAG_GROUP);
        p->packager = hdr_str(h, TAG_PACKAGER);
    }
    if (fields & RPM_DEPS) {
        static const enum tag dep_tags[DEP_COUNT] = {
            [DEP_PROVIDES] = TAG_PROVIDE,       [DEP_REQUIRES] = TAG_REQUIRE,
            [DEP_RECOMMENDS] = TAG_RECOMMEND,   [DEP_SUGGESTS] = TAG_SUGGEST,
            [DEP_SUPPLEMENTS] = TAG_SUPPLEMENT, [DEP_ENHANCES] = TAG_ENHANCE,
            [DEP_CONFLICTS] = TAG_CONFLICT,     [DEP_OBSOLETES] = TAG_OBSOLETE,
        };
        for (int kind = 0; kind < DEP_COUNT; kind++) {
            p->deps[kind] = hdr_deps(h, dep_tags[kind], 0);
        }
        // Packages built before rpm 4.12 have no weak dependency tags: their
        // strong weak dependencies are the old suggests and enhances marked
        // strong, which is how dnf5 reads them too.
        if (!h->entry[TAG_RECOMMEND].type) {
            p->deps[DEP_RECOMMENDS] = hdr_deps(h, TAG_OLD_SUGGEST, RPM_STRONG);
        }
        if (!h->entry[TAG_SUPPLEMENT].type) {
            p->deps[DEP_SUPPLEMENTS] = hdr_deps(h, TAG_OLD_ENHANCE, RPM_STRONG);
        }
    }
    if (fields & RPM_FILES) {
        strvec bases = hdr_strs(h, TAG_BASENAMES), dirs = hdr_strs(h, TAG_DIRNAMES);
        for (size_t i = 0; i < dirs.n; i++) {
            vec_push(&p->dirs, xstrdup(dirs.v[i]));
        }
        for (size_t i = 0; i < bases.n; i++) {
            if (hdr_num(h, TAG_DIRINDEXES, (uint32_t)i, &n) && n < dirs.n) {
                vec_push(&p->files, (struct rpmfile){.dir = (uint32_t)n, .base = xstrdup(bases.v[i])});
            }
        }
        free(bases.v);
        free(dirs.v);
    }
    if (fields & RPM_CHANGELOG) {
        strvec authors = hdr_strs(h, TAG_CHANGELOG_NAME), texts = hdr_strs(h, TAG_CHANGELOG_TEXT);
        for (size_t i = 0; i < authors.n && i < texts.n; i++) {
            struct changelog c = {.author = xstrdup(authors.v[i]), .text = xstrdup(texts.v[i])};
            hdr_num(h, TAG_CHANGELOG_TIME, (uint32_t)i, &c.time);
            vec_push(&p->changelogs, c);
        }
        free(authors.v);
        free(texts.v);
    }
    return p;
}

err_t rpmdb_open(const char *path, struct rpmdb **out) {
    struct sqlite *sql;
    err_t err = sqlite_open(path, &sql);
    if (err) {
        return err;
    }
    uint32_t packages = sqlite_table(sql, "Packages");
    if (!packages) {
        sqlite_close(sql);
        return "rpmdb: no Packages table";
    }
    struct rpmdb *db = xcalloc(1, sizeof(*db));
    db->sql = sql;
    db->packages = packages;
    *out = db;
    return NULL;
}

void rpmdb_close(struct rpmdb *db) {
    sqlite_close(db->sql);
    free(db);
}

struct find {
    bool (*match)(void *arg, const char *key);
    void *arg;
    u32vec *hnums;
    struct strbuf key;
    bool corrupt;
};

static bool find_row(void *arg, struct row *row) {
    struct find *f = arg;
    struct column cols[2]; // key, hnum
    if (row_columns(row, cols, 2) < 2 || !row_need(row, cols[0].off + cols[0].len)) {
        f->corrupt = true;
        return false;
    }
    f->key.n = 0;
    sb_add(&f->key, (const char *)row->data + cols[0].off, cols[0].len);
    if (f->match(f->arg, f->key.s)) {
        uint32_t hnum = (uint32_t)cols[1].num;
        for (size_t i = 0; i < f->hnums->n; i++) {
            if (f->hnums->v[i] == hnum) {
                return true;
            }
        }
        vec_push(f->hnums, hnum);
    }
    return true;
}

err_t rpmdb_find(struct rpmdb *db, const char *table, bool (*match)(void *arg, const char *key), void *arg,
                 u32vec *hnums) {
    uint32_t root = sqlite_table(db->sql, table);
    if (!root) {
        return errf("rpmdb: no %s table", table);
    }
    struct find f = {.match = match, .arg = arg, .hnums = hnums};
    err_t err = sqlite_scan(db->sql, root, find_row, &f);
    free(f.key.s);
    return err ? err : f.corrupt ? CORRUPT : NULL;
}

static bool match_key(void *arg, const char *key) {
    return streq(arg, key);
}

err_t rpmdb_find_key(struct rpmdb *db, const char *table, const char *key, u32vec *hnums) {
    return rpmdb_find(db, table, match_key, (void *)key, hnums);
}

err_t rpmdb_package(struct rpmdb *db, uint32_t hnum, enum rpm_fields fields, struct rpmpkg **out) {
    struct row row;
    struct header h;
    err_t err = sqlite_lookup(db->sql, db->packages, hnum, &row);
    if (err) {
        return err;
    }
    if (!read_header(&row, fields, &h)) {
        return CORRUPT;
    }
    *out = read_package(hnum, &h, fields);
    return NULL;
}

struct all {
    enum rpm_fields fields;
    rpmpkgs *out;
    bool corrupt;
};

static bool all_row(void *arg, struct row *row) {
    struct all *a = arg;
    struct header h;
    if (!read_header(row, a->fields, &h)) {
        a->corrupt = true;
        return false;
    }
    if (h.entry[TAG_NAME].type != TYPE_STRING ||
        !streq((const char *)h.data + h.entry[TAG_NAME].off, "gpg-pubkey")) {
        vec_push(a->out, read_package((uint32_t)row->rowid, &h, a->fields));
    }
    return true;
}

err_t rpmdb_all(struct rpmdb *db, enum rpm_fields fields, rpmpkgs *out) {
    struct all a = {.fields = fields, .out = out};
    err_t err = sqlite_scan(db->sql, db->packages, all_row, &a);
    return err ? err : a.corrupt ? CORRUPT : NULL;
}

// Finds candidates by base name in rpm's Basenames index.
struct owners {
    struct map bases; // base name -> strvec of the wanted paths
    vec(struct candidate { uint32_t hnum, idx; }) candidates;
    struct strbuf key;
    bool corrupt;
};

static bool owner_row(void *arg, struct row *row) {
    struct owners *o = arg;
    struct column cols[3]; // key, hnum, index of the file in the package
    if (row_columns(row, cols, 3) < 3 || !row_need(row, cols[0].off + cols[0].len)) {
        o->corrupt = true;
        return false;
    }
    o->key.n = 0;
    sb_add(&o->key, (const char *)row->data + cols[0].off, cols[0].len);
    if (map_get(&o->bases, o->key.s)) {
        struct candidate c = {.hnum = (uint32_t)cols[1].num, .idx = (uint32_t)cols[2].num};
        vec_push(&o->candidates, c);
    }
    return true;
}

static int cmp_candidate(const void *a, const void *b) {
    const struct candidate *x = a, *y = b;
    if (x->hnum != y->hnum) {
        return x->hnum < y->hnum ? -1 : 1;
    }
    return x->idx < y->idx ? -1 : x->idx > y->idx;
}

err_t rpmdb_file_owners(struct rpmdb *db, const strvec *paths, struct map *owners) {
    uint32_t root = sqlite_table(db->sql, "Basenames");
    if (!root) {
        return "rpmdb: no Basenames table";
    }
    if (!paths->n) {
        return NULL;
    }
    struct owners o = {0};
    for (size_t i = 0; i < paths->n; i++) {
        const char *slash = strrchr(paths->v[i], '/');
        union mapval *v = map_put(&o.bases, slash ? slash + 1 : paths->v[i]);
        if (!v->p) {
            v->p = xcalloc(1, sizeof(strvec));
        }
        vec_push((strvec *)v->p, paths->v[i]);
    }
    err_t err = sqlite_scan(db->sql, root, owner_row, &o);
    if (err || o.corrupt) {
        return err ? err : CORRUPT;
    }
    if (o.candidates.n) {
        qsort(o.candidates.v, o.candidates.n, sizeof(*o.candidates.v), cmp_candidate);
    }

    // Check each candidate's directory in its package's header, which is
    // read once for all of the package's candidates.
    struct header h;
    strvec bases = {0}, dirs = {0};
    for (size_t i = 0; i < o.candidates.n; i++) {
        struct candidate c = o.candidates.v[i];
        if (i == 0 || c.hnum != o.candidates.v[i - 1].hnum) {
            struct row row;
            if ((err = sqlite_lookup(db->sql, db->packages, c.hnum, &row))) {
                return err;
            }
            if (!read_header(&row, RPM_FILES, &h)) {
                return CORRUPT;
            }
            free(bases.v);
            free(dirs.v);
            bases = hdr_strs(&h, TAG_BASENAMES);
            dirs = hdr_strs(&h, TAG_DIRNAMES);
        }
        uint64_t dir;
        if (c.idx >= bases.n || !hdr_num(&h, TAG_DIRINDEXES, c.idx, &dir) || dir >= dirs.n) {
            return CORRUPT;
        }
        const union mapval *wanted = map_get(&o.bases, bases.v[c.idx]);
        const strvec *list = wanted ? wanted->p : &(strvec){0};
        for (size_t w = 0; w < list->n; w++) {
            size_t n = strlen(dirs.v[dir]);
            if (strncmp(list->v[w], dirs.v[dir], n) == 0 && streq(list->v[w] + n, bases.v[c.idx])) {
                union mapval *v = map_put(owners, list->v[w]);
                if (!v->p) {
                    v->p = xcalloc(1, sizeof(u32vec));
                }
                vec_push((u32vec *)v->p, c.hnum);
            }
        }
    }
    free(bases.v);
    free(dirs.v);
    return NULL;
}

char *rpmpkg_nevra(const struct rpmpkg *p) {
    return xasprintf("%s-%s.%s", p->name, p->evr, p->arch);
}
