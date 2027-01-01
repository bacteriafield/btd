#include "../../includes/cli.h"
#include "../../includes/deps.h"
#include "../../includes/i18n.h"
#include "../../includes/search.h"

#include <stdio.h>
#include <stdlib.h>

// Asks before enabling a Copr project, which can replace any package on the
// system once enabled.
static err_t confirm_copr(const struct settings *s, const char *project) {
    warn(xasprintf(
        _("%s is a third-party Copr repository: once enabled, it can replace any package on your system."),
        project));
    return confirm(s, xasprintf(_("Enable %s?"), project)) ? NULL : _("aborted");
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

// Returns true, after printing what dnf5 would, when installing names would
// change nothing: they are all installed already. That saves the
// transaction, and the password prompt.
static bool nothing_to_do(struct settings *s, const strvec *names) {
    pkgs found = {0};
    struct sack *sack = names->n ? native_sack(s) : NULL;
    if (!sack) {
        return false;
    }
    err_t err = sack_already_installed(sack, names, &found);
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

// `btd install <spec>...`. What a spec is about (a package, a version, a
// capability, a program, a @group, a file...) is for libdnf5 to say, with
// the options given: btd guessing it would find less than dnf5 does.
int cmd_install(struct settings *s, const strvec *args) {
    bool plain = !s->elevated; // the btd that started this one already checked
    for (size_t i = 0; i < args->n; i++) {
        plain &= *args->v[i] != '-';
    }
    return plain && nothing_to_do(s, args) ? 0 : transact_install(s, args);
}

// Enables the Copr projects the targets need, then installs all of them in
// a single transaction.
int install_targets(struct settings *s, const targets *list) {
    strvec specs = {0}, enabled = {0};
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
        vec_push(&specs, (char *)t->spec);
    }
    int code = enabled.n ? transact_install(s, &specs) : cmd_install(s, &specs);
    if (code == LET_DNF5) {
        strvec dnf = argv_of("install", NULL);
        argv_add(&dnf, &specs);
        code = run_dnf(s, true, &dnf);
    }
    return code;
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
