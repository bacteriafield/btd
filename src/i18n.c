#include "i18n.h"

#include <langinfo.h>
#include <locale.h>
#include <stdlib.h>
#include <wchar.h>

static bool locale_installed;
static bool set_language;

void i18n_init(void) {
    const char *language = getenv("LANGUAGE");
    locale_installed = setlocale(LC_ALL, "") != NULL;
    if (!locale_installed) {
        // dnf5 falls back to C.UTF-8 and stays untranslated. btd's messages
        // do not need the locale itself, only to know the language.
        setlocale(LC_ALL, "C.UTF-8");
        static const char *const vars[] = {"LC_ALL", "LC_MESSAGES", "LANG"};
        for (size_t i = 0; i < COUNT(vars) && !(language && *language); i++) {
            language = getenv(vars[i]);
        }
        if (language && *language && !getenv("LANGUAGE")) {
            char *name = xstrndup(language, strcspn(language, ".@")); // pt_BR.UTF-8 -> pt_BR
            setenv("LANGUAGE", name, 1);
            free(name);
            set_language = true;
        }
    }
    const char *dir = getenv("LOCALE"); // where to look for btd's catalogs instead
    bindtextdomain("btd", dir && *dir ? dir : LOCALEDIR);
    textdomain("btd");
    static const char *const domains[] = {DNF5, LIBDNF5, LIBDNF5_CLI};
    for (size_t i = 0; i < COUNT(domains); i++) {
        bindtextdomain(domains[i], "/usr/share/locale");
    }
}

void i18n_restore_env(void) {
    if (set_language) {
        unsetenv("LANGUAGE");
    }
}

const char *dnf_text(const char *domain, const char *message) {
    return locale_installed ? dgettext(domain, message) : message;
}

const char *dnf_plural(const char *domain, const char *one, const char *many, unsigned long n) {
    return locale_installed ? dngettext(domain, one, many, n) : n == 1 ? one : many;
}

char *dnf_format(const char *domain, const char *message, const char *arg) {
    const char *text = dnf_text(domain, message), *hole = strstr(text, "{}");
    return hole ? xasprintf("%.*s%s%s", (int)(hole - text), text, arg, hole + 2) : xstrdup(text);
}

bool i18n_utf8(void) {
    static int utf8 = -1;
    if (utf8 < 0) {
        utf8 = streq(nl_langinfo(CODESET), "UTF-8");
    }
    return utf8;
}

size_t text_width(const char *s) {
    size_t width = 0, left = strlen(s);
    mbstate_t state = {0};
    while (left) {
        wchar_t c;
        size_t n = mbrtowc(&c, s, left, &state);
        if (n == 0 || n > left) { // not a character: one column per byte
            n = 1;
            width++;
            state = (mbstate_t){0};
        } else {
            int w = wcwidth(c);
            width += w > 0 ? (size_t)w : 0;
        }
        s += n;
        left -= n;
    }
    return width;
}
