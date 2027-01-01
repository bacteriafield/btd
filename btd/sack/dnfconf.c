#include "../../includes/dnfconf.h"

#include "../../includes/sha256.h"

#include <errno.h>
#include <fnmatch.h>
#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/utsname.h>

const char ERR_UNSUPPORTED[] = "dnf5 configuration not supported by btd's fast path";

extern char **environ;

// Directories of drop-in files: a file in an earlier one hides those of the
// same name in later ones.
static const char *const conf_dirs[] = {"/etc/dnf/libdnf5.conf.d", "/usr/share/dnf5/libdnf.conf.d", NULL};
static const char *const override_dirs[] = {"/etc/dnf/repos.override.d", "/usr/share/dnf5/repos.override.d",
                                            NULL};
static const char repos_dirs[] = "/etc/yum.repos.d,/etc/distro.repos.d,/usr/share/dnf5/repos.d";
static const char vars_dirs[] = "/usr/share/dnf5/vars.d,/etc/dnf/vars"; // later ones win

#define LIST_SEPARATORS ", \t\n"

err_t ini_read(const char *path, sections *out) {
    char *text = read_file(path, NULL);
    if (!text) {
        return errno == ENOENT ? NULL : errf("%s: %s", path, strerror(errno));
    }
    struct section *cur = NULL;
    union mapval *last = NULL;
    for (char *line, *rest = text; (line = strsep(&rest, "\n"));) {
        bool indented = *line == ' ' || *line == '\t';
        char *s = trim(line);
        if (*s == '\0' || *s == '#' || *s == ';') {
            continue;
        }
        if (*s == '[') {
            size_t n = strlen(s);
            if (s[n - 1] != ']') {
                return errf("%s: bad section \"%s\"", path, s);
            }
            s[n - 1] = '\0';
            cur = vec_push(out, (struct section){.name = trim(s + 1)});
            last = NULL;
        } else if (indented) {
            if (last) {
                last->s = xasprintf("%s\n%s", last->s, s);
            }
        } else {
            char *eq = strchr(s, '=');
            if (!eq || !cur) {
                return errf("%s: bad line \"%s\"", path, s);
            }
            *eq = '\0';
            last = map_put(&cur->opts, trim(s));
            last->s = trim(eq + 1);
        }
    }
    return NULL;
}

static void copy_options(struct map *to, const struct map *from) {
    map_each(from, slot) {
        *map_put(to, slot->key) = slot->val;
    }
}

// The files with a suffix in dirs, sorted by file name.
static strvec drop_ins(const char *const *dirs, const char *suffix) {
    struct map seen = {0};
    strvec names = {0}, files = {0};
    for (; *dirs; dirs++) {
        strvec found = list_files(*dirs, suffix);
        for (size_t i = 0; i < found.n; i++) {
            if (!map_get(&seen, found.v[i])) {
                map_put(&seen, found.v[i])->s = xasprintf("%s/%s", *dirs, found.v[i]);
                vec_push(&names, found.v[i]);
            }
        }
    }
    strvec_sort(&names);
    for (size_t i = 0; i < names.n; i++) {
        vec_push(&files, (char *)map_str(&seen, names.v[i]));
    }
    return files;
}

err_t parse_bool(const char *v, bool def, bool *out) {
    static const char *const yes[] = {"1", "yes", "true", "on"}, *const no[] = {"0", "no", "false", "off"};
    *out = def;
    if (!*v) {
        return NULL;
    }
    for (size_t i = 0; i < COUNT(yes); i++) {
        if (strcasecmp(v, yes[i]) == 0 || strcasecmp(v, no[i]) == 0) {
            *out = strcasecmp(v, yes[i]) == 0;
            return NULL;
        }
    }
    return errf("bad boolean value \"%s\"", v);
}

