// Printing packages the way dnf5 does: same tables, colors and words.
#pragma once

#include "sack.h"

#include <stdio.h>

// The width of the terminal f writes to, 0 when it is not one.
size_t terminal_width(FILE *f);

// "8.3 MiB", "512.0   B": 1024-based units, one decimal, the unit
// right-aligned to 3 characters.
char *format_size(uint64_t bytes);
// "121 KiB": the same without the decimal, for totals.
char *format_size_short(uint64_t bytes);

// Escapes what dnf5's tables do not print as is, as \xNN: control
// characters, "\x" itself, and bytes that are not characters of the locale.
char *safe_text(const char *s, bool utf8);

// Tables with a color option from dnf5's configuration.
struct painter {
    FILE *out;
    size_t width; // of the terminal, 0 when not writing to one
    bool color;
    const char *upgrade, *reinstall;
    struct map installed; // name.arch -> its installed evr
};

struct painter painter_new(FILE *out, const struct sack *s, const pkgs *installed);

// dnf5 info: one block of "key : value" lines per package, in sections.
void print_info(struct painter *p, struct sack *s, const struct listing *l);
// dnf5 list: one line per package, in sections with shared column widths.
struct section_of {
    const char *heading;
    const pkgs *list;
};
void print_list(struct painter *p, struct sack *s, const struct section_of *parts, size_t n);
