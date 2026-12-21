#include "../../includes/sqlite.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#define CORRUPT "rpmdb: corrupt sqlite file"
#define MAX_DEPTH 64   // deeper b-trees mean a loop in a corrupt file
#define READ_AHEAD 32u // pages read at once along a chain

enum {
    PAGE_INTERIOR = 0x05,
    PAGE_LEAF = 0x0d,
};

struct sqlite {
    int fd;
    size_t page_size;
    size_t usable; // page size minus the bytes reserved at the end of each page
    vec(struct table {
        char *name;
        uint32_t root;
    }) tables;

    // Pages of a chain are nearly always next to each other in the file, so
    // several are read at once; ahead holds `ahead_n` pages from `ahead_first`.
    uint8_t *ahead;
    uint32_t ahead_first, ahead_n;

    struct strbuf scan_row, lookup_row;
};

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint32_t be16(const uint8_t *p) {
    return (uint32_t)p[0] << 8 | p[1];
}

int sqlite_varint(const uint8_t *p, size_t len, int64_t *v) {
    uint64_t x = 0;
    for (int i = 0; i < 9 && (size_t)i < len; i++) {
        if (i == 8) {
            *v = (int64_t)(x << 8 | p[i]);
            return 9;
        }
        x = x << 7 | (p[i] & 0x7f);
        if (!(p[i] & 0x80)) {
            *v = (int64_t)x;
            return i + 1;
        }
    }
    *v = 0;
    return 0;
}

// Reads n pages from page `first`; returns how many whole pages were there.
static size_t read_pages(const struct sqlite *db, uint32_t first, size_t n, uint8_t *out) {
    size_t want = n * db->page_size, have = 0;
    off_t off = (off_t)(first - 1) * (off_t)db->page_size;
    while (first && have < want) {
        ssize_t got = pread(db->fd, out + have, want - have, off + (off_t)have);
        if (got < 0 && errno == EINTR) {
            continue;
        }
        if (got <= 0) {
            break;
        }
        have += (size_t)got;
    }
    return have / db->page_size;
}

// A page of a row's overflow chain: the number of the next page, then data.
static const uint8_t *chain_page(struct sqlite *db, uint32_t n) {
    if (n < db->ahead_first || n - db->ahead_first >= db->ahead_n) {
        if (!db->ahead) {
            db->ahead = xmalloc(READ_AHEAD * db->page_size);
        }
        db->ahead_first = n;
        db->ahead_n = (uint32_t)read_pages(db, n, READ_AHEAD, db->ahead);
        if (!db->ahead_n) {
            return NULL;
        }
    }
    return db->ahead + (n - db->ahead_first) * db->page_size;
}

bool row_need(struct row *row, size_t n) {
    if (n <= row->have) {
        return true;
    }
    if (n > row->size) {
        return false;
    }
    if (row->data != (const uint8_t *)row->buf->s) { // still on the b-tree page
        row->buf->n = 0;
        sb_add(row->buf, (const char *)row->data, row->have);
    }
    while (row->have < n) {
        const uint8_t *page = row->next ? chain_page(row->db, row->next) : NULL;
        if (!page) {
            return false;
        }
        row->next = be32(page);
        size_t chunk = row->db->usable - 4;
        if (chunk > row->size - row->have) {
            chunk = row->size - row->have;
        }
        sb_add(row->buf, (const char *)page + 4, chunk);
        row->have += chunk;
    }
    row->data = (const uint8_t *)row->buf->s;
    return true;
}

int row_columns(struct row *row, struct column *cols, int n) {
    int64_t header;
    int used = sqlite_varint(row->data, row->have, &header);
    if (!used || header < used || (uint64_t)header > row->size || !row_need(row, (size_t)header)) {
        return -1;
    }
    size_t body = (size_t)header;
    int count = 0;
    for (size_t h = (size_t)used; h < (size_t)header; count++) {
        // The column's type, which also gives its size.
        int64_t type;
        used = sqlite_varint(row->data + h, (size_t)header - h, &type);
        if (!used || type < 0 || type == 10 || type == 11) {
            return -1;
        }
        h += (size_t)used;
        static const uint8_t sizes[] = {0, 1, 2, 3, 4, 6, 8, 8, 0, 0};
        size_t len = type < 10 ? sizes[type] : (size_t)(type - 12) / 2;
        if (len > row->size - body) {
            return -1;
        }
        if (count < n) {
            cols[count] = (struct column){.num = type == 9, .off = body, .len = type >= 12 ? len : 0};
            if (type >= 1 && type <= 6) { // big-endian signed integers
                if (!row_need(row, body + len)) {
                    return -1;
                }
                const uint8_t *p = row->data + body;
                uint64_t x = p[0] & 0x80 ? UINT64_MAX : 0;
                for (size_t i = 0; i < len; i++) {
                    x = x << 8 | p[i];
                }
                cols[count].num = (int64_t)x;
            }
        }
        body += len;
    }
    return count;
}

