#include "ov_protect.h"
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

// Large enough for a device prefix plus the Horizon filesystem path limit (0x301).
#define CP_MAX 1024

static char g_running[CP_MAX] = "sdmc:/switch/OunceVault_v2b.nro";
static bool g_fallback = true;
static char g_fallback_name[256] = "";
static char (*g_found)[CP_MAX] = NULL;
static size_t g_found_count = 0;

static char lc(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static bool eq(const char *a, const char *b) {
    while (*a && *b) {
        if (lc(*a) != lc(*b)) return false;
        ++a; ++b;
    }
    return *a == *b;
}

static bool dev(const char *p, const char *d) {
    while (*d) {
        if (lc(*p) != *d) return false;
        ++p; ++d;
    }
    return *p == ':';
}

static bool sep(char c) { return c == 47 || c == 92; } // / or backslash

static const char *base(const char *p) {
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

static bool ends(const char *s, const char *suffix) {
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && eq(s + a - b, suffix);
}

static bool starts(const char *s, const char *prefix) {
    while (*prefix) {
        if (lc(*s++) != lc(*prefix++)) return false;
    }
    return true;
}

// Returns 1 for sdmc/user path, 0 for another device, -1 for invalid/too long.
static int canonical(const char *in, char out[CP_MAX]) {
    if (!in || !*in) return -1;
    const char *p = in;
    while (sep(*p)) ++p;
    const char *d = "sdmc:";
    if (dev(p, "sdmc")) {
        p += 5;
    } else if (dev(p, "user")) {
        d = "user:";
        p += 5;
    } else {
        // Other device prefixes (e.g. virtual MTP streams) are handled by their own storage.
        for (const char *q = p; *q && !sep(*q); ++q) {
            if (*q == ':') return 0;
        }
    }
    size_t len = strlen(d);
    memcpy(out, d, len);
    out[len++] = '/';
    out[len] = '\0';
    const size_t root = len;

    while (*p) {
        while (sep(*p)) ++p;
        if (!*p) break;
        const char *s = p;
        while (*p && !sep(*p)) ++p;
        size_t n = (size_t)(p - s);
        if (n == 1 && s[0] == '.') continue;
        if (n == 2 && s[0] == '.' && s[1] == '.') {
            if (len > root) {
                while (len > root && out[len - 1] != '/') --len;
                if (len > root) --len;
                out[len] = '\0';
            }
            continue;
        }
        size_t add = (len > root) ? 1 : 0;
        if (len + add + n >= CP_MAX) return -1;
        if (add) out[len++] = '/';
        memcpy(out + len, s, n);
        len += n;
        out[len] = '\0';
    }
    return 1;
}

static bool ancestor(const char *dir, const char *child) {
    size_t n = strlen(dir);
    if (strlen(child) <= n) return false;
    if (n && dir[n - 1] == '/') return starts(child, dir);
    return child[n] == '/' && starts(child, dir);
}

static bool within(const char *p, const char *root) {
    return eq(p, root) || ancestor(root, p);
}

static bool is_nro(const char *name) {
    return strlen(name) > 4 && ends(name, ".nro");
}

static bool fallback_file(const char *p) {
    const char *b = base(p);
    if (!is_nro(b)) return false;
    return starts(b, "OunceVault") || (g_fallback_name[0] && eq(b, g_fallback_name));
}

static bool blocked(char *out, size_t n, const char *msg) {
    if (out && n) snprintf(out, n, "%s", msg);
    return true;
}

void ov_protect_capture_running_nro(int argc, char *const *argv) {
    free(g_found);
    g_found = NULL;
    g_found_count = 0;
    g_fallback = true;
    g_fallback_name[0] = '\0';
    snprintf(g_running, sizeof(g_running), "%s", "sdmc:/switch/OunceVault_v2b.nro");

    if (argc <= 0 || !argv || !argv[0]) return;
    const char *s = argv[0];
    while (*s && isspace((unsigned char)*s)) ++s;
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) --n;
    if (n >= 2 && ((s[0] == '"' && s[n - 1] == '"') || (s[0] == '\'' && s[n - 1] == '\''))) {
        ++s;
        n -= 2;
    }
    if (!n || n >= CP_MAX) return;

    char arg[CP_MAX], norm[CP_MAX];
    memcpy(arg, s, n);
    arg[n] = '\0';
    for (size_t i = 0; i < n; ++i) {
        if ((unsigned char)arg[i] < 0x20) return;
    }
    if (canonical(arg, norm) != 1 || !is_nro(base(norm))) return;

    bool has_sep = false;
    for (size_t i = 0; i < n; ++i) {
        if (sep(arg[i])) has_sep = true;
    }
    const char *p = arg;
    while (sep(*p)) ++p;
    bool known_dev = dev(p, "sdmc") || dev(p, "user");

    // A bare filename does not tell us which directory launched the app.
    if (!has_sep && !known_dev) {
        if (strlen(arg) < sizeof(g_fallback_name)) memcpy(g_fallback_name, arg, strlen(arg) + 1);
        return;
    }
    // Refuse device-relative forms such as "sdmc:OunceVault.nro".
    if (known_dev) {
        const char *colon = strchr(p, ':');
        if (!colon[1] || !sep(colon[1])) return;
    }
    snprintf(g_running, sizeof(g_running), "%s", norm);
    g_fallback = false;
}

static void discover(const char *dir, int depth) {
    if (depth > 8) return;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || !strncmp(e->d_name, "._", 2)) continue;
        char full[CP_MAX];
        size_t dl = strlen(dir);
        int n = snprintf(full, sizeof(full), "%s%s%s", dir, (dl && dir[dl - 1] == '/') ? "" : "/", e->d_name);
        if (n <= 0 || (size_t)n >= sizeof(full)) continue;
        if (fallback_file(full)) {
            char (*next)[CP_MAX] = realloc(g_found, (g_found_count + 1) * sizeof(*g_found));
            if (next) {
                g_found = next;
                canonical(full, g_found[g_found_count++]);
            }
            continue;
        }
        if (eq(full, "sdmc:/Nintendo") || eq(full, "sdmc:/kaihen") ||
            eq(full, "user:/Contents") || eq(full, "user:/save") || eq(full, "user:/saveMeta")) continue;
        struct stat sb;
        if (lstat(full, &sb) == 0 && S_ISDIR(sb.st_mode)) discover(full, depth + 1);
    }
    closedir(d);
}

