// OunceVault — live discovery of prod.keys on the SD card.
#define _FILE_OFFSET_BITS 64
#include "ov_keyscan.h"
#include "ov_nup.h"

#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_cached[OV_KEYSCAN_PATH_MAX];
static unsigned g_generation;
static unsigned g_seen_generation;
static bool g_last_missing;

static bool fs_path(const char *path, char *full, size_t n) {
    int k;
#ifdef OV_KEYSCAN_HOST_TEST
    const char *sd = getenv("OV_KEYSCAN_SD"), *user = getenv("OV_KEYSCAN_USER");
    if (!strncmp(path, "user:", 5)) k = snprintf(full, n, "%s%s", user ? user : "/nonexistent", path + 5);
    else k = snprintf(full, n, "%s%s", sd ? sd : "/nonexistent", path);
#else
    if (!strncmp(path, "user:", 5)) k = snprintf(full, n, "%s", path);
    else k = snprintf(full, n, "sdmc:%s", path);
#endif
    return k >= 0 && (size_t)k < n;
}

static bool usable(const char *path, size_t outn) {
    if (!path || !path[0] || strlen(path) >= outn) return false;
    char full[1024];
    struct stat sb;
    if (!fs_path(path, full, sizeof(full)) || lstat(full, &sb) != 0) return false;
    // keys_read() accepts at most 256 KiB.
    if (!S_ISREG(sb.st_mode) || sb.st_size <= 0 || sb.st_size > 256 * 1024) return false;
    FILE *f = fopen(full, "rb");
    if (!f) return false;
    int c = fgetc(f);
    bool ok = c != EOF;
    fclose(f);
    return ok;
}

static const char *base(const char *p) {
    if (!p) return "";
    const char *s = strrchr(p, '/');
    if (s) return s + 1;
    s = strrchr(p, ':');
    return s ? s + 1 : p;
}

void ov_keyscan_notify_tree(void) {
    __atomic_add_fetch(&g_generation, 1, __ATOMIC_SEQ_CST);
}

void ov_keyscan_notify(const char *path) {
    const char *b = base(path);
    if (!b[0] || !strncmp(b, "._", 2)) return;
    if (!strcasecmp(b, "prod.keys") || !strncasecmp(b, "prod.keys.", 10))
        ov_keyscan_notify_tree();
}

unsigned ov_keyscan_generation(void) {
    return __atomic_load_n(&g_generation, __ATOMIC_SEQ_CST);
}

static bool skip_dir(const char *full_rel, const char *name) {
    static const char *const junk[] = {
        "__MACOSX", ".Trashes", ".Trash", ".Spotlight-V100", ".fseventsd",
        "System Volume Information", "$RECYCLE.BIN"
    };
    if (!name[0] || !strcmp(name, ".") || !strcmp(name, "..") || !strncmp(name, "._", 2)) return true;
    for (size_t i = 0; i < sizeof(junk) / sizeof(junk[0]); i++)
        if (!strcasecmp(name, junk[i])) return true;
    // Huge installed-content trees. Other Nintendo, kaiHEN, Atmosphere and backup folders are searched.
    const char *p = full_rel;
    while ((p = strchr(p, '/')) != NULL) {
        if (!strcasecmp(p, "/Nintendo/Contents/registered") ||
            !strcasecmp(p, "/Nintendo/Contents/placehld")) return true;
        p++;
    }
    return false;
}

typedef struct {
    char *path;
    int depth;
} Node;

static bool push(Node **q, size_t *tail, size_t *cap, const char *path, int depth) {
    if (*tail == *cap) {
        size_t nc = *cap ? *cap * 2 : 64;
        Node *n = realloc(*q, nc * sizeof(Node));
        if (!n) return false;
        *q = n;
        *cap = nc;
    }
    char *copy = strdup(path);
    if (!copy) return false;
    (*q)[*tail].path = copy;
    (*q)[*tail].depth = depth;
    (*tail)++;
    return true;
}

