#include "../../includes/solv.h"

#include <endian.h>
#include <pthread.h>
#include <stdlib.h>

#define PAGE_SIZE (1u << 15) // size of a vertical data page
#define CORRUPT "solv: corrupt file"
#define FILES_CHUNK (1u << 20) // bytes of file lists to decompress at a time

// How a key's values are encoded.
enum keytype {
    T_VOID,
    T_CONSTANT,
    T_CONSTANTID,
    T_ID,
    T_NUM,
    T_DIR,
    T_STR,
    T_BINARY,
    T_IDARRAY,
    T_RELIDARRAY,
    T_DIRSTRARRAY,
    T_DIRNUMNUMARRAY,
    T_FIXARRAY,
    T_FLEXARRAY,
    T_MD5,
    T_SHA1,
    T_SHA224,
    T_SHA256,
    T_SHA384,
    T_SHA512,
    T_DELETED,
    T_UNKNOWN,
};

// The type names the file stores as strings, after "repokey:type:".
static const char *const keytype_names[] = {
    [T_VOID] = "void",
    [T_CONSTANT] = "constant",
    [T_CONSTANTID] = "constantid",
    [T_ID] = "id",
    [T_NUM] = "num",
    [T_DIR] = "dir",
    [T_STR] = "str",
    [T_BINARY] = "binary",
    [T_IDARRAY] = "idarray",
    [T_RELIDARRAY] = "relidarray",
    [T_DIRSTRARRAY] = "dirstrarray",
    [T_DIRNUMNUMARRAY] = "dirnumnumarray",
    [T_FIXARRAY] = "fixarray",
    [T_FLEXARRAY] = "flexarray",
    [T_MD5] = "md5",
    [T_SHA1] = "sha1",
    [T_SHA224] = "sha224",
    [T_SHA256] = "sha256",
    [T_SHA384] = "sha384",
    [T_SHA512] = "sha512",
    [T_DELETED] = "deleted",
};

static const uint8_t checksum_size[T_UNKNOWN] = {
    [T_MD5] = 16, [T_SHA1] = 20, [T_SHA224] = 28, [T_SHA256] = 32, [T_SHA384] = 48, [T_SHA512] = 64,
};

static const struct {
    const char *name;
    enum solv_attr attr;
} attr_names[] = {
    {"solvable:name", ATTR_NAME},
    {"solvable:arch", ATTR_ARCH},
    {"solvable:evr", ATTR_EVR},
    {"solvable:vendor", ATTR_VENDOR},
    {"solvable:summary", ATTR_SUMMARY},
    {"solvable:description", ATTR_DESCRIPTION},
    {"solvable:url", ATTR_URL},
    {"solvable:license", ATTR_LICENSE},
    {"solvable:group", ATTR_GROUP},
    {"solvable:packager", ATTR_PACKAGER},
    {"solvable:buildtime", ATTR_BUILDTIME},
    {"solvable:downloadsize", ATTR_DOWNLOADSIZE},
    {"solvable:installsize", ATTR_INSTALLSIZE},
    {"solvable:sourcename", ATTR_SOURCENAME},
    {"solvable:sourcearch", ATTR_SOURCEARCH},
    {"solvable:sourceevr", ATTR_SOURCEEVR},
    {"solvable:provides", ATTR_PROVIDES},
    {"solvable:requires", ATTR_REQUIRES},
    {"solvable:recommends", ATTR_RECOMMENDS},
    {"solvable:suggests", ATTR_SUGGESTS},
    {"solvable:supplements", ATTR_SUPPLEMENTS},
    {"solvable:enhances", ATTR_ENHANCES},
    {"solvable:conflicts", ATTR_CONFLICTS},
    {"solvable:obsoletes", ATTR_OBSOLETES},
    {"solvable:filelist", ATTR_FILELIST},
    {"solvable:prereq_ignoreinst", ATTR_PREREQ_IGNOREINST},
};

// Where a key's values live. Files from old versions use 1 for incore; a
// separate block of id arrays exists too, but dnf5 never writes one.
enum {
    STORAGE_SOLVABLE = 1,
    STORAGE_INCORE = 2,
    STORAGE_VERTICAL = 3, // incore holds (offset, length) into the pages
};

// Header flags: which optional parts and encodings the file uses.
enum {
    FLAG_PREFIX_POOL = 4,
    FLAG_SIZE_BYTES = 8,
    FLAG_USERDATA = 16,
    FLAG_IDARRAYBLOCK = 32,
};

// An attribute: which one it is, how its values are encoded and stored.
struct solv_key {
    enum solv_attr attr;
    enum keytype type;
    bool vertical;
    bool solvables;   // the array holding every package
    uint32_t size;    // the constant's value or id, or the vertical data size
    uint32_t vertoff; // where its data starts in the concatenated pages
};

// One vertical data page: where it is in the file and whether it is
// compressed.
struct solv_page {
    const uint8_t *data;
    uint32_t size;
    bool compressed;
};

// Decodes the file's integer and string encodings. Errors are sticky:
// after running out of data every read returns zero and err stays set.
struct reader {
    const uint8_t *p, *end;
    bool err;
};

// Most of the file is only walked over, to find where the next value starts.
// These look at 8 bytes at a time: a mask has the top bit of a byte set where
// that byte is the one searched for, the first byte being the lowest.
#define EACH_BYTE(x) (0x0101010101010101u * (x))

static uint64_t load8(const void *p) {
    uint64_t v;
    memcpy(&v, p, 8);
    return le64toh(v);
}

