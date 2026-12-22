// rpm version comparison.
#pragma once

#include "util.h"

// Compares two "[epoch:]version[-release]" strings as rpm does: epoch
// numerically, then version, then release. A missing epoch is 0.
int evr_cmp(const char *a, const char *b);

// Compares versions for dependency matching: a missing epoch is 0, and when
// only one side has a release they match on version alone, returning -2 (only
// b has one) or 2 (only a has one).
int evr_cmp_match(const char *a, const char *b);

// Whether a provide "name pflags pevr" satisfies a requirement
// "name flags evr" (same name; flags are REL_GT, REL_EQ and REL_LT).
bool evr_match(int pflags, const char *pevr, int flags, const char *evr);

// The parts of an evr; the epoch defaults to "0".
struct evr {
    char *epoch, *version, *release;
};
struct evr evr_split(const char *evr);
// The evr without its epoch.
const char *evr_no_epoch(const char *evr);
