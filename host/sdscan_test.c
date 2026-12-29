// Host unit test: SD card + NAND dump discovery and path routing (ov_dumpscan.c).
#include "ov_nup.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int fails = 0, checks = 0;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { fails++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static void mkdirs(const char *p) {
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s", p);
    for (char *c = tmp + 1; *c; c++) {
        if (*c == '/') { *c = 0; mkdir(tmp, 0777); *c = '/'; }
    }
    mkdir(tmp, 0777);
}
static void mkfile(const char *root, const char *rel) {
    char p[1024];
    snprintf(p, sizeof(p), "%s/%s", root, rel);
    char dir[1024];
    snprintf(dir, sizeof(dir), "%s", p);
    char *s = strrchr(dir, '/');
    if (s) { *s = 0; mkdirs(dir); }
    FILE *f = fopen(p, "wb");
    if (f) { fwrite("NUP\x01", 1, 4, f); fclose(f); }
}
static const OvDumpFound *find(const OvDumpFound *f, int n, const char *path) {
    for (int i = 0; i < n; i++) if (strcmp(f[i].path, path) == 0) return &f[i];
    return NULL;
}

int main(void) {
    char base[] = "/tmp/ov_sdscan_XXXXXX";
    if (!mkdtemp(base)) { perror("mkdtemp"); return 2; }
    char nand[512], sd[512], cmd[1200];
    snprintf(nand, sizeof(nand), "%s/user", base);   // root USER NAND (user:/)
    snprintf(sd, sizeof(sd), "%s/sdmc", base);

    // NAND layout: root USER NAND scanned recursively (depth 8)
    mkfile(nand, "RootDump.nsp");
    mkfile(nand, "project_spider/GameA.nup");
    mkfile(nand, "project_spider/games/GameB.NSP");
    mkfile(nand, "project_spider/deep/a/b/c/GameC.xci");
    mkfile(nand, "project_spider/._GameA.nup");
    mkfile(nand, "Indiana Jones/Indiana Jones.nup");
    mkfile(nand, "Project Spider/Sub/PS.nsz");
    mkfile(nand, "a/b/c/d/e/f/g/Depth8.xcz");
    mkfile(nand, "a/b/c/d/e/f/g/h/Depth9.xcz");
    mkfile(nand, "a/b/c/d/e/f/g/h/i/Depth10.xcz");
    mkfile(nand, "Contents/registered/Sys.nsp");
    mkfile(nand, "save/Save.nup");
    mkfile(nand, "saveMeta/Meta.nup");
    mkfile(nand, "temp/Temp.nup");
    mkfile(nand, "Album/Album.nup");
    mkfile(nand, "System Volume Information/Svi.nup");
    mkfile(nand, "._RootDump.nsp");

    // SD layout
    mkfile(sd, "Root.nup");
    mkfile(sd, "ROOT2.XCZ");
    mkfile(sd, "games/G1.nsp");
    mkfile(sd, "dumps/D1.nsz");
    mkfile(sd, "nup/N1.nup");
    mkfile(sd, "nsp/S1.nsp");
    mkfile(sd, "xci/X1.xci");
    mkfile(sd, "switch/ouncevault/OV1.nup");
    mkfile(sd, "switch/ouncevault/sub/OV2.nsz");
    mkfile(sd, "switch/otherapp/ShouldNotShow.nup");
    mkfile(sd, "My Folder/Sub/Deep.xci");
    mkfile(sd, "a/b/c/Depth3.nup");
    mkfile(sd, "a/b/c/d/Depth4.nup");
    mkfile(sd, "d1/d2/d3/d4/d5/d6/d7/Depth8.nsp");
    mkfile(sd, "d1/d2/d3/d4/d5/d6/d7/d8/Depth9.nsp");
    mkfile(sd, "d1/d2/d3/d4/d5/d6/d7/d8/d9/Depth10.nsp");
    mkfile(sd, "backup/B.nup");
    mkfile(sd, "backups/B2.nup");
    mkfile(sd, "__MACOSX/M.nup");
    mkfile(sd, "emummc/E.nup");
    mkfile(sd, "atmosphere/A.nup");
    mkfile(sd, "bootloader/BL.nup");
    mkfile(sd, "Nintendo/Contents/NintendoGame.nsp");
    mkfile(sd, "kaihen/KaiGame.nup");
    mkfile(sd, "System Volume Information/Sys.nup");
    mkfile(sd, "JKSV/Save.nsp");
    mkfile(sd, "config/Cfg.xci");
    mkfile(sd, "nx2-flow/Flow.nup");
    mkfile(sd, ".Trashes/Trash.nup");
    mkfile(sd, "._Root.nup");
    mkfile(sd, "games/._G1.nsp");
    mkfile(sd, "split/SplitGame.nsp/00");
    mkfile(sd, "split/SplitGame.nsp/01");
    mkfile(sd, "parts/PartGame.xci.00");
    mkfile(sd, "parts/PartGame.xci.01");
    mkfile(sd, "readme.txt");

    static OvDumpFound f[256];
    int n = 0;
    n = ov_dumpscan_nand(nand, f, 256, n);
    int nand_n = n;
    n = ov_dumpscan_nand(nand, f, 256, n);   // scanning again must not duplicate
    int nand_twice = n;
    n = ov_dumpscan_sd(sd, f, 256, n);

    printf("found %d (NAND %d, SD %d)\n", n, nand_n, n - nand_n);
    for (int i = 0; i < n; i++) printf("  %s %s%s\n", f[i].on_sd ? "[SD]  " : "[NAND]", f[i].path, f[i].is_split ? " (split)" : "");

    char p[1024];
    #define P(rel) (snprintf(p, sizeof(p), "%s/%s", sd, rel), p)
    #define N(rel) (snprintf(p, sizeof(p), "%s/%s", nand, rel), p)
    CHECK(nand_n == 8, "root USER NAND scan should find 8 dumps, got %d", nand_n);
    CHECK(nand_twice == nand_n, "re-scanning user:/ adds no duplicates (%d -> %d)", nand_n, nand_twice);
    CHECK(find(f, n, N("RootDump.nsp")) && !find(f, n, p)->on_sd, "user:/ root dump found and tagged NAND");
    CHECK(find(f, n, N("project_spider/GameA.nup")), "user:/project_spider/GameA.nup found");
    CHECK(find(f, n, N("project_spider/games/GameB.NSP")), "NAND uppercase .NSP found");
    CHECK(find(f, n, N("project_spider/deep/a/b/c/GameC.xci")), "NAND depth dump found");
    CHECK(find(f, n, N("Indiana Jones/Indiana Jones.nup")), "user:/Indiana Jones/ subfolder dump found");
    CHECK(find(f, n, N("Project Spider/Sub/PS.nsz")), "user:/Project Spider/Sub dump found");
    CHECK(find(f, n, N("a/b/c/d/e/f/g/Depth8.xcz")), "NAND depth 7 dump found");
    CHECK(find(f, n, N("a/b/c/d/e/f/g/h/Depth9.xcz")), "NAND depth 8 dump found");
    CHECK(!find(f, n, N("a/b/c/d/e/f/g/h/i/Depth10.xcz")), "NAND deeper than depth 8 not scanned");
    CHECK(!find(f, n, N("Contents/registered/Sys.nsp")), "user:/Contents skipped");
    CHECK(!find(f, n, N("save/Save.nup")), "user:/save skipped");
    CHECK(!find(f, n, N("saveMeta/Meta.nup")), "user:/saveMeta skipped");
    CHECK(!find(f, n, N("temp/Temp.nup")), "user:/temp skipped");
    CHECK(!find(f, n, N("Album/Album.nup")), "user:/Album skipped");
    CHECK(!find(f, n, N("System Volume Information/Svi.nup")), "user:/System Volume Information skipped");
    CHECK(!find(f, n, N("project_spider/._GameA.nup")) && !find(f, n, N("._RootDump.nsp")), "NAND AppleDouble ignored");

    const OvDumpFound *e;
    CHECK((e = find(f, n, P("Root.nup"))) && e->on_sd, "SD root .nup found and tagged SD");
    CHECK(find(f, n, P("ROOT2.XCZ")), "SD root uppercase .XCZ found");
    CHECK(find(f, n, P("games/G1.nsp")), "sdmc:/games");
    CHECK(find(f, n, P("dumps/D1.nsz")), "sdmc:/dumps");
    CHECK(find(f, n, P("nup/N1.nup")), "sdmc:/nup");
    CHECK(find(f, n, P("nsp/S1.nsp")), "sdmc:/nsp");
    CHECK(find(f, n, P("xci/X1.xci")), "sdmc:/xci");
    CHECK(find(f, n, P("switch/ouncevault/OV1.nup")), "sdmc:/switch/ouncevault");
    CHECK(find(f, n, P("switch/ouncevault/sub/OV2.nsz")), "sdmc:/switch/ouncevault subfolder");
    CHECK(find(f, n, P("switch/otherapp/ShouldNotShow.nup")), "other sdmc:/switch folders scanned too");
    CHECK(find(f, n, P("My Folder/Sub/Deep.xci")), "user folder depth 3");
    CHECK(find(f, n, P("a/b/c/Depth3.nup")), "depth 3 file found");
    CHECK(find(f, n, P("a/b/c/d/Depth4.nup")), "SD depth 4 file found");
    CHECK(find(f, n, P("d1/d2/d3/d4/d5/d6/d7/Depth8.nsp")), "SD depth 7 file found");
    CHECK(find(f, n, P("d1/d2/d3/d4/d5/d6/d7/d8/Depth9.nsp")), "SD depth 8 file found");
    CHECK(!find(f, n, P("d1/d2/d3/d4/d5/d6/d7/d8/d9/Depth10.nsp")), "SD deeper than depth 8 not scanned");
    CHECK(!find(f, n, P("backup/B.nup")) && !find(f, n, P("backups/B2.nup")), "backup/backups skipped");
    CHECK(!find(f, n, P("__MACOSX/M.nup")), "__MACOSX skipped");
    CHECK(!find(f, n, P("emummc/E.nup")) && !find(f, n, P("atmosphere/A.nup")) && !find(f, n, P("bootloader/BL.nup")), "emummc/atmosphere/bootloader skipped");
    CHECK(!find(f, n, P("Nintendo/Contents/NintendoGame.nsp")), "Nintendo/ skipped");
    CHECK(!find(f, n, P("kaihen/KaiGame.nup")), "kaihen/ skipped");
    CHECK(!find(f, n, P("System Volume Information/Sys.nup")), "System Volume Information skipped");
    CHECK(!find(f, n, P("JKSV/Save.nsp")), "JKSV skipped");
    CHECK(!find(f, n, P("config/Cfg.xci")), "config skipped");
    CHECK(!find(f, n, P("nx2-flow/Flow.nup")), "nx2-flow skipped");
    CHECK(!find(f, n, P(".Trashes/Trash.nup")), ".Trashes skipped");
    CHECK(!find(f, n, P("._Root.nup")), "AppleDouble ._Root.nup ignored");
    CHECK(!find(f, n, P("games/._G1.nsp")), "AppleDouble games/._G1.nsp ignored");
    CHECK((e = find(f, n, P("split/SplitGame.nsp"))) && e->is_split, "split folder dump detected");
    CHECK((e = find(f, n, P("parts/PartGame.xci"))) && e->is_split, "split .00 parts detected");
    CHECK((e = find(f, n, P("games/G1.nsp"))) && strcmp(e->rel_path, "games/G1.nsp") == 0, "SD rel_path is relative to sdmc:/");
    int sd_count = 0, apple = 0;
    for (int i = 0; i < n; i++) {
        if (f[i].on_sd) sd_count++;
        if (strstr(f[i].filename, "._") == f[i].filename) apple++;
        for (int j = i + 1; j < n; j++) CHECK(strcmp(f[i].path, f[j].path) != 0, "duplicate %s", f[i].path);
    }
    CHECK(apple == 0, "no AppleDouble entries");
    CHECK(sd_count == 17, "expected 17 SD dumps, got %d", sd_count);

    // Path routing
    char out[512];
    ov_nup_to_vfs_path("sdmc:/games/G1.nsp", out, sizeof(out));
    CHECK(strcmp(out, "/games/G1.nsp") == 0, "sdmc:/ -> SD vfs path, got %s", out);
    ov_nup_to_vfs_path("user:/project_spider/GameA.nup", out, sizeof(out));
    CHECK(strcmp(out, "user:/project_spider/GameA.nup") == 0, "user:/ unchanged");
    ov_nup_to_vfs_path("/games/G1.nsp", out, sizeof(out));
    CHECK(strcmp(out, "/games/G1.nsp") == 0, "SD vfs path unchanged");
    ov_nup_to_vfs_path("sdmc:/", out, sizeof(out));
    CHECK(strcmp(out, "/") == 0, "sdmc:/ root");
    ov_nup_display_path("/games/G1.nsp", out, sizeof(out));
    CHECK(strcmp(out, "sdmc:/games/G1.nsp") == 0, "display path sdmc:");
    ov_nup_display_path("user:/project_spider/GameA.nup", out, sizeof(out));
    CHECK(strcmp(out, "user:/project_spider/GameA.nup") == 0, "display NAND unchanged");
    CHECK(ov_nup_path_is_sd("sdmc:/x.nup") && ov_nup_path_is_sd("/x.nup") && !ov_nup_path_is_sd("user:/project_spider/x.nup"), "path source classification");
    CHECK(!ov_dump_name_is_dump("._Game.nup") && ov_dump_name_is_dump("Game.NuP") && !ov_dump_name_is_dump("Game.nro"), "dump name rules");
    CHECK(ov_nup_is_appledouble("._x.nsp"), "appledouble detect");

    // Target routing (host preview stubs echo the chosen target label)
    OvNupState st; OvPreflight pf;
    ov_nup_init(&st);
    ov_nup_preflight_target(&st, "sdmc:/games/G1.nsp", true, &pf);
    CHECK(strcmp(pf.storage_label, "SD Card (HOME)") == 0, "preflight target SD label: %s", pf.storage_label);
    ov_nup_preflight_target(&st, "/games/G1.nsp", false, &pf);
    CHECK(strcmp(pf.storage_label, "System Memory (NAND)") == 0, "preflight target NAND label: %s", pf.storage_label);
    char msg[128]; bool nr = false;
    CHECK(ov_nup_install_path_to_home_target(&st, "sdmc:/Root.nup", true, NULL, NULL, &nr, msg, sizeof(msg)), "install target API callable");

    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", base);
    (void)system(cmd);
    printf("%s: %d checks, %d failures\n", fails ? "FAILED" : "PASSED", checks, fails);
    return fails ? 1 : 0;
}
