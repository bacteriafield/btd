// The Copr API v3.
#pragma once

#include "settings.h"

struct project {
    const char *owner, *name;
    const char *full_name;   // owner/name
    const char *description; // its first line
};
typedef vec(struct project) projects;

// The projects matching query that have builds for this system's chroot, in
// the API's order.
err_t copr_search(const struct settings *s, const char *query, projects *out);
// The names of the packages in a project.
err_t copr_packages(const struct settings *s, const struct project *p, strvec *names);