static void copy8(void *to, const void *from) {
    memcpy(to, from, 8);
}

static uint64_t nul_bytes(uint64_t v) {
    return (v - EACH_BYTE(1)) & ~v & EACH_BYTE(0x80);
}

static size_t first_byte(uint64_t mask) {
    return (size_t)__builtin_ctzll(mask) / 8;
}

static uint8_t rd_u8(struct reader *r) {
    if (r->p >= r->end) {
        r->err = true;
        return 0;
    }
    return *r->p++;
}

static uint32_t rd_u32(struct reader *r) {
    if (r->end - r->p < 4) {
        r->err = true;
        return 0;
    }
    r->p += 4;
    return (uint32_t)r->p[-4] << 24 | (uint32_t)r->p[-3] << 16 | (uint32_t)r->p[-2] << 8 | r->p[-1];
}

static const uint8_t *rd_bytes(struct reader *r, size_t n) {
    if ((size_t)(r->end - r->p) < n) {
        r->err = true;
        r->p = r->end;
        return NULL;
    }
    r->p += n;
    return r->p - n;
}

// A varint: 7 bits per byte, most significant first, 0x80 set on every byte
// but the last.
static uint64_t rd_num(struct reader *r) {
    uint64_t x = 0;
    while (r->p < r->end) {
        uint8_t c = *r->p++;
        if (!(c & 0x80)) {
            return x << 7 | c;
        }
        x = x << 7 | (c & 0x7f);
    }
    r->err = true;
    return 0;
}

static uint32_t rd_id(struct reader *r) {
    return (uint32_t)rd_num(r);
}

// An id array element: like an id, but the last byte keeps 6 bits and its
// 0x40 bit tells whether more elements follow.
static uint32_t rd_id_eof(struct reader *r, bool *eof) {
    uint32_t x = 0;
    while (r->p < r->end) {
        uint32_t c = *r->p++;
        if (!(c & 0x80)) {
            *eof = !(c & 0x40);
            return x << 6 | (c & 0x3f);
        }
        x = x << 7 | (c & 0x7f);
    }
    r->err = true;
    *eof = true;
    return 0;
}

static const char *rd_str(struct reader *r) {
    const uint8_t *nul = r->p < r->end ? memchr(r->p, 0, (size_t)(r->end - r->p)) : NULL;
    if (!nul) {
        r->err = true;
        r->p = r->end;
        return "";
    }
    const char *s = (const char *)r->p;
    r->p = nul + 1;
    return s;
}

// Moves past n varints: each ends with the only byte without 0x80.
static void skip_varints(struct reader *r, uint64_t n) {
    while (n && r->end - r->p >= 8) {
        uint64_t ends = ~load8(r->p) >> 7 & EACH_BYTE(1);
        uint64_t count = ends * EACH_BYTE(1) >> 56;
        if (count > n) {
            break;
        }
        n -= count;
        r->p += 8;
    }
    for (; n && r->p < r->end; r->p++) {
        n -= !(*r->p & 0x80);
    }
    r->err |= n > 0;
}

// Moves past an id array: elements end with a byte without 0x80, and the
// last one also lacks 0x40.
static void skip_idarray(struct reader *r) {
    for (; r->end - r->p >= 8; r->p += 8) {
        uint64_t v = load8(r->p), last = ~(v | v << 1) & EACH_BYTE(0x80);
        if (last) {
            r->p += first_byte(last) + 1;
            return;
        }
    }
    while (r->p < r->end && *r->p & 0xc0) {
        r->p++;
    }
    rd_u8(r);
}

// The string pool, as stored: each string is the number of bytes it shares
// with the previous one, then the rest, NUL-terminated.
struct pool {
    struct solv *f;
    const uint8_t *p, *end;
    uint32_t size; // once expanded
    bool ok;
};

// Expanding can write this far past the end, to copy 8 bytes at a time.
#define POOL_SLACK 512

// Appends the rest of a string at *p to out; returns the end of it, or NULL
// when it does not fit before limit.
static char *copy_rest(const struct pool *pool, const uint8_t **p, char *out, const char *limit) {
    const uint8_t *file_end = pool->f->data + pool->f->len, *in = *p;
    for (; file_end - in >= 8; in += 8, out += 8) {
        if (out > limit) {
            return NULL;
        }
        uint64_t nul = nul_bytes(load8(in));
        copy8(out, in);
        if (nul) {
            *p = in + first_byte(nul) + 1;
            out += first_byte(nul) + 1;
            return *p <= pool->end && out <= limit ? out : NULL;
        }
    }
    while (in < pool->end && out < limit) {
        *out++ = (char)*in;
        if (!*in++) {
            *p = in;
            return out;
        }
    }
    return NULL;
}

// Expands the whole string pool, noting where each string starts.
static void *expand_pool(void *arg) {
    struct pool *pool = arg;
    struct solv *f = pool->f;
    f->strs = xmalloc((size_t)pool->size + POOL_SLACK);
    f->stroff = xmalloc(((size_t)f->numid + 1) * sizeof(uint32_t));
    f->strs[0] = '\0';
    f->stroff[0] = 0;

    char *dest = f->strs, *prev = f->strs, *limit = f->strs + pool->size;
    const uint8_t *p = pool->p;
    for (uint32_t i = 1; i < f->numid; i++) {
        size_t same = p < pool->end ? *p++ : SIZE_MAX;
        if (same > (size_t)(dest - prev)) {
            return NULL;
        }
        for (size_t k = 0; k < same; k += 8) {
            copy8(dest + k, prev + k);
        }
        char *next = copy_rest(pool, &p, dest + same, limit);
        if (!next) {
            return NULL;
        }
        f->stroff[i] = (uint32_t)(dest - f->strs);
        prev = dest;
        dest = next;
    }
    f->stroff[f->numid] = pool->size;
    pool->ok = dest == limit;
    return NULL;
}

