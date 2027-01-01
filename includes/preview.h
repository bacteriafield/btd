// The plan of a transaction before libdnf5 has one, from libbtd.
#pragma once

#include "bridge.h"
#include "settings.h"

// Plans a transaction with libbtd, as its interface (libbtd.h) says. false
// when it cannot, or when there is nothing to show: then it is for libdnf5.
bool preview_plan(const struct settings *s, enum dnf_action action, const strvec *specs,
                  struct dnf_plan *out);

// Whether two plans do the same: the same changes to the same packages from
// the same repositories, for the same reasons, and nothing to say about
// them. Sizes, and the order, take no part.
bool plan_same(const struct dnf_plan *a, const struct dnf_plan *b);
