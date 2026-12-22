#include "../../includes/menu.h"

#include "../../includes/i18n.h"

#include <ctype.h>
#include <stdlib.h>

void menu_print(FILE *out, const struct item *items, size_t n, bool bottom_up, bool single_line) {
    for (size_t row = 0; row < n; row++) {
        size_t i = bottom_up ? n - 1 - row : row;
        const struct item *it = &items[i];
        fprintf(out, "%zu [%s]", i + 1, it->source);
        const char *words[] = {it->name, it->version};
        for (size_t w = 0; w < COUNT(words); w++) {
            if (words[w] && *words[w]) {
                fprintf(out, " %s", words[w]);
            }
        }
        if (it->description && *it->description) {
            fprintf(out, single_line ? " - %s" : "\n    %s", it->description);
        }
        fputc('\n', out);
    }
}

static bool parse_number(const char **p, size_t max, size_t *n) {
    if (!isdigit((unsigned char)**p)) {
        return false;
    }
    char *end;
    unsigned long v = strtoul(*p, &end, 10);
    *p = end;
    *n = v;
    return v >= 1 && v <= max;
}

err_t menu_parse(const char *input, size_t n, u32vec *picked) {
    strvec fields = split(input, " ,\t\n\r");
    bool *seen = xcalloc(n, sizeof(bool));
    err_t err = NULL;
    for (size_t i = 0; i < fields.n && !err; i++) {
        const char *p = fields.v[i];
        size_t from = 0, to = 0;
        bool ok = parse_number(&p, n, &from);
        to = from;
        if (ok && *p == '-') {
            p++;
            ok = parse_number(&p, n, &to);
        }
        if (!ok || *p || from > to) {
            err = errf(_("invalid selection: %s"), fields.v[i]);
            break;
        }
        for (size_t k = from - 1; k < to; k++) {
            if (!seen[k]) {
                seen[k] = true;
                vec_push(picked, (uint32_t)k);
            }
        }
    }
    free(seen);
    return err;
}

char *ask(const char *question) {
    fputs(question, stdout);
    fflush(stdout);
    char *line = NULL;
    size_t cap = 0;
    return getline(&line, &cap, stdin) < 0 ? xstrdup("") : trim(line);
}

err_t ask_one(const char *question, size_t n, uint32_t *picked) {
    u32vec all = {0};
    err_t err = menu_parse(ask(question), n, &all);
    if (!err && all.n != 1) {
        err = _("pick exactly one number");
    }
    if (!err) {
        *picked = all.v[0];
    }
    free(all.v);
    return err;
}

bool confirm(const struct settings *s, const char *question) {
    if (s->assume_yes || s->assume_no) {
        return s->assume_yes;
    }
    char *text = xasprintf("%s [y/N] ", question);
    const char *answer = ask(text);
    free(text);
    return strcasecmp(answer, "y") == 0 || strcasecmp(answer, "yes") == 0;
}