// Finds a few strings by id without waiting for the whole pool. ids maps an
// id to an index in found.
static bool find_strings(const struct pool *pool, const uint32_t *ids, size_t n, char **found) {
    uint32_t last = 0;
    for (size_t i = 0; i < n; i++) {
        last = ids[i] > last ? ids[i] : last;
    }
    if (last >= pool->f->numid) {
        return false;
    }
    uint8_t *wanted = xcalloc((size_t)last + 1, 1);
    for (size_t i = 0; i < n; i++) {
        wanted[ids[i]] = 1;
    }
    struct strbuf cur = {0}; // the string being looked at, built over the previous one
    cur.cap = 4096;
    cur.s = xcalloc(cur.cap + POOL_SLACK, 1);
    const uint8_t *p = pool->p;
    bool ok = true;
    for (uint32_t id = 1; id <= last && ok; id++) {
        size_t same = p < pool->end ? *p++ : 0;
        const uint8_t *start = p;
        char *end = copy_rest(pool, &p, cur.s + same, cur.s + cur.cap);
        if (!end) { // longer than any attribute name: only skip it
            const uint8_t *nul = memchr(start, 0, (size_t)(pool->end - start));
            ok = nul != NULL;
            p = ok ? nul + 1 : p;
        }
        for (size_t i = 0; wanted[id] && i < n; i++) {
            if (ids[i] == id) {
                found[i] = xstrdup(cur.s);
            }
        }
    }
    free(cur.s);
    free(wanted);
    return ok;
}

// The directory tree: a parent marker (minus the parent's number), then the
// name of each directory in it. Entries 0 and 1 (none and "/") are implicit.
static bool read_dirs(struct solv *f, struct reader *r) {
    f->dirs = xcalloc((size_t)f->numdir + 2, sizeof(int32_t));
    f->dirs[1] = 1;
    for (uint32_t i = 2; i < f->numdir; i++) {
        uint32_t id = rd_id(r);
        if (id >= f->numid) {
            if (id - f->numid >= i || i + 1 >= f->numdir) {
                return false;
            }
            f->dirs[i++] = -(int32_t)(id - f->numid);
            id = rd_id(r);
        }
        if (id >= f->numid) {
            return false;
        }
        f->dirs[i] = id ? (int32_t)id : 1;
    }
    return !r->err;
}

static err_t read_keys(struct solv *f, struct reader *r, const struct pool *pool) {
    f->keys = xcalloc(f->numkeys, sizeof(*f->keys));
    uint32_t vertical = 0;
    u32vec ids = {0}; // the name and the type of each key
    for (uint32_t i = 1; i < f->numkeys; i++) {
        struct solv_key *k = &f->keys[i];
        vec_push(&ids, rd_id(r));
        vec_push(&ids, rd_id(r));
        k->size = rd_id(r);
        uint32_t storage = rd_id(r);
        if (storage == STORAGE_VERTICAL) {
            k->vertical = true;
            k->vertoff = vertical;
            if (__builtin_add_overflow(vertical, k->size, &vertical)) {
                return CORRUPT;
            }
        } else if (storage != STORAGE_INCORE && storage != STORAGE_SOLVABLE) {
            return errf("solv: unsupported key storage %u", storage);
        }
    }
    f->npages = (uint32_t)(((uint64_t)vertical + PAGE_SIZE - 1) / PAGE_SIZE);

    char **names = xcalloc(ids.n, sizeof(char *));
    if (r->err || !find_strings(pool, ids.v, ids.n, names)) {
        return CORRUPT;
    }
    for (uint32_t i = 1; i < f->numkeys; i++) {
        struct solv_key *k = &f->keys[i];
        const char *name = names[2 * (i - 1)], *type = names[2 * (i - 1) + 1];
        name = name ? name : "";
        type = type ? type : "";
        for (size_t a = 0; a < COUNT(attr_names); a++) {
            if (streq(attr_names[a].name, name)) {
                k->attr = attr_names[a].attr;
            }
        }
        k->solvables = streq(name, "repository:solvables");
        k->type = T_UNKNOWN;
        if (has_prefix(type, "repokey:type:")) {
            for (size_t t = 0; t < COUNT(keytype_names); t++) {
                if (streq(keytype_names[t], type + strlen("repokey:type:"))) {
                    k->type = (enum keytype)t;
                }
            }
        }
        if (k->type == T_UNKNOWN) {
            return errf("solv: unknown key type \"%s\"", type);
        }
    }
    free(names);
    free(ids.v);
    return NULL;
}

// Schemata: each is an id array of key indexes; schema 0 is empty.
static bool read_schemata(struct solv *f, struct reader *r) {
    static uint32_t empty[] = {0};
    rd_id(r); // total size of all schemata, a hint btd does not need
    f->schemas = xmalloc(f->numschemata * sizeof(*f->schemas));
    for (uint32_t i = 0; i < f->numschemata; i++) {
        f->schemas[i] = empty;
        if (i == 0) {
            continue;
        }
        u32vec keys = {0};
        for (bool eof = false; !eof && !r->err;) {
            uint32_t key = rd_id_eof(r, &eof);
            if (key >= f->numkeys) {
                return false;
            }
            if (key) {
                vec_push(&keys, key);
            }
        }
        vec_push(&keys, 0);
        f->schemas[i] = keys.v;
    }
    return !r->err;
}

