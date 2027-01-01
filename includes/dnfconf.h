// dnf5's configuration, as far as btd needs it: main options, variables, and
// the repositories with the directory where dnf5 caches each one. Paths and
// defaults are dnf5's.
#pragma once

#include "rpmdb.h"

#define DNF_CONF "/etc/dnf/dnf.conf"
#define DNF_STATE_DIR "/usr/lib/sysimage/libdnf5"

// The configuration uses something btd does not model, so its answer could
// differ from dnf5's: the caller has to use the full library instead.
extern const char ERR_UNSUPPORTED[];

// One [name] of an ini file, in file order.
struct section {
    char *name;
    struct map opts; // option -> value
};
typedef vec(struct section) sections;

// Parses a dnf configuration file: [section] headers, key=value lines, # and
// ; comments, and indented continuation lines, which extend the previous
// value. A missing file has no sections.
err_t ini_read(const char *path, sections *out);

struct repoconf {
    const char *id;
    const char *file; // the .repo file defining it
    struct map opts;
    bool enabled;
    int priority; // lower wins
};

struct dnfconf {
    struct map main;
    sections mains; // the [main] of each file, in the order they apply
    struct map vars;
    vec(struct repoconf) repos; // enabled and disabled ones, in dnf5's order
};

// Reads the main configuration, the variables and the repositories, in the
// order dnf5 reads them.
err_t dnfconf_load(struct rpmdb *db, struct dnfconf *c);
// ERR_UNSUPPORTED when an option hides packages from queries (excludes,
// modules, locked versions...).
err_t dnfconf_check(const struct dnfconf *c);

// The name of a repository's cache directory: its id and the first 8 bytes
// of the SHA-256 of its metalink, mirrorlist or first baseurl, in hex.
err_t dnfconf_cache_name(const struct dnfconf *c, const struct repoconf *r, char **out);
// How long a repository's metadata stays fresh, in seconds, -1 for ever.
err_t dnfconf_expire(const struct dnfconf *c, const struct repoconf *r, int64_t *seconds);
// Expands $var and ${var}; unknown variables stay as they are.
err_t dnfconf_substitute(const struct dnfconf *c, const char *s, char **out);

// A list option that every file adds to: the defaults, then each file's. An
// empty first item drops what came before, and "glob:<path>" stands for the
// lines of the files it matches.
strvec dnfconf_list(const struct dnfconf *c, const char *option, const strvec *defaults);

err_t parse_bool(const char *v, bool def, bool *out);
// A number with an optional s, m, h or d unit, or -1 / "never".
err_t parse_seconds(const char *v, int64_t *out);

// Reads a field of every entry of one of dnf5's state files, whose lines
// look like: "bash.x86_64" = {reason = "User"}. Missing files are an error.
err_t state_read(const char *file, const char *field, struct map *out);
