// The commands that change the system, through libdnf5.
#include "bridge/bridge.h"
#include "cli.h"
#include "i18n.h"
#include "menu.h"
#include "output.h"
#include "progress.h"

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

// Loads the libdnf5 module; NULL when dnf5 has to run instead: the module is
// not installed, or was built for another version of libdnf5.
static const struct dnf_api *load_api(const struct settings *s) {
    static const struct dnf_api *api;
    if (api) {
        return api;
    }
    // Only this process's user can point btd somewhere else, not whoever
    // starts a privileged btd.
    const char *dir = secure_getenv("BTD_LIBDIR");
    char *path = xasprintf("%s/btd-dnf.so", dir && *dir ? dir : BTD_LIBDIR);
    void *lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    const struct dnf_api *(*get)(void) = NULL;
    void *symbol = lib ? dlsym(lib, DNF_BRIDGE_SYMBOL) : NULL;
    if (symbol) {
        memcpy(&get, &symbol, sizeof(get));
        api = get();
    }
    if (api && api->version != DNF_BRIDGE_VERSION) {
        api = NULL;
    }
    if (!api) {
        const char *why = lib ? "another version of btd" : dlerror();
        debugf(s, "not using libdnf5 directly: %s", why ? why : path);
    }
    free(path);
    return api;
}

// ---- Options ----

struct request {
    struct dnf_options options;
    strvec setopts, enable, disable, only, types, advisories;
    strvec specs;
};

// Takes the options btd knows out of args. false for any other one: dnf5
// has to run the command.
static bool parse_request(const strvec *args, struct request *r) {
    const struct {
        const char *name;
        bool *flag;
    } flags[] = {
        {"--refresh", &r->options.refresh},
        {"--allowerasing", &r->options.allow_erasing},
        {"--skip-broken", &r->options.skip_broken},
        {"--skip-unavailable", &r->options.skip_unavailable},
        {"--downloadonly", &r->options.download_only},
        {"--minimal", &r->options.minimal},
    };
    const struct {
        const char *name;
        strvec *list;
    } lists[] = {
        {"--setopt", &r->setopts},       {"--enable-repo", &r->enable},    {"--enablerepo", &r->enable},
        {"--disable-repo", &r->disable}, {"--disablerepo", &r->disable},   {"--repo", &r->only},
        {"--repoid", &r->only},          {"--advisories", &r->advisories}, {"--advisory", &r->advisories},
    };
    static const struct {
        const char *name, *type;
    } types[] = {{"--security", "security"},
                 {"--bugfix", "bugfix"},
                 {"--enhancement", "enhancement"},
                 {"--newpackage", "newpackage"}};
    static const struct {
        const char *name, *setopt;
    } setopts[] = {{"--best", "best=1"}, {"--no-best", "best=0"}, {"--nogpgcheck", NULL}};

    for (size_t i = 0; i < args->n; i++) {
        const char *arg = args->v[i];
        if (*arg != '-') {
            vec_push(&r->specs, args->v[i]);
            continue;
        }
        bool known = false;
        for (size_t f = 0; f < COUNT(flags); f++) {
            if (streq(arg, flags[f].name)) {
                *flags[f].flag = known = true;
            }
        }
        for (size_t t = 0; t < COUNT(types); t++) {
            if (streq(arg, types[t].name)) {
                vec_push(&r->types, (char *)types[t].type);
                known = true;
            }
        }
        for (size_t o = 0; o < COUNT(setopts); o++) {
            if (setopts[o].setopt && streq(arg, setopts[o].name)) {
                vec_push(&r->setopts, (char *)setopts[o].setopt);
                known = true;
            }
        }
        const char *eq = strchr(arg, '=');
        size_t n = eq ? (size_t)(eq - arg) : strlen(arg);
        for (size_t l = 0; l < COUNT(lists) && !known; l++) {
            if (strlen(lists[l].name) != n || strncmp(lists[l].name, arg, n) != 0) {
                continue;
            }
            const char *value = eq ? eq + 1 : i + 1 < args->n ? args->v[++i] : NULL;
            if (!value) {
                return false;
            }
            known = true;
            // Repositories and advisories can be lists; options cannot.
            strvec values = {0};
            if (lists[l].list == &r->setopts) {
                vec_push(&values, (char *)value);
            } else {
                values = split(value, ",");
            }
            argv_add(lists[l].list, &values);
        }
        const char *value = eq ? eq + 1 : NULL;
        if (value && has_prefix(arg, "--releasever=")) {
            r->options.releasever = value;
            known = true;
        } else if (value && has_prefix(arg, "--installroot=") && *value == '/') {
            r->options.installroot = value;
            known = true;
        }
        if (!known) {
            return false;
        }
    }
    r->options.setopts = (struct dnf_strings){r->setopts.v, r->setopts.n};
    r->options.enable_repos = (struct dnf_strings){r->enable.v, r->enable.n};
    r->options.disable_repos = (struct dnf_strings){r->disable.v, r->disable.n};
    r->options.only_repos = (struct dnf_strings){r->only.v, r->only.n};
    r->options.advisory_types = (struct dnf_strings){r->types.v, r->types.n};
    r->options.advisory_names = (struct dnf_strings){r->advisories.v, r->advisories.n};
    return true;
}

