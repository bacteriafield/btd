#include "../../includes/cli.h"

#include "../../includes/i18n.h"

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

// Every command btd knows, with dnf5's aliases, so `btd in foo` still gets
// the Copr fallback. Commands without a function always go to dnf5.
//
// This is the command list of dnf5 5.4: a command added to dnf5 must be
// added here too, otherwise `btd <command>` searches for it instead.
static const struct command {
    const char *name;
    const char *dnf; // the name dnf5 gets, when it is not the same
    command_fn *run;
    bool reads; // runs as the user; the others need root
} commands[] = {
    {"install", NULL, cmd_install, false},
    {"in", "install", cmd_install, false},
    {"-i", "install", cmd_install, false},
    {"search", NULL, cmd_search, true},
    {"se", "search", cmd_search, true},
    {"-s", "search", cmd_search, true},
    {"autoremove", NULL, cmd_autoremove, false},
    {"-a", "autoremove", cmd_autoremove, false},
    {"info", NULL, cmd_info, true},
    {"if", "info", cmd_info, true},
    {"list", NULL, cmd_list, true},
    {"ls", "list", cmd_list, true},
    {"check-upgrade", NULL, cmd_check_upgrade, true},
    {"check-update", "check-upgrade", cmd_check_upgrade, true},
    {"provides", NULL, cmd_provides, true},
    {"leaves", NULL, cmd_leaves, true},
    {"repo", NULL, cmd_repo, false},

    {"upgrade", NULL, cmd_upgrade, false},
    {"up", "upgrade", cmd_upgrade, false},
    {"update", "upgrade", cmd_upgrade, false},
    {"-u", "upgrade", cmd_upgrade, false},
    {"remove", NULL, cmd_remove, false},
    {"rm", "remove", cmd_remove, false},
    {"-r", "remove", cmd_remove, false},

    {"downgrade", NULL, cmd_downgrade, false},
    {"dg", "downgrade", cmd_downgrade, false},
    {"reinstall", NULL, cmd_reinstall, false},
    {"rei", "reinstall", cmd_reinstall, false},
    {"distro-sync", NULL, cmd_distro_sync, false},
    {"dsync", "distro-sync", cmd_distro_sync, false},
    {"advisory", NULL, NULL, false},
    {"build-dep", NULL, NULL, false},
    {"builddep", NULL, NULL, false},
    {"changelog", NULL, NULL, true},
    {"check", NULL, NULL, true},
    {"clean", NULL, cmd_clean, false},
    {"config-manager", NULL, NULL, false},
    {"copr", NULL, NULL, false},
    {"debuginfo-install", NULL, NULL, false},
    {"deptree", NULL, NULL, true},
    {"do", NULL, NULL, false},
    {"download", NULL, NULL, true},
    {"environment", NULL, NULL, false},
    {"group", NULL, cmd_group, false},
    {"grp", "group", cmd_group, false},
    {"history", NULL, cmd_history, false},
    {"makecache", NULL, cmd_makecache, false},
    {"manifest", NULL, NULL, false},
    {"mark", NULL, cmd_mark, false},
    {"mc", "makecache", cmd_makecache, false},
    {"module", NULL, NULL, false},
    {"needs-restarting", NULL, NULL, true},
    {"offline", NULL, NULL, false},
    {"offline-distrosync", NULL, NULL, false},
    {"offline-upgrade", NULL, NULL, false},
    {"replay", NULL, NULL, false},
    {"repoclosure", NULL, NULL, true},
    {"repoinfo", NULL, NULL, true},
    {"repolist", NULL, NULL, true},
    {"repomanage", NULL, NULL, false},
    {"repoquery", NULL, NULL, true},
    {"reposync", NULL, NULL, false},
    {"rq", NULL, NULL, true},
    {"status", NULL, NULL, true},
    {"swap", NULL, cmd_swap, false},
    {"system-upgrade", NULL, NULL, false},
    {"updateinfo", NULL, NULL, false},
    {"upgrade-minimal", NULL, NULL, false},
    {"versionlock", NULL, NULL, false},
};

static const struct command *find_command(const char *name) {
    for (size_t i = 0; i < COUNT(commands); i++) {
        if (streq(commands[i].name, name)) {
            return &commands[i];
        }
    }
    return NULL;
}

// Whether a passed-through dnf5 call must be elevated: read-only commands
// and `<command> list|info` run as the user.
static bool needs_root(const strvec *args) {
    const struct command *command = NULL;
    for (size_t i = 0; i < args->n; i++) {
        if (*args->v[i] == '-') {
            continue;
        }
        if (command) {
            return !streq(args->v[i], "list") && !streq(args->v[i], "info");
        }
        command = find_command(args->v[i]);
        if (!command || command->reads) {
            return !command;
        }
    }
    return true;
}

static const char *usage(void) {
    return _("usage: btd [command] [options] [targets]\n"
             "\n"
             "commands:\n"
             "  btd                        upgrade the system\n"
             "  btd <term>                 search official repos and Copr, then pick what to install\n"
             "  btd install|in|-i <pkg>    install from official repos, falling back to Copr\n"
             "  btd install owner/project/pkg\n"
             "                             install pkg from that Copr project\n"
             "  btd search|se|-s <term>    search official repos and Copr\n"
             "  btd upgrade|up|-u          upgrade packages\n"
             "  btd remove|rm|-r <pkg>     remove packages\n"
             "  btd autoremove|-a          remove dependencies nothing needs anymore\n"
             "  btd <dnf command>          any other dnf5 command is passed through\n"
             "\n"
             "options:\n"
             "  -h, --help                 show this help\n"
             "  --version                  show btd's version\n"
             "  -y, --assumeyes            answer yes to btd and dnf questions\n"
             "  --save                     save the given options to the config file\n"
             "  --copr-url <url>           Copr server\n"
             "  --dnf-bin <path>           dnf5 binary\n"
             "  --sudo-bin <path>          privilege elevator (sudo, run0, doas, pkexec)\n"
             "  --sudo-flags <flags>       flags for the privilege elevator\n"
             "  --[no-]bottom-up           show the best match last, next to the prompt\n"
             "  --[no-]single-line-results show each result on one line\n"
             "  --[no-]debug               print the commands and URLs btd runs\n");
}

