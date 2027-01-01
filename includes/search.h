// Search results: packages from the enabled repositories.
#pragma once

#include "menu.h"
#include "sack.h"

struct result {
    struct item item;
    bool program; // has a program named like the search
};
typedef vec(struct result) results;

// Orders results by exact name, then packages with a program of that name,
// then name containing query, then the rest.
void results_rank(results *list, const char *query);
void results_print(const struct settings *s, const results *list);

// Reads `name<tab>evr<tab>repo<tab>summary` lines, one entry per name.
void results_parse(results *list, char *text);
