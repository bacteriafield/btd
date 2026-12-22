// Numbered results and the user's answers about them.
#pragma once

#include "settings.h"

#include <stdio.h>

// One menu entry; source is shown as its [label].
struct item {
    const char *source, *name, *version, *description;
};

// Numbers items from 1, most relevant first. With bottom_up the list is
// printed reversed, so number 1 sits right above the prompt.
void menu_print(FILE *out, const struct item *items, size_t n, bool bottom_up, bool single_line);

// Turns input such as "1 3 2-4" into 0-based indexes of a menu with n items,
// in input order and without duplicates.
err_t menu_parse(const char *input, size_t n, u32vec *picked);

// Prints a question and returns the answer; the end of input is an empty
// one.
char *ask(const char *question);
// Asks for exactly one number of an n-item menu.
err_t ask_one(const char *question, size_t n, uint32_t *picked);
// A yes/no question that defaults to no; --assumeyes and --assumeno answer
// it.
bool confirm(const struct settings *s, const char *question);
