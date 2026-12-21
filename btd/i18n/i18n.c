#include "../../includes/i18n.h"

#include <langinfo.h>
#include <locale.h>
#include <stdlib.h>
#include <wchar.h>

static bool locale_installed;

void i18n_init(void) {
    locale_installed = setlocale(LC_ALL, "") != NULL;
    if (!locale_installed) { // dnf5 falls back to this too, untranslated
        setlocale(LC_ALL, "C.UTF-8");
    }
    // Numbers keep their point: dnf5 prints them so, and its configuration
    // is written so.
    setlocale(LC_NUMERIC, "C");
    const char *dir = getenv("LOCALE"); // where to look for btd's catalogs instead
    bindtextdomain("btd", dir && *dir ? dir : LOCALEDIR);
    textdomain("btd");
    static const char *const domains[] = {DNF5, LIBDNF5, LIBDNF5_CLI};
    for (size_t i = 0; i < COUNT(domains); i++) {
        bindtextdomain(domains[i], "/usr/share/locale");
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