// Reads the options of a command, and runs btd again as root when it is not.
// Returns true when that settled it, with the exit code or LET_DNF5.
static bool start(struct settings *s, const char *command, const strvec *args, struct request *r, int *code) {
    *code = LET_DNF5;
    if (!parse_request(args, r)) {
        return true;
    }
    strvec line = argv_of(command, NULL);
    argv_add(&line, args);
    if (geteuid() != 0) {
        *code = run_self_as_root(s, &line);
        return true;
    }
    r->options.command_line = xasprintf("btd %s", join(line.v, line.n, " "));
    return false;
}

// ---- The metadata cache ----

bool refresh_cache(const struct settings *s) {
    const struct dnf_api *api = load_api(s);
    if (!api) {
        return false;
    }
    struct progress *progress = progress_new(s);
    struct dnf_ui ui = progress_ui(progress);
    struct dnf_options options = {.available = true};
    struct dnf *d;
    const char *err = api->open(&options, &ui, &d);
    if (!err) {
        err = api->load(d);
        progress_end(progress);
        if (err) {
            debugf(s, "cannot refresh the metadata: %s", err);
        }
        api->close(d);
    }
    return !err;
}

static int run_cache(struct settings *s, const char *command, const strvec *args, const char *what) {
    struct request r = {0};
    int code;
    if (start(s, command, args, &r, &code)) {
        return code;
    }
    const struct dnf_api *api = load_api(s);
    if (!api) {
        return LET_DNF5;
    }
    struct progress *progress = progress_new(s);
    struct dnf_ui ui = progress_ui(progress);
    struct dnf *d;
    r.options.available = true;
    const char *err = api->open(&r.options, &ui, &d);
    if (err) {
        return fail(err);
    }
    struct dnf_clean_stats stats;
    err = what ? api->clean(d, what, &stats) : api->load(d);
    progress_end(progress);
    if (err) {
        fail(err);
    } else if (what) {
        printf(_("Removed %zu files and %zu directories, %s in total. %zu errors."), stats.files, stats.dirs,
               format_size_short(stats.bytes), stats.errors);
        putchar('\n');
    } else {
        puts(_("The metadata cache is up to date."));
    }
    code = err ? 1 : 0;
    api->close(d);
    return code;
}

int cmd_makecache(struct settings *s, const strvec *args) {
    return run_cache(s, "makecache", args, NULL);
}

int cmd_clean(struct settings *s, const strvec *args) {
    static const char *const kinds[] = {"all", "packages", "metadata", "dbcache", "expire-cache"};
    for (size_t i = 0; i < COUNT(kinds) && args->n == 1; i++) {
        if (streq(args->v[0], kinds[i])) {
            return run_cache(s, "clean", args, kinds[i]);
        }
    }
    return LET_DNF5;
}
