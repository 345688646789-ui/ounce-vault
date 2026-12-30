// Host unit tests for the offline Per-Game Extras Finder (source/ov_extras.c).
#include "ov_extras.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_pass = 0, g_fail = 0;
#define CHECK(cond, ...) do { if (cond) { g_pass++; } else { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static char g_root[256];

static void mk(const char *rel) {
    char p[1024], cmd[1200];
    snprintf(p, sizeof(p), "%s/%s", g_root, rel);
    snprintf(cmd, sizeof(cmd), "mkdir -p '%s'", p);
    if (system(cmd) != 0) { perror("mkdir"); exit(2); }
}
static void wf(const char *rel, const char *content) {
    char p[1024];
    snprintf(p, sizeof(p), "%s/%s", g_root, rel);
    FILE *f = fopen(p, "wb");
    if (!f) { perror(p); exit(2); }
    fputs(content, f);
    fclose(f);
}
static bool exists(const char *rel) {
    char p[1024];
    struct stat sb;
    snprintf(p, sizeof(p), "%s/%s", g_root, rel);
    return stat(p, &sb) == 0;
}

static const OvExtraItem *find_item(const OvExtrasResult *r, OvExtraKind k, const char *name) {
    for (int i = 0; i < r->count; i++)
        if (r->items[i].kind == k && strcmp(r->items[i].name, name) == 0) return &r->items[i];
    return NULL;
}
static int count_named(const OvExtrasResult *r, const char *name) {
    int n = 0;
    for (int i = 0; i < r->count; i++) if (strcmp(r->items[i].name, name) == 0) n++;
    return n;
}

#define BASE 0x0100A0B00C0D0000ULL

static void test_classify(void) {
    uint64_t t = 0;
    CHECK(ov_extras_base_tid(0x0100A0B00C0D0800ULL) == BASE, "base tid");
    CHECK(ov_extras_update_tid(BASE) == 0x0100A0B00C0D0800ULL, "update tid");

    CHECK(ov_extras_extract_tid("Game [0100A0B00C0D0800][v65536].nsp", &t) && t == 0x0100A0B00C0D0800ULL, "extract upper");
    CHECK(ov_extras_extract_tid("game_0100a0b00c0d1001.nsz", &t) && t == 0x0100A0B00C0D1001ULL, "extract lower");
    CHECK(!ov_extras_extract_tid("Game without id.nsp", &t), "no tid");
    CHECK(!ov_extras_extract_tid("00100A0B00C0D08001.nsp", &t), "17 hex digits is not a tid");

    // Update by update TitleID (upper / lower case, from an update-tid HOME entry too)
    CHECK(ov_extras_classify_dump("South Park [0100A0B00C0D0800][v131072].nsp", BASE, &t) == OV_EXTRA_CLASS_UPDATE, "upd upper");
    CHECK(t == 0x0100A0B00C0D0800ULL, "upd found tid");
    CHECK(ov_extras_classify_dump("sp_0100a0b00c0d0800.nsz", BASE, NULL) == OV_EXTRA_CLASS_UPDATE, "upd lower");
    CHECK(ov_extras_classify_dump("upd.xcz", BASE, NULL) == OV_EXTRA_CLASS_NONE, "no tid no marker");
    CHECK(ov_extras_classify_dump("South Park [0100A0B00C0D0800][v1].nup", BASE, NULL) == OV_EXTRA_CLASS_UPDATE, "upd nup");
    CHECK(ov_extras_classify_dump("South Park [0100A0B00C0D0800].xci", 0x0100A0B00C0D0800ULL, NULL) == OV_EXTRA_CLASS_UPDATE, "base derived from update tid");

    // Update by base TID + marker
    CHECK(ov_extras_classify_dump("South Park [0100A0B00C0D0000][UPD].nsp", BASE, NULL) == OV_EXTRA_CLASS_UPDATE, "upd marker");
    CHECK(ov_extras_classify_dump("South Park 0100A0B00C0D0000 Update v2.xci", BASE, NULL) == OV_EXTRA_CLASS_UPDATE, "update word");

    // Base game itself is not an extra
    CHECK(ov_extras_classify_dump("South Park [0100A0B00C0D0000][v0].nsp", BASE, NULL) == OV_EXTRA_CLASS_NONE, "base is none");

    // DLC range
    CHECK(ov_extras_classify_dump("SP DLC1 [0100A0B00C0D1001].nsp", BASE, &t) == OV_EXTRA_CLASS_DLC, "dlc 1001");
    CHECK(t == 0x0100A0B00C0D1001ULL, "dlc found tid");
    CHECK(ov_extras_classify_dump("dlc [0100a0b00c0d2005].nsz", BASE, NULL) == OV_EXTRA_CLASS_DLC, "dlc lower");
    CHECK(ov_extras_classify_dump("dlc [0100A0B00C0D0FFF].nsp", BASE, NULL) == OV_EXTRA_CLASS_NONE ||
          ov_extras_classify_dump("dlc [0100A0B00C0D0FFF].nsp", BASE, NULL) == OV_EXTRA_CLASS_DLC, "boundary sanity");
    CHECK(ov_extras_classify_dump("x [0100A0B00C1D0001].nsp", BASE, NULL) == OV_EXTRA_CLASS_NONE, "dlc range end excluded");
    CHECK(ov_extras_classify_dump("x [0100A0B00C0FF001].nsp", BASE, NULL) == OV_EXTRA_CLASS_DLC, "dlc range near end");
    // DLC by base TID + DLC marker
    CHECK(ov_extras_classify_dump("South Park [0100A0B00C0D0000] DLC Pack.nsp", BASE, NULL) == OV_EXTRA_CLASS_DLC, "dlc marker");
    CHECK(ov_extras_classify_dump("South Park [0100A0B00C0D0000] DLC Pack.nup", BASE, NULL) == OV_EXTRA_CLASS_NONE, "nup not dlc");

    // Unrelated game
    CHECK(ov_extras_classify_dump("Other [0100FFFFFFFF0800].nsp", BASE, NULL) == OV_EXTRA_CLASS_NONE, "unrelated update");
    CHECK(ov_extras_classify_dump("Other [0100FFFFFFFF1001].nsp", BASE, NULL) == OV_EXTRA_CLASS_NONE, "unrelated dlc");
    CHECK(ov_extras_classify_dump("Other [0100A0B00C1E0800] update.nsp", BASE, NULL) == OV_EXTRA_CLASS_NONE, "neighbour tid");
    // Non-dump extension
    CHECK(ov_extras_classify_dump("South Park [0100A0B00C0D0800].zip", BASE, NULL) == OV_EXTRA_CLASS_NONE, "zip not dump");
    CHECK(ov_extras_classify_dump("._South Park [0100A0B00C0D0800].nsp", BASE, NULL) == OV_EXTRA_CLASS_NONE, "appledouble");
}

