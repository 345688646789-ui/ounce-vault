// Host unit test: Files tab move helpers + same/cross partition moves (source/ov_move.c).
#include "ov_move.h"
#include "ov_safety.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int fails = 0, checks = 0;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { fails++; printf("FAIL: " __VA_ARGS__); printf("\n"); } else { printf("ok: " __VA_ARGS__); printf("\n"); } } while (0)

static char root[256];

static void hostpath(const char *logical, char *out, size_t n) {
    const char *colon = strchr(logical, ':');
    snprintf(out, n, "%s/%.*s%s", root, (int)(colon - logical), logical, colon + 1);
}
static void mkdirs_logical(const char *logical) {
    char p[512];
    hostpath(logical, p, sizeof(p));
    char *base = p + strlen(root);
    for (char *c = base + 1; *c; c++) {
        if (*c == '/') { *c = 0; mkdir(p, 0777); *c = '/'; }
    }
    mkdir(p, 0777);
}
static void mkfile_logical(const char *logical, const char *content) {
    char p[512];
    hostpath(logical, p, sizeof(p));
    char d[512];
    snprintf(d, sizeof(d), "%s", logical);
    char *s = strrchr(d, '/');
    if (s && s > d + 5) { *s = 0; mkdirs_logical(d); }
    FILE *f = fopen(p, "wb");
    if (f) { fputs(content, f); fclose(f); }
}
static bool exists_logical(const char *logical) {
    char p[512];
    struct stat sb;
    hostpath(logical, p, sizeof(p));
    return stat(p, &sb) == 0;
}
static bool file_is(const char *logical, const char *content) {
    char p[512], buf[256] = "";
    hostpath(logical, p, sizeof(p));
    FILE *f = fopen(p, "rb");
    if (!f) return false;
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = 0;
    fclose(f);
    return strcmp(buf, content) == 0;
}