// Records where the vertical pages are; they are decompressed only when a
// vertical value is read.
static err_t read_pages(struct solv *f, struct reader *r) {
    if (f->npages == 0) {
        return NULL;
    }
    if (rd_u32(r) != PAGE_SIZE) {
        return "solv: unsupported page size";
    }
    f->pages = xcalloc(f->npages, sizeof(*f->pages));
    for (uint32_t i = 0; i < f->npages; i++) {
        uint32_t n = rd_u32(r);
        if (n >> 1 > PAGE_SIZE) {
            return CORRUPT;
        }
        f->pages[i] = (struct solv_page){.size = n >> 1, .compressed = n & 1};
        f->pages[i].data = rd_bytes(r, n >> 1);
    }
    return r->err ? CORRUPT : NULL;
}

// Moves r past the value of a key without decoding it.
static void skip(const struct solv *f, struct reader *r, const struct solv_key *k) {
    if (k->vertical) { // just (offset, length) here
        rd_num(r);
        rd_num(r);
        return;
    }
    bool eof = false;
    switch (k->type) {
    case T_VOID:
    case T_CONSTANT:
    case T_CONSTANTID:
    case T_DELETED:
        return;
    case T_ID:
    case T_NUM:
    case T_DIR:
        rd_num(r);
        return;
    case T_STR:
        rd_str(r);
        return;
    case T_BINARY:
        rd_bytes(r, rd_id(r));
        return;
    case T_IDARRAY:
    case T_RELIDARRAY:
        skip_idarray(r);
        return;
    case T_DIRSTRARRAY: // (dir, string) pairs, the end flag on the dir
        while (!eof && !r->err) {
            rd_id_eof(r, &eof);
            rd_str(r);
        }
        return;
    case T_DIRNUMNUMARRAY: // (dir, num, num) triples, the end flag on the last num
        while (!eof && !r->err) {
            rd_num(r);
            rd_num(r);
            rd_id_eof(r, &eof);
        }
        return;
    case T_FIXARRAY:
    case T_FLEXARRAY: {
        // n entries; a fixarray has one schema for all of them, a flexarray
        // one per entry.
        uint32_t n = rd_id(r);
        uint32_t schema = n ? rd_id(r) : 0;
        for (uint32_t e = 0; e < n && !r->err; e++) {
            if (e > 0 && k->type == T_FLEXARRAY) {
                schema = rd_id(r);
            }
            if (schema >= f->numschemata) {
                r->err = true;
                return;
            }
            for (const uint32_t *key = f->schemas[schema]; *key; key++) {
                skip(f, r, &f->keys[*key]);
            }
        }
        return;
    }
    default:
        if (k->type < T_UNKNOWN && checksum_size[k->type]) {
            rd_bytes(r, checksum_size[k->type]);
        } else {
            r->err = true;
        }
    }
}

// Reads the array of packages, recording where each one's data starts and
// decoding its name, arch, evr and vendor.
static bool read_packages(struct solv *f, struct reader *r, uint32_t numsolv) {
    if (rd_id(r) != numsolv) {
        return false;
    }
    f->pkgs = xcalloc(numsolv, sizeof(*f->pkgs));
    f->npkgs = numsolv;
    for (uint32_t i = 0; i < numsolv; i++) {
        struct solvable *s = &f->pkgs[i];
        s->schema = rd_id(r);
        if (s->schema >= f->numschemata) {
            return false;
        }
        s->off = (uint32_t)(r->p - f->incore);
        for (const uint32_t *key = f->schemas[s->schema]; *key; key++) {
            const struct solv_key *k = &f->keys[*key];
            solv_id *dst = NULL;
            switch (k->attr) {
            case ATTR_NAME:
                dst = &s->name;
                break;
            case ATTR_ARCH:
                dst = &s->arch;
                break;
            case ATTR_EVR:
                dst = &s->evr;
                break;
            case ATTR_VENDOR:
                dst = &s->vendor;
                break;
            default:
                break;
            }
            if (k->attr == ATTR_FILELIST && k->type == T_DIRSTRARRAY && k->vertical) {
                uint32_t files = rd_id(r);
                s->files_len = rd_id(r);
                if (s->files_len > k->size || files > k->size - s->files_len) {
                    return false;
                }
                s->files_off = k->vertoff + files;
            } else if (dst && k->type == T_ID && !k->vertical) {
                *dst = rd_id(r);
            } else if (dst && k->type == T_CONSTANTID) {
                *dst = k->size;
            } else {
                skip(f, r, k);
            }
        }
        if (r->err) {
            return false;
        }
    }
    return true;
}

// Walks the incore data once: the main schema's keys, one of which is the
// array of packages.
static bool read_incore(struct solv *f, uint32_t numsolv) {
    struct reader r = {.p = f->incore, .end = f->incore + f->incore_len};
    uint32_t schema = rd_id(&r);
    if (schema >= f->numschemata) {
        return false;
    }
    for (const uint32_t *key = f->schemas[schema]; *key; key++) {
        const struct solv_key *k = &f->keys[*key];
        if (k->solvables && k->type == T_FLEXARRAY && !k->vertical) {
            if (!read_packages(f, &r, numsolv)) {
                return false;
            }
        } else {
            skip(f, &r, k);
        }
    }
    return !r.err;
}