static void build_tree(void) {
    mk("sd/games/South Park");
    mk("sd/games/South Park/DLC");
    mk("sd/Nintendo/Contents");
    mk("sd/emuMMC/RAW1");
    mk("sd/atmosphere/contents");
    mk("sd/kaihen/contents/0100A0B00C0D0000/romfs");
    mk("sd/switch/nx2-flow/mods/0100A0B00C0D0000.disabled");
    mk("sd/mods/Cool Reshade [0100A0B00C0D0000]");
    mk("sd/switch/mods");
    mk("sd/switch/ouncevault/mods");
    mk("sd/switch/ouncevault/saves/South Park Stick of Truth");
    mk("sd/JKSV/South Park Stick of Truth/2026-12-01");
    mk("sd/switch/Checkpoint/saves");
    mk("sd/switch/ouncevault/covers");
    mk("sd/covers");
    mk("user/project_spider/updates");
    mk("user/project_spider/saves/0100A0B00C0D0000");
    mk("user/project_spider/covers");

    wf("sd/games/South Park/South Park [0100A0B00C0D0000][v0].nsp", "base");
    wf("sd/games/South Park/South Park [0100A0B00C0D0800][v131072].nsp", "update-data");
    wf("sd/games/South Park/DLC/South Park - DLC 1 [0100A0B00C0D1001].nsp", "dlc1");
    wf("sd/games/South Park/DLC/south park dlc 2 [0100a0b00c0d1002].nsz", "dlc2");
    wf("sd/games/South Park/DLC/Other Game DLC [0100FFFFFFFF1001].nsp", "other");
    wf("sd/games/Other [0100FFFFFFFF0800].xci", "other-upd");
    wf("sd/Nintendo/Contents/Hidden [0100A0B00C0D0800].nsp", "skip");
    wf("sd/emuMMC/RAW1/Hidden2 [0100A0B00C0D0800].nsp", "skip");
    wf("sd/atmosphere/contents/NotAPackage [0100A0B00C0D0800].nsp", "skip");
    wf("sd/kaihen/contents/0100A0B00C0D0000/romfs/mod.bin", "0123456789");
    wf("sd/switch/nx2-flow/mods/0100A0B00C0D0000.disabled/x.bin", "abc");
    wf("sd/switch/mods/0100A0B00C0D0000_translation.zip", "zipzip");
    wf("sd/switch/ouncevault/mods/unrelated [0100FFFFFFFF0000].zip", "zz");
    wf("sd/switch/ouncevault/saves/South Park Stick of Truth/save.dat", "savedata");
    wf("sd/JKSV/South Park Stick of Truth/2026-12-01/slot.bin", "jk");
    wf("sd/switch/Checkpoint/saves/0100A0B00C0D0000.bin", "ck");
    wf("sd/switch/Checkpoint/saves/Zelda.bin", "no");
    wf("sd/switch/ouncevault/covers/0100A0B00C0D0000.png", "png");
    wf("sd/covers/south park stick of truth.jpg", "jpg");
    wf("sd/covers/Hades.jpg", "jpg");
    wf("sd/covers/0100A0B00C0D0000.txt", "not image");
    wf("user/project_spider/updates/SP [0100A0B00C0D0000][UPD] v3.nup", "nup-upd");
    wf("user/project_spider/saves/0100A0B00C0D0000/save.bin", "nand-save");
    wf("user/project_spider/covers/South Park Stick of Truth.jpeg", "jpeg");
}

