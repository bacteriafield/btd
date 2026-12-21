#include "../../includes/output.h"

#include "../../includes/evr.h"
#include "../../includes/i18n.h"

#include <stdlib.h>
#include <sys/ioctl.h>

#define RESET "\033[0m"

size_t terminal_width(FILE *f) {
    struct winsize ws;
    if (ioctl(fileno(f), TIOCGWINSZ, &ws) != 0) {
        return 0;
    }
    return ws.ws_col ? ws.ws_col : 80;
}

static const char *scale(uint64_t bytes, float *value) {
    static const char *const units[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB", "EiB"};
    size_t i = 0;
    *value = (float)bytes; // dnf5 computes in float
    while (*value > 999 && i < COUNT(units) - 1) {
        *value /= 1024;
        i++;
    }
    return units[i];
}

char *format_size(uint64_t bytes) {
    float value;
    const char *unit = scale(bytes, &value);
    return xasprintf("%.1f %3s", (double)value, unit);
}

char *format_size_short(uint64_t bytes) {
    float value;
    const char *unit = scale(bytes, &value);
    return xasprintf("%.0f %s", (double)value, unit);
}

// The length of the UTF-8 character at s, 0 when it is not one.
static size_t utf8_len(const char *s, uint32_t *rune) {
    const uint8_t *p = (const uint8_t *)s;
    static const uint32_t smallest[] = {0, 0, 0x80, 0x800, 0x10000};
    size_t n = p[0] < 0x80 ? 1 : p[0] >> 5 == 6 ? 2 : p[0] >> 4 == 14 ? 3 : p[0] >> 3 == 30 ? 4 : 0;
    if (!n) {
        return 0;
    }
    *rune = n == 1 ? p[0] : p[0] & (0x7fu >> n);
    for (size_t i = 1; i < n; i++) {
        if (p[i] >> 6 != 2) {
            return 0;
        }
        *rune = *rune << 6 | (p[i] & 0x3f);
    }
    bool valid = *rune >= smallest[n] && *rune <= 0x10ffff && (*rune < 0xd800 || *rune > 0xdfff);
    return valid ? n : 0;
}

char *safe_text(const char *s, bool utf8) {
    struct strbuf b = {0};
    while (*s) {
        uint32_t rune = 0;
        size_t n = utf8_len(s, &rune);
        bool ascii = (uint8_t)*s < 0x80;
        // C1 control characters are not printable either.
        bool print = ascii ? rune >= 0x20 && rune != 0x7f && !(s[0] == '\\' && s[1] == 'x')
                           : utf8 && n && rune >= 0xa0;
        n = n && (ascii || utf8) ? n : 1;
        if (print) {
            sb_add(&b, s, n);
        } else {
            for (size_t i = 0; i < n; i++) {
                sb_addf(&b, "\\x%02x", (uint8_t)s[i]);
            }
        }
        s += n;
    }
    return sb_str(&b);
}

// Moves past at most n characters of s.
static const char *skip_chars(const char *s, size_t n) {
    while (*s && n--) {
        uint32_t rune;
        size_t len = utf8_len(s, &rune);
        s += len ? len : 1;
    }
    return s;
}

static size_t count_chars(const char *s) {
    size_t n = 0;
    for (; *s; n++) {
        s = skip_chars(s, 1);
    }
    return n;
}

// Turns a dnf color option ("bold,blue") into escape sequences.
static const char *color_escape(const char *option, const char *fallback) {
    static const struct {
        const char *name, *code;
    } codes[] = {
        {"bold", "1"},   {"dim", "2"},      {"underline", "4"}, {"blink", "5"},  {"reverse", "7"},
        {"black", "30"}, {"red", "31"},     {"green", "32"},    {"brown", "33"}, {"yellow", "33"},
        {"blue", "34"},  {"magenta", "35"}, {"cyan", "36"},     {"white", "37"}, {"gray", "90"},
    };
    option = *option ? option : fallback;
    if (*option < 'a' || *option > 'z') { // already an escape sequence
        return option;
    }
    struct strbuf b = {0};
    strvec names = split(option, ",");
    for (size_t i = 0; i < names.n; i++) {
        for (size_t c = 0; c < COUNT(codes); c++) {
            if (streq(names.v[i], codes[c].name)) {
                sb_addf(&b, "\033[%sm", codes[c].code);
            }
        }
    }
    return sb_str(&b);
}

struct painter painter_new(FILE *out, const struct sack *s, const pkgs *installed) {
    const struct map *conf = &s->conf.main;
    struct painter p = {
        .out = out,
        .width = terminal_width(out),
        .upgrade = color_escape(map_str(conf, "color_list_available_upgrade"), "bold,blue"),
        .reinstall = color_escape(map_str(conf, "color_list_available_reinstall"), "bold,green"),
    };
    const char *color = map_str(conf, "color");
    p.color = streq(color, "always") || (!streq(color, "never") && p.width > 0);
    for (size_t i = 0; p.color && i < installed->n; i++) {
        struct pkg pkg = installed->v[i];
        union mapval *v = map_put(&p.installed, xasprintf("%s.%s", pkg_name(pkg), pkg_arch(pkg)));
        if (!v->s || evr_cmp(pkg_evr(pkg), v->s) > 0) {
            v->s = pkg_evr(pkg);
        }
    }
    return p;
}

// Packages are compared with the installed version of the same name and
// arch: equal can be reinstalled, newer is an upgrade.
static const char *color_for(const struct painter *p, struct pkg pkg) {
    char *na = xasprintf("%s.%s", pkg_name(pkg), pkg_arch(pkg));
    const char *installed = map_str(&p->installed, na);
    free(na);
    int c = *installed ? evr_cmp(pkg_evr(pkg), installed) : -1;
    return c > 0 ? p->upgrade : c == 0 ? p->reinstall : "\033[m";
}

static void pad(FILE *out, size_t n) {
    fprintf(out, "%*s", (int)n, "");
}

struct line {
    const char *key, *value;
};

static void print_package(struct painter *p, struct sack *s, struct pkg pkg) {
    static const char *const keys[] = {
        "Name",   "Epoch", "Version", "Release", "Architecture", "Download size", "Installed size",
        "Source", "",      "Summary", "URL",     "License",      "Description",   "Vendor",
    };
    bool utf8 = i18n_utf8(), installed = pkg.rpm != NULL;
    struct evr evr = evr_split(pkg_evr(pkg));
    const char *values[COUNT(keys)] = {
        pkg_name(pkg),
        evr.epoch,
        evr.version,
        evr.release,
        pkg_arch(pkg),
        installed ? NULL : format_size(pkg_download_size(pkg)),
        format_size(pkg_install_size(pkg)),
        pkg_is_source(pkg) ? NULL : pkg_source(pkg),
        pkg_repo(s, pkg),
        pkg_summary(pkg),
        pkg_url(pkg),
        pkg_license(pkg),
        pkg_description(pkg),
        pkg_vendor(pkg),
    };

    vec(struct line) lines = {0};
    size_t key_width = 0;
    for (size_t i = 0; i < COUNT(keys); i++) {
        if (!values[i]) {
            continue;
        }
        const char *key = *keys[i] ? keys[i] : installed ? "From repository" : "Repository";
        key = dnf_text(LIBDNF5_CLI, key);
        size_t width = count_chars(key);
        key_width = width > key_width ? width : key_width;
        // A description takes one row per line.
        for (char *text = xstrdup(values[i]), *part; (part = strsep(&text, "\n"));) {
            vec_push(&lines, (struct line){key, safe_text(part, utf8)});
            if (!streq(keys[i], "Description")) {
                break;
            }
            key = "";
        }
    }

    const char *separator = dnf_text(LIBDNF5_CLI, " : ");
    size_t used = key_width + count_chars(separator);
    size_t value_width = p->width > used ? p->width - used : 0;
    for (size_t i = 0; i < lines.n; i++) {
        const char *key = lines.v[i].key, *value = lines.v[i].value;
        do { // long values are cut to the terminal, not at word boundaries
            const char *end = value_width ? skip_chars(value, value_width) : value + strlen(value);
            bool paint = i == 0 && p->color;
            fprintf(p->out, "%s%s", paint ? color_for(p, pkg) : "", key);
            pad(p->out, key_width - count_chars(key));
            fprintf(p->out, "%s%.*s%s\n", separator, (int)(end - value), value, paint ? RESET : "");
            value = end;
            key = "";
        } while (*value);
    }
}

void print_info(struct painter *p, struct sack *s, const struct listing *l) {
    const struct section_of parts[] = {{"Installed packages", &l->installed},
                                       {"Available packages", &l->available}};
    bool first = true;
    for (size_t i = 0; i < COUNT(parts); i++) {
        for (size_t j = 0; j < parts[i].list->n; j++) {
            if (!first) {
                fputc('\n', p->out);
            }
            first = false;
            if (j == 0) {
                fprintf(p->out, "%s\n", dnf_text(DNF5, parts[i].heading));
            }
            print_package(p, s, parts[i].list->v[j]);
        }
    }
}

void print_list(struct painter *p, struct sack *s, const struct section_of *parts, size_t n) {
    struct strbuf na = {0};
    size_t name_width = 0, evr_width = 0;
    for (size_t i = 0; i < n; i++) {
        for (size_t j = 0; j < parts[i].list->n; j++) {
            struct pkg pkg = parts[i].list->v[j];
            size_t name = strlen(pkg_name(pkg)) + 1 + strlen(pkg_arch(pkg)), evr = strlen(pkg_evr(pkg));
            name_width = name > name_width ? name : name_width;
            evr_width = evr > evr_width ? evr : evr_width;
        }
    }
    bool first = true;
    for (size_t i = 0; i < n; i++) {
        const pkgs *list = parts[i].list;
        if (!list->n) {
            continue;
        }
        fprintf(p->out, "%s%s", first ? "" : "\n", dnf_text(DNF5, parts[i].heading));
        if (p->color) { // what the colors mean
            fprintf(p->out, " (available for %sreinstall" RESET ", available for %supgrade" RESET ")",
                    p->reinstall, p->upgrade);
        }
        fputc('\n', p->out);
        first = false;
        for (size_t j = 0; j < list->n; j++) {
            struct pkg pkg = list->v[j];
            const char *repo = pkg_repo(s, pkg);
            na.n = 0;
            sb_addf(&na, "%s.%s", pkg_name(pkg), pkg_arch(pkg));
            // The repository is cut when the line is wider than the terminal,
            // down to one character.
            size_t used = name_width + 1 + evr_width + 1, room = strlen(repo);
            size_t left = p->width > used ? p->width - used : 1;
            if (p->width && room > left) {
                room = left;
            }
            fprintf(p->out, "%s%-*s %-*s %.*s%s\n", p->color ? color_for(p, pkg) : "", (int)name_width, na.s,
                    (int)evr_width, pkg_evr(pkg), (int)room, repo, p->color ? RESET : "");
        }
    }
    free(na.s);
}