// A parsed b-tree page header.
struct btree {
    const uint8_t *page;
    uint8_t kind;
    uint32_t ncells;
    const uint8_t *cells; // big-endian offsets of the cells in the page
    uint32_t right;       // interior pages: the right-most child
};

static bool parse_btree(const struct sqlite *db, uint32_t n, const uint8_t *page, struct btree *out) {
    size_t h = n == 1 ? 100 : 0; // page 1 starts with the file header
    *out = (struct btree){.page = page, .kind = page[h], .ncells = be16(page + h + 3)};
    switch (out->kind) {
    case PAGE_LEAF:
        out->cells = page + h + 8;
        break;
    case PAGE_INTERIOR:
        out->right = be32(page + h + 8);
        out->cells = page + h + 12;
        break;
    default:
        return false;
    }
    return (size_t)(out->cells - page) + 2 * (size_t)out->ncells <= db->page_size;
}

// The offset of cell i, checked to leave room for a child page number.
static bool cell_offset(const struct sqlite *db, const struct btree *b, uint32_t i, size_t *off) {
    *off = be16(b->cells + 2 * i);
    return *off + 4 <= db->page_size;
}

// Parses a table leaf cell: row size, rowid, the part of the row on this
// page, then, for big rows, the first page of the rest.
static bool leaf_cell(struct sqlite *db, const uint8_t *page, size_t c, struct strbuf *buf, struct row *row) {
    int64_t size, rowid;
    int n = sqlite_varint(page + c, db->page_size - c, &size);
    c += (size_t)n;
    int m = sqlite_varint(page + c, db->page_size - c, &rowid);
    c += (size_t)m;
    if (!n || !m || size < 0 || size > INT32_MAX) {
        return false;
    }
    // How much of the row is on this page (section 1.6 of the format).
    size_t total = (size_t)size, u = db->usable, max_local = u - 35, local = total;
    if (local > max_local) {
        size_t min_local = (u - 12) * 32 / 255 - 23;
        local = min_local + (total - min_local) % (u - 4);
        if (local > max_local) {
            local = min_local;
        }
    }
    if (c + local + (local < total ? 4 : 0) > db->page_size) {
        return false;
    }
    *row = (struct row){.rowid = rowid, .size = total, .data = page + c, .have = local, .db = db, .buf = buf};
    if (local < total) {
        row->next = be32(page + c + local);
    }
    return true;
}

struct scan {
    struct sqlite *db;
    bool (*fn)(void *arg, struct row *row);
    void *arg;
    bool stopped;
};

static err_t walk(struct scan *scan, uint32_t n, int depth) {
    struct sqlite *db = scan->db;
    if (depth > MAX_DEPTH) {
        return CORRUPT;
    }
    // One page per level is alive at a time.
    uint8_t *page = xmalloc(db->page_size);
    struct btree b;
    err_t err = NULL;
    if (read_pages(db, n, 1, page) != 1 || !parse_btree(db, n, page, &b)) {
        err = CORRUPT;
    }
    for (uint32_t i = 0; !err && !scan->stopped && i < b.ncells; i++) {
        size_t off;
        struct row row;
        if (!cell_offset(db, &b, i, &off)) {
            err = CORRUPT;
        } else if (b.kind == PAGE_INTERIOR) { // the left child, then a key btd does not need
            err = walk(scan, be32(page + off), depth + 1);
        } else if (!leaf_cell(db, page, off, &db->scan_row, &row)) {
            err = CORRUPT;
        } else {
            scan->stopped = !scan->fn(scan->arg, &row);
        }
    }
    if (!err && !scan->stopped && b.kind == PAGE_INTERIOR) {
        err = walk(scan, b.right, depth + 1);
    }
    free(page);
    return err;
}