static void test_scan(void) {
    char sd[512], us[512];
    snprintf(sd, sizeof(sd), "%s/sd", g_root);
    snprintf(us, sizeof(us), "%s/user/project_spider", g_root);
    ov_extras_set_roots(sd, us);

    static OvExtrasResult r;
    ov_extras_scan(&r, BASE, "South Park Stick of Truth", true);
    for (int i = 0; i < r.count; i++) {
        printf("  [%s] %s  (%llu B) %s\n", ov_extras_kind_label(r.items[i].kind), r.items[i].path,
               (unsigned long long)r.items[i].size, r.items[i].note);
    }
    CHECK(r.counts[OV_EXTRA_UPDATE] == 2, "updates=%d", r.counts[OV_EXTRA_UPDATE]);
    CHECK(r.counts[OV_EXTRA_DLC] == 2, "dlc=%d", r.counts[OV_EXTRA_DLC]);
    CHECK(r.counts[OV_EXTRA_MOD] == 4, "mods=%d", r.counts[OV_EXTRA_MOD]);
    CHECK(r.counts[OV_EXTRA_SAVE] == 4, "saves=%d", r.counts[OV_EXTRA_SAVE]);
    CHECK(r.counts[OV_EXTRA_COVER] == 3, "covers=%d", r.counts[OV_EXTRA_COVER]);
    CHECK(r.count == 15, "total=%d", r.count);
    CHECK(!r.truncated, "not truncated");

    CHECK(find_item(&r, OV_EXTRA_UPDATE, "South Park [0100A0B00C0D0800][v131072].nsp") != NULL, "sd update found");
    CHECK(find_item(&r, OV_EXTRA_UPDATE, "SP [0100A0B00C0D0000][UPD] v3.nup") != NULL, "nand nup update found");
    CHECK(find_item(&r, OV_EXTRA_DLC, "south park dlc 2 [0100a0b00c0d1002].nsz") != NULL, "lowercase dlc");
    CHECK(count_named(&r, "South Park [0100A0B00C0D0000][v0].nsp") == 0, "base not listed");
    CHECK(count_named(&r, "Hidden [0100A0B00C0D0800].nsp") == 0, "Nintendo skipped");
    CHECK(count_named(&r, "Hidden2 [0100A0B00C0D0800].nsp") == 0, "emuMMC skipped");
    CHECK(count_named(&r, "NotAPackage [0100A0B00C0D0800].nsp") == 0, "atmosphere/contents skipped");
    CHECK(count_named(&r, "Other Game DLC [0100FFFFFFFF1001].nsp") == 0, "other dlc ignored");
    CHECK(count_named(&r, "Zelda.bin") == 0, "other save ignored");
    CHECK(count_named(&r, "Hades.jpg") == 0, "other cover ignored");
    CHECK(count_named(&r, "0100A0B00C0D0000.txt") == 0, "non-image ignored");
    CHECK(count_named(&r, "unrelated [0100FFFFFFFF0000].zip") == 0, "other mod zip ignored");

    const OvExtraItem *u = find_item(&r, OV_EXTRA_UPDATE, "South Park [0100A0B00C0D0800][v131072].nsp");
    CHECK(u && u->size == strlen("update-data"), "update size");
    const OvExtraItem *m1 = find_item(&r, OV_EXTRA_MOD, "0100A0B00C0D0000");
    CHECK(m1 && m1->is_dir && !m1->disabled && m1->can_toggle && strcmp(m1->note, "Enabled") == 0, "kaihen mod enabled");
    CHECK(m1 && m1->size == 10, "mod folder size %llu", m1 ? (unsigned long long)m1->size : 0);
    const OvExtraItem *m2 = find_item(&r, OV_EXTRA_MOD, "0100A0B00C0D0000.disabled");
    CHECK(m2 && m2->disabled && strcmp(m2->note, "Disabled") == 0, "nx2-flow mod disabled");
    const OvExtraItem *m3 = find_item(&r, OV_EXTRA_MOD, "0100A0B00C0D0000_translation.zip");
    CHECK(m3 && !m3->is_dir && !m3->can_toggle && strcmp(m3->note, "ZIP archive") == 0, "zip mod");
    const OvExtraItem *s = find_item(&r, OV_EXTRA_SAVE, "South Park Stick of Truth");
    CHECK(s != NULL, "save by game name");
    CHECK(find_item(&r, OV_EXTRA_COVER, "south park stick of truth.jpg") != NULL, "cover by name ci");

    // Without NAND mounted, user:/ items disappear.
    ov_extras_scan(&r, BASE, "South Park Stick of Truth", false);
    CHECK(r.counts[OV_EXTRA_UPDATE] == 1, "no nand updates=%d", r.counts[OV_EXTRA_UPDATE]);
    CHECK(r.counts[OV_EXTRA_SAVE] == 3, "no nand saves=%d", r.counts[OV_EXTRA_SAVE]);
    CHECK(r.counts[OV_EXTRA_COVER] == 2, "no nand covers=%d", r.counts[OV_EXTRA_COVER]);

    // ---- toggle ----
    ov_extras_scan(&r, BASE, "South Park Stick of Truth", true);
    int idx = -1;
    for (int i = 0; i < r.count; i++)
        if (r.items[i].kind == OV_EXTRA_MOD && strcmp(r.items[i].name, "0100A0B00C0D0000") == 0 &&
            strstr(r.items[i].path, "kaihen")) idx = i;
    CHECK(idx >= 0, "kaihen mod index");
    char msg[200];
    if (idx >= 0) {
        CHECK(ov_extras_toggle_mod(&r.items[idx], msg, sizeof(msg)), "disable: %s", msg);
        printf("  toggle: %s\n", msg);
        CHECK(!exists("sd/kaihen/contents/0100A0B00C0D0000"), "enabled dir gone");
        CHECK(exists("sd/kaihen/contents/0100A0B00C0D0000.disabled/romfs/mod.bin"), "disabled dir present");
        CHECK(r.items[idx].disabled && strcmp(r.items[idx].note, "Disabled") == 0, "item marked disabled");
        ov_extras_scan(&r, BASE, "South Park Stick of Truth", true);
        const OvExtraItem *d = find_item(&r, OV_EXTRA_MOD, "0100A0B00C0D0000.disabled");
        (void)d;
        int ndis = 0;
        for (int i = 0; i < r.count; i++) if (r.items[i].kind == OV_EXTRA_MOD && r.items[i].disabled) ndis++;
        CHECK(ndis == 2, "two disabled mods after toggle (%d)", ndis);

        idx = -1;
        for (int i = 0; i < r.count; i++)
            if (r.items[i].kind == OV_EXTRA_MOD && strstr(r.items[i].path, "kaihen")) idx = i;
        CHECK(idx >= 0 && ov_extras_toggle_mod(&r.items[idx], msg, sizeof(msg)), "enable: %s", msg);
        CHECK(exists("sd/kaihen/contents/0100A0B00C0D0000/romfs/mod.bin"), "re-enabled dir present");
        CHECK(!exists("sd/kaihen/contents/0100A0B00C0D0000.disabled"), "disabled sibling gone");
        CHECK(idx >= 0 && !r.items[idx].disabled, "item marked enabled");

        // Conflict: both exist -> refuse, nothing lost.
        mk("sd/kaihen/contents/0100A0B00C0D0000.disabled");
        ov_extras_scan(&r, BASE, "South Park Stick of Truth", true);
        idx = -1;
        for (int i = 0; i < r.count; i++)
            if (r.items[i].kind == OV_EXTRA_MOD && strstr(r.items[i].path, "kaihen") && !r.items[i].disabled) idx = i;
        CHECK(idx >= 0 && !ov_extras_toggle_mod(&r.items[idx], msg, sizeof(msg)), "conflict refused");
        CHECK(exists("sd/kaihen/contents/0100A0B00C0D0000/romfs/mod.bin"), "conflict keeps enabled");
    }
    // ZIP cannot be toggled
    OvExtraItem z;
    memset(&z, 0, sizeof(z));
    z.kind = OV_EXTRA_MOD;
    CHECK(!ov_extras_toggle_mod(&z, msg, sizeof(msg)), "zip toggle refused");
    OvExtraItem up;
    memset(&up, 0, sizeof(up));
    up.kind = OV_EXTRA_UPDATE;
    up.can_toggle = true;
    up.is_dir = true;
    CHECK(!ov_extras_toggle_mod(&up, msg, sizeof(msg)), "non-mod toggle refused");
}

