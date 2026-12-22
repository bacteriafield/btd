// Translations: btd's own messages, and the ones it prints like dnf5, which
// come from dnf5's catalogs so they are in the same words and language.
#pragma once

#include "util.h"

#include <libintl.h>

#define _(message) gettext(message)
#define N_(message) message // translated later, where it is used

// The catalogs dnf5 installs.
#define DNF5 "dnf5"
#define LIBDNF5 "libdnf5"
#define LIBDNF5_CLI "libdnf5-cli"

void i18n_init(void);

// A message from one of dnf5's catalogs. Like dnf5, untranslated when the
// user's locale is not installed.
const char *dnf_text(const char *domain, const char *message) __attribute__((format_arg(2)));
// The same, with its first {} replaced.
char *dnf_format(const char *domain, const char *message, const char *arg);
const char *dnf_plural(const char *domain, const char *one, const char *many, unsigned long n);

// Whether the locale's characters are UTF-8, and how many characters or
// columns a string takes on a terminal.
bool i18n_utf8(void);
size_t text_width(const char *s);

// Undoes what i18n_init changed in the environment, for programs btd runs.
void i18n_restore_env(void);
