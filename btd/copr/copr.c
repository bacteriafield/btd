#include "../../includes/copr.h"

#include "../../includes/i18n.h"

#include <curl/curl.h>
#include <dlfcn.h>
#include <json-c/json.h>
#include <stdlib.h>
#include <sys/utsname.h>

// Copr's project search takes 10-17s on its side.
#define TIMEOUT_SECONDS 30L

// libcurl brings some twenty libraries with it, which would take most of
// btd's start-up time. Only Copr needs it, so it is loaded here, when used.
struct curl_api {
    __typeof__(curl_easy_init) *easy_init;
    __typeof__(curl_easy_setopt) *easy_setopt;
    __typeof__(curl_easy_perform) *easy_perform;
    __typeof__(curl_easy_getinfo) *easy_getinfo;
    __typeof__(curl_easy_strerror) *easy_strerror;
    __typeof__(curl_easy_cleanup) *easy_cleanup;
    __typeof__(curl_easy_escape) *easy_escape;
};

static err_t load_curl(struct curl_api *api) {
    void *lib = dlopen("libcurl.so.4", RTLD_NOW);
    if (!lib) {
        return errf("copr: %s", dlerror());
    }
    const struct {
        const char *name;
        void *slot;
    } symbols[] = {
        {"curl_easy_init", &api->easy_init},         {"curl_easy_setopt", &api->easy_setopt},
        {"curl_easy_perform", &api->easy_perform},   {"curl_easy_getinfo", &api->easy_getinfo},
        {"curl_easy_strerror", &api->easy_strerror}, {"curl_easy_cleanup", &api->easy_cleanup},
        {"curl_easy_escape", &api->easy_escape},
    };
    for (size_t i = 0; i < COUNT(symbols); i++) {
        void *symbol = dlsym(lib, symbols[i].name);
        if (!symbol) {
            return errf("copr: %s", dlerror());
        }
        memcpy(symbols[i].slot, &symbol, sizeof(symbol));
    }
    return NULL;
}

static size_t receive(char *data, size_t size, size_t n, void *arg) {
    sb_add(arg, data, size * n);
    return size * n;
}

// Requests a path with one or two query parameters and parses the answer.
static err_t get(const struct settings *s, const char *path, const char *const params[][2], size_t nparams,
                 struct json_object **json) {
    struct curl_api api;
    err_t err = load_curl(&api);
    if (err) {
        return err;
    }
    CURL *curl = api.easy_init();
    if (!curl) {
        return "copr: cannot start curl";
    }
    size_t base = strlen(s->copr_url);
    while (base && s->copr_url[base - 1] == '/') {
        base--;
    }
    struct strbuf url = {0}, body = {0};
    sb_add(&url, s->copr_url, base);
    sb_adds(&url, path);
    for (size_t i = 0; i < nparams; i++) {
        sb_addf(&url, "%c%s=%s", i ? '&' : '?', params[i][0], api.easy_escape(curl, params[i][1], 0));
    }
    debugf(s, "GET %s", url.s);

    // The typeof'd pointer is variadic without curl's checking macros.
    api.easy_setopt(curl, CURLOPT_URL, url.s);
    api.easy_setopt(curl, CURLOPT_USERAGENT, "btd/" BTD_VERSION);
    api.easy_setopt(curl, CURLOPT_TIMEOUT, TIMEOUT_SECONDS);
    api.easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    api.easy_setopt(curl, CURLOPT_NOSIGNAL, 1L); // it runs in a thread
    api.easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
    api.easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive);
    api.easy_setopt(curl, CURLOPT_WRITEDATA, &body);
    CURLcode code = api.easy_perform(curl);
    long status = 0;
    api.easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    if (code != CURLE_OK) {
        err = errf("copr: %s", api.easy_strerror(code));
    } else if (status != 200) {
        err = errf("copr: HTTP %ld", status);
    } else if (!(*json = json_tokener_parse(sb_str(&body)))) {
        err = "copr: bad answer";
    }
    api.easy_cleanup(curl);
    free(body.s);
    free(url.s);
    return err;
}

static const char *string_of(struct json_object *object, const char *key) {
    struct json_object *value;
    return json_object_object_get_ex(object, key, &value) && json_object_is_type(value, json_type_string)
               ? json_object_get_string(value)
               : "";
}

static struct json_object *items_of(struct json_object *json) {
    struct json_object *items;
    return json_object_object_get_ex(json, "items", &items) && json_object_is_type(items, json_type_array)
               ? items
               : NULL;
}

// This system's Copr chroot, e.g. fedora-44-x86_64, or fedora-rawhide-x86_64
// on rawhide, which has "rawhide" for a version.
static err_t chroot_name(char **out) {
    static const char key[] = "REDHAT_SUPPORT_PRODUCT_VERSION=";
    char *text = read_file("/etc/os-release", NULL);
    for (char *line; text && (line = strsep(&text, "\n"));) {
        if (has_prefix(line, key)) {
            char *version = line + strlen(key);
            version += strspn(version, "\"'");
            version[strcspn(version, "\"' ")] = '\0';
            struct utsname u;
            if (*version && uname(&u) == 0) {
                *out = xasprintf("fedora-%s-%s", version, u.machine);
                return NULL;
            }
        }
    }
    return _("unsupported system: no REDHAT_SUPPORT_PRODUCT_VERSION in /etc/os-release");
}

err_t copr_search(const struct settings *s, const char *query, projects *out) {
    char *chroot = NULL;
    struct json_object *json = NULL;
    err_t err = chroot_name(&chroot);
    if (err ||
        (err = get(s, "/api_3/project/search", (const char *const[][2]){{"query", query}}, 1, &json))) {
        return err;
    }
    struct json_object *items = items_of(json);
    for (size_t i = 0; items && i < json_object_array_length(items); i++) {
        struct json_object *item = json_object_array_get_idx(items, i), *repos;
        if (!json_object_object_get_ex(item, "chroot_repos", &repos) ||
            !json_object_object_get_ex(repos, chroot, NULL)) {
            continue; // not built for this system
        }
        // Descriptions are often paragraphs of markdown.
        char *description = trim(xstrdup(string_of(item, "description")));
        description[strcspn(description, "\n")] = '\0';
        struct project p = {.owner = string_of(item, "ownername"),
                            .name = string_of(item, "name"),
                            .full_name = string_of(item, "full_name"),
                            .description = trim(description)};
        vec_push(out, p);
    }
    return NULL; // json stays: the strings point into it
}

err_t copr_packages(const struct settings *s, const struct project *p, strvec *names) {
    struct json_object *json = NULL;
    err_t err = get(s, "/api_3/package/list",
                    (const char *const[][2]){{"ownername", p->owner}, {"projectname", p->name}}, 2, &json);
    struct json_object *items = err ? NULL : items_of(json);
    for (size_t i = 0; items && i < json_object_array_length(items); i++) {
        vec_push(names, (char *)string_of(json_object_array_get_idx(items, i), "name"));
    }
    return err;
}