err_t sqlite_scan(struct sqlite *db, uint32_t root, bool (*fn)(void *arg, struct row *row), void *arg) {
    struct scan scan = {.db = db, .fn = fn, .arg = arg};
    return walk(&scan, root, 0);
}

err_t sqlite_lookup(struct sqlite *db, uint32_t root, int64_t rowid, struct row *out) {
    uint8_t *page = xmalloc(db->page_size);
    uint32_t n = root;
    err_t err = CORRUPT;
    for (int depth = 0; depth < MAX_DEPTH; depth++) {
        struct btree b;
        if (read_pages(db, n, 1, page) != 1 || !parse_btree(db, n, page, &b)) {
            break;
        }
        size_t off;
        if (b.kind == PAGE_LEAF) {
            for (uint32_t i = 0; i < b.ncells; i++) {
                if (!cell_offset(db, &b, i, &off) || !leaf_cell(db, page, off, &db->lookup_row, out)) {
                    break;
                }
                if (out->rowid == rowid) { // copy it off the page, which is freed
                    db->lookup_row.n = 0;
                    sb_add(&db->lookup_row, (const char *)out->data, out->have);
                    out->data = (const uint8_t *)db->lookup_row.s;
                    err = NULL;
                    break;
                }
            }
            break;
        }
        // The left child of the first cell whose key is >= rowid holds it;
        // past every key, the right-most child does.
        n = b.right;
        for (uint32_t i = 0; i < b.ncells; i++) {
            int64_t key;
            if (!cell_offset(db, &b, i, &off) ||
                !sqlite_varint(page + off + 4, db->page_size - off - 4, &key)) {
                n = 0;
                break;
            }
            if (rowid <= key) {
                n = be32(page + off);
                break;
            }
        }
    }
    free(page);
    return err;
}

// Collects the tables from the schema table at page 1 (columns: type, name,
// tbl_name, rootpage, sql).
static bool add_table(void *arg, struct row *row) {
    struct sqlite *db = arg;
    struct column cols[4];
    if (row_columns(row, cols, 4) < 4 || !row_need(row, cols[1].off + cols[1].len)) {
        return true;
    }
    if (cols[0].len == 5 && memcmp(row->data + cols[0].off, "table", 5) == 0) {
        struct table t = {.name = xstrndup((const char *)row->data + cols[1].off, cols[1].len),
                          .root = (uint32_t)cols[3].num};
        vec_push(&db->tables, t);
    }
    return true;
}

uint32_t sqlite_table(const struct sqlite *db, const char *name) {
    for (size_t i = 0; i < db->tables.n; i++) {
        if (streq(db->tables.v[i].name, name)) {
            return db->tables.v[i].root;
        }
    }
    return 0;
}

err_t sqlite_open(const char *path, struct sqlite **out) {
    // A non-empty write-ahead log holds changes not yet in the main file;
    // reading the main file alone would miss them.
    struct stat st;
    char *wal = xasprintf("%s-wal", path);
    bool busy = stat(wal, &st) == 0 && st.st_size > 0;
    free(wal);
    if (busy) {
        return "rpmdb: write-ahead log not empty";
    }

    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return errf("%s: %s", path, strerror(errno));
    }
    uint8_t h[100];
    if (pread(fd, h, sizeof(h), 0) != (ssize_t)sizeof(h) || memcmp(h, "SQLite format 3", 16) != 0) {
        close(fd);
        return "rpmdb: not an sqlite file";
    }
    size_t page_size = be16(h + 16) == 1 ? 65536 : be16(h + 16);
    if (page_size < 512 || page_size & (page_size - 1) || h[20] > page_size - 480) {
        close(fd);
        return CORRUPT;
    }
    struct sqlite *db = xcalloc(1, sizeof(*db));
    db->fd = fd;
    db->page_size = page_size;
    db->usable = page_size - h[20];
    err_t err = sqlite_scan(db, 1, add_table, db);
    if (err) {
        sqlite_close(db);
        return err;
    }
    *out = db;
    return NULL;
}

void sqlite_close(struct sqlite *db) {
    close(db->fd);
    for (size_t i = 0; i < db->tables.n; i++) {
        free(db->tables.v[i].name);
    }
    free(db->tables.v);
    free(db->ahead);
    free(db->scan_row.s);
    free(db->lookup_row.s);
    free(db);
}
