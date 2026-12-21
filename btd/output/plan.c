#include "../../includes/plan.h"

#include "../../includes/i18n.h"
#include "../../includes/output.h"

#include <stdlib.h>

enum cell { COL_NAME, COL_ARCH, COL_VERSION, COL_REPO, COL_SIZE, COLUMNS };

struct line {
    const char *heading; // set for a heading, which spans the table
    const char *cells[COLUMNS];
    const char *color;
};
typedef vec(struct line) lines;

// The sections of the table, in order. A section holds the packages with
// its change and one of its reasons.
#define ANY 0xffu
#define R(reason) (1u << DNF_REASON_##reason)
static const struct {
    enum dnf_change change;
    unsigned reasons;
    const char *heading, *color;
} sections_of[] = {
    {DNF_CHANGE_INSTALL, ANY & ~(R(DEPENDENCY) | R(WEAK) | R(GROUP)), "Installing:", "32"},
    {DNF_CHANGE_INSTALL, R(GROUP), "Installing group/module packages:", "32"},
    {DNF_CHANGE_INSTALL, R(DEPENDENCY), "Installing dependencies:", "32"},
    {DNF_CHANGE_INSTALL, R(WEAK), "Installing weak dependencies:", "32"},
    {DNF_CHANGE_UPGRADE, ANY, "Upgrading:", "32"},
    {DNF_CHANGE_DOWNGRADE, ANY, "Downgrading:", "35"},
    {DNF_CHANGE_REINSTALL, ANY, "Reinstalling:", "32"},
    {DNF_CHANGE_REMOVE, ANY & ~(R(DEPENDENCY) | R(CLEAN)), "Removing:", "31"},
    {DNF_CHANGE_REMOVE, R(DEPENDENCY), "Removing dependent packages:", "31"},
    {DNF_CHANGE_REMOVE, R(CLEAN), "Removing unused dependencies:", "31"},
    {DNF_CHANGE_REASON, ANY, "Changing reason:", "33"},
};

static struct line package_line(const struct dnf_item *it, const char *prefix, const char *color) {
    return (struct line){
        .cells = {xasprintf("%s%s", prefix, it->name), it->arch, it->evr, it->repo, format_size(it->size)},
        .color = color,
    };
}

static int cmp_item(const void *a, const void *b) {
    const struct dnf_item *x = *(const struct dnf_item *const *)a, *y = *(const struct dnf_item *const *)b;
    int c = strcmp(x->name, y->name);
    return c ? c : strcmp(x->arch, y->arch);
}

static void add_packages(lines *out, const struct dnf_plan *plan) {
    const struct dnf_item **sorted = xcalloc(plan->n, sizeof(*sorted));
    for (size_t i = 0; i < plan->n; i++) {
        sorted[i] = &plan->items[i];
    }
    if (plan->n) {
        qsort(sorted, plan->n, sizeof(*sorted), cmp_item);
    }
    for (size_t s = 0; s < COUNT(sections_of); s++) {
        bool open = false;
        for (size_t i = 0; i < plan->n; i++) {
            const struct dnf_item *it = sorted[i];
            if (it->change != sections_of[s].change || !(sections_of[s].reasons & 1u << it->reason)) {
                continue;
            }
            if (!open) {
                vec_push(out, (struct line){.heading = dnf_text(LIBDNF5_CLI, sections_of[s].heading)});
                open = true;
            }
            vec_push(out, package_line(it, " ", sections_of[s].color));
            for (size_t r = 0; r < it->nreplaces; r++) {
                const struct dnf_item *old = &plan->replaced[it->replaces + r];
                char *name = dnf_format(LIBDNF5_CLI, "replacing {}", old->name);
                struct line l = package_line(old, "", "90");
                l.cells[COL_NAME] = xasprintf("   %s", name);
                vec_push(out, l);
            }
        }
    }
    free(sorted);
}

static void add_groups(lines *out, const struct dnf_plan *plan) {
    static const struct {
        enum dnf_change change;
        const char *heading, *color;
    } parts[] = {
        {DNF_CHANGE_INSTALL, "Installing groups:", "32"},
        {DNF_CHANGE_UPGRADE, "Upgrading groups:", "32"},
        {DNF_CHANGE_REMOVE, "Removing groups:", "31"},
    };
    for (size_t p = 0; p < COUNT(parts); p++) {
        bool open = false;
        for (size_t i = 0; i < plan->ngroups; i++) {
            if (plan->groups[i].change != parts[p].change) {
                continue;
            }
            if (!open) {
                vec_push(out, (struct line){.heading = dnf_text(LIBDNF5_CLI, parts[p].heading)});
                open = true;
            }
            struct line l = {.cells = {xasprintf(" %s", plan->groups[i].name), "", "", "", ""},
                             .color = parts[p].color};
            vec_push(out, l);
        }
    }
}

