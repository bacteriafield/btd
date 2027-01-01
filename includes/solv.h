// Reader for the .solv files dnf5 keeps as its metadata cache
// (/var/cache/libdnf5/<repo>-<hash>/solv/<repo>.solv), file format versions
// 8 and 9, read-only.
//
// Only what btd needs is decoded: name, arch, evr and vendor for every
// package while the file is read; anything else (summary, description,
// sizes, provides...) on demand, for the packages a query matched. No index
// of every string or dependency is built.
//
// File layout, in order (all counts are big-endian u32):
//
//	"SOLV" version numid numrel numdir numsolv numkeys numschemata flags
//	[userdata]           dnf5 stores the repomd.xml checksum here
//	string pool          prefix-compressed, NUL-separated
//	relations            name/evr/flags triples: "foo >= 1.0"
//	dirs                 directory tree of the file lists
//	keys                 (name, type, size, storage) of every attribute
//	schemata             lists of keys: which attributes an entry has
//	incore data          main schema, then one record per package
//	vertical pages       big strings (descriptions...), compressed pages
#pragma once

#include "util.h"

// An id indexes the file's string pool; an id at or above the number of
// strings is a relation ("name op evr").
typedef uint32_t solv_id;

// The package attributes btd reads.
enum solv_attr {
    ATTR_NONE,
    ATTR_NAME,
    ATTR_ARCH,
    ATTR_EVR,
    ATTR_VENDOR,
    ATTR_SUMMARY,
    ATTR_DESCRIPTION,
    ATTR_URL,
    ATTR_LICENSE,
    ATTR_GROUP,
    ATTR_PACKAGER,
    ATTR_BUILDTIME,
    ATTR_DOWNLOADSIZE,
    ATTR_INSTALLSIZE,
    ATTR_SOURCENAME,
    ATTR_SOURCEARCH,
    ATTR_SOURCEEVR,
    ATTR_PROVIDES,
    ATTR_REQUIRES,
    ATTR_RECOMMENDS,
    ATTR_SUGGESTS,
    ATTR_SUPPLEMENTS,
    ATTR_ENHANCES,
    ATTR_CONFLICTS,
    ATTR_OBSOLETES,
    ATTR_FILELIST,
    ATTR_PREREQ_IGNOREINST, // requires an installed package can go without
};

// Relation flags: version comparisons combine the first three bits (">="
// is REL_GT|REL_EQ); values from 16 on are operators joining two
// dependencies.
enum {
    REL_GT = 1,
    REL_EQ = 2,
    REL_LT = 4,
    REL_AND = 16,
    REL_OR = 17,
    REL_WITH = 18,
    REL_NAMESPACE = 19,
    REL_ARCH = 20,
    REL_COND = 22,
    REL_ELSE = 26,
    REL_WITHOUT = 28,
    REL_UNLESS = 29,
};

struct solv_rel {
    solv_id name, evr;
    uint8_t flags;
};

// One package of the repository.
struct solvable {
    solv_id name, arch, evr, vendor;
    uint32_t schema;               // which keys the package has, in storage order
    uint32_t off;                  // where its key data starts in the incore data
    uint32_t files_off, files_len; // its file list in the vertical data
};

// A parsed .solv file. Its relations are decoded when a dependency is first
// looked at, so only one thread at a time can use it.
struct solv {
    const uint8_t *userdata;
    size_t userdata_len;
    struct solvable *pkgs;
    uint32_t npkgs;

    const uint8_t *data; // the whole file
    size_t len;
    char *strs;       // expanded string pool, strings separated by NUL
    uint32_t *stroff; // where each string starts in strs
    uint32_t numid;   // number of strings; ids from here on are relations
    const uint8_t *packed_rels, *packed_rels_end;
    struct solv_rel *rels; // NULL until needed
    uint32_t numrel;
    int32_t *dirs; // per directory: its component's string id, or minus the
                   // parent directory of the entries that follow
    uint32_t numdir;
    struct solv_key *keys;
    uint32_t numkeys;
    uint32_t **schemas; // schema id -> key indexes, 0-terminated
    uint32_t numschemata;
    const uint8_t *incore;
    size_t incore_len;
    struct solv_page *pages;
    uint32_t npages;
};

// Parses a .solv file held in data, which must outlive the result: strings
// point into it.
err_t solv_parse(const uint8_t *data, size_t len, struct solv **out);

const char *solv_str(const struct solv *f, solv_id id); // "" when out of range

// Decodes the relations now, after which several threads can read the file.
void solv_share(struct solv *f);

// The relation behind a dependency id, or NULL when it is a plain string.
const struct solv_rel *solv_rel(const struct solv *f, solv_id id);
// The name a dependency is about: the string itself, or the name of a
// versioned relation. Rich dependencies give "".
const char *solv_dep_name(const struct solv *f, solv_id id);
// The dependency as rpm writes it, e.g. "foo >= 1.0" or "(a if b)".
char *solv_dep_str(const struct solv *f, solv_id id);

// The attribute of a package: strings are "" and numbers 0 when missing.
const char *solv_lookup_str(const struct solv *f, const struct solvable *s, enum solv_attr attr);
uint64_t solv_lookup_num(const struct solv *f, const struct solvable *s, enum solv_attr attr);
// Whether the attribute is there with no value, used as a flag ("the source
// name is the same as the name").
bool solv_lookup_void(const struct solv *f, const struct solvable *s, enum solv_attr attr);
// The ids of a dependency attribute, without the markers that separate
// parts of some of them. deps is emptied first, so a loop can reuse it.
void solv_lookup_deps(const struct solv *f, const struct solvable *s, enum solv_attr attr, u32vec *deps);
// The same, and the index in deps of the first id after a marker, which in
// requirements is where those of scripts start; deps->n when there is none.
size_t solv_lookup_marked(const struct solv *f, const struct solvable *s, enum solv_attr attr, u32vec *deps);

// Calls fn with every id of every dependency attribute of a package, going
// through its data once.
void solv_each_dep(const struct solv *f, const struct solvable *s,
                   void (*fn)(void *arg, enum solv_attr attr, solv_id id), void *arg);

// The files a package lists in the primary metadata: every program and
// configuration file, but not all files. Calls fn with the directory id and
// base name of each until it returns false.
void solv_files(const struct solv *f, const struct solvable *s,
                bool (*fn)(void *arg, uint32_t dir, const char *base), void *arg);
// Calls fn with every package that lists path.
void solv_find_file(const struct solv *f, const char *path, void (*fn)(void *arg, const struct solvable *s),
                    void *arg);
// Looks for many paths in one pass over packages from..to: calls fn with the
// index of a path and of a package that lists it.
void solv_find_paths(const struct solv *f, const strvec *paths, uint32_t from, uint32_t to,
                     void (*fn)(void *arg, size_t path, uint32_t pkg), void *arg);
char *solv_dir_str(const struct solv *f, uint32_t dir); // "/usr/bin"

// Undoes the compression of vertical data pages; returns the size written
// to out, or -1 when the data is corrupt.
long solv_decompress(const uint8_t *in, size_t len, uint8_t *out, size_t cap);
