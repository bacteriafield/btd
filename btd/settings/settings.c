#include "../../includes/settings.h"

#include "../../includes/i18n.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <libgen.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

// The fields of config.json, in the order they are written.
enum field_type { STRING, BOOLEAN };
static const struct {
    const char *key;
    enum field_type type;
    size_t offset;
} fields[] = {
    {"copr_url", STRING, offsetof(struct settings, copr_url)},
    {"dnf_bin", STRING, offsetof(struct settings, dnf_bin)},
    {"sudo_bin", STRING, offsetof(struct settings, sudo_bin)},
    {"sudo_flags", STRING, offsetof(struct settings, sudo_flags)},
    {"bottom_up", BOOLEAN, offsetof(struct settings, bottom_up)},
    {"single_line_results", BOOLEAN, offsetof(struct settings, single_line_results)},
    {"debug", BOOLEAN, offsetof(struct settings, debug)},
};

#define FIELD(s, i, type) ((type *)((char *)(s) + fields[i].offset))

// Expands $VAR and ${VAR} from the environment, and a leading ~/.
static char *expand(const char *s) {
    struct strbuf b = {0};
    const char *home = getenv("HOME");
    if (has_prefix(s, "~/") && home) {
        sb_adds(&b, home);
        s++;
    }
    while (*s) {
        if (*s != '$') {
            sb_addc(&b, *s++);
            continue;
        }
        bool braces = s[1] == '{';
        const char *name = s + 1 + braces;
        size_t n = 0;
        while (isalnum((unsigned char)name[n]) || name[n] == '_') {
            n++;
        }
        if (!n || (braces && name[n] != '}')) {
            sb_addc(&b, *s++);
            continue;
        }
        char *key = xstrndup(name, n);
        const char *value = getenv(key);
        sb_adds(&b, value ? value : "");
        free(key);
        s = name + n + braces;
    }
    return sb_str(&b);
}

char *settings_path(void) {
    const char *config = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
    return config && *config ? xasprintf("%s/btd/config.json", config)
                             : xasprintf("%s/.config/btd/config.json", home ? home : "");
}

static void load_file(struct settings *s, const char *path) {
    char *text = read_file(path, NULL);
    if (!text) {
        if (errno != ENOENT && errno != ENOTDIR) {
            fprintf(stderr, _("failed to read config file '%s': %s"), path, strerror(errno));
            fputc('\n', stderr);
        }
        return;
    }
    enum json_tokener_error error;
    struct json_object *json = json_tokener_parse_verbose(text, &error);
    free(text);
    if (!json_object_is_type(json, json_type_object)) {
        fprintf(stderr, _("failed to read config file '%s': %s"), path, json_tokener_error_desc(error));
        fputc('\n', stderr);
        json_object_put(json);
        return;
    }
    for (size_t i = 0; i < COUNT(fields); i++) {
        struct json_object *value;
        if (!json_object_object_get_ex(json, fields[i].key, &value)) {
            continue;
        }
        if (fields[i].type == STRING && json_object_is_type(value, json_type_string)) {
            *FIELD(s, i, char *) = xstrdup(json_object_get_string(value));
        } else if (fields[i].type == BOOLEAN && json_object_is_type(value, json_type_boolean)) {
            *FIELD(s, i, bool) = json_object_get_boolean(value);
        }
    }
    json_object_put(json);
}

void settings_load(struct settings *s, const char *path) {
    *s = (struct settings){
        .copr_url = "https://copr.fedorainfracloud.org",
        .dnf_bin = "dnf5",
        .sudo_bin = "sudo",
        .sudo_flags = "",
        .bottom_up = true,
    };
    load_file(s, path);
    const char *sudo = getenv("BTD_SUDO");
    if (sudo && *sudo) {
        if (!streq(sudo, s->sudo_bin)) {
            s->sudo_flags = ""; // the configured flags were meant for another tool
        }
        s->sudo_bin = (char *)sudo;
    }
    for (size_t i = 0; i < COUNT(fields); i++) {
        if (fields[i].type == STRING) {
            *FIELD(s, i, char *) = expand(*FIELD(s, i, char *));
        }
    }
}

err_t settings_save(const struct settings *s, const char *path) {
    struct json_object *json = json_object_new_object();
    for (size_t i = 0; i < COUNT(fields); i++) {
        struct json_object *value = fields[i].type == STRING ? json_object_new_string(*FIELD(s, i, char *))
                                                             : json_object_new_boolean(*FIELD(s, i, bool));
        json_object_object_add(json, fields[i].key, value);
    }
    const char *text = json_object_to_json_string_ext(
        json, JSON_C_TO_STRING_PRETTY | JSON_C_TO_STRING_PRETTY_TAB | JSON_C_TO_STRING_NOSLASHESCAPE);
    char *dir = xstrdup(path);
    err_t err = NULL;
    int fd = make_dirs(dirname(dir), 0755) ? open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600) : -1;
    if (fd < 0 || dprintf(fd, "%s\n", text) < 0) {
        err = errf("%s: %s", path, strerror(errno));
    }
    if (fd >= 0) {
        close(fd);
    }
    free(dir);
    json_object_put(json);
    return err;
}

err_t settings_find_elevator(struct settings *s) {
    char *configured = s->sudo_bin;
    if (in_path(configured)) {
        return NULL;
    }
    static char *const others[] = {"sudo", "run0", "doas", "pkexec"};
    for (size_t i = 0; i < COUNT(others); i++) {
        if (in_path(others[i])) {
            s->sudo_bin = others[i];
            if (i > 0) {
                s->sudo_flags = ""; // the flags were meant for the configured tool
            }
            return NULL;
        }
    }
    return errf(_("no privilege elevator found (tried %s, sudo, run0, doas and pkexec)"), configured);
}

void debugf(const struct settings *s, const char *fmt, ...) {
    if (s->debug) {
        va_list ap;
        va_start(ap, fmt);
        fputs("debug: ", stderr);
        vfprintf(stderr, fmt, ap);
        fputc('\n', stderr);
        va_end(ap);
    }
}

void warn(const char *message) {
    fprintf(stderr, "%s %s\n", _("warning:"), message);
}

int fail(const char *message) {
    fflush(stdout);
    fprintf(stderr, "%s %s\n", _("error:"), message);
    return 1;
}
