#include "../../includes/cli.h"
#include "../../includes/deps.h"
#include "../../includes/i18n.h"
#include "../../includes/output.h"

#include <stdio.h>
#include <stdlib.h>

// Splits a query's arguments into package specs and what to show. Any other
// option goes to dnf5.
static bool parse_show(const strvec *args, strvec *specs, enum show *show) {
    static const struct {
        const char *option;
        enum show show;
    } options[] = {
        {"--installed", SHOW_INSTALLED},
        {"--available", SHOW_AVAILABLE},
        {"--upgrades", SHOW_UPGRADES},
    };
    *show = SHOW_ALL;
    for (size_t i = 0; i < args->n; i++) {
        if (*args->v[i] != '-') {
            vec_push(specs, args->v[i]);
            continue;
        }
        bool known = false;
        for (size_t o = 0; o < COUNT(options) && *show == SHOW_ALL; o++) {
            if (streq(args->v[i], options[o].option)) {
                *show = options[o].show;
                known = true;
            }
        }
        if (!known) {
            return false;
        }
    }
    return true;
}

// Finds the packages for list, info and check-upgrade; false when dnf5 has
// to.
static bool find_packages(struct settings *s, const char *command, const strvec *specs, enum show show,
                          enum rpm_fields fields, struct sack **sack, struct listing *found) {
    static struct sack installed_only;
    err_t err = NULL;
    if (show == SHOW_INSTALLED) { // needs no repository
        *sack = &installed_only;
        err = sack_open(*sack);
        err = err ? err : dnfconf_check(&(*sack)->conf);
    } else if (!(*sack = native_sack(s))) {
        return false;
    }
    if (err || (err = sack_list(*sack, specs, show, fields, found))) {
        debugf(s, "running dnf5 %s: %s", command, err);
        return false;
    }
    return true;
}

static int no_matches(const struct sack *sack, const struct listing *found) {
    bool any = false;
    for (size_t i = 0; i < sack->conf.repos.n; i++) {
        any |= sack->conf.repos.v[i].enabled;
    }
    if (!found->installed.n && !found->available.n) {
        fprintf(stderr, "%s\n",
                dnf_text(DNF5, any ? "No matches found." : "No matches found: no repositories are enabled."));
        return 1;
    }
    for (size_t i = 0; i < found->unmatched.n; i++) {
        fprintf(stderr, "%s\n", dnf_format(DNF5, "No matches found for \"{}\".", found->unmatched.v[i]));
    }
    return 0;
}

// `btd info <spec>...`, with the same output as `dnf5 info`.
int cmd_info(struct settings *s, const strvec *args) {
    strvec specs = {0};
    enum show show;
    struct sack *sack;
    struct listing found = {0};
    if (!parse_show(args, &specs, &show) || !specs.n || show == SHOW_UPGRADES ||
        !find_packages(s, "info", &specs, show, RPM_TEXT, &sack, &found)) {
        return LET_DNF5;
    }
    int code = no_matches(sack, &found);
    if (!code) {
        struct painter p = painter_new(stdout, sack, &found.all_installed);
        print_info(&p, sack, &found);
    }
    return code;
}

// `btd list [--installed|--available|--upgrades] [<spec>...]`.
int cmd_list(struct settings *s, const strvec *args) {
    strvec specs = {0};
    enum show show;
    struct sack *sack;
    struct listing found = {0};
    if (!parse_show(args, &specs, &show) ||
        !find_packages(s, "list", &specs, show, RPM_BASIC, &sack, &found)) {
        return LET_DNF5;
    }
    if (show == SHOW_UPGRADES && !found.available.n) {
        return LET_DNF5; // dnf5 tells apart nothing found from nothing newer
    }
    int code = no_matches(sack, &found);
    if (!code) {
        const struct section_of parts[] = {
            {"Installed packages", &found.installed},
            {show == SHOW_UPGRADES ? "Available upgrades" : "Available packages", &found.available},
        };
        struct painter p = painter_new(stdout, sack, &found.all_installed);
        print_list(&p, sack, parts, COUNT(parts));
    }
    return code;
}

// `btd check-upgrade`: exits with 100 when there are upgrades.
int cmd_check_upgrade(struct settings *s, const strvec *args) {
    strvec specs = {0};
    enum show show;
    struct sack *sack;
    struct listing found = {0};
    pkgs obsoletes = {0};
    if (!parse_show(args, &specs, &show) || show != SHOW_ALL ||
        !find_packages(s, "check-upgrade", &specs, SHOW_UPGRADES, RPM_BASIC, &sack, &found) ||
        found.unmatched.n) {
        return LET_DNF5;
    }
    sack_obsoletes(sack, &found.all_installed, &obsoletes);
    if (obsoletes.n) {
        debugf(s, "running dnf5 check-upgrade: %s obsoletes an installed package", pkg_nevra(obsoletes.v[0]));
        return LET_DNF5;
    }
    if (!found.available.n) {
        return 0;
    }
    const struct section_of section = {"Upgrades", &found.available};
    struct painter p = painter_new(stdout, sack, &found.all_installed);
    print_list(&p, sack, &section, 1);
    return 100;
}

