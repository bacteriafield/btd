#include "../../includes/search.h"

#include "../../includes/cli.h"
#include "../../includes/i18n.h"

#include <pthread.h>
#include <stdlib.h>

// Naive name-match ranking; switch to a scored match if results feel off.
static int score(const struct result *r, const char *query) {
    const char *name = r->copr ? r->copr->name : r->item.name;
    return strcasecmp(name, query) == 0 ? 0 : strcasestr(name, query) ? 1 : 2;
}

void results_rank(results *list, const char *query) {
    results ranked = {0};
    for (int wanted = 0; wanted < 3; wanted++) {
        for (size_t i = 0; i < list->n; i++) {
            if (score(&list->v[i], query) == wanted) {
                vec_push(&ranked, list->v[i]);
            }
        }
    }
    free(list->v);
    *list = ranked;
}

void results_add_projects(results *list, const projects *found) {
    for (size_t i = 0; i < found->n; i++) {
        const struct project *p = &found->v[i];
        struct item item = {.source = xasprintf("copr:%s", p->full_name), .description = p->description};
        vec_push(list, (struct result){.item = item, .copr = p});
    }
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

// Lists the latest available packages whose name contains any term.
static err_t search_repos(struct settings *s, const strvec *terms, results *out) {
    struct sack *sack = fresh_sack(s);
    if (sack) {
        pkgs found = {0};
        sack_search(sack, terms, &found);
        for (size_t i = 0; i < found.n; i++) {
            struct pkg p = found.v[i];
            struct item item = {.source = pkg_repo(sack, p),
                                .name = pkg_name(p),
                                .version = pkg_evr(p),
                                .description = pkg_summary(p)};
            vec_push(out, (struct result){.item = item});
        }
        return NULL;
    }
    strvec argv = argv_of(s->dnf_bin, "-q", "repoquery", "--latest-limit=1", "--qf",
                          "%{name}\t%{evr}\t%{repoid}\t%{summary}\n", NULL);
    for (size_t i = 0; i < terms->n; i++) {
        vec_push(&argv, xasprintf("*%s*", terms->v[i]));
    }
    char *text;
    err_t err = run_capture(s, &argv, &text);
    if (!err) {
        results_parse(out, text);
    }
    return err;
}

struct copr_job {
    const struct settings *s;
    const char *query;
    projects found;
    err_t err;
};

static void *search_copr(void *arg) {
    struct copr_job *job = arg;
    job->err = copr_search(job->s, job->query, &job->found);
    return NULL;
}

// Searches the enabled repositories and Copr; a Copr failure only leaves its
// projects out. Copr is slow, so it runs alongside the repositories.
static err_t search_all(struct settings *s, const strvec *terms, results *out) {
    if (!terms->n) {
        return _("no search terms given");
    }
    fprintf(stderr, "%s\n", _("Searching the repositories and Copr..."));
    static struct copr_job job; // results point into it
    job = (struct copr_job){.s = s, .query = join(terms->v, terms->n, " ")};
    pthread_t thread;
    bool started = pthread_create(&thread, NULL, search_copr, &job) == 0;

    err_t err = search_repos(s, terms, out);
    if (started) {
        pthread_join(thread, NULL);
    } else {
        search_copr(&job);
    }
    if (err) {
        return err;
    }
    if (job.err) {
        warn(xasprintf(_("Copr search failed, showing the enabled repositories only: %s"), job.err));
    }
    results_add_projects(out, &job.found);
    results_rank(out, job.query);
    return NULL;
}

// Searches and prints; returns an exit code when there is nothing to pick.
static int search_and_print(struct settings *s, const strvec *terms, results *found) {
    err_t err = search_all(s, terms, found);
    if (err) {
        return fail(err);
    }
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
    targets list = {0};
    for (size_t i = 0; i < picked.n && !err; i++) {
        const struct result *r = &found.v[picked.v[i]];
        struct target t = {.spec = r->item.name};
        if (r->copr) {
            err = target_from_copr(s, r->copr, join(terms->v, terms->n, " "), &t);
        }
        vec_push(&list, t);
    }
    if (err) {
        return fail(err);
    }
    return list.n ? install_targets(s, &list, &(strvec){0}) : 0;
}