// Everything after the string pool.
static err_t read_rest(struct solv *f, struct reader *r, const struct pool *pool, uint32_t numsolv) {
    // Relations are a name, an evr and flags, which are always below 0x80:
    // for this purpose, three varints.
    f->packed_rels = r->p;
    skip_varints(r, 3 * (uint64_t)f->numrel);
    f->packed_rels_end = r->p;
    if (r->err || !read_dirs(f, r)) {
        return CORRUPT;
    }
    err_t err = read_keys(f, r, pool);
    if (err) {
        return err;
    }
    if (!read_schemata(f, r)) {
        return CORRUPT;
    }
    rd_id(r); // the largest record, a buffer size hint
    f->incore_len = rd_id(r);
    f->incore = rd_bytes(r, f->incore_len);
    if (r->err) {
        return CORRUPT;
    }
    err = read_pages(f, r);
    return err ? err : read_incore(f, numsolv) ? NULL : CORRUPT;
}

err_t solv_parse(const uint8_t *data, size_t len, struct solv **out) {
    struct solv *f = xcalloc(1, sizeof(*f));
    struct reader r = {.p = data, .end = data + len};
    f->data = data;
    f->len = len;

    const uint8_t *magic = rd_bytes(&r, 4);
    if (!magic || memcmp(magic, "SOLV", 4) != 0) {
        return "solv: not a solv file";
    }
    uint32_t version = rd_u32(&r);
    if (version != 8 && version != 9) {
        return errf("solv: unsupported version %u", version);
    }
    f->numid = rd_u32(&r);
    f->numrel = rd_u32(&r);
    f->numdir = rd_u32(&r);
    uint32_t numsolv = rd_u32(&r);
    f->numkeys = rd_u32(&r);
    f->numschemata = rd_u32(&r);
    uint32_t flags = rd_u32(&r);
    // Each of these takes at least a byte in the file, so a count above the
    // file's size is corrupt; it also bounds the allocations below.
    if (r.err || f->numid > len || f->numrel > len || f->numdir > len || numsolv > len || f->numkeys > len ||
        f->numschemata > len || f->numid == 0 || f->numkeys == 0 || f->numschemata == 0) {
        return CORRUPT;
    }
    // The files dnf5 writes always prefix-compress the strings, store sizes
    // in bytes and have no separate id array block. Others go to dnf5.
    if (flags & FLAG_IDARRAYBLOCK || !(flags & FLAG_SIZE_BYTES) || !(flags & FLAG_PREFIX_POOL)) {
        return "solv: unsupported file flags";
    }
    if (flags & FLAG_USERDATA) {
        f->userdata_len = rd_u32(&r);
        f->userdata = rd_bytes(&r, f->userdata_len);
    }
    struct pool pool = {.f = f, .size = rd_u32(&r)};
    uint32_t packed = rd_u32(&r);
    pool.p = rd_bytes(&r, packed);
    pool.end = r.p;
    // A string takes at least a byte once expanded, and shares at most 255.
    if (r.err || pool.size >= 0xf0000000u || pool.size / 256 > packed) {
        return CORRUPT;
    }

    // Expanding the strings and walking the packages take about as long and
    // do not depend on each other: big files do both at once.
    pthread_t thread;
    bool threaded = packed > 1 << 18 && pthread_create(&thread, NULL, expand_pool, &pool) == 0;
    err_t err = read_rest(f, &r, &pool, numsolv);
    if (threaded) {
        pthread_join(thread, NULL);
    } else {
        expand_pool(&pool);
    }
    *out = f;
    return err ? err : pool.ok ? NULL : CORRUPT;
}

const char *solv_str(const struct solv *f, solv_id id) {
    return id && id < f->numid ? f->strs + f->stroff[id] : "";
}

// Name and evr may point to strings or to earlier relations (rich
// dependencies nest); anything else is read as empty.
static void decode_rels(struct solv *f) {
    struct reader r = {.p = f->packed_rels, .end = f->packed_rels_end};
    f->rels = xmalloc(((size_t)f->numrel + 1) * sizeof(*f->rels));
    for (uint32_t i = 0; i < f->numrel; i++) {
        solv_id name = rd_id(&r), evr = rd_id(&r);
        f->rels[i] = (struct solv_rel){
            .name = name < f->numid + i ? name : 0, .evr = evr < f->numid + i ? evr : 0, .flags = rd_u8(&r)};
    }
}

void solv_share(struct solv *f) {
    if (!f->rels) {
        decode_rels(f);
    }
}

const struct solv_rel *solv_rel(const struct solv *f, solv_id id) {
    if (id < f->numid || id - f->numid >= f->numrel) {
        return NULL;
    }
    if (!f->rels) {
        decode_rels((struct solv *)f);
    }
    return &f->rels[id - f->numid];
}

const char *solv_dep_name(const struct solv *f, solv_id id) {
    const struct solv_rel *rel = solv_rel(f, id);
    if (rel) {
        return rel->flags > 7 ? "" : solv_str(f, rel->name);
    }
    return solv_str(f, id);
}

static const char *const rel_ops[] = {
    [REL_GT] = ">",           [REL_EQ] = "=",           [REL_GT | REL_EQ] = ">=", [REL_LT] = "<",
    [REL_LT | REL_GT] = "<>", [REL_LT | REL_EQ] = "<=", [REL_AND] = "and",        [REL_OR] = "or",
    [REL_WITH] = "with",      [REL_COND] = "if",        [REL_ELSE] = "else",      [REL_WITHOUT] = "without",
    [REL_UNLESS] = "unless",
};