// ---- provides ----

struct providers {
    const char *spec;
    pkgs list;
    u32vec deps;
};

static bool add_provider(void *arg, struct pkg p) {
    struct providers *want = arg;
    solv_lookup_deps(p.repo->file, p.s, ATTR_PROVIDES, &want->deps);
    for (size_t i = 0; i < want->deps.n; i++) {
        if (streq(solv_dep_name(p.repo->file, want->deps.v[i]), want->spec)) {
            vec_push(&want->list, p);
            break;
        }
    }
    return true;
}

struct owners {
    const struct repo *repo;
    pkgs *list;
};

static void add_owner(void *arg, const struct solvable *s) {
    struct owners *o = arg;
    vec_push(o->list, (struct pkg){.repo = o->repo, .s = s});
}

static err_t add_installed(struct sack *sack, const u32vec *hnums, pkgs *out) {
    err_t err = NULL;
    for (size_t i = 0; i < hnums->n && !err; i++) {
        struct rpmpkg *p;
        err = rpmdb_package(sack->db, hnums->v[i], RPM_TEXT, &p);
        if (!err) {
            vec_push(out, (struct pkg){.rpm = p});
        }
    }
    return err;
}

// The installed and available packages that own a file.
static err_t find_owners(struct sack *sack, const char *path, pkgs *out) {
    strvec paths = {0};
    struct map owners = {0};
    vec_push(&paths, (char *)path);
    err_t err = rpmdb_file_owners(sack->db, &paths, &owners);
    const union mapval *hnums = map_get(&owners, path);
    if (err || (hnums && (err = add_installed(sack, hnums->p, out)))) {
        return err;
    }
    for (size_t i = 0; i < sack->repos.n; i++) {
        struct owners o = {.repo = &sack->repos.v[i], .list = out};
        solv_find_file(sack->repos.v[i].file, path, add_owner, &o);
    }
    return NULL;
}

static void print_field(const char *key, const char *value) {
    const char *text = dnf_text(LIBDNF5_CLI, key);
    size_t width = text_width(text);
    printf("%s%*s : %s\n", text, width < 12 ? (int)(12 - width) : 0, "", value);
}

static void print_provider(struct pkg p, const char *file) {
    printf("%s : %s\n", pkg_nevra(p), pkg_summary(p));
    print_field("Repo", p.rpm ? "@System" : p.repo->conf->id);
    print_field("Matched From", "");
    if (file) {
        print_field("Filename", file);
    } else {
        print_field("Provide", xasprintf("%s = %s", pkg_name(p), pkg_evr(p)));
    }
    putchar('\n');
}

// Installed packages first, then by name, version and arch.
static int cmp_provider(const void *a, const void *b) {
    const struct pkg *x = a, *y = b;
    bool installed_x = x->rpm != NULL, installed_y = y->rpm != NULL;
    return installed_x != installed_y ? (installed_x ? -1 : 1) : pkg_cmp(x, y);
}

// `btd provides <spec>...`: a capability or a file. The
// cache only lists programs and configuration files; dnf5 downloads the
// full lists to find others.
int cmd_provides(struct settings *s, const strvec *args) {
    for (size_t i = 0; i < args->n; i++) {
        const char *spec = args->v[i];
        bool in_cache = *spec != '/' || strstr(spec, "bin/") || has_prefix(spec, "/etc/");
        if (*spec == '-' || strpbrk(spec, "*?[] <>=") || !in_cache) {
            return LET_DNF5;
        }
    }
    struct sack *sack = args->n ? native_sack(s) : NULL;
    if (!sack) {
        return LET_DNF5;
    }
    struct {
        pkgs list;
        const char *file;
    } *found = xcalloc(args->n, sizeof(*found));
    for (size_t i = 0; i < args->n; i++) {
        const char *spec = args->v[i];
        err_t err = NULL;
        if (*spec != '/') {
            u32vec hnums = {0};
            struct providers want = {.spec = spec};
            err = rpmdb_find_key(sack->db, "Providename", spec, &hnums);
            err = err ? err : add_installed(sack, &hnums, &want.list);
            sack_each(sack, add_provider, &want);
            found[i].list = want.list;
        } else {
            // /bin and /sbin are links into /usr.
            const char *usr = has_prefix(spec, "/bin/") || has_prefix(spec, "/sbin/") ? "/usr" : "";
            found[i].file = xasprintf("%s%s", usr, spec);
            err = find_owners(sack, found[i].file, &found[i].list);
        }
        if (err || !found[i].list.n) { // dnf5 also looks for programs of that name
            debugf(s, "running dnf5 provides: %s", err ? err : "nothing found in the cache");
            return LET_DNF5;
        }
        qsort(found[i].list.v, found[i].list.n, sizeof(struct pkg), cmp_provider);
    }
    for (size_t i = 0; i < args->n; i++) {
        for (size_t p = 0; p < found[i].list.n; p++) {
            print_provider(found[i].list.v[p], found[i].file);
        }
    }
    return 0;
}

