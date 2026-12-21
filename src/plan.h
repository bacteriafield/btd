// Printing what a transaction would do, before asking.
#pragma once

#include "bridge/bridge.h"
#include "util.h"

#include <stdio.h>

// The table of changes, the summary and the sizes, on out. width is the
// terminal's, 0 when not writing to one.
void plan_print(FILE *out, const struct dnf_plan *plan, size_t width);