err_t parse_seconds(const char *v, int64_t *out) {
    *out = -1;
    if (streq(v, "-1") || streq(v, "never")) {
        return NULL;
    }
    char *end;
    double n = strtod(v, &end);
    double unit = 1;
    if (end != v && *end) {
        switch (*end++) {
        case 's':
        case 'S':
            break;
        case 'm':
        case 'M':
            unit = 60;
            break;
        case 'h':
        case 'H':
            unit = 3600;
            break;
        case 'd':
        case 'D':
            unit = 86400;
            break;
        default:
            end--;
        }
    }
    if (end == v || *end || !(n >= 0) || n * unit > 1e15) {
        return errf("bad time value \"%s\"", v);
    }
    *out = (int64_t)(n * unit);
    return NULL;
}

// Maps a machine arch to its base arch, for the arches Fedora ships.
static const char *base_arch(const char *arch) {
    static const struct {
        const char *base, *arches[8];
    } table[] = {
        {"i386", {"i386", "i486", "i586", "i686", "athlon", "geode", "pentium3", "pentium4"}},
        {"armhfp", {"armv7l", "armv7hl", "armv7hnl", "armv8l", "armv8hl"}},
        {"x86_64", {"amd64", "ia32e", "x86_64_v2", "x86_64_v3", "x86_64_v4"}},
    };
    for (size_t i = 0; i < COUNT(table); i++) {
        for (size_t j = 0; j < COUNT(table[i].arches) && table[i].arches[j]; j++) {
            if (streq(table[i].arches[j], arch)) {
                return table[i].base;
            }
        }
    }
    return arch; // x86_64, aarch64, ppc64le, s390x, riscv64...
}

