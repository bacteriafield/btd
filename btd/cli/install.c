#include "../../includes/cli.h"
#include "../../includes/deps.h"
#include "../../includes/i18n.h"
#include "../../includes/search.h"

#include <stdio.h>
#include <stdlib.h>

// Reports whether an enabled repository provides spec, which covers package
// names and capabilities such as pkgconfig(gtk4).
static err_t provided(struct settings *s, const char *spec, bool *yes) {
    struct sack *sack = fresh_sack(s);
    if (sack && !sack_provided(sack, spec, yes)) {
        return NULL;
    }
    strvec argv = argv_of(s->dnf_bin, "-q", "repoquery", "--whatprovides", spec, "--qf", "%{name}\n", NULL);
    char *text;
    err_t err = run_capture(s, &argv, &text);
    *yes = !err && *trim(text);
    return err;
}

// Asks before enabling a Copr project, which can replace any package on the
// system once enabled.
static err_t confirm_copr(const struct settings *s, const char *project) {
    warn(xasprintf(
        _("%s is a third-party Copr repository: once enabled, it can replace any package on your system."),
        project));
    return confirm(s, xasprintf(_("Enable %s?"), project)) ? NULL : _("aborted");
}

bool explicit_copr(const char *arg, struct target *t) {
    // Paths, URLs and local rpms are not owner/project/pkg.
    if (*arg == '.' || strchr(arg, ':') || has_suffix(arg, ".rpm")) {
        return false;
    }
    const char *project = strchr(arg, '/'), *spec = project ? strchr(project + 1, '/') : NULL;
    if (!spec || project == arg || spec == project + 1 || !spec[1] || strchr(spec + 1, '/')) {
        return false;
    }
    *t = (struct target){.spec = spec + 1, .copr = xstrndup(arg, (size_t)(spec - arg))};
    return true;
}

err_t target_from_copr(struct settings *s, const struct project *p, const char *term, struct target *t) {
    strvec names = {0};
    err_t err = copr_packages(s, p, &names);
    if (err) {
        return err;
    }
    *t = (struct target){.spec = term, .copr = p->full_name};
    if (!strvec_has(&names, term)) {
        if (s->assume_yes || !names.n) {
            return errf(_("no package named %s in %s"), term, p->full_name);
        }
        results list = {0};
        for (size_t i = 0; i < names.n; i++) {
            struct item item = {.source = xasprintf("copr:%s", p->full_name), .name = names.v[i]};
            vec_push(&list, (struct result){.item = item});
        }
        results_print(s, &list);
        uint32_t picked;
        if ((err = ask_one(_("Package to install: "), names.n, &picked))) {
            return err;
        }
        t->spec = names.v[picked];
    }
    return confirm_copr(s, p->full_name);
}

// Finds where arg comes from: an explicit owner/project/pkg, a path or URL
// left to dnf5, the enabled repositories, or a Copr project the user picks.
static err_t resolve(struct settings *s, const char *arg, struct target *t) {
    if (explicit_copr(arg, t)) {
        return confirm_copr(s, t->copr);
    }
    *t = (struct target){.spec = arg};
    if (strchr(arg, '/') || has_suffix(arg, ".rpm")) {
        return NULL;
    }
    bool found;
    err_t err = provided(s, arg, &found);
    if (err || found) {
        return err;
    }
    // -y never picks a third-party repository on its own.
    if (s->assume_yes) {
        return errf(
            _("%1$s is not in the enabled repositories; use owner/project/%1$s to install it from Copr with -y"),
            arg);
    }

    fprintf(stderr, _("%s is not in the enabled repositories, searching Copr..."), arg);
    fputc('\n', stderr);
    projects found_in = {0};
    results list = {0};
    if ((err = copr_search(s, arg, &found_in))) {
        return err;
    }
    if (!found_in.n) {
        return errf(_("target not found: %s"), arg);
    }
    results_add_projects(&list, &found_in);
    results_rank(&list, arg);
    results_print(s, &list);
    uint32_t picked;
    if ((err = ask_one(_("Copr project to use: "), list.n, &picked))) {
        return err;
    }
    return target_from_copr(s, list.v[picked].copr, arg, t);
}

