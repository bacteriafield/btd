// btd's own configuration: config.json, the flags that override it, and the
// tool that runs commands as root.
#pragma once

#include "util.h"

struct settings {
    char *copr_url;
    char *dnf_bin;
    char *sudo_bin, *sudo_flags;
    bool bottom_up;
    bool single_line_results;
    bool debug;

    // Not saved.
    bool save;
    bool assume_yes, assume_no;
    bool elevated; // btd started this btd as root
};

// $XDG_CONFIG_HOME/btd/config.json, or ~/.config/btd/config.json.
char *settings_path(void);
// The defaults overridden by the config file and BTD_SUDO.
void settings_load(struct settings *s, const char *path);
err_t settings_save(const struct settings *s, const char *path);

// Picks the tool that runs dnf5 as root: the configured one, then sudo,
// run0, doas and pkexec.
err_t settings_find_elevator(struct settings *s);

// Prints a line to stderr with --debug.
void debugf(const struct settings *s, const char *fmt, ...) PRINTF(2, 3);
void warn(const char *message);
int fail(const char *message); // prints an error and returns 1