static void dep_str(const struct solv *f, solv_id id, struct strbuf *b, unsigned chain) {
    const struct solv_rel *rel = solv_rel(f, id);
    if (!rel) {
        sb_adds(b, solv_str(f, id));
        return;
    }
    const char *op = rel->flags < COUNT(rel_ops) && rel_ops[rel->flags] ? rel_ops[rel->flags] : "?";
    bool rich = rel->flags > 7;
    // "a and b and c" and "a if b else c" need no inner parentheses.
    bool parens = rich && !(chain == rel->flags && (chain == REL_AND || chain == REL_OR)) &&
                  !(rel->flags == REL_ELSE && (chain == REL_COND || chain == REL_UNLESS));
    if (parens) {
        sb_addc(b, '(');
    }
    dep_str(f, rel->name, b, rich ? rel->flags : 0);
    sb_addf(b, " %s ", op);
    dep_str(f, rel->evr, b, rich ? rel->flags : 0);
    if (parens) {
        sb_addc(b, ')');
    }
}

char *solv_dep_str(const struct solv *f, solv_id id) {
    struct strbuf b = {0};
    dep_str(f, id, &b, 0);
    return sb_str(&b);
}

// Walks a package's data up to an attribute, leaving r at its value; NULL
// when the package does not have it.
static const struct solv_key *find(const struct solv *f, const struct solvable *s, enum solv_attr attr,
                                   struct reader *r) {
    *r = (struct reader){.p = f->incore + s->off, .end = f->incore + f->incore_len};
    for (const uint32_t *key = f->schemas[s->schema]; *key; key++) {
        const struct solv_key *k = &f->keys[*key];
        if (k->attr == attr) {
            return r->err ? NULL : k;
        }
        skip(f, r, k);
    }
    return NULL;
}

// Decompresses n bytes of vertical data starting at `start` of the
// concatenated pages; NULL when they are corrupt.
static uint8_t *vertical_data(const struct solv *f, uint32_t start, uint32_t n) {
    uint64_t end = (uint64_t)start + n;
    uint32_t first = start / PAGE_SIZE, skipped = start % PAGE_SIZE;
    uint32_t last = (uint32_t)((end + PAGE_SIZE - 1) / PAGE_SIZE); // one past
    if (!n || last > f->npages) {
        return NULL;
    }
    uint8_t *buf = xmalloc((size_t)(last - first) * PAGE_SIZE);
    size_t have = 0;
    for (uint32_t i = first; i < last; i++) {
        const struct solv_page *page = &f->pages[i];
        long size = page->size;
        if (page->compressed) {
            size = solv_decompress(page->data, page->size, buf + have, PAGE_SIZE);
        } else {
            memcpy(buf + have, page->data, page->size);
        }
        // Every page but the last is full.
        if (size < 0 || (i + 1 < last && size != PAGE_SIZE)) {
            free(buf);
            return NULL;
        }
        have += (size_t)size;
    }
    if (have < (size_t)skipped + n) {
        free(buf);
        return NULL;
    }
    memmove(buf, buf + skipped, n);
    return buf;
}

// Reads a vertical string: its (offset, length) are in the incore data.
static const char *vertical_str(const struct solv *f, const struct solv_key *k, struct reader *r) {
    uint32_t off = rd_id(r), n = rd_id(r);
    if (r->err || n > k->size || off > k->size - n) {
        return "";
    }
    uint8_t *data = vertical_data(f, k->vertoff + off, n);
    char *s = data ? xstrndup((char *)data, n) : "";
    free(data);
    return s;
}

const char *solv_lookup_str(const struct solv *f, const struct solvable *s, enum solv_attr attr) {
    struct reader r;
    const struct solv_key *k = find(f, s, attr, &r);
    if (!k) {
        return "";
    }
    if (k->vertical) {
        return vertical_str(f, k, &r);
    }
    switch (k->type) {
    case T_STR:
        return rd_str(&r);
    case T_ID:
        return solv_str(f, rd_id(&r));
    case T_CONSTANTID:
        return solv_str(f, k->size);
    default:
        return "";
    }
}

uint64_t solv_lookup_num(const struct solv *f, const struct solvable *s, enum solv_attr attr) {
    struct reader r;
    const struct solv_key *k = find(f, s, attr, &r);
    if (!k || k->vertical) {
        return 0;
    }
    return k->type == T_NUM ? rd_num(&r) : k->type == T_CONSTANT ? k->size : 0;
}

bool solv_lookup_void(const struct solv *f, const struct solvable *s, enum solv_attr attr) {
    struct reader r;
    const struct solv_key *k = find(f, s, attr, &r);
    return k && k->type == T_VOID;
}

size_t solv_lookup_marked(const struct solv *f, const struct solvable *s, enum solv_attr attr, u32vec *deps) {
    deps->n = 0;
    struct reader r;
    const struct solv_key *k = find(f, s, attr, &r);
    if (!k || k->vertical || (k->type != T_IDARRAY && k->type != T_RELIDARRAY)) {
        return 0;
    }
    // A relidarray holds sorted ids as deltas (+1); a 0 is a marker that
    // restarts the deltas (e.g. between provides and file provides). In an
    // idarray the marker is 1, the empty string.
    uint32_t old = 0;
    size_t marked = SIZE_MAX;
    for (bool eof = false; !eof && !r.err;) {
        uint32_t x = rd_id_eof(&r, &eof);
        if (k->type == T_RELIDARRAY) {
            old = x ? old + x - 1 : 0;
            x = old;
        }
        if (x > 1) {
            vec_push(deps, x);
        } else if (marked == SIZE_MAX) {
            marked = deps->n;
        }
    }
    if (r.err) {
        deps->n = 0;
    }
    return marked < deps->n ? marked : deps->n;
}

