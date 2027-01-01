// libbtd: works out what a transaction will do, before libdnf5 is ready to.
//
// libdnf5 needs over half a second to load everything and find a solution.
// libbtd finds the same one in a fraction of that, so btd can show it while
// libdnf5 is still starting. It is built on libsolv, the solver libdnf5
// uses too, and saves the time around it:
//
//   - the installed packages are read again from the rpmdb only after it
//     changed (installed.c);
//   - repositories are read in parallel, and only the packages the
//     transaction can reach are given to libsolv (universe.c);
//   - the request is turned into the jobs libdnf5 would give the solver
//     (planner.c).
//
// libbtd only plans, and changes nothing in the system. libdnf5 plans again
// and carries the transaction out, and when the two differ its plan is the
// one that counts. Whatever libbtd does not model, and any plan that is not
// a clean one (conflicts, protected packages...), is an error here, which
// means waiting for libdnf5.
//
// It is a module of its own, loaded only to plan, so queries do not load
// libsolv.
#pragma once

#include "bridge.h"
#include "sack.h"

// Changes whenever this interface, or a struct it uses, does.
#define BTD_PLANNER_VERSION 1

struct btd_planner {
    int version;
    // Plans installing, removing (specs are package names) or upgrading (no
    // specs: everything). Removing needs the sack open; the others, loaded.
    // What the plan points to is never freed.
    err_t (*plan)(struct sack *sack, enum dnf_action action, const strvec *specs, struct dnf_plan *out);
};

// The module's only symbol.
#define BTD_PLANNER_SYMBOL "btd_planner"
__attribute__((visibility("default"))) const struct btd_planner *btd_planner(void);