// Returns true, after printing what dnf5 would, when installing the targets
// would change nothing: they are all installed already. That saves the
// transaction, and the password prompt.
static bool nothing_to_do(struct settings *s, const targets *list) {
    strvec names = {0};
    pkgs found = {0};
    for (size_t i = 0; i < list->n; i++) {
        if (list->v[i].copr) { // enabling the project is a change
            return false;
        }
        vec_push(&names, (char *)list->v[i].spec);
    }
    struct sack *sack = names.n ? native_sack(s) : NULL;
    if (!sack) {
        return false;
    }
    err_t err = sack_already_installed(sack, &names, &found);
    if (err) {
        debugf(s, "something to install: %s", err);
        return false;
    }
    for (size_t i = 0; i < found.n; i++) {
        fprintf(stderr, "%s\n",
                dnf_format(LIBDNF5, "Package \"{}\" is already installed.", pkg_nevra(found.v[i])));
    }
    fputc('\n', stderr);
    puts(dnf_text(LIBDNF5_CLI, "Nothing to do."));
    return true;
}

// Enables the Copr projects the targets need, then installs all of them in
// a single transaction.
int install_targets(struct settings *s, const targets *list, const strvec *flags) {
    if (!flags->n && nothing_to_do(s, list)) {
        return 0;
    }
    strvec args = {0}, enabled = {0};
    argv_add(&args, flags);
    for (size_t i = 0; i < list->n; i++) {
        const struct target *t = &list->v[i];
        if (t->copr && !strvec_has(&enabled, t->copr)) {
            vec_push(&enabled, (char *)t->copr);
            // btd already asked, so dnf5's own Copr disclaimer gets a -y.
            strvec enable = argv_of("copr", "enable", t->copr, "-y", NULL);
            int code = run_dnf(s, true, &enable);
            if (code) {
                return code;
            }
        }
        vec_push(&args, (char *)t->spec);
    }
    int code = transact_install(s, &args);
    if (code == LET_DNF5) {
        strvec dnf = argv_of("install", NULL);
        argv_add(&dnf, &args);
        code = run_dnf(s, true, &dnf);
    }
    return code;
}

int cmd_install(struct settings *s, const strvec *args) {
    if (s->elevated) { // the btd that started this one did the rest
        return transact_install(s, args);
    }
    targets list = {0};
    strvec flags = {0};
    for (size_t i = 0; i < args->n; i++) {
        if (*args->v[i] == '-') {
            vec_push(&flags, args->v[i]);
            continue;
        }
        struct target t;
        err_t err = resolve(s, args->v[i], &t);
        if (err) {
            return fail(err);
        }
        vec_push(&list, t);
    }
    return install_targets(s, &list, &flags);
}

// `btd autoremove`: remove the packages that were installed as dependencies
// and that nothing needs anymore. btd works out the list itself; when it is
// empty, it says so without starting a transaction or asking for a password.
int cmd_autoremove(struct settings *s, const strvec *args) {
    if (args->n) {
        return LET_DNF5;
    }
    struct sack sack = {0};
    rpmpkgs unneeded = {0};
    err_t err = sack_open(&sack);
    if (err || (err = dnfconf_check(&sack.conf)) || (err = deps_unneeded(sack.db, &unneeded))) {
        debugf(s, "running dnf5 autoremove: %s", err);
        return LET_DNF5;
    }
    if (!unneeded.n) {
        puts(dnf_text(LIBDNF5_CLI, "Nothing to do."));
        return 0;
    }
    for (size_t i = 0; i < unneeded.n; i++) {
        debugf(s, "no longer needed: %s", rpmpkg_nevra(unneeded.v[i]));
    }
    return transact_autoremove(s);
}
