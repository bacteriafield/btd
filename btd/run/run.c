#include "../../includes/run.h"

#include "../../includes/i18n.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

strvec argv_of(const char *first, ...) {
    strvec argv = {0};
    va_list ap;
    va_start(ap, first);
    for (const char *arg = first; arg; arg = va_arg(ap, const char *)) {
        vec_push(&argv, (char *)arg);
    }
    va_end(ap);
    return argv;
}

void argv_add(strvec *argv, const strvec *more) {
    for (size_t i = 0; i < more->n; i++) {
        vec_push(argv, more->v[i]);
    }
}

// In the child: becomes the program, or exits like a shell would.
static _Noreturn void exec_program(const strvec *args) {
    strvec argv = {0};
    argv_add(&argv, args);
    vec_push(&argv, NULL);
    execvp(argv.v[0], argv.v);
    dprintf(STDERR_FILENO, "%s: %s\n", argv.v[0], strerror(errno));
    _exit(errno == ENOENT ? 127 : 126);
}

static int wait_for(pid_t pid) {
    int status;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return 1;
        }
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

static void debug_command(const struct settings *s, const strvec *argv) {
    if (s->debug) {
        debugf(s, "%s", join(argv->v, argv->n, " "));
    }
}

int run_program(const struct settings *s, const strvec *argv) {
    debug_command(s, argv);
    fflush(NULL);
    struct sigaction ignore = {.sa_handler = SIG_IGN}, old;
    sigaction(SIGINT, &ignore, &old);
    pid_t pid = fork();
    if (pid == 0) {
        sigaction(SIGINT, &old, NULL);
        exec_program(argv);
    }
    int code = pid < 0 ? fail(strerror(errno)) : wait_for(pid);
    sigaction(SIGINT, &old, NULL);
    return code;
}

err_t run_capture(const struct settings *s, const strvec *argv, char **out) {
    debug_command(s, argv);
    fflush(NULL);
    // Files instead of pipes: the program can fill both without waiting for
    // btd to read either.
    int files[2];
    for (int i = 0; i < 2; i++) {
        files[i] = open("/tmp", O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);
        if (files[i] < 0) {
            return errf("/tmp: %s", strerror(errno));
        }
    }
    pid_t pid = fork();
    if (pid == 0) {
        dup2(files[0], STDOUT_FILENO);
        dup2(files[1], STDERR_FILENO);
        exec_program(argv);
    }
    int code = pid < 0 ? 1 : wait_for(pid);
    char *text[2];
    for (int i = 0; i < 2; i++) {
        struct strbuf b = {0};
        char chunk[4096];
        ssize_t n;
        lseek(files[i], 0, SEEK_SET);
        while ((n = read(files[i], chunk, sizeof(chunk))) > 0) {
            sb_add(&b, chunk, (size_t)n);
        }
        close(files[i]);
        text[i] = sb_str(&b);
    }
    *out = text[0];
    return code ? errf("%s: %s", argv->v[0], trim(text[1])) : NULL;
}

// Puts the elevator and its flags in front of a command.
static err_t elevate(struct settings *s, strvec *argv) {
    err_t err = settings_find_elevator(s);
    if (!err) {
        vec_push(argv, s->sudo_bin);
        strvec flags = split(s->sudo_flags, " \t");
        argv_add(argv, &flags);
    }
    return err;
}

int run_dnf(struct settings *s, bool root, const strvec *args) {
    strvec argv = {0};
    if (root && geteuid() != 0) {
        err_t err = elevate(s, &argv);
        if (err) {
            return fail(err);
        }
    }
    vec_push(&argv, s->dnf_bin);
    argv_add(&argv, args);
    if (s->assume_yes) {
        vec_push(&argv, "-y");
    } else if (s->assume_no) {
        vec_push(&argv, "--assumeno");
    }
    return run_program(s, &argv);
}

int run_self_as_root(struct settings *s, const strvec *args) {
    char self[4096];
    ssize_t n = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (n < 0) {
        return fail(strerror(errno));
    }
    self[n] = '\0';
    strvec argv = {0};
    err_t err = elevate(s, &argv);
    if (err) {
        return fail(err);
    }
    // root has its own config file, so what counts here is passed on.
    strvec own = argv_of(self, "--elevated", "--dnf-bin", s->dnf_bin, NULL);
    argv_add(&argv, &own);
    if (s->debug) {
        vec_push(&argv, "--debug");
    }
    if (s->assume_yes) {
        vec_push(&argv, "-y");
    }
    if (s->assume_no) {
        vec_push(&argv, "--assumeno");
    }
    argv_add(&argv, args);
    return run_program(s, &argv);
}

void *load_symbol(const struct settings *s, const char *module, const char *symbol) {
    // Only this process's user can point btd somewhere else, not whoever
    // starts a privileged btd.
    const char *dir = secure_getenv("BTD_LIBDIR");
    char *path = xasprintf("%s/%s", dir && *dir ? dir : BTD_LIBDIR, module);
    void *lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    void *found = lib ? dlsym(lib, symbol) : NULL;
    if (!found) {
        const char *why = dlerror();
        debugf(s, "not using %s: %s", module, why ? why : path);
    }
    free(path);
    return found;
}
