#include "../../includes/progress.h"

#include "../../includes/i18n.h"
#include "../../includes/menu.h"
#include "../../includes/output.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

// How often the line in progress is drawn again.
#define REDRAW_MS 100

struct transfer {
    double size, done;
    bool started, finished;
};

struct progress {
    const struct settings *s;
    FILE *out;
    size_t width; // of the terminal, 0 when not writing to one
    bool drawn;   // the last line on screen is one in progress
    int64_t last; // when it was drawn

    size_t expected, finished; // steps
    vec(struct transfer) transfers;
    int64_t start; // of the first transfer that is still counted

    enum dnf_step step; // what the transaction is doing
    char *package;      // to whom
};

static int64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

struct progress *progress_new(const struct settings *s, FILE *out) {
    struct progress *p = xcalloc(1, sizeof(*p));
    p->s = s;
    p->out = out;
    p->width = terminal_width(out);
    p->step = DNF_STEP_PREPARE;
    return p;
}

void progress_expect(struct progress *p, size_t steps) {
    p->expected = steps;
    p->finished = 0;
}

static void clear_line(struct progress *p) {
    if (p->drawn) {
        fputs("\r\033[K", p->out);
        p->drawn = false;
    }
}

void progress_end(struct progress *p) {
    clear_line(p);
    fflush(p->out);
}

// Prints a line that stays, with its number when steps are counted.
static void print_done(struct progress *p, const char *text) {
    clear_line(p);
    if (p->expected) {
        int digits = snprintf(NULL, 0, "%zu", p->expected);
        p->finished += p->finished < p->expected;
        fprintf(p->out, "[%*zu/%zu] ", digits, p->finished, p->expected);
    }
    fprintf(p->out, "%s\n", text);
    fflush(p->out);
}

// Draws the line in progress over the last one, on terminals only.
static void draw(struct progress *p, const char *text, bool now) {
    int64_t t = now_ms();
    if (!p->width || (!now && p->drawn && t - p->last < REDRAW_MS)) {
        return;
    }
    clear_line(p);
    fprintf(p->out, "%.*s", (int)p->width - 1, text);
    fflush(p->out);
    p->drawn = true;
    p->last = t;
}

static void on_message(void *arg, const char *text) {
    struct progress *p = arg;
    clear_line(p);
    fflush(p->out);
    fprintf(stderr, "%s\n", text);
}

static bool on_import_key(void *arg, const struct dnf_key *key) {
    struct progress *p = arg;
    clear_line(p);
    fflush(p->out);
    fprintf(stderr, "%s\n UserID     : \"%s\"\n Fingerprint: %s\n From       : %s\n",
            dnf_format("dnf5", "Importing OpenPGP key 0x{}:", key->id), key->user, key->fingerprint,
            key->url);
    return confirm(p->s, dnf_text("dnf5", "Is this ok"));
}

static void on_transfer(void *arg, size_t id, const char *name, double size, double done,
                        enum dnf_transfer state, const char *note) {
    struct progress *p = arg;
    while (p->transfers.n <= id) {
        vec_push(&p->transfers, (struct transfer){0});
    }
    struct transfer *t = &p->transfers.v[id];
    if (!p->start) {
        p->start = now_ms();
    }
    t->started = true;
    t->size = size;
    t->done = done;
    if (note) {
        on_message(p, xasprintf("%s: %s", name, note));
    }
    if (state != DNF_TRANSFER_RUNNING && !t->finished) {
        t->finished = true;
        if (state != DNF_TRANSFER_FAILED) {
            char *line = xasprintf("%s  %s%s", name, state == DNF_TRANSFER_CACHED ? "cached, " : "",
                                   format_size_short((uint64_t)size));
            print_done(p, line);
            free(line);
        }
        return;
    }

    double total = 0, got = 0;
    for (size_t i = 0; i < p->transfers.n; i++) {
        total += p->transfers.v[i].size;
        got += p->transfers.v[i].done;
    }
    int64_t elapsed = now_ms() - p->start;
    char *speed = format_size_short(elapsed > 0 ? (uint64_t)(got * 1000 / (double)elapsed) : 0);
    char *line = xasprintf("%3.0f%% of %s, %s/s  %s", total > 0 ? got * 100 / total : 0,
                           format_size_short((uint64_t)total), speed, name);
    draw(p, line, false);
    free(line);
    free(speed);
}

static void on_step(void *arg, enum dnf_step step, const char *package, uint64_t done, uint64_t total) {
    static const char *const labels[] = {
        [DNF_STEP_VERIFY] = N_("Verifying the packages"),
        [DNF_STEP_PREPARE] = N_("Preparing the transaction"),
        [DNF_STEP_INSTALL] = N_("Installing"),
        [DNF_STEP_REMOVE] = N_("Removing"),
        [DNF_STEP_SCRIPT] = N_("Running the scripts of"),
    };
    struct progress *p = arg;
    const char *label = _(labels[step]);
    bool finished = total && done >= total;
    bool counted = step == DNF_STEP_INSTALL || step == DNF_STEP_REMOVE;
    // rpm reports the end of a package more than once.
    bool same = p->package && package && p->step == step && streq(p->package, package);
    if (counted && finished) {
        if (!same) {
            char *line = xasprintf("%s %s", label, package);
            print_done(p, line);
            free(line);
            free(p->package);
            p->package = xstrdup(package);
            p->step = step;
        }
        return;
    }
    char *line =
        total ? xasprintf("%s %s %3.0f%%", label, package ? package : "", (double)done * 100 / (double)total)
              : xasprintf("%s %s", label, package ? package : "");
    draw(p, line, p->step != step);
    free(line);
}

struct dnf_ui progress_ui(struct progress *p) {
    return (struct dnf_ui){
        .arg = p,
        .message = on_message,
        .import_key = on_import_key,
        .transfer = on_transfer,
        .step = on_step,
    };
}
