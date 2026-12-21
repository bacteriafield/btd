#include "../../includes/evr.h"

#include "../../includes/solv.h"

static bool is_digit(char c) {
    return c >= '0' && c <= '9';
}

static bool is_alpha(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static bool is_separator(char c) {
    return !is_digit(c) && !is_alpha(c) && c != '~' && c != '^';
}

// A piece of a version string; versions are compared without copying them.
struct span {
    const char *p, *end;
};

static char at(struct span s) {
    return s.p < s.end ? *s.p : '\0';
}

// Compares two version or release strings the way rpm does: they are split
// into runs of digits and of letters, compared pairwise, numbers numerically
// and above letters; "~" sorts before anything, even the end of the string
// ("1.0~rc1" < "1.0"), and "^" after the end but before anything else
// ("1.0" < "1.0^git1" < "1.0.1").
static int vercmp(struct span a, struct span b) {
    while (a.p < a.end || b.p < b.end) {
        while (a.p < a.end && is_separator(*a.p)) {
            a.p++;
        }
        while (b.p < b.end && is_separator(*b.p)) {
            b.p++;
        }
        if (at(a) == '~' || at(b) == '~') {
            if (at(a) != '~') {
                return 1;
            }
            if (at(b) != '~') {
                return -1;
            }
            a.p++, b.p++;
            continue;
        }
        if (at(a) == '^' || at(b) == '^') {
            if (a.p == a.end) {
                return -1;
            }
            if (b.p == b.end) {
                return 1;
            }
            if (*a.p != '^') {
                return 1;
            }
            if (*b.p != '^') {
                return -1;
            }
            a.p++, b.p++;
            continue;
        }
        if (a.p == a.end || b.p == b.end) {
            break;
        }

        // Take the next run of the same kind from both strings.
        bool number = is_digit(*a.p);
        bool (*in_run)(char) = number ? is_digit : is_alpha;
        const char *x = a.p, *y = b.p;
        while (a.p < a.end && in_run(*a.p)) {
            a.p++;
        }
        while (b.p < b.end && in_run(*b.p)) {
            b.p++;
        }
        if (y == b.p) { // different kinds: numbers are newer than letters
            return number ? 1 : -1;
        }
        if (number) {
            while (x < a.p && *x == '0') {
                x++;
            }
            while (y < b.p && *y == '0') {
                y++;
            }
            if (a.p - x != b.p - y) {
                return a.p - x > b.p - y ? 1 : -1;
            }
        }
        size_t nx = (size_t)(a.p - x), ny = (size_t)(b.p - y);
        int c = memcmp(x, y, nx < ny ? nx : ny);
        if (c) {
            return c > 0 ? 1 : -1;
        }
        if (nx != ny) {
            return nx > ny ? 1 : -1;
        }
    }
    bool a_done = a.p == a.end, b_done = b.p == b.end;
    return a_done && b_done ? 0 : a_done ? -1 : 1;
}

struct parts {
    struct span epoch, version, release;
    bool has_epoch, has_release;
};

static struct parts parse(const char *s) {
    struct parts out = {0};
    const char *colon = s;
    while (is_digit(*colon)) {
        colon++;
    }
    if (colon > s && *colon == ':') {
        out.has_epoch = true;
        out.epoch = (struct span){s, colon};
        s = colon + 1;
    }
    const char *end = s + strlen(s), *dash = strrchr(s, '-');
    out.version = (struct span){s, dash ? dash : end};
    if (dash) {
        out.release = (struct span){dash + 1, end};
        out.has_release = dash + 1 < end; // rpm reads "foo = 4-" as no release
    }
    return out;
}

static int epoch_cmp(const struct parts *a, const struct parts *b) {
    static const char zero[] = "0";
    const struct span none = {zero, zero + 1};
    return vercmp(a->has_epoch ? a->epoch : none, b->has_epoch ? b->epoch : none);
}

int evr_cmp(const char *a, const char *b) {
    if (a == b || streq(a, b)) {
        return 0;
    }
    struct parts pa = parse(a), pb = parse(b);
    int c = epoch_cmp(&pa, &pb);
    if (!c) {
        c = vercmp(pa.version, pb.version);
    }
    return c ? c : vercmp(pa.release, pb.release);
}

int evr_cmp_match(const char *a, const char *b) {
    struct parts pa = parse(a), pb = parse(b);
    int c = epoch_cmp(&pa, &pb);
    if (!c) {
        c = vercmp(pa.version, pb.version);
    }
    if (c) {
        return c;
    }
    if (pa.has_release && pb.has_release) {
        return vercmp(pa.release, pb.release);
    }
    return pb.has_release ? -2 : pa.has_release ? 2 : 0;
}

bool evr_match(int pflags, const char *pevr, int flags, const char *evr) {
    const int any = REL_LT | REL_EQ | REL_GT;
    if (!pflags || !flags || pflags > any || flags > any) {
        return false;
    }
    if (flags == any || pflags == any) {
        return true; // every version
    }
    if (pflags & flags & (REL_LT | REL_GT)) {
        return true; // both point the same way
    }
    switch (evr_cmp_match(pevr, evr)) {
    case -2:
        return pflags & REL_EQ;
    case -1:
        return flags & REL_LT || pflags & REL_GT;
    case 0:
        return flags & pflags & REL_EQ;
    case 1:
        return flags & REL_GT || pflags & REL_LT;
    default:
        return flags & REL_EQ;
    }
}

struct evr evr_split(const char *evr) {
    struct parts p = parse(evr);
    return (struct evr){
        .epoch = p.has_epoch ? xstrndup(p.epoch.p, (size_t)(p.epoch.end - p.epoch.p)) : "0",
        .version = xstrndup(p.version.p, (size_t)(p.version.end - p.version.p)),
        .release = p.release.p ? xstrndup(p.release.p, (size_t)(p.release.end - p.release.p)) : "",
    };
}

const char *evr_no_epoch(const char *evr) {
    const char *p = evr;
    while (is_digit(*p)) {
        p++;
    }
    return p > evr && *p == ':' ? p + 1 : evr;
}
