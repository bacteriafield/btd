// What a transaction shows while it runs: downloads, then the packages being
// installed and removed.
#pragma once

#include "bridge/bridge.h"
#include "settings.h"

struct progress;

struct progress *progress_new(const struct settings *s);
// The functions libdnf5 reports to, drawing on progress.
struct dnf_ui progress_ui(struct progress *p);
// How many packages will be fetched, or changed, so lines can count them.
void progress_expect(struct progress *p, size_t steps);
// Finishes the line being drawn, if any.
void progress_end(struct progress *p);
