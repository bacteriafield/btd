// Running other programs: dnf5, and btd itself as root.
#pragma once

#include "settings.h"

// Runs a program attached to the terminal and returns its exit code. Ctrl+C
// reaches the program from the terminal; btd only waits for it, because
// killing a transaction halfway can break the rpmdb.
int run_program(const struct settings *s, const strvec *argv);

// Runs a program and gives what it writes to stdout; its stderr becomes the
// error when it fails.
err_t run_capture(const struct settings *s, const strvec *argv, char **out);

// Runs dnf5 with args, as root (through the elevator) or as the user.
int run_dnf(struct settings *s, bool root, const strvec *args);

// Runs this same btd as root with args, keeping the flags that matter.
int run_self_as_root(struct settings *s, const strvec *args);

strvec argv_of(const char *first, ...) __attribute__((sentinel));
void argv_add(strvec *argv, const strvec *more);

// Loads one of btd's modules and finds its symbol; NULL when it is not
// installed, or needs a library that is not.
void *load_symbol(const struct settings *s, const char *module, const char *symbol);