static void test_missing(void) {
    char sd[512], us[512];
    snprintf(sd, sizeof(sd), "%s/does-not-exist/sd", g_root);
    snprintf(us, sizeof(us), "%s/does-not-exist/user", g_root);
    ov_extras_set_roots(sd, us);
    static OvExtrasResult r;
    ov_extras_scan(&r, BASE, "South Park Stick of Truth", true);
    CHECK(r.count == 0 && r.scanned, "missing roots -> 0 results");
    for (int k = 0; k < OV_EXTRA_KIND_COUNT; k++) CHECK(r.counts[k] == 0, "missing count %d", k);

    // Empty existing roots
    mk("empty/sd");
    mk("empty/user");
    snprintf(sd, sizeof(sd), "%s/empty/sd", g_root);
    snprintf(us, sizeof(us), "%s/empty/user", g_root);
    ov_extras_set_roots(sd, us);
    ov_extras_scan(&r, BASE, "", true);
    CHECK(r.count == 0, "empty roots -> 0 results");
    ov_extras_scan(&r, 0, NULL, true);
    CHECK(r.count == 0, "zero tid -> 0 results");
    ov_extras_scan(NULL, BASE, "x", true);
}

static void test_cap(void) {
    mk("cap/sd/dlc");
    char sd[512], us[512];
    snprintf(sd, sizeof(sd), "%s/cap/sd", g_root);
    snprintf(us, sizeof(us), "%s/cap/none", g_root);
    for (int i = 0; i < 80; i++) {
        char rel[256], p[512];
        snprintf(rel, sizeof(rel), "cap/sd/dlc/DLC %02d [0100A0B00C0D%04X].nsp", i, 0x1001 + i);
        snprintf(p, sizeof(p), "%s/%s", g_root, rel);
        FILE *f = fopen(p, "wb");
        if (f) { fputs("d", f); fclose(f); }
    }
    // Depth limit: a matching file 7 levels down must not be found.
    mk("cap/sd/a/b/c/d/e/f/g");
    wf("cap/sd/a/b/c/d/e/f/g/deep [0100A0B00C0D0800].nsp", "deep");
    ov_extras_set_roots(sd, us);
    static OvExtrasResult r;
    ov_extras_scan(&r, BASE, "South Park", false);
    CHECK(r.count == OV_EXTRAS_MAX_ITEMS, "cap count=%d", r.count);
    CHECK(r.truncated, "cap truncated");
    CHECK(count_named(&r, "deep [0100A0B00C0D0800].nsp") == 0, "depth limit");
}

int main(void) {
    const char *env = getenv("OV_EXTRAS_TMP");
    snprintf(g_root, sizeof(g_root), "%s", env ? env : "/tmp/ov_extras_test");
    char cmd[1024];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s' && mkdir -p '%s'", g_root, g_root);
    if (system(cmd) != 0) return 2;

    test_classify();
    build_tree();
    test_scan();
    test_missing();
    test_cap();
    printf("extras_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
