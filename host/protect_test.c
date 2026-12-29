// Host unit test: running NRO, boot files and NAND delete/move protection.
#define _GNU_SOURCE
#include "ov_protect.h"
#include "ov_move.h"
#include "ov_safety.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <dirent.h>
#include <ftw.h>

static int fails = 0, checks = 0;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

typedef unsigned int Result;
#define R_SUCCEEDED(r) ((r) == 0)

static int remove_entry(const char *p, const struct stat *sb, int flag, struct FTW *ftw) {
    (void)sb; (void)flag; (void)ftw;
    return remove(p);
}
static Result fsdevDeleteDirectoryRecursively(const char *p) {
    return nftw(p, remove_entry, 16, FTW_DEPTH | FTW_PHYS) == 0 ? 0 : 1;
}

// The actual Files tab deletion functions are extracted from source/ov_fs.c by the runner.
#include "protect_fs_delete.inc"

static char root[256];

static void capture(const char *arg) {
    char buf[1024];
    if (!arg) {
        ov_protect_capture_running_nro(0, NULL);
        return;
    }
    snprintf(buf, sizeof(buf), "%s", arg);
    char *argv[] = { buf, NULL };
    ov_protect_capture_running_nro(1, argv);
}

static void protected_path(const char *p, const char *msg) {
    char reason[192] = "";
    bool v = ov_path_is_delete_protected(p, reason, sizeof(reason));
    CHECK(v, "expected protected: %s", p ? p : "(null)");
    CHECK(reason[0] != 0, "missing reason: %s", p ? p : "(null)");
    if (msg) CHECK(strcmp(reason, msg) == 0, "%s: reason '%s', expected '%s'", p, reason, msg);
}

static void allowed_path(const char *p) {
    char reason[192] = "stale";
    bool v = ov_path_is_delete_protected(p, reason, sizeof(reason));
    CHECK(!v, "expected allowed: %s (%s)", p, reason);
    CHECK(reason[0] == 0, "allowed path left a reason: %s", p);
}

static void dirs(const char *path) {
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; ++p) {
        if (*p == 47) { *p = 0; mkdir(tmp, 0777); *p = 47; }
    }
    mkdir(tmp, 0777);
}

static void put(const char *path, const char *data) {
    char d[1024];
    snprintf(d, sizeof(d), "%s", path);
    char *s = strrchr(d, 47);
    if (s) { *s = 0; dirs(d); }
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(2); }
    fputs(data, f);
    fclose(f);
}

static bool exists(const char *p) {
    struct stat sb;
    return stat(p, &sb) == 0;
}

