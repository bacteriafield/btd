// Entry points for the tests of the command line: menus, settings, output.
#include "../../includes/cli.h"
#include "../../includes/menu.h"
#include "../../includes/output.h"
#include "../../includes/search.h"

err_t ut_menu_parse(const char *input, size_t n, char **out);
char *ut_menu_print(const char *items, bool bottom_up, bool single_line);
char *ut_explicit_copr(const char *arg);
char *ut_rank(const char *names, const char *query);
char *ut_parse_results(const char *text);
err_t ut_settings(const char *path, const char *save_to, char **out);

err_t ut_menu_parse(const char *input, size_t n, char **out) {
    u32vec picked = {0};
    struct strbuf b = {0};
    err_t err = menu_parse(input, n, &picked);
    for (size_t i = 0; !err && i < picked.n; i++) {
        sb_addf(&b, "%u ", picked.v[i]);
    }
    *out = sb_str(&b);
    return err;
}

// One item per line: source|name|version|description.
char *ut_menu_print(const char *text, bool bottom_up, bool single_line) {
    vec(struct item) items = {0};
    char *lines = xstrdup(text);
    for (char *line; (line = strsep(&lines, "\n"));) {
        struct item it = {.source = strsep(&line, "|")};
        it.name = strsep(&line, "|");
        it.version = strsep(&line, "|");
        it.description = line;
        vec_push(&items, it);
    }
    char *out = NULL;
    size_t size;
    FILE *f = open_memstream(&out, &size);
    menu_print(f, items.v, items.n, bottom_up, single_line);
    fclose(f);
    return out;
}

char *ut_explicit_copr(const char *arg) {
    struct target t;
    return explicit_copr(arg, &t) ? xasprintf("%s from %s", t.spec, t.copr) : "";
}

// Names, with copr: in front of projects, one per line.
char *ut_rank(const char *names, const char *query) {
    results list = {0};
    strvec lines = split(names, "\n");
    for (size_t i = 0; i < lines.n; i++) {
        struct result r = {.item.name = lines.v[i]};
        if (has_prefix(lines.v[i], "copr:")) {
            struct project *p = xcalloc(1, sizeof(*p));
            p->name = lines.v[i] + strlen("copr:");
            r.copr = p;
        }
        vec_push(&list, r);
    }
    results_rank(&list, query);
    struct strbuf b = {0};
    for (size_t i = 0; i < list.n; i++) {
        sb_addf(&b, "%s\n", list.v[i].item.name);
    }
    return sb_str(&b);
}

char *ut_parse_results(const char *text) {
    results list = {0};
    results_parse(&list, xstrdup(text));
    struct strbuf b = {0};
    for (size_t i = 0; i < list.n; i++) {
        struct item it = list.v[i].item;
        sb_addf(&b, "%s|%s|%s|%s\n", it.name, it.version, it.source, it.description);
    }
    return sb_str(&b);
}

// Loads settings, saves them somewhere else and shows the interesting ones.
err_t ut_settings(const char *path, const char *save_to, char **out) {
    struct settings s;
    settings_load(&s, path);
    *out = xasprintf("%s|%s|%s|%d%d%d", s.dnf_bin, s.sudo_bin, s.sudo_flags, s.bottom_up,
                     s.single_line_results, s.debug);
    return settings_save(&s, save_to);
}
