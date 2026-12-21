#include "util.h"

#include <stdio.h>

int main(int argc, char **argv) {
    if (argc == 2 && streq(argv[1], "--version")) {
        puts("btd v" BTD_VERSION);
        return 0;
    }
    fputs("usage: btd --version\n", stderr);
    return 1;
}
