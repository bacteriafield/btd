// The commands that change the system, through libdnf5.
#include "../../includes/bridge.h"
#include "../../includes/cli.h"
#include "../../includes/i18n.h"
#include "../../includes/menu.h"
#include "../../includes/output.h"
#include "../../includes/plan.h"
#include "../../includes/preview.h"
#include "../../includes/progress.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

// Loads the libdnf5 module; NULL when dnf5 has to run instead: the module is
// not installed, or was built for another version of libdnf5.
static const struct dnf_api *load_api(const struct settings *s) {
    static const struct dnf_api *api;
    if (api) {
        return api;
    }
    const struct dnf_api *(*get)(void) = NULL;
    void *symbol = load_symbol(s, "btd-dnf.so", DNF_BRIDGE_SYMBOL);
    if (symbol) {
        memcpy(&get, &symbol, sizeof(get));
        api = get();
    }
    if (api && api->version != DNF_BRIDGE_VERSION) {
        debugf(s, "btd-dnf.so is of another version of btd");
        api = NULL;
    }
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

// ---- Running a transaction ----

struct job {
    enum dnf_action action;
    const char *spec;
};
typedef vec(struct job) jobs;

// A libdnf5 session, from opening it to having a plan. That can go on in a
// thread, while the user reads the plan libbtd made and decides; what
// libdnf5 has to say meanwhile waits for the answer.
struct session {
    const struct dnf_api *api;
    const struct request *request;
    const jobs *jobs;
    struct dnf_ui ui;     // the one that prints
    pthread_mutex_t talk; // held while the user is being asked
    struct dnf *d;
    struct dnf_plan plan;
    const char *err;
};

static void on_message(void *arg, const char *text) {
    struct session *ses = arg;
    pthread_mutex_lock(&ses->talk);
    ses->ui.message(ses->ui.arg, text);
    pthread_mutex_unlock(&ses->talk);
}

static bool on_import_key(void *arg, const struct dnf_key *key) {
    struct session *ses = arg;
    pthread_mutex_lock(&ses->talk);
    bool ok = ses->ui.import_key(ses->ui.arg, key);
    pthread_mutex_unlock(&ses->talk);
    return ok;
}

static void on_transfer(void *arg, size_t id, const char *name, double size, double done,
                        enum dnf_transfer state, const char *note) {
    struct session *ses = arg;
    pthread_mutex_lock(&ses->talk);
    ses->ui.transfer(ses->ui.arg, id, name, size, done, state, note);
    pthread_mutex_unlock(&ses->talk);
}

static void on_step(void *arg, enum dnf_step step, const char *package, uint64_t done, uint64_t total) {
    struct session *ses = arg;
    pthread_mutex_lock(&ses->talk);
    ses->ui.step(ses->ui.arg, step, package, done, total);
    pthread_mutex_unlock(&ses->talk);
}

static void *prepare(void *arg) {
    struct session *ses = arg;
    struct dnf_ui ui = {ses, on_message, on_import_key, on_transfer, on_step};
    ses->err = ses->api->open(&ses->request->options, &ui, &ses->d);
    for (size_t i = 0; i < ses->jobs->n && !ses->err; i++) {
        ses->err = ses->api->add(ses->d, ses->jobs->v[i].action, ses->jobs->v[i].spec);
    }
    if (!ses->err) {
        ses->err = ses->api->resolve(ses->d, &ses->plan);
    }
    return NULL;
}

static bool ask_plan(const struct settings *s, const struct request *r, const struct dnf_plan *plan) {
    plan_print(stdout, plan, terminal_width(stdout));
    if (r->options.download_only) {
        puts(_("The packages will only be downloaded."));
    }
    return confirm(s, _("Is this ok?"));
}

// Shows libdnf5's plan and asks, unless the user said yes to this very one
// already, and carries it out.
static int run_plan(const struct session *ses, const struct settings *s, const struct dnf_plan *accepted,
                    struct progress *progress) {
    const struct dnf_plan *plan = &ses->plan;
    const struct request *r = ses->request;
    if (ses->err) {
        return fail(ses->err);
    }
    if (!accepted || !plan_same(accepted, plan)) {
        if (accepted) {
            warn(_("libdnf5 worked out a different transaction. This is the one that will run:"));
        }
        for (size_t i = 0; i < plan->problems.n; i++) {
            fprintf(stderr, "%s\n", plan->problems.v[i]);
        }
        if (plan->failed) {
            return 1;
        }
        if (!plan->n && !plan->ngroups) {
            puts(dnf_text(LIBDNF5_CLI, "Nothing to do."));
            return 0;
        }
        if (plan->problems.n) {
            fputc('\n', stderr);
        }
        if (!ask_plan(s, r, plan)) {
            return fail(_("aborted"));
        }
    }

    size_t inbound = 0;
    for (size_t i = 0; i < plan->n; i++) {
        enum dnf_change change = plan->items[i].change;
        inbound += change != DNF_CHANGE_REMOVE && change != DNF_CHANGE_REASON;
    }
    if (inbound) {
        progress_expect(progress, inbound);
        const char *err = ses->api->download(ses->d);
        progress_end(progress);
        if (err) {
            return fail(err);
        }
    }
    if (r->options.download_only) {
        return 0;
    }
    size_t changes = plan->nreplaced;
    for (size_t i = 0; i < plan->n; i++) {
        changes += plan->items[i].change != DNF_CHANGE_REASON;
    }
    progress_expect(progress, changes);
    const char *err = ses->api->commit(ses->d);
    progress_end(progress);
    if (err) {
        return fail(err);
    }
    puts(dnf_text(DNF5, "Complete!"));
    return 0;
}

// Whether libbtd can plan these jobs: one kind of action, on everything or
// on named packages, with no option that changes the outcome.
static bool can_preview(const struct settings *s, const struct request *r, const jobs *list, strvec *specs) {
    const struct dnf_options *o = &r->options;
    bool remove = list->v[0].action == DNF_REMOVE;
    if (s->assume_yes || s->assume_no || o->refresh || (o->allow_erasing && !remove) || o->skip_broken ||
        o->skip_unavailable || o->minimal || o->installroot || o->releasever || r->setopts.n || r->enable.n ||
        r->disable.n || r->only.n || r->types.n || r->advisories.n) {
        return false;
    }
    for (size_t i = 0; i < list->n; i++) {
        if (list->v[i].action != list->v[0].action) {
            return false;
        }
        if (list->v[i].spec) {
            vec_push(specs, (char *)list->v[i].spec);
        }
    }
    return true;
}

// Runs jobs in one transaction, or LET_DNF5.
static int run_jobs(struct settings *s, struct request *r, const jobs *list) {
    const struct dnf_api *api = load_api(s);
    if (!api || access("/usr", W_OK) != 0) { // image-based systems have their own rules
        return LET_DNF5;
    }
    bool groups = false;
    for (size_t i = 0; i < list->n; i++) {
        enum dnf_action action = list->v[i].action;
        groups |= action == DNF_GROUP_INSTALL || action == DNF_GROUP_REMOVE || action == DNF_GROUP_UPGRADE ||
                  (list->v[i].spec && *list->v[i].spec == '@');
        // Removals and reasons are about installed packages only.
        r->options.available |= action != DNF_REMOVE && action != DNF_AUTOREMOVE && action != DNF_MARK_USER &&
                                action != DNF_MARK_DEPENDENCY && action != DNF_MARK_WEAK &&
                                action != DNF_GROUP_REMOVE;
    }
    // `remove` takes along what needs the package, as in dnf5.
    r->options.allow_erasing |=
        list->n && list->v[0].action == DNF_REMOVE && list->v[list->n - 1].action == DNF_REMOVE;
    // Groups and advisories take a good part of the loading time. They can
    // be left out when nothing here is about them and the cache is fresh;
    // otherwise libdnf5 is about to download it, and has to get all of it.
    bool plain = !groups && !r->types.n && !r->advisories.n && !r->options.refresh && !r->options.installroot;
    r->options.packages_only = plain && r->options.available && native_sack(s);
    r->options.assume_yes = s->assume_yes;
    r->options.assume_no = s->assume_no;

    struct progress *progress = progress_new(s, stdout);
    struct session ses = {.api = api, .request = r, .jobs = list, .ui = progress_ui(progress)};
    pthread_mutex_init(&ses.talk, NULL);

    // libdnf5 starts on the same transaction while libbtd plans it.
    strvec specs = {0};
    pthread_t thread;
    bool preview = can_preview(s, r, list, &specs), asked = false, yes = false;
    struct dnf_plan plan;
    pthread_mutex_lock(&ses.talk);
    bool threaded = preview && pthread_create(&thread, NULL, prepare, &ses) == 0;
    if (threaded && preview_plan(s, list->v[0].action, &specs, &plan)) {
        asked = true;
        yes = ask_plan(s, r, &plan);
    }
    pthread_mutex_unlock(&ses.talk);
    if (threaded && asked && !yes) {
        // libdnf5 is let finish, to leave nothing halfway, unless what it is
        // doing is waiting for another program to leave the rpmdb.
        struct timespec limit;
        clock_gettime(CLOCK_REALTIME, &limit);
        limit.tv_sec += 10;
        if (pthread_timedjoin_np(thread, NULL, &limit) != 0) {
            fail(_("aborted"));
            fflush(NULL);
            _exit(1);
        }
    } else if (threaded) {
        pthread_join(thread, NULL);
    } else {
        prepare(&ses);
    }
    progress_end(progress);
    int code = asked && !yes ? fail(_("aborted")) : run_plan(&ses, s, asked ? &plan : NULL, progress);
    if (ses.d) {
        api->close(ses.d);
    }
    pthread_mutex_destroy(&ses.talk);
    return code;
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

// Runs a command as one action on each of its specs. need_specs: without
// any, dnf5 gives the error; otherwise it means the whole system.
static int run_action(struct settings *s, const char *command, enum dnf_action action, const strvec *args,
                      bool need_specs) {
    struct request r = {0};
    int code;
    if ((need_specs && !args->n) || start(s, command, args, &r, &code)) {
        return args->n || !need_specs ? code : LET_DNF5;
    }
    if (need_specs && !r.specs.n) {
        return LET_DNF5;
    }
    jobs list = {0};
    for (size_t i = 0; i < r.specs.n; i++) {
        vec_push(&list, (struct job){action, r.specs.v[i]});
    }
    if (!r.specs.n) {
        vec_push(&list, (struct job){action, NULL});
    }
    return run_jobs(s, &r, &list);
}

int transact_install(struct settings *s, const strvec *args) {
    return run_action(s, "install", DNF_INSTALL, args, true);
}

int cmd_remove(struct settings *s, const strvec *args) {
    return run_action(s, "remove", DNF_REMOVE, args, true);
}

int cmd_upgrade(struct settings *s, const strvec *args) {
    return run_action(s, "upgrade", DNF_UPGRADE, args, false);
}

int cmd_downgrade(struct settings *s, const strvec *args) {
    return run_action(s, "downgrade", DNF_DOWNGRADE, args, true);
}

int cmd_reinstall(struct settings *s, const strvec *args) {
    return run_action(s, "reinstall", DNF_REINSTALL, args, true);
}

int cmd_distro_sync(struct settings *s, const strvec *args) {
    return run_action(s, "distro-sync", DNF_DISTRO_SYNC, args, false);
}

int transact_autoremove(struct settings *s) {
    return run_action(s, "autoremove", DNF_AUTOREMOVE, &(strvec){0}, false);
}

// `btd swap <installed> <new>`: both in one transaction, so what needs one
// of them is never left without either.
int cmd_swap(struct settings *s, const strvec *args) {
    struct request r = {0};
    int code;
    if (start(s, "swap", args, &r, &code)) {
        return code;
    }
    if (r.specs.n != 2) {
        return LET_DNF5;
    }
    r.options.allow_erasing = true;
    jobs list = {0};
    vec_push(&list, (struct job){DNF_REMOVE, r.specs.v[0]});
    vec_push(&list, (struct job){DNF_INSTALL, r.specs.v[1]});
    return run_jobs(s, &r, &list);
}

// Runs `btd <command> <word> <spec>...`, where each word is an action of its
// own.
struct word {
    const char *word;
    enum dnf_action action;
};

static int run_word(struct settings *s, const char *command, const struct word *words, size_t n,
                    const strvec *args, bool one_spec) {
    const struct word *found = NULL;
    for (size_t i = 0; i < n && args->n; i++) {
        found = streq(args->v[0], words[i].word) ? &words[i] : found;
    }
    struct request r = {0};
    int code;
    if (!found) { // list, info...
        return LET_DNF5;
    }
    if (start(s, command, args, &r, &code)) {
        return code;
    }
    if (r.specs.n < 2 || (one_spec && r.specs.n != 2)) {
        return LET_DNF5;
    }
    jobs list = {0};
    for (size_t i = 1; i < r.specs.n; i++) {
        vec_push(&list, (struct job){found->action, r.specs.v[i]});
    }
    return run_jobs(s, &r, &list);
}

// `btd mark user|dependency|weak <pkg>...`: why a package is installed,
// which is what autoremove goes by.
int cmd_mark(struct settings *s, const strvec *args) {
    static const struct word words[] = {
        {"user", DNF_MARK_USER}, {"dependency", DNF_MARK_DEPENDENCY}, {"weak", DNF_MARK_WEAK}};
    return run_word(s, "mark", words, COUNT(words), args, false);
}

int cmd_group(struct settings *s, const strvec *args) {
    static const struct word words[] = {
        {"install", DNF_GROUP_INSTALL}, {"remove", DNF_GROUP_REMOVE}, {"upgrade", DNF_GROUP_UPGRADE}};
    return run_word(s, "group", words, COUNT(words), args, false);
}

// `btd history undo|redo|rollback <id>`. Ids like last-1 go to dnf5.
int cmd_history(struct settings *s, const strvec *args) {
    static const struct word words[] = {
        {"undo", DNF_HISTORY_UNDO}, {"redo", DNF_HISTORY_REDO}, {"rollback", DNF_HISTORY_ROLLBACK}};
    if (args->n < 2 || strspn(args->v[1], "0123456789") != strlen(args->v[1])) {
        return LET_DNF5;
    }
    return run_word(s, "history", words, COUNT(words), args, true);
}

// ---- The metadata cache ----

bool refresh_cache(const struct settings *s) {
    const struct dnf_api *api = load_api(s);
    if (!api) {
        return false;
    }
    struct progress *progress = progress_new(s, stderr);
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
    struct progress *progress = progress_new(s, stdout);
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
