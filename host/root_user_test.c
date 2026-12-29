// Host unit test: Root USER NAND path sanitization and opt-in gating.
#include "ov_safety.h"
#include <stdio.h>
#include <string.h>

static int fails = 0, checks = 0;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { fails++; printf("FAIL: " __VA_ARGS__); printf("\n"); } else { printf("ok: " __VA_ARGS__); printf("\n"); } } while (0)

int main(void) {
    char out[512];

    CHECK(ov_root_user_nand_safe_path("/", out, sizeof(out)) && strcmp(out, "/") == 0, "root slash -> /");
    CHECK(ov_root_user_nand_safe_path("", out, sizeof(out)) && strcmp(out, "/") == 0, "empty -> /");
    CHECK(ov_root_user_nand_safe_path("/Contents", out, sizeof(out)) && strcmp(out, "/Contents") == 0, "/Contents stays under user root");
    CHECK(ov_root_user_nand_safe_path("save/file", out, sizeof(out)) && strcmp(out, "/save/file") == 0, "relative save path");
    CHECK(ov_root_user_nand_safe_path("user:/Indiana Jones.nup", out, sizeof(out)) && strcmp(out, "/Indiana Jones.nup") == 0, "user:/ prefix stripped");
    CHECK(ov_root_user_nand_safe_path("/user:/project_spider/a.nup", out, sizeof(out)) && strcmp(out, "/project_spider/a.nup") == 0, "/user:/ prefix stripped");
    CHECK(ov_root_user_nand_safe_path("/Contents/", out, sizeof(out)) && strcmp(out, "/Contents") == 0, "trailing slash stripped");

    CHECK(!ov_root_user_nand_safe_path("/../Contents", out, sizeof(out)), "reject .. at start");
    CHECK(!ov_root_user_nand_safe_path("Contents/../../save", out, sizeof(out)), "reject .. in the middle");
    CHECK(!ov_root_user_nand_safe_path("foo/..", out, sizeof(out)), "reject trailing ..");
    CHECK(!ov_root_user_nand_safe_path("foo/./bar", out, sizeof(out)), "reject . segment");
    CHECK(!ov_root_user_nand_safe_path("foo//bar", out, sizeof(out)), "reject empty segment");
    CHECK(!ov_root_user_nand_safe_path("foo\\bar", out, sizeof(out)), "reject backslash");
    CHECK(!ov_root_user_nand_safe_path("sdmc:/x", out, sizeof(out)), "reject other device colon");
    CHECK(!ov_root_user_nand_safe_path("bad\x01name", out, sizeof(out)), "reject control char");
    CHECK(!ov_root_user_nand_safe_path(NULL, out, sizeof(out)), "reject null");

    CHECK(ov_is_root_user_nand_child("user:/Indiana Jones.nup"), "root file is a child");
    CHECK(ov_is_root_user_nand_child("user:/folder/game.nsp"), "subfolder dump is a child");
    CHECK(ov_is_root_user_nand_child("user:/Contents"), "Contents is a child path");
    CHECK(!ov_is_root_user_nand_child("user:/"), "user:/ itself is not a child");
    CHECK(!ov_is_root_user_nand_child("user:/../save"), "traversal is not a child");
    CHECK(!ov_is_root_user_nand_child("sdmc:/game.nup"), "SD path is not USER root child");
    CHECK(!ov_can_delete_path("user:/Indiana Jones.nup"), "default delete gate still blocks root USER files");
    CHECK(ov_can_delete_path("user:/project_spider/game.nup"), "project_spider children remain deletable");

    CHECK(!ov_root_user_usb_should_expose(false, true), "opt-in OFF hides storage 5");
    CHECK(!ov_root_user_usb_should_expose(false, false), "opt-in OFF and unmounted hides storage 5");
    CHECK(!ov_root_user_usb_should_expose(true, false), "opt-in ON but USER not mounted hides storage 5");
    CHECK(ov_root_user_usb_should_expose(true, true), "opt-in ON and mounted exposes storage 5");

    printf("%d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