// Applies btd's flags to the settings and collects the arguments left for
// the command; `--` stops parsing.
static err_t parse_flags(struct settings *s, char **argv, strvec *rest) {
    const struct {
        const char *flag;
        char **value;
    } strings[] = {
        {"--copr-url", &s->copr_url},
        {"--dnf-bin", &s->dnf_bin},
        {"--sudo-bin", &s->sudo_bin},
        {"--sudo-flags", &s->sudo_flags},
    };
    const struct {
        const char *flag;
        bool *value;
        bool negatable;
    } bools[] = {
        {"--bottom-up", &s->bottom_up, true}, {"--single-line-results", &s->single_line_results, true},
        {"--debug", &s->debug, true},         {"--save", &s->save, false},
        {"-y", &s->assume_yes, false},        {"--assumeyes", &s->assume_yes, false},
        {"--assumeno", &s->assume_no, false}, {"--elevated", &s->elevated, false},
    };

    for (; *argv; argv++) {
        const char *arg = *argv;
        bool used = false;
        if (streq(arg, "--")) {
            for (argv++; *argv; argv++) {
                vec_push(rest, *argv);
            }
            return NULL;
        }
        for (size_t i = 0; i < COUNT(strings) && !used; i++) {
            size_t n = strlen(strings[i].flag);
            if (strncmp(arg, strings[i].flag, n) != 0 || (arg[n] && arg[n] != '=')) {
                continue;
            }
            used = true;
            if (arg[n]) {
                *strings[i].value = (char *)arg + n + 1;
            } else if (argv[1]) {
                *strings[i].value = *++argv;
            } else {
                return errf(_("flag %s requires a value"), strings[i].flag);
            }
        }
        for (size_t i = 0; i < COUNT(bools) && !used; i++) {
            bool negated =
                bools[i].negatable && has_prefix(arg, "--no-") && streq(arg + 5, bools[i].flag + 2);
            if (negated || streq(arg, bools[i].flag)) {
                *bools[i].value = !negated;
                used = true;
            }
        }
        if (!used) {
            vec_push(rest, *argv);
        }
    }
    return NULL;
}

static struct sack sack;
static enum { UNTRIED, USABLE, UNUSABLE } sack_state;

struct sack *native_sack(const struct settings *s) {
    if (sack_state == UNTRIED) {
        err_t err = sack_load(&sack);
        sack_state = err ? UNUSABLE : USABLE;
        if (err) {
            debugf(s, "not reading dnf5's cache directly: %s", err);
        }
    }
    return sack_state == USABLE ? &sack : NULL;
}

struct sack *fresh_sack(const struct settings *s) {
    struct sack *found = native_sack(s);
    if (found || !sack.stale || !refresh_cache(s)) {
        return found;
    }
    sack = (struct sack){0};
    sack_state = UNTRIED;
    return native_sack(s);
}

// Runs the command in args: btd's own, a dnf5 passthrough, or the
// interactive search for anything else.
static int run_command(struct settings *s, const strvec *args) {
    strvec upgrade = argv_of("upgrade", NULL);
    args = args->n ? args : &upgrade;
    const char *name = args->v[0];
    if (streq(name, "-h") || streq(name, "--help")) {
        fputs(usage(), stdout);
        fputs(_("\n"
                "answered from dnf5's cache:\n"
                "  info, list, check-upgrade, provides, leaves, repo list\n"
                "\n"
                "run through libdnf5:\n"
                "  install, upgrade, remove, autoremove, downgrade, reinstall, distro-sync, swap,\n"
                "  mark user|dependency|weak, group install|remove|upgrade,\n"
                "  history undo|redo|rollback, makecache, clean\n"
                "\n"
                "Options these do not know, and every other command, go to dnf5.\n"),
              stdout);
        return 0;
    }
    if (streq(name, "--version")) {
        puts("btd v" BTD_VERSION);
        return 0;
    }
    const struct command *command = find_command(name);
    if (!command && *name != '-') {
        return interactive(s, args);
    }
    strvec rest = {.v = args->v + 1, .n = args->n - 1};
    if (command && command->run) {
        int code = command->run(s, &rest);
        if (code != LET_DNF5) {
            return code;
        }
    }
    strvec dnf = argv_of(command && command->dnf ? command->dnf : name, NULL);
    argv_add(&dnf, &rest);
    return run_dnf(s, needs_root(&dnf), &dnf);
}

int cli_main(int argc, char **argv) {
    i18n_init();
    setvbuf(stdout, NULL, isatty(STDOUT_FILENO) ? _IOLBF : _IOFBF, 1 << 16);

    struct settings s;
    strvec args = {0};
    char *path = settings_path();
    settings_load(&s, path);
    err_t err = argc > 0 ? parse_flags(&s, argv + 1, &args) : NULL;
    if (geteuid() == 0 && !s.elevated) {
        warn(_("avoid running btd as root"));
    }
    if (err) {
        return fail(err);
    }
    if (s.save) {
        if ((err = settings_save(&s, path))) {
            return fail(err);
        }
        if (!args.n) {
            return 0;
        }
    }
    int code = run_command(&s, &args);
    if (fflush(stdout) != 0 && !code) { // e.g. a full disk
        code = 1;
    }
    return code;
}
