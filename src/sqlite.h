// Reads tables from an SQLite 3 file: just enough of the file format
// (https://www.sqlite.org/fileformat2.html) to walk table b-trees, which is
// all btd needs. No SQL, no indexes, no writes.
//
// Pages are read as needed instead of mapping the file: a desktop's rpmdb is
// hundreds of MB, of which a query touches a few pages, and rpm may write to
// it while btd reads.
#pragma once

#include "util.h"

struct sqlite;

err_t sqlite_open(const char *path, struct sqlite **out);
void sqlite_close(struct sqlite *db);

// The root page of a table, 0 when there is none.
uint32_t sqlite_table(const struct sqlite *db, const char *name);

// A row being read. Big rows are spread over a chain of pages, which are
// only read as far as asked for: use row_need before touching data.
struct row {
    int64_t rowid;
    size_t size;         // bytes in the whole row
    const uint8_t *data; // the first `have` bytes
    size_t have;

    struct sqlite *db;
    uint32_t next;      // the page the rest continues on
    struct strbuf *buf; // where the row is assembled
};

// Makes the first n bytes of the row available in data; false when the row
// is shorter or the file is corrupt. data may move.
bool row_need(struct row *row, size_t n);

// A column of a row: an integer, or the position of a text or blob in the
// row's data. NULLs are zero.
struct column {
    int64_t num;
    size_t off, len;
};

// Locates the first n columns; returns how many the row has, or -1 when it
// is corrupt.
int row_columns(struct row *row, struct column *cols, int n);

// Calls fn with every row of the table rooted at page root, in rowid order,
// until it returns false. A row is only valid during the call.
err_t sqlite_scan(struct sqlite *db, uint32_t root, bool (*fn)(void *arg, struct row *row), void *arg);

// Reads one row by rowid. It stays valid until the next lookup.
err_t sqlite_lookup(struct sqlite *db, uint32_t root, int64_t rowid, struct row *out);

// An SQLite varint: big-endian, 7 bits per byte with the high bit set on all
// but the last, except that a 9th byte keeps all 8 bits. Returns the number
// of bytes read, 0 if the data ends first.
int sqlite_varint(const uint8_t *p, size_t len, int64_t *v);
