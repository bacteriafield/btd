// Search results: packages from the enabled repositories and Copr projects.
#pragma once

#include "copr.h"
#include "menu.h"
#include "sack.h"

struct result {
    struct item item;
    const struct project *copr; // NULL for a package
};
typedef vec(struct result) results;

// Orders results by exact name, then name containing query, then the rest;
// ties keep the enabled repositories before Copr.
void results_rank(results *list, const char *query);
void results_add_projects(results *list, const projects *found);
void results_print(const struct settings *s, const results *list);

// Reads `name<tab>evr<tab>repo<tab>summary` lines, one entry per name.
void results_parse(results *list, char *text);