// ---- leaves ----

struct leaves {
    const rpmpkgs *pkgs;
};

// Prints a group: "- " before its first package. Packages are in order, so
// groups come out ordered by their first one.
static void print_leaves(void *arg, const uint32_t *members, size_t n) {
    const struct leaves *l = arg;
    for (size_t i = 0; i < n; i++) {
        const struct rpmpkg *p = l->pkgs->v[members[i]];
        printf("%s %s-%u:%s-%s.%s\n", i ? " " : "-", p->name, p->epoch, p->version, p->release, p->arch);
    }
}

// `btd leaves`: the installed packages no other installed package needs.
int cmd_leaves(struct settings *s, const strvec *args) {
    struct sack sack = {0};
    struct depgraph *g;
    rpmpkgs installed = {0};
    if (args->n) {
        return LET_DNF5;
    }
    err_t err = sack_open(&sack);
    if (err || (err = dnfconf_check(&sack.conf)) || (err = depgraph_load(sack.db, &g, &installed))) {
        debugf(s, "running dnf5 leaves: %s", err);
        return LET_DNF5;
    }
    bool weak;
    if (parse_bool(map_str(&sack.conf.main, "install_weak_deps"), true, &weak)) {
        return LET_DNF5;
    }
    struct leaves l = {.pkgs = &installed};
    depgraph_leaves(g, weak, print_leaves, &l);
    return 0;
}

// ---- repo list ----

static int cmp_repo(const void *a, const void *b) {
    const struct repoconf *x = *(const struct repoconf *const *)a, *y = *(const struct repoconf *const *)b;
    return strcmp(x->id, y->id);
}

// `btd repo list [--all|--enabled|--disabled]`: only needs the
// configuration.
int cmd_repo(struct settings *s, const strvec *args) {
    bool enabled = true, disabled = false;
    if (!args->n || !streq(args->v[0], "list") || args->n > 2) {
        return LET_DNF5;
    }
    if (args->n == 2) {
        disabled = streq(args->v[1], "--all") || streq(args->v[1], "--disabled");
        enabled = !streq(args->v[1], "--disabled");
        if (!disabled && !streq(args->v[1], "--enabled")) {
            return LET_DNF5;
        }
    }
    struct sack sack = {0};
    err_t err = sack_open(&sack);
    vec(const struct repoconf *) list = {0};
    size_t id_width = strlen(dnf_text(LIBDNF5_CLI, "repo id"));
    size_t name_width = strlen(dnf_text(LIBDNF5_CLI, "repo name"));
    for (size_t i = 0; !err && i < sack.conf.repos.n; i++) {
        struct repoconf *r = &sack.conf.repos.v[i];
        if (!(r->enabled ? enabled : disabled)) {
            continue;
        }
        char *name;
        if ((err = dnfconf_substitute(&sack.conf, map_str(&r->opts, "name"), &name))) {
            break;
        }
        map_put(&r->opts, "name")->s = *name ? name : r->id;
        vec_push(&list, r);
        id_width = strlen(r->id) > id_width ? strlen(r->id) : id_width;
        name_width = text_width(name) > name_width ? text_width(name) : name_width;
    }
    bool status = enabled && disabled;
    // On a terminal dnf5 stretches and cuts the columns.
    if (err || !list.n || terminal_width(stdout)) {
        debugf(s, "running dnf5 repo list: %s", err ? err : "table for a terminal");
        return LET_DNF5;
    }
    qsort(list.v, list.n, sizeof(*list.v), cmp_repo);
    printf("%-*s %s", (int)id_width, dnf_text(LIBDNF5_CLI, "repo id"), dnf_text(LIBDNF5_CLI, "repo name"));
    if (status) {
        printf("%*s", (int)(name_width - strlen(dnf_text(LIBDNF5_CLI, "repo name")) + 1), "");
        printf("  %s", dnf_text(LIBDNF5_CLI, "status"));
    }
    putchar('\n');
    for (size_t i = 0; i < list.n; i++) {
        const char *name = map_str(&list.v[i]->opts, "name");
        printf("%-*s %s", (int)id_width, list.v[i]->id, name);
        if (status) {
            printf("%*s", (int)(name_width - text_width(name) + 1), "");
            printf("%8s", dnf_text(LIBDNF5_CLI, list.v[i]->enabled ? "enabled" : "disabled"));
        }
        putchar('\n');
    }
    return 0;
}
