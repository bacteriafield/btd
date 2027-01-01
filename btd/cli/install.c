#include "../../includes/cli.h"
#include "../../includes/deps.h"
#include "../../includes/i18n.h"

#include <stdio.h>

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