static void print_table(FILE *out, const lines *all, size_t width) {
    static const char *const titles[COLUMNS] = {"Package", "Arch", "Version", "Repository", "Size"};
    size_t widths[COLUMNS], total = COLUMNS - 1;
    for (int c = 0; c < COLUMNS; c++) {
        widths[c] = text_width(dnf_text(LIBDNF5_CLI, titles[c]));
        for (size_t i = 0; i < all->n; i++) {
            size_t w = all->v[i].heading ? 0 : text_width(all->v[i].cells[c]);
            widths[c] = w > widths[c] ? w : widths[c];
        }
        total += widths[c];
    }
    // Too wide for the terminal: shorten the widest of the columns that can
    // be, a character at a time.
    static const enum cell flexible[] = {COL_VERSION, COL_REPO, COL_NAME};
    for (; width && total > width; total--) {
        enum cell widest = flexible[0];
        for (size_t f = 1; f < COUNT(flexible); f++) {
            widest = widths[flexible[f]] > widths[widest] ? flexible[f] : widest;
        }
        if (widths[widest] <= 8) {
            break;
        }
        widths[widest]--;
    }

    for (size_t i = 0; i <= all->n; i++) { // line 0 is the titles
        const struct line *l = i ? &all->v[i - 1] : NULL;
        if (l && l->heading) {
            fprintf(out, "%s\n", l->heading);
            continue;
        }
        for (int c = 0; c < COLUMNS; c++) {
            const char *text = l ? l->cells[c] : dnf_text(LIBDNF5_CLI, titles[c]);
            const char *color = !width ? NULL : !l ? "1" : c == COL_NAME ? l->color : NULL;
            size_t w = text_width(text), room = widths[c];
            // Cut names are ASCII: the only cells ever longer than their column.
            int cut = w > room ? (int)room : (int)strlen(text);
            int left = w < room ? (int)(room - w) : 0;
            // The last column with something in it needs no padding.
            bool right = c == COL_SIZE;
            fprintf(out, "%s", c ? " " : "");
            if (color) {
                fprintf(out, "\033[%sm", color);
            }
            fprintf(out, "%*s%.*s%*s", right ? left : 0, "", cut, text, right ? 0 : left, "");
            if (color) {
                fputs("\033[0m", out);
            }
        }
        fputc('\n', out);
    }
}

static void print_summary(FILE *out, const struct dnf_plan *plan) {
    static const struct {
        enum dnf_change change;
        const char *one, *many;
    } kinds[] = {
        {DNF_CHANGE_INSTALL, " Installing:      {:4} package\n", " Installing:      {:4} packages\n"},
        {DNF_CHANGE_REINSTALL, " Reinstalling:    {:4} package\n", " Reinstalling:    {:4} packages\n"},
        {DNF_CHANGE_UPGRADE, " Upgrading:       {:4} package\n", " Upgrading:       {:4} packages\n"},
        {DNF_CHANGE_REPLACED, " Replacing:       {:4} package\n", " Replacing:       {:4} packages\n"},
        {DNF_CHANGE_REMOVE, " Removing:        {:4} package\n", " Removing:        {:4} packages\n"},
        {DNF_CHANGE_DOWNGRADE, " Downgrading:     {:4} package\n", " Downgrading:     {:4} packages\n"},
        {DNF_CHANGE_REASON, " Changing reason: {:4} package\n", " Changing reason: {:4} packages\n"},
    };
    fprintf(out, "\n%s", dnf_text(LIBDNF5_CLI, "Transaction Summary:\n"));
    for (size_t k = 0; k < COUNT(kinds); k++) {
        size_t n = kinds[k].change == DNF_CHANGE_REPLACED ? plan->nreplaced : 0;
        for (size_t i = 0; i < plan->n; i++) {
            n += plan->items[i].change == kinds[k].change;
        }
        if (n) {
            const char *text = dnf_plural(LIBDNF5_CLI, kinds[k].one, kinds[k].many, n);
            const char *hole = strstr(text, "{:4}");
            if (hole) {
                fprintf(out, "%.*s%4zu%s", (int)(hole - text), text, n, hole + strlen("{:4}"));
            }
        }
    }
}

static void print_sizes(FILE *out, const struct dnf_plan *plan) {
    if (!plan->added && !plan->removed) { // only reasons change
        return;
    }
    fputc('\n', out);
    if (plan->inbound) {
        fprintf(out, _("Total size of inbound packages is %s. Need to download %s."),
                format_size_short(plan->inbound), format_size_short(plan->download));
        fputc('\n', out);
    }
    char *added = format_size_short(plan->added), *removed = format_size_short(plan->removed);
    if (plan->added >= plan->removed) {
        fprintf(out, _("After this operation, %s extra will be used (install %s, remove %s)."),
                format_size_short(plan->added - plan->removed), added, removed);
    } else {
        fprintf(out, _("After this operation, %s will be freed (install %s, remove %s)."),
                format_size_short(plan->removed - plan->added), added, removed);
    }
    fputc('\n', out);
}

void plan_print(FILE *out, const struct dnf_plan *plan, size_t width) {
    lines all = {0};
    add_packages(&all, plan);
    add_groups(&all, plan);
    if (plan->nskipped) {
        const char *heading = dnf_text(LIBDNF5_CLI, "Skipping packages with broken dependencies:");
        vec_push(&all, (struct line){.heading = heading});
        for (size_t i = 0; i < plan->nskipped; i++) {
            vec_push(&all, package_line(&plan->skipped[i], " ", "33"));
        }
    }
    print_table(out, &all, width);
    print_summary(out, plan);
    print_sizes(out, plan);
    free(all.v);
}