void ov_protect_discover_fallback(bool user_mounted) {
    if (!g_fallback) return;
    discover("sdmc:/", 0);
    if (user_mounted) discover("user:/", 0);
}

const char *ov_protect_running_nro(void) { return g_running; }
bool ov_protect_using_fallback(void) { return g_fallback; }

bool ov_path_is_delete_protected(const char *path, char *reason_out, size_t reason_size) {
    if (reason_out && reason_size) reason_out[0] = '\0';
    char p[CP_MAX];
    int c = canonical(path, p);
    if (c < 0) return blocked(reason_out, reason_size, "Protected: invalid or too long path cannot be deleted/moved");
    if (c == 0) return false;

    const char *running_msg = "Protected: running OunceVault .nro cannot be deleted/moved";
    const char *folder_msg = "Protected: folder contains running OunceVault";
    if (!g_fallback) {
        if (eq(p, g_running)) return blocked(reason_out, reason_size, running_msg);
        if (ancestor(p, g_running)) return blocked(reason_out, reason_size, folder_msg);
    } else {
        static const char *const defaults[] = {
            "sdmc:/OunceVault_v2b.nro",
            "sdmc:/OunceVault.nro",
            "sdmc:/switch/OunceVault_v2b.nro",
            "sdmc:/switch/OunceVault.nro",
            "sdmc:/switch/OunceVault/OunceVault_v2b.nro",
            "sdmc:/switch/OunceVault/OunceVault.nro",
            "user:/project_spider/OunceVault_v2b.nro",
        };
        if (fallback_file(p)) return blocked(reason_out, reason_size, running_msg);
        for (size_t i = 0; i < sizeof(defaults) / sizeof(defaults[0]); ++i) {
            if (ancestor(p, defaults[i]) && !eq(p, "user:/project_spider"))
                return blocked(reason_out, reason_size, folder_msg);
        }
        for (size_t i = 0; i < g_found_count; ++i) {
            if (eq(p, g_found[i])) return blocked(reason_out, reason_size, running_msg);
            if (ancestor(p, g_found[i])) return blocked(reason_out, reason_size, folder_msg);
        }
    }

    if (eq(p, "sdmc:/hbmenu.nro")) return blocked(reason_out, reason_size, "Protected: hbmenu.nro");
    if (within(p, "sdmc:/kaihen")) return blocked(reason_out, reason_size, "Protected: kaihen CFW folder");
#ifdef OV_SWITCH1
    if (eq(p, "sdmc:/atmosphere") || within(p, "sdmc:/atmosphere/kips") || within(p, "sdmc:/atmosphere/exefs_patches"))
        return blocked(reason_out, reason_size, "Protected: Atmosphere CFW system folder");
    if (within(p, "sdmc:/bootloader")) return blocked(reason_out, reason_size, "Protected: Hekate bootloader folder");
    if (within(p, "sdmc:/emuMMC")) return blocked(reason_out, reason_size, "Protected: emuMMC partition folder");
    if (within(p, "sdmc:/Nintendo")) return blocked(reason_out, reason_size, "Protected: Nintendo content folder");
#endif
    if (eq(p, "sdmc:/") || eq(p, "user:/")) return blocked(reason_out, reason_size, "Protected: storage root cannot be deleted/moved");

    static const char *const system_dirs[] = { "user:/Contents", "user:/save", "user:/saveMeta" };
    static const char *const system_msgs[] = {
        "Protected: user:/Contents system data",
        "Protected: user:/save system data",
        "Protected: user:/saveMeta system data",
    };
    for (size_t i = 0; i < 3; ++i) {
        if (within(p, system_dirs[i])) return blocked(reason_out, reason_size, system_msgs[i]);
    }
    if (eq(p, "user:/project_spider")) return blocked(reason_out, reason_size, "Protected: user:/project_spider root folder");
    return false;
}

bool ov_path_is_mtp_updatable(const char *path) {
    char p[CP_MAX];
    if (canonical(path, p) != 1 || !is_nro(base(p))) return false;
    if (!g_fallback) return eq(p, g_running);
    if (within(p, "sdmc:/kaihen") || within(p, "user:/Contents") ||
        within(p, "user:/save") || within(p, "user:/saveMeta")) return false;
    return fallback_file(p);
}