void solv_lookup_deps(const struct solv *f, const struct solvable *s, enum solv_attr attr, u32vec *deps) {
    solv_lookup_marked(f, s, attr, deps);
}

void solv_each_dep(const struct solv *f, const struct solvable *s,
                   void (*fn)(void *arg, enum solv_attr attr, solv_id id), void *arg) {
    struct reader r = {.p = f->incore + s->off, .end = f->incore + f->incore_len};
    for (const uint32_t *key = f->schemas[s->schema]; *key && !r.err; key++) {
        const struct solv_key *k = &f->keys[*key];
        if (k->attr < ATTR_PROVIDES || k->attr > ATTR_OBSOLETES || k->vertical ||
            (k->type != T_IDARRAY && k->type != T_RELIDARRAY)) {
            skip(f, &r, k);
            continue;
        }
        solv_id old = 0; // as in solv_lookup_deps
        for (bool eof = false; !eof && !r.err;) {
            solv_id x = rd_id_eof(&r, &eof);
            if (k->type == T_RELIDARRAY) {
                old = x ? old + x - 1 : 0;
                x = old;
            }
            if (x > 1 && !r.err) {
                fn(arg, k->attr, x);
            }
        }
    }
}

// A file list is made of (directory, base name) pairs, the last one marked.
static void each_file(struct reader r, bool (*fn)(void *arg, uint32_t dir, const char *base), void *arg) {
    for (bool eof = false; !eof && !r.err;) {
        uint32_t dir = rd_id_eof(&r, &eof);
        const char *base = rd_str(&r);
        if (!r.err && !fn(arg, dir, base)) {
            return;
        }
    }
}

void solv_files(const struct solv *f, const struct solvable *s,
                bool (*fn)(void *arg, uint32_t dir, const char *base), void *arg) {
    uint8_t *data = vertical_data(f, s->files_off, s->files_len);
    if (data) {
        each_file((struct reader){.p = data, .end = data + s->files_len}, fn, arg);
        free(data);
    }
}

struct find_file {
    uint32_t dir;
    const char *base;
    bool found;
};

static bool same_file(void *arg, uint32_t dir, const char *base) {
    struct find_file *want = arg;
    want->found = dir == want->dir && streq(base, want->base);
    return !want->found;
}

void solv_find_file(const struct solv *f, const char *path, void (*fn)(void *arg, const struct solvable *s),
                    void *arg) {
    const char *slash = strrchr(path, '/');
    if (!slash || !slash[1]) {
        return;
    }
    struct find_file want = {.base = slash + 1};
    char *dirname = xstrndup(path, (size_t)(slash - path));
    const char *last = strrchr(dirname, '/');
    for (uint32_t d = 1; d < f->numdir && !want.dir; d++) {
        if (f->dirs[d] > 0 && streq(solv_str(f, (solv_id)f->dirs[d]), last ? last + 1 : dirname)) {
            char *name = solv_dir_str(f, d);
            want.dir = streq(name, dirname) ? d : 0;
            free(name);
        }
    }
    free(dirname);

    // The file lists of all packages are next to each other: decompress them
    // together, then only look into those that contain the base name.
    uint32_t start = UINT32_MAX, end = 0;
    for (uint32_t i = 0; i < f->npkgs; i++) {
        const struct solvable *s = &f->pkgs[i];
        if (s->files_len) {
            start = s->files_off < start ? s->files_off : start;
            end = s->files_off + s->files_len > end ? s->files_off + s->files_len : end;
        }
    }
    uint8_t *data = want.dir && end > start ? vertical_data(f, start, end - start) : NULL;
    if (!data) {
        return;
    }
    size_t n = strlen(want.base) + 1; // with its NUL
    for (uint32_t i = 0; i < f->npkgs; i++) {
        const struct solvable *s = &f->pkgs[i];
        const uint8_t *files = data + (s->files_off - start);
        if (s->files_len && memmem(files, s->files_len, want.base, n)) {
            want.found = false;
            each_file((struct reader){.p = files, .end = files + s->files_len}, same_file, &want);
            if (want.found) {
                fn(arg, s);
            }
        }
    }
    free(data);
}

// The paths looked for in one directory.
struct wanted {
    const char *base;
    size_t path;
    uint32_t next; // the next one in the same directory, 0 for none
};

struct find_paths {
    uint32_t *first; // per directory: its first wanted path, 0 for none
    uint32_t numdir;
    const struct wanted *wanted; // entry 0 is unused
    uint32_t pkg;
    void (*fn)(void *arg, size_t path, uint32_t pkg);
    void *arg;
};

static bool check_paths(void *arg, uint32_t dir, const char *base) {
    const struct find_paths *find = arg;
    for (uint32_t w = dir < find->numdir ? find->first[dir] : 0; w; w = find->wanted[w].next) {
        if (streq(find->wanted[w].base, base)) {
            find->fn(find->arg, find->wanted[w].path, find->pkg);
        }
    }
    return true;
}

