// btd's command line.
#pragma once

#include "copr.h"
#include "run.h"
#include "sack.h"

// What a command returns when dnf5 has to answer instead.
#define LET_DNF5 (-1)

int cli_main(int argc, char **argv);

// dnf5's data read directly, or NULL when dnf5 has to be run instead: stale
// cache, unsupported configuration... It is loaded once.
struct sack *native_sack(const struct settings *s);
// The same, but downloads the repositories' metadata when it is old.
struct sack *fresh_sack(const struct settings *s);
// Downloads what is missing or old, through libdnf5; false when it cannot.
bool refresh_cache(const struct settings *s);

// The commands btd answers itself: args are what follows the command. Each
// returns an exit code or LET_DNF5.
typedef int command_fn(struct settings *s, const strvec *args);

// queries.c
command_fn cmd_info, cmd_list, cmd_check_upgrade, cmd_provides, cmd_leaves, cmd_repo;
// search.c
command_fn cmd_search;
int interactive(struct settings *s, const strvec *terms);
// install.c
command_fn cmd_install, cmd_autoremove;
// transact.c
command_fn cmd_remove, cmd_upgrade, cmd_downgrade, cmd_reinstall, cmd_distro_sync, cmd_swap, cmd_mark;
command_fn cmd_group, cmd_history, cmd_makecache, cmd_clean;
// install without looking for Copr projects, and autoremove without checking
// first whether there is anything to remove.
command_fn transact_install;
int transact_autoremove(struct settings *s);

// A package or project to install: a spec, and the Copr project to enable
// before, if any.
struct target {
    const char *spec;
    const char *copr; // owner/project, NULL for the enabled repositories
};
typedef vec(struct target) targets;

// Parses owner/project/pkg; false when arg is something else.
bool explicit_copr(const char *arg, struct target *t);
// Picks the package named term in a Copr project, or lets the user choose
// one, then asks before enabling the project.
err_t target_from_copr(struct settings *s, const struct project *p, const char *term, struct target *t);
int install_targets(struct settings *s, const targets *list, const strvec *flags);
