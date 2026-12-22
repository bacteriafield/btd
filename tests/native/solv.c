// Entry points for the tests of the .solv reader.
#include "../../includes/solv.h"
#include "../../includes/sha256.h"

const char *ut_sha256(const char *data, size_t len, size_t chunk);
uint32_t ut_solv_count(const struct solv *f);
const char *ut_solv_package(const struct solv *f, uint32_t i);
uint32_t ut_solv_incomplete(const struct solv *f);
const char *ut_solv_owners(const struct solv *f, const char *path);
const char *ut_solv_deps(const struct solv *f, uint32_t i, int attr);
const char *ut_solv_files(const struct solv *f, uint32_t i);

// Hashes data in pieces of a given size, to cross block boundaries.
const char *ut_sha256(const char *data, size_t len, size_t chunk) {
    struct sha256 h;
    sha256_init(&h);
    for (size_t off = 0; off < len; off += chunk) {
        sha256_add(&h, data + off, len - off < chunk ? len - off : chunk);
    }
    uint8_t sum[SHA256_SIZE];
    sha256_final(&h, sum);
    struct strbuf hex = {0};
    for (int i = 0; i < SHA256_SIZE; i++) {
        sb_addf(&hex, "%02x", sum[i]);
    }
    return sb_str(&hex);
}

uint32_t ut_solv_count(const struct solv *f) {
    return f->npkgs;
}

// One package as "name|evr|arch|vendor|summary|installed size|description".
const char *ut_solv_package(const struct solv *f, uint32_t i) {
    const struct solvable *s = &f->pkgs[i];
    return xasprintf("%s|%s|%s|%s|%s|%ju|%s", solv_str(f, s->name), solv_str(f, s->evr), solv_str(f, s->arch),
                     solv_str(f, s->vendor), solv_lookup_str(f, s, ATTR_SUMMARY),
                     (uintmax_t)solv_lookup_num(f, s, ATTR_INSTALLSIZE),
                     solv_lookup_str(f, s, ATTR_DESCRIPTION));
}

const char *ut_solv_deps(const struct solv *f, uint32_t i, int attr) {
    u32vec deps = {0};
    struct strbuf b = {0};
    solv_lookup_deps(f, &f->pkgs[i], (enum solv_attr)attr, &deps);
    for (size_t d = 0; d < deps.n; d++) {
        sb_addf(&b, "%s\n", solv_dep_str(f, deps.v[d]));
    }
    return sb_str(&b);
}

struct files {
    const struct solv *f;
    struct strbuf b;
};

static bool add_file(void *arg, uint32_t dir, const char *base) {
    struct files *files = arg;
    sb_addf(&files->b, "%s/%s\n", solv_dir_str(files->f, dir), base);
    return true;
}

const char *ut_solv_files(const struct solv *f, uint32_t i) {
    struct files files = {.f = f};
    solv_files(f, &f->pkgs[i], add_file, &files);
    return sb_str(&files.b);
}

// The first package without a name, version or arch; the count when all are
// complete.
uint32_t ut_solv_incomplete(const struct solv *f) {
    uint32_t i = 0;
    while (i < f->npkgs && *solv_str(f, f->pkgs[i].name) && strchr(solv_str(f, f->pkgs[i].evr), '-') &&
           *solv_str(f, f->pkgs[i].arch)) {
        i++;
    }
    return i;
}

static void add_owner(void *arg, const struct solvable *s) {
    struct files *files = arg;
    sb_addf(&files->b, "%s\n", solv_str(files->f, s->name));
}

const char *ut_solv_owners(const struct solv *f, const char *path) {
    struct files files = {.f = f};
    solv_find_file(f, path, add_owner, &files);
    return sb_str(&files.b);
}
