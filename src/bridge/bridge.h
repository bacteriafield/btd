// libdnf5 behind a C interface.
//
// libdnf5 only has a C++ API, so this is the one part of btd that is not C.
// It is a module of its own, btd-dnf.so, loaded only when there is something
// to change: queries start in about a millisecond because they do not carry
// libdnf5 and the dozens of libraries it needs.
//
// The module has no user interface. It turns C calls into libdnf5 ones and
// libdnf5's answers into plain structs; what to print and what to ask is up
// to the caller, through struct dnf_ui.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Changes whenever this interface does: btd refuses a module of another
// version.
#define DNF_BRIDGE_VERSION 1

enum dnf_action {
    DNF_INSTALL,
    DNF_REMOVE,
    DNF_UPGRADE, // these two take a NULL spec for the whole system
    DNF_DISTRO_SYNC,
    DNF_DOWNGRADE,
    DNF_REINSTALL,
    DNF_AUTOREMOVE, // takes no spec
    DNF_MARK_USER,
    DNF_MARK_DEPENDENCY,
    DNF_MARK_WEAK,
    DNF_GROUP_INSTALL,
    DNF_GROUP_REMOVE,
    DNF_GROUP_UPGRADE,
    DNF_HISTORY_UNDO, // the spec is a transaction id
    DNF_HISTORY_REDO,
    DNF_HISTORY_ROLLBACK,
};

struct dnf_strings {
    char *const *v;
    size_t n;
};

struct dnf_options {
    const char *command_line;                                   // recorded in the transaction history
    const char *installroot;                                    // NULL for the running system
    const char *releasever;                                     // NULL for the system's
    struct dnf_strings setopts;                                 // option=value or repo.option=value
    struct dnf_strings enable_repos, disable_repos, only_repos; // id globs
    struct dnf_strings advisory_types, advisory_names;          // only upgrade what these fix
    bool available;     // load the repositories, not only what is installed
    bool packages_only; // leave out groups and advisories, to load faster
    bool refresh;       // check the repositories for new metadata
    bool allow_erasing, skip_broken, skip_unavailable, minimal, download_only;
    bool assume_yes, assume_no;
};

struct dnf_key {
    const char *id, *user, *fingerprint, *url;
};

enum dnf_step {
    DNF_STEP_VERIFY,
    DNF_STEP_PREPARE,
    DNF_STEP_INSTALL,
    DNF_STEP_REMOVE,
    DNF_STEP_SCRIPT,
};

enum dnf_transfer {
    DNF_TRANSFER_RUNNING,
    DNF_TRANSFER_DONE,
    DNF_TRANSFER_CACHED,
    DNF_TRANSFER_FAILED,
};

// What the library tells the user, or asks. Every function is required.
struct dnf_ui {
    void *arg;
    void (*message)(void *arg, const char *text);
    bool (*import_key)(void *arg, const struct dnf_key *key);
    // The progress of one download, told apart by id. note is a problem, or
    // NULL. The size is 0 until it is known.
    void (*transfer)(void *arg, size_t id, const char *name, double size, double done,
                     enum dnf_transfer state, const char *note);
    // The progress of the transaction itself. package is NULL for steps that
    // are about all of them.
    void (*step)(void *arg, enum dnf_step step, const char *package, uint64_t done, uint64_t total);
};

enum dnf_change {
    DNF_CHANGE_INSTALL,
    DNF_CHANGE_UPGRADE,
    DNF_CHANGE_DOWNGRADE,
    DNF_CHANGE_REINSTALL,
    DNF_CHANGE_REMOVE,
    DNF_CHANGE_REPLACED, // goes away with an upgrade; listed under it
    DNF_CHANGE_REASON,
};

enum dnf_reason {
    DNF_REASON_NONE,
    DNF_REASON_USER,
    DNF_REASON_DEPENDENCY,
    DNF_REASON_WEAK,
    DNF_REASON_GROUP,
    DNF_REASON_CLEAN, // an unused dependency being removed
};

struct dnf_item {
    enum dnf_change change;
    enum dnf_reason reason;
    const char *name, *arch, *evr; // the evr always has an epoch
    const char *repo;              // where it comes from, or came from
    uint64_t size;                 // installed
    size_t replaces, nreplaces;    // the packages it replaces, in plan->replaced
};

// Groups and environments the transaction changes.
struct dnf_group_item {
    enum dnf_change change;
    const char *id, *name;
};

// What a transaction would do.
struct dnf_plan {
    const struct dnf_item *items;
    size_t n;
    const struct dnf_item *replaced;
    size_t nreplaced;
    const struct dnf_group_item *groups;
    size_t ngroups;
    const struct dnf_item *skipped; // conflicts or broken dependencies
    size_t nskipped;
    struct dnf_strings problems; // why it cannot be done, or what was ignored
    bool failed;
    uint64_t inbound, download; // bytes to install, and to fetch
    uint64_t added, removed;    // bytes on disk
};

struct dnf_clean_stats {
    size_t files, dirs, errors;
    uint64_t bytes;
};

struct dnf; // a session

// Every function that can fail returns an error message, or NULL. Strings
// and structs given back are valid until the session is closed.
struct dnf_api {
    int version;
    const char *(*open)(const struct dnf_options *options, const struct dnf_ui *ui, struct dnf **out);
    void (*close)(struct dnf *d);

    // Loads the repositories, downloading what is missing or old. The rest
    // does it when needed.
    const char *(*load)(struct dnf *d);
    const char *(*add)(struct dnf *d, enum dnf_action action, const char *spec);
    const char *(*resolve)(struct dnf *d, struct dnf_plan *plan);
    const char *(*download)(struct dnf *d);
    const char *(*commit)(struct dnf *d); // what resolve planned

    // Removes cached files: "all", "packages", "metadata", "dbcache", or
    // "expire-cache" to only mark them as old.
    const char *(*clean)(struct dnf *d, const char *what, struct dnf_clean_stats *stats);
};

// The module's only symbol.
#define DNF_BRIDGE_SYMBOL "btd_dnf_api"
__attribute__((visibility("default"))) const struct dnf_api *btd_dnf_api(void);

#ifdef __cplusplus
}
#endif
