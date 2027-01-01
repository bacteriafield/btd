#include "../../includes/search.h"

#include "../../includes/cli.h"
#include "../../includes/i18n.h"

#include <stdlib.h>

// Naive name-match ranking; switch to a scored match if results feel off.
static int score(const struct result *r, const char *query) {
    const char *name = r->item.name;
    return strcasecmp(name, query) == 0 ? 0 : r->program ? 1 : strcasestr(name, query) ? 2 : 3;
}

void results_rank(results *list, const char *query) {
    results ranked = {0};
    for (int wanted = 0; wanted < 4; wanted++) {
        for (size_t i = 0; i < list->n; i++) {
            if (score(&list->v[i], query) == wanted) {
                vec_push(&ranked, list->v[i]);
            }
        }
    }
    free(list->v);
    *list = ranked;
}

void results_print(const struct settings *s, const results *list) {
    struct item *items = xcalloc(list->n, sizeof(*items));
    for (size_t i = 0; i < list->n; i++) {
        items[i] = list->v[i].item;
    }
    menu_print(stdout, items, list->n, s->bottom_up, s->single_line_results);
    free(items);
}

void results_parse(results *list, char *text) {
    struct map seen = {0};
    for (char *line; (line = strsep(&text, "\n"));) {
        char *name = strsep(&line, "\t"), *evr = strsep(&line, "\t"), *repo = strsep(&line, "\t");
        if (!line || map_get(&seen, name)) { // not four fields, or multilib
            continue;
        }
        map_put(&seen, name);
        struct item item = {.source = repo, .name = name, .version = evr, .description = line};
        vec_push(list, (struct result){.item = item});
    }
}

static struct result result_of(struct sack *sack, struct pkg p) {
    struct item item = {.source = pkg_repo(sack, p),
                        .name = pkg_name(p),
                        .version = pkg_evr(p),
                        .description = pkg_summary(p)};
    return (struct result){.item = item};
}

// Adds the packages with a program named term, which is often not the
// package's name: snap is in snapd, and rg in ripgrep.
static void add_programs(struct sack *sack, const char *term, results *out) {
    if (!*term || strpbrk(term, "*?[]/")) {
        return;
    }
    pkgs found = {0};
    sack_programs(sack, term, &found);
    for (size_t i = 0; i < found.n; i++) {
        struct result r = result_of(sack, found.v[i]);
        size_t at = 0;
        while (at < out->n && !streq(out->v[at].item.name, r.item.name)) {
            at++;
        }
        if (at == out->n) {
            vec_push(out, r);
        }
        struct result *shown = &out->v[at];
        shown->program = true;
        shown->item.description = xasprintf("%s (%s)", shown->item.description, term);
    }
}

// Lists the latest available packages whose name contains any term, or that
// have a program named like one.
static err_t search_repos(struct settings *s, const strvec *terms, results *out) {
    struct sack *sack = fresh_sack(s);
    if (sack) {
        pkgs found = {0};
        sack_search(sack, terms, &found);
        for (size_t i = 0; i < found.n; i++) {
            vec_push(out, result_of(sack, found.v[i]));
        }
        for (size_t i = 0; i < terms->n; i++) {
            add_programs(sack, terms->v[i], out);
        }
        return NULL;
    }
    strvec argv = argv_of(s->dnf_bin, "-q", "repoquery", "--latest-limit=1", "--qf",
                          "%{name}\t%{evr}\t%{repoid}\t%{summary}\n", NULL);
    for (size_t i = 0; i < terms->n; i++) {
        vec_push(&argv, xasprintf("*%s*", terms->v[i]));
        if (!strpbrk(terms->v[i], "*?[]/")) { // the package with that program
            vec_push(&argv, xasprintf("/usr/bin/%s", terms->v[i]));
        }
    }
    char *text;
    err_t err = run_capture(s, &argv, &text);
    if (!err) {
        results_parse(out, text);
    }
    return err;
}

// Searches and prints; returns an exit code when there is nothing to pick.
static int search_and_print(struct settings *s, const strvec *terms, results *found) {
    err_t err = terms->n ? search_repos(s, terms, found) : _("no search terms given");
    if (err) {
        return fail(err);
    }
    results_rank(found, join(terms->v, terms->n, " "));
    if (!found->n) {
        fprintf(stderr, "%s\n", _("no packages found"));
        return 1;
    }
    results_print(s, found);
    return 0;
}

int cmd_search(struct settings *s, const strvec *args) {
    results found = {0};
    return search_and_print(s, args, &found);
}

// `btd <term>`: search, then install what the user picks.
int interactive(struct settings *s, const strvec *terms) {
    results found = {0};
    int code = search_and_print(s, terms, &found);
    if (code) {
        return code;
    }
    u32vec picked = {0};
    err_t err = menu_parse(ask(_("Packages to install (e.g. 1 2 3, 1-3): ")), found.n, &picked);
    if (err) {
        return fail(err);
    }
    if (!picked.n) {
        return 0;
    }
    strvec names = {0};
    for (size_t i = 0; i < picked.n; i++) {
        vec_push(&names, (char *)found.v[picked.v[i]].item.name);
    }
    code = cmd_install(s, &names);
    if (code == LET_DNF5) {
        strvec dnf = argv_of("install", NULL);
        argv_add(&dnf, &names);
        code = run_dnf(s, true, &dnf);
    }
    return code;
}