int main(void) {
    char tmpl[] = "/tmp/ov_protect_XXXXXX";
    if (!mkdtemp(tmpl)) return 2;
    snprintf(root, sizeof(root), "%s", tmpl);
    ov_move_host_root = root;
    if (chdir(root) != 0) return 2;
    dirs("sdmc:");
    dirs("user:/project_spider");
    if (symlink("sdmc:", "sdmc") != 0 || symlink("user:", "user") != 0) return 2;

    const char *run_msg = "Protected: running OunceVault .nro cannot be deleted/moved";
    const char *dir_msg = "Protected: folder contains running OunceVault";

    const char *startups[] = {
        "sdmc:/switch/OunceVault_v2b.nro",
        "/switch/OunceVault_v2b.nro",
        "SDMC:////switch//./OunceVault_v2b.nro/",
        "/sdmc:/switch/OunceVault_v2b.nro",
        "switch/OunceVault_v2b.nro",
        "\"sdmc:/switch/OunceVault_v2b.nro\"",
        "  sdmc:/switch/OunceVault_v2b.nro  ",
    };
    for (size_t i = 0; i < sizeof(startups) / sizeof(startups[0]); ++i) {
        capture(startups[i]);
        CHECK(!ov_protect_using_fallback(), "startup should be recognized: %s", startups[i]);
        CHECK(strcmp(ov_protect_running_nro(), "sdmc:/switch/OunceVault_v2b.nro") == 0,
              "startup %s normalized to %s", startups[i], ov_protect_running_nro());
    }

    capture("sdmc:/switch/OunceVault_v2b.nro");
    protected_path("sdmc:/switch/OunceVault_v2b.nro", run_msg);
    protected_path("SDMC:/SWITCH/ouncevault_v2b.NRO", run_msg);
    protected_path("sdmc://switch/./OunceVault_v2b.nro/", run_msg);
    protected_path("sdmc:/games/../switch/OunceVault_v2b.nro", run_msg);
    protected_path("/switch/OunceVault_v2b.nro", run_msg);
    protected_path("sdmc:/switch", dir_msg);
    protected_path("SDMC:/SWITCH/", dir_msg);
    protected_path("sdmc:/", dir_msg);
    protected_path("sdmc:", dir_msg);
    protected_path("/", dir_msg);

    const char *allowed[] = {
        "sdmc:/switch/other.nro", "sdmc:/switch/OunceVault_old.nro",
        "sdmc:/switch/OunceVault_v2b.nro.ovpart", "sdmc:/switch2",
        "sdmc:/switch_backup/OunceVault_v2b.nro", "sdmc:/games/foo.nup",
        "sdmc:/my_kaihen_backup/", "sdmc:/kaihen_backup", "sdmc:/kaihen2/file",
        "sdmc:/games/kaihen/file", "sdmc:/hbmenu.nro.bak", "sdmc:/switch/hbmenu.nro",
        "user:/project_spider/file.txt", "user:/project_spider2", "user:/Contents2",
        "user:/save_backup", "user:/switch", "user:/games/foo.nup",
        "user:/switch/OunceVault_v2b.nro", "streamsd:/game.nup",
    };
    for (size_t i = 0; i < sizeof(allowed) / sizeof(allowed[0]); ++i) allowed_path(allowed[i]);

    const char *boot[][2] = {
        { "sdmc:/hbmenu.nro", "Protected: hbmenu.nro" },
        { "SDMC:/HBMENU.NRO", "Protected: hbmenu.nro" },
        { "sdmc:/kaihen", "Protected: kaihen CFW folder" },
        { "sdmc:/KAIHEN/", "Protected: kaihen CFW folder" },
        { "sdmc:/kaihen/bin/hen/main", "Protected: kaihen CFW folder" },
    };
    for (size_t i = 0; i < sizeof(boot) / sizeof(boot[0]); ++i) protected_path(boot[i][0], boot[i][1]);

    const char *nand[] = {
        "user:/", "user:/Contents", "user:/contents/registered/a.nsp",
        "user:/save", "user:/SAVE/0001", "user:/saveMeta", "user:/savemeta/a",
        "user:/project_spider", "USER:/Project_Spider/",
    };
    for (size_t i = 0; i < sizeof(nand) / sizeof(nand[0]); ++i) protected_path(nand[i], NULL);

    protected_path(NULL, NULL);
    protected_path("", NULL);
    char longpath[1600];
    memset(longpath, 'a', sizeof(longpath) - 1);
    longpath[sizeof(longpath) - 1] = 0;
    memcpy(longpath, "sdmc:/", 6);
    protected_path(longpath, NULL);
    char tiny[5];
    CHECK(ov_path_is_delete_protected("sdmc:/kaihen", tiny, sizeof(tiny)) && strcmp(tiny, "Prot") == 0,
          "small reason buffer is terminated");
    CHECK(ov_path_is_delete_protected("sdmc:/kaihen", NULL, 0), "optional reason buffer");

    // Actual Files tab deletion and cross/same-storage moves.
    put("sdmc:/switch/OunceVault/OunceVault_v2b.nro", "running");
    put("sdmc:/switch/other.nro", "other");
    put("sdmc:/hbmenu.nro", "menu");
    put("sdmc:/kaihen/bin/hen/main", "hen");
    put("sdmc:/games/foo.nup", "game");
    put("sdmc:/my_kaihen_backup/a", "backup");
    put("user:/project_spider/file.txt", "spider");
    put("user:/Contents/a", "contents");
    put("user:/save/a", "save");
    put("user:/saveMeta/a", "meta");
    dirs("sdmc:/destination");

    capture("sdmc:/switch//OunceVault/./OunceVault_v2b.nro");
    protected_path("sdmc:/switch/OunceVault", dir_msg);
    protected_path("sdmc:/switch", dir_msg);

    const char *blocked_files[] = {
        "sdmc:/switch/OunceVault/OunceVault_v2b.nro", "sdmc:/switch/OunceVault",
        "sdmc:/switch", "sdmc:/", "sdmc:/hbmenu.nro", "sdmc:/kaihen",
        "sdmc:/kaihen/bin/hen/main",
    };
    char dst[512];
    for (size_t i = 0; i < sizeof(blocked_files) / sizeof(blocked_files[0]); ++i) {
        const char *p = blocked_files[i];
        CHECK(!ov_fs_delete_safe(p), "Files delete blocked: %s", p);
        CHECK(ov_move_check(p, "sdmc:/destination", true, dst, sizeof(dst)) == OV_MOVE_PROTECTED,
              "Files move check blocked: %s", p);
        CHECK(ov_move_execute(p, "sdmc:/destination", true, NULL, NULL, dst, sizeof(dst)) == OV_MOVE_PROTECTED,
              "Files move blocked: %s", p);
        CHECK(ov_move_execute(p, "user:/project_spider", true, NULL, NULL, dst, sizeof(dst)) == OV_MOVE_PROTECTED,
              "Files cross-storage move blocked: %s", p);
        CHECK(exists(p), "protected item remains: %s", p);
    }
    for (size_t i = 0; i < sizeof(nand) / sizeof(nand[0]); ++i) {
        CHECK(!ov_fs_delete_user_root(nand[i]), "unlocked NAND delete blocked: %s", nand[i]);
        CHECK(!ov_fs_delete_safe(nand[i]), "NAND delete blocked: %s", nand[i]);
    }

    CHECK(ov_move_execute("sdmc:/games/foo.nup", "sdmc:/switch", false, NULL, NULL, dst, sizeof(dst)) == OV_MOVE_OK,
          "unrelated file can be moved into the folder containing OunceVault");
    CHECK(ov_move_execute("sdmc:/switch/foo.nup", "sdmc:/destination", false, NULL, NULL, dst, sizeof(dst)) == OV_MOVE_OK,
          "sibling dump can be moved");
    put("sdmc:/games/foo.nup", "game");
    CHECK(ov_fs_delete_safe("sdmc:/switch/other.nro") && !exists("sdmc:/switch/other.nro"), "sibling NRO can be deleted");
    put("sdmc:/switch/other.nro", "other");
    CHECK(ov_move_execute("sdmc:/switch/other.nro", "sdmc:/destination", false, NULL, NULL, dst, sizeof(dst)) == OV_MOVE_OK,
          "sibling NRO can be moved");
    CHECK(ov_fs_delete_safe("sdmc:/games/foo.nup"), "unrelated dump can be deleted");
    CHECK(ov_fs_delete_safe("sdmc:/my_kaihen_backup/"), "similarly named folder can be deleted recursively");
    dirs("sdmc:/my_kaihen_backup");
    CHECK(ov_move_execute("sdmc:/my_kaihen_backup", "sdmc:/destination", false, NULL, NULL, dst, sizeof(dst)) == OV_MOVE_OK,
          "similarly named folder can be moved");
    CHECK(ov_fs_delete_safe("user:/project_spider/file.txt"), "project_spider children remain deletable");

    capture("sdmc:/Standalone.nro");
    protected_path("sdmc:/standalone.NRO", run_msg);
    allowed_path("sdmc:/switch/OunceVault/OunceVault_v2b.nro");
    allowed_path("sdmc:/switch");
    allowed_path("sdmc:/switch/OunceVault");

    capture("user:/project_spider/apps/Custom.nro");
    CHECK(!ov_protect_using_fallback() && strcmp(ov_protect_running_nro(), "user:/project_spider/apps/Custom.nro") == 0,
          "running NRO on user storage is preserved");
    protected_path("user:/project_spider/apps/custom.nro", run_msg);
    protected_path("user:/project_spider/apps", dir_msg);
    allowed_path("user:/project_spider/apps/other.nro");

    const char *fallbacks[] = { "", "OunceVault", "netloader", "romfs:/OunceVault.nro", "sdmc:/", "OunceVault.nro", "Custom.nro" };
    put("sdmc:/custom/deep/OunceVault_special.nro", "fallback");
    for (size_t i = 0; i <= sizeof(fallbacks) / sizeof(fallbacks[0]); ++i) {
        capture(i < sizeof(fallbacks) / sizeof(fallbacks[0]) ? fallbacks[i] : NULL);
        CHECK(ov_protect_using_fallback(), "fallback enabled for case %zu", i);
        protected_path("sdmc:/switch/OunceVault_v2b.nro", run_msg);
        protected_path("sdmc:/switch/OunceVault", dir_msg);
        protected_path("sdmc:/switch", dir_msg);
        protected_path("sdmc:/custom/deep/ouncevault_special.nro", run_msg);
        protected_path("sdmc:/hbmenu.nro", "Protected: hbmenu.nro");
        protected_path("sdmc:/kaihen/bin/hen/main", "Protected: kaihen CFW folder");
        allowed_path("sdmc:/switch/other.nro");
    }
    capture(NULL);
    ov_protect_discover_fallback(true);
    protected_path("sdmc:/custom/deep", dir_msg);
    protected_path("sdmc:/custom", dir_msg);
    allowed_path("sdmc:/custom/deep/other.nro");

    char *null_argv[] = { NULL };
    ov_protect_capture_running_nro(1, null_argv);
    CHECK(ov_protect_using_fallback(), "null argv[0] enables fallback");
    capture("Custom.nro");
    protected_path("sdmc:/somewhere/custom.nro", run_msg);

    capture("sdmc:/switch/OunceVault_v2b.nro");
    CHECK(ov_path_is_mtp_updatable("SDMC:/switch/OUNCEVAULT_V2B.nro"), "running NRO remains updatable");
    CHECK(!ov_path_is_mtp_updatable("sdmc:/switch"), "parent folder is not an updatable file");
    allowed_path("sdmc:/custom");

    if (chdir("/tmp") == 0) fsdevDeleteDirectoryRecursively(root);
    printf("%s: protect_test %d checks, %d failures\n", fails ? "FAILED" : "PASSED", checks, fails);
    return fails ? 1 : 0;
}