static bool join(char *out, size_t n, const char *dir, const char *name) {
    int k = snprintf(out, n, "%s%s%s", dir, (dir[0] && dir[strlen(dir) - 1] == '/') ? "" : "/", name);
    return k >= 0 && (size_t)k < n;
}

static bool scan_sd(char *out, size_t outn) {
    Node *q = NULL;
    size_t head = 0, tail = 0, cap = 0;
    bool found = false;
    if (!push(&q, &tail, &cap, "/", 0)) return false;
    while (head < tail && !found) {
        Node node = q[head++];
        char full[1024];
        DIR *d = fs_path(node.path, full, sizeof(full)) ? opendir(full) : NULL;
        if (!d) {
            free(node.path);
            continue;
        }
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            const char *name = e->d_name;
            if (!strcmp(name, ".") || !strcmp(name, "..") || !strncmp(name, "._", 2)) continue;
            char child[OV_KEYSCAN_PATH_MAX];
            size_t limit = outn < sizeof(child) ? outn : sizeof(child);
            if (!join(child, limit, node.path, name)) continue;
            bool dir = false;
#ifdef DT_DIR
            if (e->d_type == DT_DIR) dir = true;
            else if (e->d_type == DT_UNKNOWN) {
#endif
                char fp[1024];
                struct stat sb;
                if (fs_path(child, fp, sizeof(fp)) && lstat(fp, &sb) == 0) dir = S_ISDIR(sb.st_mode);
#ifdef DT_DIR
            }
#endif
            if (dir) {
                if (node.depth < OV_KEYSCAN_MAX_DEPTH && !skip_dir(child, name))
                    push(&q, &tail, &cap, child, node.depth + 1);
            } else if (!strcasecmp(name, "prod.keys") && usable(child, outn)) {
                snprintf(out, outn, "%s", child);
                found = true;
                break;
            }
        }
        closedir(d);
        free(node.path);
    }
    for (size_t i = head; i < tail; i++) free(q[i].path);
    free(q);
    return found;
}

static bool find_impl(char *out, size_t outn, const char *seedswap_root, bool passive) {
    if (!out || !outn) return false;
    out[0] = 0;
    pthread_mutex_lock(&g_lock);
    unsigned gen = ov_keyscan_generation();
    if (gen != g_seen_generation) {
        g_cached[0] = 0;
        g_last_missing = false;
        g_seen_generation = gen;
    }
    char own[OV_KEYSCAN_PATH_MAX] = "";
    if (seedswap_root && seedswap_root[0]) join(own, sizeof(own), seedswap_root, "prod.keys");
    const char *cands[] = {
        OV_DEFAULT_KEYS_SD_PATH,
        "/switch/prod.keys",
        own,
        "/prod.keys",
        "/kaihen/prod.keys",
        "/atmosphere/prod.keys",
        "user:/project_spider/prod.keys",
    };
    bool found = false;
    for (size_t i = 0; i < sizeof(cands) / sizeof(cands[0]); i++) {
        if (usable(cands[i], outn)) {
            snprintf(out, outn, "%s", cands[i]);
            found = true;
            break;
        }
    }
    if (!found && g_cached[0] && usable(g_cached, outn)) {
        snprintf(out, outn, "%s", g_cached);
        found = true;
    }
    if (!found) {
        g_cached[0] = 0;
        if (!(passive && g_last_missing)) found = scan_sd(out, outn);
        if (found) snprintf(g_cached, sizeof(g_cached), "%s", out);
    }
    g_last_missing = !found;
    pthread_mutex_unlock(&g_lock);
    return found;
}

bool ov_keyscan_find(char *out, size_t outn, const char *seedswap_root) {
    return find_impl(out, outn, seedswap_root, false);
}

bool ov_keyscan_find_passive(char *out, size_t outn, const char *seedswap_root) {
    return find_impl(out, outn, seedswap_root, true);
}