int main(void) {
    char tmpl[] = "/tmp/ov_move_XXXXXX";
    if (!mkdtemp(tmpl)) { perror("mkdtemp"); return 2; }
    snprintf(root, sizeof(root), "%s", tmpl);
    ov_move_host_root = root;

    // ---- root jump paths ----
    CHECK(strcmp(ov_files_root_for_tab(TAB_SD), "sdmc:/") == 0, "SD root jump -> sdmc:/");
    CHECK(strcmp(ov_files_root_for_tab(TAB_USER), "user:/project_spider") == 0, "Project Spider root jump -> user:/project_spider");
    CHECK(strcmp(ov_files_root_for_tab(TAB_USER_ROOT), "user:/") == 0, "Root USER NAND root jump -> user:/");
    char parent[512];
    CHECK(ov_parent_path("sdmc:/switch", parent, sizeof(parent)) && strcmp(parent, "sdmc:/") == 0, "B from sdmc:/switch goes up to sdmc:/ (got %s)", parent);
    CHECK(!ov_parent_path("sdmc:/", parent, sizeof(parent)), "B at sdmc:/ stays at sdmc:/");

    // ---- path helpers ----
    char dst[512];
    CHECK(ov_move_build_dest("sdmc:/games/A.nup", "sdmc:/dumps", dst, sizeof(dst)) && strcmp(dst, "sdmc:/dumps/A.nup") == 0, "dest path file: %s", dst);
    CHECK(ov_move_build_dest("sdmc:/games/Folder", "sdmc:/", dst, sizeof(dst)) && strcmp(dst, "sdmc:/Folder") == 0, "dest path into sdmc:/ root: %s", dst);
    CHECK(ov_move_build_dest("user:/project_spider/X", "user:/", dst, sizeof(dst)) && strcmp(dst, "user:/X") == 0, "dest path into user:/ root: %s", dst);
    CHECK(ov_move_is_into_self("sdmc:/a", true, "sdmc:/a"), "folder into itself rejected");
    CHECK(ov_move_is_into_self("sdmc:/a", true, "sdmc:/a/b/c"), "folder into descendant rejected");
    CHECK(ov_move_is_into_self("sdmc:/A", true, "sdmc:/a/b"), "descendant check is case-insensitive");
    CHECK(!ov_move_is_into_self("sdmc:/a", true, "sdmc:/ab"), "sibling with same prefix is not a descendant");
    CHECK(!ov_move_is_into_self("sdmc:/a", false, "sdmc:/a/b"), "file is never 'into itself'");
    CHECK(ov_move_is_same_parent("sdmc:/games/A.nup", "sdmc:/games"), "same parent detected");
    CHECK(ov_move_is_same_parent("sdmc:/A.nup", "sdmc:/"), "same parent at sdmc:/ root");
    CHECK(!ov_move_is_same_parent("sdmc:/games/A.nup", "sdmc:/"), "different parent");
    CHECK(ov_move_device("sdmc:/x") == 0 && ov_move_device("user:/x") == 1 && ov_move_device("other:/x") == -1, "device classification");
    CHECK(ov_move_device("sdmc:/../x") == -1, "traversal rejected");

    // ---- filesystem layout ----
    mkdirs_logical("sdmc:/");
    mkdirs_logical("user:/project_spider");
    mkfile_logical("sdmc:/switch/Game.nup", "GAME");
    mkfile_logical("sdmc:/Indiana Jones.nup", "INDY");
    mkdirs_logical("sdmc:/Folder/Sub");
    mkfile_logical("sdmc:/Folder/Sub/inner.txt", "INNER");
    mkfile_logical("sdmc:/dumps/Game.nup", "OTHER");
    mkfile_logical("user:/project_spider/Spider.nup", "SPIDER");
    mkfile_logical("user:/RootFile.nsp", "ROOT");
    mkdirs_logical("user:/Contents");
    mkfile_logical("user:/Contents/Sys.bin", "SYS");

    OvMoveResult r;
    // same-partition file move on SD, including out of sdmc:/switch up to sdmc:/ root
    r = ov_move_execute("sdmc:/switch/Game.nup", "sdmc:/", false, NULL, NULL, dst, sizeof(dst));
    CHECK(r == OV_MOVE_OK && !exists_logical("sdmc:/switch/Game.nup") && file_is("sdmc:/Game.nup", "GAME"), "SD file moved sdmc:/switch -> sdmc:/ (%s)", ov_move_result_text(r));

    // folder move
    r = ov_move_execute("sdmc:/Folder", "sdmc:/dumps", false, NULL, NULL, dst, sizeof(dst));
    CHECK(r == OV_MOVE_OK && !exists_logical("sdmc:/Folder") && file_is("sdmc:/dumps/Folder/Sub/inner.txt", "INNER"), "SD folder moved with contents (%s)", ov_move_result_text(r));

    // folder into itself / descendant
    r = ov_move_execute("sdmc:/dumps/Folder", "sdmc:/dumps/Folder/Sub", false, NULL, NULL, dst, sizeof(dst));
    CHECK(r == OV_MOVE_INTO_SELF && exists_logical("sdmc:/dumps/Folder/Sub/inner.txt"), "folder into own subfolder refused (%s)", ov_move_result_text(r));
    r = ov_move_execute("sdmc:/dumps/Folder", "sdmc:/dumps/Folder", false, NULL, NULL, dst, sizeof(dst));
    CHECK(r == OV_MOVE_INTO_SELF, "folder into itself refused (%s)", ov_move_result_text(r));

    // same parent no-op
    r = ov_move_execute("sdmc:/Game.nup", "sdmc:/", false, NULL, NULL, dst, sizeof(dst));
    CHECK(r == OV_MOVE_SAME_PARENT && file_is("sdmc:/Game.nup", "GAME"), "same folder is a no-op (%s)", ov_move_result_text(r));

    // collision refused, nothing overwritten
    mkfile_logical("sdmc:/dumps/Game.nup", "OTHER");
    r = ov_move_execute("sdmc:/Game.nup", "sdmc:/dumps", false, NULL, NULL, dst, sizeof(dst));
    CHECK(r == OV_MOVE_EXISTS && file_is("sdmc:/dumps/Game.nup", "OTHER") && file_is("sdmc:/Game.nup", "GAME"), "collision refused, destination untouched (%s)", ov_move_result_text(r));

    // user:/ <-> user:/project_spider is the same partition (rename)
    r = ov_move_execute("user:/project_spider/Spider.nup", "user:/", true, NULL, NULL, dst, sizeof(dst));
    CHECK(r == OV_MOVE_OK && file_is("user:/Spider.nup", "SPIDER") && !exists_logical("user:/project_spider/Spider.nup"), "project_spider -> user:/ moved (%s)", ov_move_result_text(r));
    r = ov_move_execute("user:/Spider.nup", "user:/project_spider", false, NULL, NULL, dst, sizeof(dst));
    CHECK(r == OV_MOVE_PROTECTED && exists_logical("user:/Spider.nup"), "root USER item needs the root unlock (%s)", ov_move_result_text(r));
    r = ov_move_execute("user:/Spider.nup", "user:/project_spider", true, NULL, NULL, dst, sizeof(dst));
    CHECK(r == OV_MOVE_OK && file_is("user:/project_spider/Spider.nup", "SPIDER"), "user:/ -> project_spider moved when unlocked (%s)", ov_move_result_text(r));

    // protected system folders
    r = ov_move_execute("user:/Contents", "user:/project_spider", true, NULL, NULL, dst, sizeof(dst));
    CHECK(r == OV_MOVE_PROTECTED && exists_logical("user:/Contents/Sys.bin"), "user:/Contents cannot be moved (%s)", ov_move_result_text(r));
    r = ov_move_execute("user:/project_spider", "sdmc:/", true, NULL, NULL, dst, sizeof(dst));
    CHECK(r == OV_MOVE_PROTECTED, "project_spider folder itself cannot be moved (%s)", ov_move_result_text(r));

    // cross-partition SD -> user:/project_spider
    r = ov_move_execute("sdmc:/Indiana Jones.nup", "user:/project_spider", false, NULL, NULL, dst, sizeof(dst));
    CHECK(r == OV_MOVE_OK && !exists_logical("sdmc:/Indiana Jones.nup") && file_is("user:/project_spider/Indiana Jones.nup", "INDY"), "cross SD -> project_spider copy+delete (%s)", ov_move_result_text(r));

    // cross-partition folder user:/ -> SD
    mkdirs_logical("user:/Indiana Jones");
    mkfile_logical("user:/Indiana Jones/data.bin", "DATA");
    r = ov_move_execute("user:/Indiana Jones", "sdmc:/", true, NULL, NULL, dst, sizeof(dst));
    CHECK(r == OV_MOVE_OK && !exists_logical("user:/Indiana Jones") && file_is("sdmc:/Indiana Jones/data.bin", "DATA"), "cross folder user:/ -> sdmc:/ (%s)", ov_move_result_text(r));

    // cross-partition collision
    r = ov_move_execute("user:/RootFile.nsp", "sdmc:/dumps", true, NULL, NULL, dst, sizeof(dst));
    CHECK(r == OV_MOVE_OK && file_is("sdmc:/dumps/RootFile.nsp", "ROOT"), "cross file user:/ -> sdmc:/dumps (%s)", ov_move_result_text(r));
    mkfile_logical("user:/RootFile.nsp", "AGAIN");
    r = ov_move_execute("user:/RootFile.nsp", "sdmc:/dumps", true, NULL, NULL, dst, sizeof(dst));
    CHECK(r == OV_MOVE_EXISTS && file_is("sdmc:/dumps/RootFile.nsp", "ROOT") && file_is("user:/RootFile.nsp", "AGAIN"), "cross collision refused (%s)", ov_move_result_text(r));

    // missing source
    r = ov_move_execute("sdmc:/nope.nup", "sdmc:/dumps", false, NULL, NULL, dst, sizeof(dst));
    CHECK(r == OV_MOVE_NOT_FOUND, "missing source reported (%s)", ov_move_result_text(r));

    char cmd[300];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", root);
    (void)system(cmd);
    printf("%s: %d checks, %d failures\n", fails ? "FAILED" : "PASSED", checks, fails);
    return fails ? 1 : 0;
}