static int cmp_u32(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

// Finds the release version: the first installed package providing
// system-release(releasever), else system-release; its version, or the
// version of its "= ..." provide.
static err_t detect_releasever(struct rpmdb *db, struct map *vars) {
    static const char *const provides[] = {"system-release(releasever)", "system-release"};
    for (size_t i = 0; i < COUNT(provides); i++) {
        u32vec hnums = {0};
        err_t err = rpmdb_find_key(db, "Providename", provides[i], &hnums);
        if (err) {
            return err;
        }
        if (!hnums.n) {
            continue;
        }
        qsort(hnums.v, hnums.n, sizeof(uint32_t), cmp_u32); // rpm looks at the lowest number first
        struct rpmpkg *p;
        if ((err = rpmdb_package(db, hnums.v[0], RPM_DEPS, &p))) {
            return err;
        }
        map_put(vars, "releasever")->s = p->version;
        for (size_t d = 0; d < p->deps[DEP_PROVIDES].n; d++) {
            const struct rpmdep *dep = &p->deps[DEP_PROVIDES].v[d];
            if ((dep->flags & (RPM_LESS | RPM_GREATER | RPM_EQUAL)) != RPM_EQUAL || !*dep->version) {
                continue;
            }
            if (streq(dep->name, provides[i])) {
                map_put(vars, "releasever")->s = dep->version;
            } else if (streq(dep->name, "system-release(releasever_major)")) {
                map_put(vars, "releasever_major")->s = dep->version;
            } else if (streq(dep->name, "system-release(releasever_minor)")) {
                map_put(vars, "releasever_minor")->s = dep->version;
            }
        }
        return NULL;
    }
    return "cannot detect the release version";
}

// Collects dnf5's variables: files in the vars directories, then DNF_VAR_*
// and DNF0-9 from the environment, then arch, basearch and releasever
// detected from the system.
static err_t load_vars(struct rpmdb *db, struct dnfconf *c) {
    const char *dirs_opt = map_str(&c->main, "varsdir");
    strvec dirs = split(*dirs_opt ? dirs_opt : vars_dirs, LIST_SEPARATORS);
    for (size_t i = 0; i < dirs.n; i++) {
        strvec names = list_files(dirs.v[i], "");
        for (size_t j = 0; j < names.n; j++) {
            char *path = xasprintf("%s/%s", dirs.v[i], names.v[j]);
            char *text = read_file(path, NULL);
            if (!text) {
                return errf("%s: %s", path, strerror(errno));
            }
            text[strcspn(text, "\n")] = '\0';
            map_put(&c->vars, names.v[j])->s = text;
        }
    }
    for (char **e = environ; *e; e++) {
        const char *eq = strchr(*e, '=');
        if (!eq) {
            continue;
        }
        if (has_prefix(*e, "DNF_VAR_")) {
            const char *name = *e + strlen("DNF_VAR_");
            map_put(&c->vars, xstrndup(name, (size_t)(eq - name)))->s = eq + 1;
        } else if (eq - *e == 4 && has_prefix(*e, "DNF") && (*e)[3] >= '0' && (*e)[3] <= '9') {
            map_put(&c->vars, xstrndup(*e, 4))->s = eq + 1;
        }
    }

    if (!*map_str(&c->vars, "arch")) {
        struct utsname u;
        if (uname(&u) != 0) {
            return errf("uname: %s", strerror(errno));
        }
        map_put(&c->vars, "arch")->s = xstrdup(u.machine);
    }
    if (!*map_str(&c->vars, "basearch")) {
        map_put(&c->vars, "basearch")->s = base_arch(map_str(&c->vars, "arch"));
    }
    if (!*map_str(&c->vars, "releasever")) {
        err_t err = detect_releasever(db, &c->vars);
        if (err) {
            return err;
        }
    }
    if (!*map_str(&c->vars, "releasever_major")) {
        const char *rel = map_str(&c->vars, "releasever"), *dot = strchr(rel, '.');
        map_put(&c->vars, "releasever_major")->s = dot ? xstrndup(rel, (size_t)(dot - rel)) : rel;
        map_put(&c->vars, "releasever_minor")->s = dot ? dot + 1 : "";
    }
    return NULL;
}

err_t dnfconf_substitute(const struct dnfconf *c, const char *s, char **out) {
    struct strbuf b = {0};
    while (*s) {
        if (*s != '$') {
            size_t n = strcspn(s, "$");
            sb_add(&b, s, n);
            s += n;
            continue;
        }
        const char *name = s + 1, *end;
        size_t n;
        if (*name == '{') {
            name++;
            n = strcspn(name, "}");
            end = name + n + 1;
            // ${var:-word} and ${var:+word} are left to the full library.
            if (!name[n] || strcspn(name, ":-+") < n) {
                return ERR_UNSUPPORTED;
            }
        } else {
            n = strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_");
            end = name + n;
        }
        if (!n) {
            return ERR_UNSUPPORTED;
        }
        char *key = xstrndup(name, n);
        const union mapval *v = map_get(&c->vars, key);
        if (v) {
            sb_adds(&b, v->s);
        } else {
            sb_add(&b, s, (size_t)(end - s));
        }
        free(key);
        s = end;
    }
    *out = sb_str(&b);
    return NULL;
}

static err_t add_repos(struct dnfconf *c, const char *file, const sections *secs) {
    for (size_t i = 0; i < secs->n; i++) {
        if (streq(secs->v[i].name, "main")) {
            continue;
        }
        char *id;
        err_t err = dnfconf_substitute(c, secs->v[i].name, &id);
        if (err) {
            return err;
        }
        // The first definition of an id wins; dnf5 ignores the others.
        bool known = false;
        for (size_t j = 0; j < c->repos.n; j++) {
            known |= streq(c->repos.v[j].id, id);
        }
        if (!known) {
            vec_push(&c->repos, (struct repoconf){.id = id, .file = file, .opts = secs->v[i].opts});
        }
    }
    return NULL;
}

// Creates the repositories from dnf.conf's other sections and the .repo
// files, then applies the overrides.
static err_t load_repos(struct dnfconf *c, const sections *conf) {
    err_t err = add_repos(c, DNF_CONF, conf);
    if (err) {
        return err;
    }
    const char *dirs_opt = map_str(&c->main, "reposdir");
    strvec dirs = split(*dirs_opt ? dirs_opt : repos_dirs, LIST_SEPARATORS);
    for (size_t i = 0; i < dirs.n; i++) {
        strvec names = list_files(dirs.v[i], ".repo");
        for (size_t j = 0; j < names.n; j++) {
            char *file = xasprintf("%s/%s", dirs.v[i], names.v[j]);
            sections secs = {0};
            if ((err = ini_read(file, &secs)) || (err = add_repos(c, file, &secs))) {
                return err;
            }
        }
    }

    // Overrides: each section is a repository id glob whose options are
    // applied to every matching repository.
    strvec overrides = drop_ins(override_dirs, ".repo");
    for (size_t i = 0; i < overrides.n; i++) {
        sections secs = {0};
        if ((err = ini_read(overrides.v[i], &secs))) {
            return err;
        }
        for (size_t s = 0; s < secs.n; s++) {
            char *pattern;
            if ((err = dnfconf_substitute(c, secs.v[s].name, &pattern))) {
                return err;
            }
            for (size_t r = 0; r < c->repos.n; r++) {
                if (fnmatch(pattern, c->repos.v[r].id, 0) == 0) {
                    copy_options(&c->repos.v[r].opts, &secs.v[s].opts);
                }
            }
        }
    }

    for (size_t i = 0; i < c->repos.n; i++) {
        struct repoconf *r = &c->repos.v[i];
        if ((err = parse_bool(map_str(&r->opts, "enabled"), true, &r->enabled))) {
            return err;
        }
        const char *priority = map_str(&r->opts, "priority");
        r->priority = 99;
        if (*priority) {
            char *end;
            long v = strtol(priority, &end, 10);
            if (*end || v < INT32_MIN || v > INT32_MAX) {
                return errf("repository %s: bad priority \"%s\"", r->id, priority);
            }
            r->priority = (int)v;
        }
    }
    return NULL;
}

err_t dnfconf_load(struct rpmdb *db, struct dnfconf *c) {
    // Main options: drop-ins first, then dnf.conf.
    strvec files = drop_ins(conf_dirs, ".conf");
    vec_push(&files, DNF_CONF);
    sections conf = {0};
    for (size_t i = 0; i < files.n; i++) {
        sections secs = {0};
        err_t err = ini_read(files.v[i], &secs);
        if (err) {
            return err;
        }
        for (size_t s = 0; s < secs.n; s++) {
            if (streq(secs.v[s].name, "main")) {
                copy_options(&c->main, &secs.v[s].opts);
                vec_push(&c->mains, secs.v[s]);
            }
        }
        conf = secs; // the last one is dnf.conf
    }
    err_t err = load_vars(db, c);
    return err ? err : load_repos(c, &conf);
}

err_t dnfconf_check(const struct dnfconf *c) {
    static const char *const main_opts[] = {"excludepkgs", "exclude",  "includepkgs",
                                            "installroot", "cachedir", "system_cachedir"};
    static const char *const repo_opts[] = {"excludepkgs", "exclude", "includepkgs"};
    for (size_t i = 0; i < COUNT(main_opts); i++) {
        if (*map_str(&c->main, main_opts[i])) {
            return ERR_UNSUPPORTED;
        }
    }
    for (size_t i = 0; i < c->repos.n; i++) {
        const struct repoconf *r = &c->repos.v[i];
        const char *type = map_str(&r->opts, "type");
        if (r->enabled && *type && !streq(type, "rpm-md") && !streq(type, "rpm")) {
            return ERR_UNSUPPORTED;
        }
        for (size_t o = 0; r->enabled && o < COUNT(repo_opts); o++) {
            if (*map_str(&r->opts, repo_opts[o])) {
                return ERR_UNSUPPORTED;
            }
        }
    }
    struct stat st; // locked versions hide the other ones
    return stat("/etc/dnf/versionlock.toml", &st) == 0 && st.st_size > 0 ? ERR_UNSUPPORTED : NULL;
}

err_t dnfconf_cache_name(const struct dnfconf *c, const struct repoconf *r, char **out) {
    const char *source = map_str(&r->opts, "metalink");
    if (!*source) {
        source = map_str(&r->opts, "mirrorlist");
    }
    if (!*source) {
        strvec urls = split(map_str(&r->opts, "baseurl"), LIST_SEPARATORS);
        source = urls.n ? urls.v[0] : "";
    }
    char *url;
    err_t err = dnfconf_substitute(c, source, &url);
    if (err) {
        return err;
    }
    if (!*url) {
        url = xstrdup(r->id);
    }
    struct sha256 h;
    uint8_t sum[SHA256_SIZE];
    sha256_init(&h);
    sha256_add(&h, url, strlen(url));
    sha256_final(&h, sum);
    struct strbuf b = {0};
    sb_addf(&b, "%s-", r->id);
    for (int i = 0; i < 8; i++) {
        sb_addf(&b, "%02x", sum[i]);
    }
    *out = sb_str(&b);
    return NULL;
}

err_t dnfconf_expire(const struct dnfconf *c, const struct repoconf *r, int64_t *seconds) {
    const char *v = map_str(&r->opts, "metadata_expire");
    if (!*v) {
        v = map_str(&c->main, "metadata_expire");
    }
    return parse_seconds(*v ? v : "48h", seconds);
}

static void add_lines(strvec *out, const char *pattern) {
    glob_t found;
    if (glob(pattern, 0, NULL, &found) == 0) {
        for (size_t i = 0; i < found.gl_pathc; i++) {
            char *text = read_file(found.gl_pathv[i], NULL);
            strvec lines = text ? split(text, "\n") : (strvec){0};
            for (size_t l = 0; l < lines.n; l++) {
                char *line = trim(lines.v[l]);
                if (*line && *line != '#') {
                    vec_push(out, line);
                }
            }
            free(lines.v);
        }
        globfree(&found);
    }
}

strvec dnfconf_list(const struct dnfconf *c, const char *option, const strvec *defaults) {
    strvec items = {0}, out = {0};
    for (size_t i = 0; i < defaults->n; i++) {
        vec_push(&items, defaults->v[i]);
    }
    for (size_t i = 0; i < c->mains.n; i++) {
        const union mapval *value = map_get(&c->mains.v[i].opts, option);
        if (!value) {
            continue;
        }
        if (!*value->s || *value->s == ',') {
            items.n = 0;
        }
        strvec more = split(value->s, LIST_SEPARATORS);
        for (size_t m = 0; m < more.n; m++) {
            vec_push(&items, more.v[m]);
        }
        free(more.v);
    }
    for (size_t i = 0; i < items.n; i++) {
        if (has_prefix(items.v[i], "glob:")) {
            add_lines(&out, items.v[i] + strlen("glob:"));
        } else {
            vec_push(&out, items.v[i]);
        }
    }
    free(items.v);
    return out;
}

err_t state_read(const char *file, const char *field, struct map *out) {
    char *path = xasprintf(DNF_STATE_DIR "/%s", file);
    char *text = read_file(path, NULL);
    if (!text) {
        return errf("%s: %s", path, strerror(errno));
    }
    char *open = xasprintf("{%s = \"", field);
    for (char *line, *rest = text; (line = strsep(&rest, "\n"));) {
        char *key_end, *value, *value_end;
        if (*line != '"' || !(key_end = strchr(line + 1, '"')) || !(value = strstr(key_end, open))) {
            continue;
        }
        value += strlen(open);
        if (!(value_end = strchr(value, '"'))) {
            continue;
        }
        *key_end = *value_end = '\0';
        map_put(out, line + 1)->s = value;
    }
    free(open);
    return NULL;
}