void solv_find_paths(const struct solv *f, const strvec *paths, uint32_t from, uint32_t to,
                     void (*fn)(void *arg, size_t path, uint32_t pkg), void *arg) {
    struct find_paths find = {.numdir = f->numdir, .fn = fn, .arg = arg};
    vec(struct wanted) wanted = {0};
    struct map dirs = {0}; // directory -> its first wanted path
    vec_push(&wanted, (struct wanted){0});
    for (size_t i = 0; i < paths->n; i++) {
        const char *slash = strrchr(paths->v[i], '/');
        if (slash && slash[1]) {
            union mapval *first = map_put(&dirs, xstrndup(paths->v[i], (size_t)(slash - paths->v[i])));
            vec_push(&wanted, (struct wanted){.base = slash + 1, .path = i, .next = (uint32_t)first->u});
            first->u = wanted.n - 1;
        }
    }
    // Only directories whose last component is one of theirs are spelled out.
    struct map names = {0};
    map_each(&dirs, slot) {
        const char *slash = strrchr(slot->key, '/');
        map_put(&names, slash ? slash + 1 : slot->key);
    }
    find.first = xcalloc((size_t)f->numdir + 1, sizeof(*find.first));
    bool any = false;
    for (uint32_t d = 1; d < f->numdir; d++) {
        if (f->dirs[d] > 0 && map_get(&names, solv_str(f, (solv_id)f->dirs[d]))) {
            char *dir = solv_dir_str(f, d);
            const union mapval *first = map_get(&dirs, dir);
            find.first[d] = first ? (uint32_t)first->u : 0;
            any |= first != NULL;
            free(dir);
        }
    }
    find.wanted = wanted.v;
    for (uint32_t i = from; any && i < to;) {
        // The lists are next to each other: decompress a good many at once.
        uint32_t start = f->pkgs[i].files_off, end = start, last = i;
        for (; last < to; last++) {
            const struct solvable *s = &f->pkgs[last];
            if (!s->files_len) {
                continue;
            }
            if (end == start) {
                start = end = s->files_off;
            }
            if (s->files_off != end || end - start > FILES_CHUNK) {
                break;
            }
            end += s->files_len;
        }
        uint8_t *data = end > start ? vertical_data(f, start, end - start) : NULL;
        for (; i < last; i++) {
            const struct solvable *s = &f->pkgs[i];
            if (data && s->files_len) {
                const uint8_t *files = data + (s->files_off - start);
                find.pkg = i;
                each_file((struct reader){.p = files, .end = files + s->files_len}, check_paths, &find);
            }
        }
        free(data);
    }
    free(find.first);
    free(wanted.v);
    map_each(&dirs, slot) {
        free((char *)slot->key);
    }
    free(dirs.slots);
    free(names.slots);
}

static void dir_str(const struct solv *f, uint32_t dir, struct strbuf *b) {
    if (dir < 2 || dir >= f->numdir || f->dirs[dir] <= 0) {
        return;
    }
    uint32_t i = dir; // the marker before the directory names its parent
    while (i > 0 && f->dirs[i] > 0) {
        i--;
    }
    dir_str(f, (uint32_t)-f->dirs[i], b);
    sb_addc(b, '/');
    sb_adds(b, solv_str(f, (solv_id)f->dirs[dir]));
}

char *solv_dir_str(const struct solv *f, uint32_t dir) {
    struct strbuf b = {0};
    dir_str(f, dir, &b);
    return sb_str(&b);
}

// An LZ77 variant: literal runs and back references of a few encodings,
// picked by the high bits of each command byte. Every read and write is
// bounds checked, so a corrupt or malicious page is an error, not a crash.
long solv_decompress(const uint8_t *in, size_t len, uint8_t *out, size_t cap) {
    size_t i = 0, o = 0;
#define NEED(k)                                                                                              \
    do {                                                                                                     \
        if (len - i < (k)) {                                                                                 \
            return -1;                                                                                       \
        }                                                                                                    \
    } while (0)
    while (i < len) {
        unsigned first = in[i++];
        size_t off, n;
        if (first < 0x80) { // 0LLLLLLL: one literal byte
            if (o >= cap) {
                return -1;
            }
            out[o++] = (uint8_t)first;
            continue;
        }
        switch (first >> 4) {
        case 8:
        case 9: // 100lllll: l+1 literal bytes follow
            n = (first & 31) + 1;
            NEED(n);
            if (n > cap - o) {
                return -1;
            }
            memcpy(out + o, in + i, n);
            i += n;
            o += n;
            continue;
        case 10:
        case 11: // 101oolll <8o>: short reference
            NEED(1);
            off = (first & 0x18) << 5 | in[i++];
            n = (first & 7) + 2;
            break;
        case 12:
        case 13: // 110lllll <8o>
            NEED(1);
            off = in[i++];
            n = (first & 31) + 10;
            break;
        case 14: // 1110llll <8o> <8o>
            NEED(2);
            off = in[i] | (size_t)in[i + 1] << 8;
            i += 2;
            n = (first & 15) + 3;
            break;
        default: // 11110lll <8l> <8o> <8o> or 11111lll <8l> <8o> <8o> <8o>
            if (first & 8) {
                NEED(4);
                n = ((first & 7) << 8 | in[i]) + 5;
                off = in[i + 1] | (size_t)in[i + 2] << 8 | (size_t)in[i + 3] << 16;
                i += 4;
            } else {
                NEED(3);
                n = ((first & 7) << 8 | in[i]) + 19;
                off = in[i + 1] | (size_t)in[i + 2] << 8;
                i += 3;
            }
        }
        if (off + 1 > o || n > cap - o) {
            return -1;
        }
        for (size_t end = o + n; o < end; o++) { // byte by byte: they may overlap
            out[o] = out[o - off - 1];
        }
    }
#undef NEED
    return (long)o;
}
