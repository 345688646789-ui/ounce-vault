// Host unit test for OunceVault LayeredFS mod installer.
#include "ov_modinst.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#include <stdint.h>
#include <zlib.h>

void app_log(const char *fmt, ...) { (void)fmt; }

static int fails = 0, checks = 0;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static const char *ROOT = "/tmp/ov_modtest";

static void sh(const char *cmd) { if (system(cmd) != 0) { printf("cmd failed: %s\n", cmd); exit(2); } }

static void mkdirs(const char *p) {
    char cmd[1024];
    snprintf(cmd, sizeof(cmd), "mkdir -p '%s'", p);
    sh(cmd);
}
static void writef(const char *p, const char *data) {
    char dir[1024];
    snprintf(dir, sizeof(dir), "%s", p);
    char *s = strrchr(dir, '/'); if (s) { *s = 0; mkdirs(dir); }
    FILE *f = fopen(p, "wb");
    if (!f) { printf("cannot write %s\n", p); exit(2); }
    fwrite(data, 1, strlen(data), f);
    fclose(f);
}
static bool exists(const char *p) { struct stat sb; return stat(p, &sb) == 0; }
static char *readf(const char *p) {
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    static char buf[4096];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = 0;
    fclose(f);
    return buf;
}

// ---- minimal zip writer (stored or deflate), optional ZIP64 ----
typedef struct { char name[512]; uint8_t *data; size_t n; int method; uint32_t crc; uint32_t coff; uint32_t csize; } ZW;
static void put16(FILE *f, uint16_t v) { fputc(v & 255, f); fputc(v >> 8, f); }
static void put32(FILE *f, uint32_t v) { for (int i = 0; i < 4; i++) fputc((v >> (8 * i)) & 255, f); }
static void put64(FILE *f, uint64_t v) { put32(f, (uint32_t)v); put32(f, (uint32_t)(v >> 32)); }

static void zip_write(const char *path, ZW *e, int n, bool zip64) {
    FILE *f = fopen(path, "wb");
    for (int i = 0; i < n; i++) {
        e[i].crc = (uint32_t)crc32(0, e[i].data, (uInt)e[i].n);
        e[i].coff = (uint32_t)ftell(f);
        const uint8_t *out = e[i].data;
        size_t on = e[i].n;
        uint8_t *comp = NULL;
        if (e[i].method == 8) {
            z_stream s; memset(&s, 0, sizeof(s));
            deflateInit2(&s, 6, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
            comp = malloc(e[i].n + 1024);
            s.next_in = e[i].data; s.avail_in = (uInt)e[i].n;
            s.next_out = comp; s.avail_out = (uInt)(e[i].n + 1024);
            deflate(&s, Z_FINISH);
            on = s.total_out;
            deflateEnd(&s);
            out = comp;
        }
        e[i].csize = (uint32_t)on;
        put32(f, 0x04034b50); put16(f, 20); put16(f, 0); put16(f, (uint16_t)e[i].method);
        put16(f, 0); put16(f, 0); put32(f, e[i].crc); put32(f, (uint32_t)on); put32(f, (uint32_t)e[i].n);
        put16(f, (uint16_t)strlen(e[i].name)); put16(f, 0);
        fwrite(e[i].name, 1, strlen(e[i].name), f);
        fwrite(out, 1, on, f);
        free(comp);
    }
    uint32_t cd = (uint32_t)ftell(f);
    for (int i = 0; i < n; i++) {
        put32(f, 0x02014b50); put16(f, 20); put16(f, 20); put16(f, 0); put16(f, (uint16_t)e[i].method);
        put16(f, 0); put16(f, 0); put32(f, e[i].crc);
        put32(f, zip64 ? 0xFFFFFFFFu : e[i].csize);
        put32(f, zip64 ? 0xFFFFFFFFu : (uint32_t)e[i].n);
        put16(f, (uint16_t)strlen(e[i].name)); put16(f, zip64 ? 28 : 0); put16(f, 0);
        put16(f, 0); put16(f, 0); put32(f, 0);
        put32(f, zip64 ? 0xFFFFFFFFu : e[i].coff);
        fwrite(e[i].name, 1, strlen(e[i].name), f);
        if (zip64) { put16(f, 1); put16(f, 24); put64(f, e[i].n); put64(f, e[i].csize); put64(f, e[i].coff); }
    }
    uint32_t cde = (uint32_t)ftell(f);
    if (zip64) {
        uint64_t z = (uint64_t)ftell(f);
        put32(f, 0x06064b50); put64(f, 44); put16(f, 45); put16(f, 45); put32(f, 0); put32(f, 0);
        put64(f, (uint64_t)n); put64(f, (uint64_t)n); put64(f, cde - cd); put64(f, cd);
        put32(f, 0x07064b50); put32(f, 0); put64(f, z); put32(f, 1);
    }
    put32(f, 0x06054b50); put16(f, 0); put16(f, 0);
    put16(f, zip64 ? 0xFFFF : (uint16_t)n); put16(f, zip64 ? 0xFFFF : (uint16_t)n);
    put32(f, zip64 ? 0xFFFFFFFFu : cde - cd); put32(f, zip64 ? 0xFFFFFFFFu : cd); put16(f, 0);
    fclose(f);
}

static ZW mk(const char *name, const char *data, int method) {
    ZW z; memset(&z, 0, sizeof(z));
    snprintf(z.name, sizeof(z.name), "%s", name);
    z.n = strlen(data);
    z.data = (uint8_t *)strdup(data);
    z.method = method;
    return z;
}

static OvStagedMod *find_staged(OvModInstallState *st, const char *name) {
    for (int i = 0; i < st->count; i++) if (strcmp(st->items[i].name, name) == 0) return &st->items[i];
    return NULL;
}

static int prog_calls = 0;
static bool prog(void *c, uint64_t d, uint64_t t, int fd, int ft, const char *cur) {
    (void)c; (void)d; (void)t; (void)fd; (void)ft; (void)cur;
    prog_calls++;
    return true;
}

int main(void) {
    sh("rm -rf /tmp/ov_modtest");
    char contents[256], manifests[256], su[256], ss[256], ss2[256];
    snprintf(contents, sizeof(contents), "%s/sdmc/kaihen/contents", ROOT);
    snprintf(manifests, sizeof(manifests), "%s/sdmc/switch/ouncevault/mod_manifests", ROOT);
    snprintf(su, sizeof(su), "%s/user/project_spider/mods", ROOT);
    snprintf(ss, sizeof(ss), "%s/sdmc/switch/ouncevault/mods", ROOT);
    snprintf(ss2, sizeof(ss2), "%s/sdmc/mods", ROOT);
    ov_modinst_set_roots(contents, manifests, su, ss, ss2);

    // ---------- layout detection ----------
    OvModPathInfo pi;
    struct { const char *p; const char *tid; const char *rel; } cases[] = {
        { "atmosphere/contents/0100F2C0115B6000/romfs/Movie/a.bk2", "0100F2C0115B6000", "romfs/Movie/a.bk2" },
        { "kaihen/contents/0100F2C0115B6000/romfs/x.bin", "0100F2C0115B6000", "romfs/x.bin" },
        { "Hogwarts_RU_Voice/atmosphere/contents/0100F2C0115B6000/romfs/a.bin", "0100F2C0115B6000", "romfs/a.bin" },
        { "0100F2C0115B6000/romfs/a.bin", "0100F2C0115B6000", "romfs/a.bin" },
        { "Wrapper/romfs/a.bin", "", "romfs/a.bin" },
        { "romfs/a.bin", "", "romfs/a.bin" },
        { "contents/0100f2c0115b6000/exefs/main.npdm", "0100F2C0115B6000", "exefs/main.npdm" },
        { "Atmosphere\\Contents\\0100F2C0115B6000\\romfs\\w.bin", "0100F2C0115B6000", "romfs/w.bin" },
        { "Hogwarts RU/kaihen/contents/0100F2C0115B6000/cheats/abc.txt", "0100F2C0115B6000", "cheats/abc.txt" },
        { "exefs/main", "", "exefs/main" },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        bool ok = ov_modinst_classify(cases[i].p, &pi);
        CHECK(ok, "classify '%s' failed", cases[i].p);
        CHECK(strcmp(pi.tid_hex, cases[i].tid) == 0, "classify '%s' tid '%s' want '%s'", cases[i].p, pi.tid_hex, cases[i].tid);
        CHECK(strcmp(pi.rel, cases[i].rel) == 0, "classify '%s' rel '%s' want '%s'", cases[i].p, pi.rel, cases[i].rel);
    }
    const char *bad[] = { "../evil", "romfs/../../evil", "atmosphere/contents/0100F2C0115B6000/romfs/../../../evil",
                          "/romfs/abs", "\\romfs\\abs", "C:/romfs/x", "romfs/./../../x" };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        bool ok = ov_modinst_classify(bad[i], &pi);
        CHECK(!ok && pi.unsafe, "traversal '%s' not rejected (ok=%d unsafe=%d)", bad[i], ok, pi.unsafe);
    }
    CHECK(ov_modinst_is_seedswap_protected("exefs.seedswap"), "seedswap exefs");
    CHECK(ov_modinst_is_seedswap_protected("standin.seedswap"), "seedswap standin");
    CHECK(ov_modinst_is_seedswap_protected("romfs.replace"), "seedswap romfs.replace");
    CHECK(ov_modinst_is_seedswap_protected("EXEFS.SEEDSWAP"), "seedswap case");
    CHECK(!ov_modinst_is_seedswap_protected("romfs/a.bin"), "romfs not protected");
    CHECK(!ov_modinst_is_seedswap_protected("exefs/main"), "exefs dir not protected");

    // ---------- staging scan ----------
    mkdirs(su); mkdirs(ss);
    // zip mod with wrapper + deflate + stored + traversal + seedswap collision
    ZW z[7];
    z[0] = mk("Hogwarts_RU_Voice/atmosphere/contents/0100F2C0115B6000/romfs/sound/voice_ru.pck", "RU VOICE DATA deflated", 8);
    z[1] = mk("Hogwarts_RU_Voice/atmosphere/contents/0100F2C0115B6000/romfs/sound/sub/b.pck", "stored data", 0);
    z[2] = mk("Hogwarts_RU_Voice/atmosphere/contents/0100F2C0115B6000/exefs.seedswap", "EVIL", 0);
    z[3] = mk("Hogwarts_RU_Voice/atmosphere/contents/0100F2C0115B6000/romfs/../../../../evil.txt", "EVIL", 8);
    z[4] = mk("__MACOSX/._junk", "junk", 0);
    z[5] = mk("Hogwarts_RU_Voice/atmosphere/contents/0100F2C0115B6000/romfs/big.bin", "", 8);
    // big file > chunk size
    free(z[5].data);
    z[5].n = 700 * 1024;
    z[5].data = malloc(z[5].n);
    for (size_t i = 0; i < z[5].n; i++) z[5].data[i] = (uint8_t)(i * 7);
    z[6] = mk("Hogwarts_RU_Voice/atmosphere/contents/0100F2C0115B6000/romfs/", "", 0);
    char zp[512];
    snprintf(zp, sizeof(zp), "%s/Hogwarts_RU_Voice.zip", su);
    zip_write(zp, z, 7, false);

    // zip64 archive, raw romfs (needs game pick)
    ZW z2[2];
    z2[0] = mk("romfs/ui/text.bin", "zip64 text", 8);
    z2[1] = mk("exefs/subsdk0", "subsdk", 0);
    snprintf(zp, sizeof(zp), "%s/raw_voice.zip", ss);
    zip_write(zp, z2, 2, true);

    // folder mod <TID>/romfs
    char fp[512];
    snprintf(fp, sizeof(fp), "%s/0100F2C0115B6000/romfs/folder.txt", ss2);
    writef(fp, "folder mod");
    snprintf(fp, sizeof(fp), "%s/KaiFolder/kaihen/contents/0100F2C0115B6000/romfs/k.txt", ss2);
    writef(fp, "kai folder");
    mkdirs(ss2);

    OvModHomeTitle home[1] = { { 0x0100F2C0115B6000ULL, "Hogwarts Legacy" } };
    OvModInstallState *st = calloc(1, sizeof(*st));
    ov_modinst_scan(st, home, 1);
    printf("staged: %d\n", st->count);
    for (int i = 0; i < st->count; i++)
        printf("  %s zip=%d valid=%d tid=%s pick=%d files=%d unpacked=%llu game=%s note=%s\n", st->items[i].name, st->items[i].is_zip,
               st->items[i].valid, st->items[i].tid_hex, st->items[i].needs_game_pick, st->items[i].files,
               (unsigned long long)st->items[i].unpacked, st->items[i].game_name, st->items[i].note);
    CHECK(st->count == 4, "expected 4 staged, got %d", st->count);
    OvStagedMod *hz = find_staged(st, "Hogwarts_RU_Voice.zip");
    CHECK(hz && hz->valid && hz->tid_known && strcmp(hz->tid_hex, "0100F2C0115B6000") == 0, "hogwarts zip tid");
    CHECK(hz && strcmp(hz->game_name, "Hogwarts Legacy") == 0, "hogwarts game name match");
    CHECK(hz && hz->files == 3 && hz->has_romfs, "hogwarts files=%d", hz ? hz->files : -1);
    CHECK(hz && hz->rejected >= 2, "hogwarts rejected=%d", hz ? hz->rejected : -1);
    OvStagedMod *rz = find_staged(st, "raw_voice.zip");
    CHECK(rz && rz->valid && rz->needs_game_pick && !rz->tid_known && rz->has_romfs && rz->has_exefs, "zip64 raw needs pick");
    OvStagedMod *fd = find_staged(st, "0100F2C0115B6000");
    CHECK(fd && !fd->is_zip && fd->tid_known && fd->files == 1, "folder named TID");
    OvStagedMod *kf = find_staged(st, "KaiFolder");
    CHECK(kf && kf->tid_known && kf->files == 1, "wrapper folder kaihen");

    // ---------- install zip ----------
    char p[1024], msg[300];
    // pre-existing SeedSwap files and another mod file
    snprintf(p, sizeof(p), "%s/0100F2C0115B6000/exefs.seedswap", contents); writef(p, "SEEDSWAP-EXEFS");
    snprintf(p, sizeof(p), "%s/0100F2C0115B6000/standin.seedswap", contents); writef(p, "SEEDSWAP-STANDIN");
    snprintf(p, sizeof(p), "%s/0100F2C0115B6000/romfs.replace", contents); writef(p, "SEEDSWAP-REPLACE");
    snprintf(p, sizeof(p), "%s/0100F2C0115B6000/romfs/other_mod.txt", contents); writef(p, "other mod");

    bool ok = ov_modinst_install(hz, hz->tid_hex, 0, false, prog, NULL, msg, sizeof(msg));
    printf("install: %d %s (progress calls %d)\n", ok, msg, prog_calls);
    CHECK(ok, "install zip failed: %s", msg);
    CHECK(prog_calls > 0, "progress not pumped");
    snprintf(p, sizeof(p), "%s/0100F2C0115B6000/romfs/sound/voice_ru.pck", contents);
    CHECK(exists(p) && strcmp(readf(p), "RU VOICE DATA deflated") == 0, "deflated file content");
    snprintf(p, sizeof(p), "%s/0100F2C0115B6000/romfs/sound/sub/b.pck", contents);
    CHECK(exists(p) && strcmp(readf(p), "stored data") == 0, "stored file content");
    snprintf(p, sizeof(p), "%s/0100F2C0115B6000/romfs/big.bin", contents);
    struct stat sb;
    CHECK(stat(p, &sb) == 0 && (size_t)sb.st_size == 700 * 1024, "big file size");
    if (stat(p, &sb) == 0) {
        FILE *f = fopen(p, "rb");
        uint8_t *b = malloc(700 * 1024);
        size_t got = fread(b, 1, 700 * 1024, f);
        fclose(f);
        bool same = got == 700 * 1024;
        for (size_t i = 0; same && i < got; i++) same = b[i] == (uint8_t)(i * 7);
        CHECK(same, "big file content mismatch");
        free(b);
    }
    snprintf(p, sizeof(p), "%s/0100F2C0115B6000/exefs.seedswap", contents);
    CHECK(strcmp(readf(p), "SEEDSWAP-EXEFS") == 0, "SeedSwap exefs.seedswap overwritten!");
    snprintf(p, sizeof(p), "%s/evil.txt", ROOT);
    CHECK(!exists(p), "traversal wrote outside");
    CHECK(!exists("/tmp/evil.txt"), "traversal wrote /tmp/evil.txt");
    snprintf(p, sizeof(p), "%s/sdmc/kaihen/evil.txt", ROOT);
    CHECK(!exists(p), "traversal escaped contents");
    CHECK(ov_modinst_manifest_count("0100F2C0115B6000") == 1, "manifest count after zip");

    // free space check
    ok = ov_modinst_install(hz, hz->tid_hex, 1024, true, prog, NULL, msg, sizeof(msg));
    CHECK(!ok && strstr(msg, "Not enough SD space"), "free space check: %s", msg);

    // ---------- zip64 raw with picked game ----------
    ok = ov_modinst_install(rz, NULL, 0, false, prog, NULL, msg, sizeof(msg));
    CHECK(!ok, "raw mod without pick should fail");
    ok = ov_modinst_install(rz, "0100F2C0115B6000", 0, false, prog, NULL, msg, sizeof(msg));
    printf("install zip64 raw: %d %s\n", ok, msg);
    CHECK(ok, "zip64 raw install failed: %s", msg);
    snprintf(p, sizeof(p), "%s/0100F2C0115B6000/romfs/ui/text.bin", contents);
    CHECK(exists(p) && strcmp(readf(p), "zip64 text") == 0, "zip64 content");
    snprintf(p, sizeof(p), "%s/0100F2C0115B6000/exefs/subsdk0", contents);
    CHECK(exists(p), "zip64 exefs");
    CHECK(ov_modinst_manifest_count("0100F2C0115B6000") == 2, "manifest count 2");

    // folder install
    ok = ov_modinst_install(kf, kf->tid_hex, 0, false, prog, NULL, msg, sizeof(msg));
    CHECK(ok, "folder install: %s", msg);
    snprintf(p, sizeof(p), "%s/0100F2C0115B6000/romfs/k.txt", contents);
    CHECK(exists(p), "folder file installed");

    // disabled mod: install goes into romfs.disabled
    snprintf(p, sizeof(p), "mv '%s/0100F2C0115B6000/romfs' '%s/0100F2C0115B6000/romfs.disabled'", contents, contents);
    sh(p);
    ok = ov_modinst_install(fd, fd->tid_hex, 0, false, prog, NULL, msg, sizeof(msg));
    CHECK(ok, "disabled install: %s", msg);
    snprintf(p, sizeof(p), "%s/0100F2C0115B6000/romfs.disabled/folder.txt", contents);
    CHECK(exists(p), "installed into romfs.disabled while mod disabled");
    snprintf(p, sizeof(p), "%s/0100F2C0115B6000/romfs", contents);
    CHECK(!exists(p), "did not create parallel romfs while disabled");

    // ---------- uninstall ----------
    ok = ov_modinst_uninstall_tid("0100F2C0115B6000", msg, sizeof(msg));
    printf("uninstall: %d %s\n", ok, msg);
    CHECK(ok, "uninstall failed");
    snprintf(p, sizeof(p), "%s/0100F2C0115B6000/romfs.disabled/sound/voice_ru.pck", contents);
    CHECK(!exists(p), "manifest file not removed (disabled)");
    snprintf(p, sizeof(p), "%s/0100F2C0115B6000/romfs.disabled/folder.txt", contents);
    CHECK(!exists(p), "folder mod file not removed");
    snprintf(p, sizeof(p), "%s/0100F2C0115B6000/exefs/subsdk0", contents);
    CHECK(!exists(p), "exefs file not removed");
    snprintf(p, sizeof(p), "%s/0100F2C0115B6000/exefs", contents);
    CHECK(!exists(p), "empty exefs dir not pruned");
    snprintf(p, sizeof(p), "%s/0100F2C0115B6000/romfs.disabled/other_mod.txt", contents);
    CHECK(exists(p), "other mod file deleted!");
    snprintf(p, sizeof(p), "%s/0100F2C0115B6000/exefs.seedswap", contents);
    CHECK(exists(p) && strcmp(readf(p), "SEEDSWAP-EXEFS") == 0, "seedswap exefs lost");
    snprintf(p, sizeof(p), "%s/0100F2C0115B6000/standin.seedswap", contents);
    CHECK(exists(p) && strcmp(readf(p), "SEEDSWAP-STANDIN") == 0, "seedswap standin lost");
    snprintf(p, sizeof(p), "%s/0100F2C0115B6000/romfs.replace", contents);
    CHECK(exists(p) && strcmp(readf(p), "SEEDSWAP-REPLACE") == 0, "seedswap romfs.replace lost");
    CHECK(ov_modinst_manifest_count("0100F2C0115B6000") == 0, "manifests removed");
    ok = ov_modinst_uninstall_tid("0100F2C0115B6000", msg, sizeof(msg));
    CHECK(!ok, "second uninstall should report no record");

    // malicious manifest cannot delete SeedSwap or escape
    snprintf(p, sizeof(p), "%s/0100F2C0115B6000_evil.txt", manifests);
    writef(p, "OVMODv1\ntid=0100F2C0115B6000\nfile=exefs.seedswap\nfile=../0100F2C0115B6000/standin.seedswap\nfile=romfs.replace\n");
    ov_modinst_uninstall_tid("0100F2C0115B6000", msg, sizeof(msg));
    snprintf(p, sizeof(p), "%s/0100F2C0115B6000/exefs.seedswap", contents);
    CHECK(exists(p), "malicious manifest deleted exefs.seedswap");
    snprintf(p, sizeof(p), "%s/0100F2C0115B6000/standin.seedswap", contents);
    CHECK(exists(p), "malicious manifest deleted standin.seedswap");
    snprintf(p, sizeof(p), "%s/0100F2C0115B6000/romfs.replace", contents);
    CHECK(exists(p), "malicious manifest deleted romfs.replace");

    // delete source refuses outside staging
    OvStagedMod evil = *hz;
    snprintf(evil.path, sizeof(evil.path), "%s/sdmc/kaihen/contents", ROOT);
    ok = ov_modinst_delete_source(&evil, msg, sizeof(msg));
    CHECK(!ok, "delete source outside staging allowed");
    ok = ov_modinst_delete_source(hz, msg, sizeof(msg));
    CHECK(ok && !exists(hz->path), "delete source zip: %s", msg);


    // ---------- nx2-flow layouts ----------
    {
        struct { const char *p; const char *tid; const char *rel; } nx[] = {
            { "hogwarts_legacy_RUS SOUND_1.4_switch2_mod/nx2-flow/04009570209f8000/mods/Phoenix/Content/Movies/intro.bk2", "04009570209F8000", "romfs/Phoenix/Content/Movies/intro.bk2" },
            { "nx2-flow/04009570209f8000/mods/exefs/subsdk9", "04009570209F8000", "exefs/subsdk9" },
            { "nx2-flow/04009570209f8000/modsets/ru_voice/Phoenix/Content/Paks/ru.pak", "04009570209F8000", "romfs/Phoenix/Content/Paks/ru.pak" },
            { "nx2-flow/04009570209f8000/modsets/ru_voice/romfs/a.bin", "04009570209F8000", "romfs/a.bin" },
            { "nx2-flow/04009570209f8000/modsets/ru_voice/exefs/main", "04009570209F8000", "exefs/main" },
            { "nx2-flow/04009570209f8000/exefs_patches/ips/a.ips", "04009570209F8000", "exefs_patches/ips/a.ips" },
            { "04009570209f8000/mods/Phoenix/Content/Paks/ru.pak", "04009570209F8000", "romfs/Phoenix/Content/Paks/ru.pak" },
            { "wrap/04009570209F8000/mods/exefs/subsdk9", "04009570209F8000", "exefs/subsdk9" },
            { "NX2-FLOW/04009570209f8000/mods/Phoenix/x.pak", "04009570209F8000", "romfs/Phoenix/x.pak" },
        };
        for (size_t i = 0; i < sizeof(nx) / sizeof(nx[0]); i++) {
            bool ok2 = ov_modinst_classify(nx[i].p, &pi);
            CHECK(ok2, "nx2 classify '%s' failed", nx[i].p);
            CHECK(strcmp(pi.tid_hex, nx[i].tid) == 0, "nx2 '%s' tid '%s'", nx[i].p, pi.tid_hex);
            CHECK(strcmp(pi.rel, nx[i].rel) == 0, "nx2 '%s' rel '%s' want '%s'", nx[i].p, pi.rel, nx[i].rel);
        }
        const char *junk[] = { ".DS_Store", "romfs/.DS_Store", "nx2-flow/04009570209f8000/mods/.DS_Store",
                               "nx2-flow/04009570209f8000/mods/Phoenix/._intro.bk2", "__MACOSX/romfs/a",
                               "wrapper/__MACOSX/nx2-flow/04009570209f8000/mods/a", "hogwarts/nx2-flow/04009570209f8000/mods/Phoenix/.DS_Store" };
        for (size_t i = 0; i < sizeof(junk) / sizeof(junk[0]); i++) {
            bool ok2 = ov_modinst_classify(junk[i], &pi);
            CHECK(!ok2 && pi.ignored && !pi.unsafe, "junk '%s' not skipped", junk[i]);
        }
        bool ok2 = ov_modinst_classify("nx2-flow/04009570209f8000/mods/../../evil", &pi);
        CHECK(!ok2 && pi.unsafe, "nx2 traversal not rejected");
    }

    // Real-world folder layout staged as the wrapper folder, plus nx2-flow staged directly, plus TID folder staged.
    {
        const char *base = "hogwarts_legacy_RUS SOUND_1.4_switch2_mod/nx2-flow/04009570209f8000/mods/Phoenix/Content";
        snprintf(p, sizeof(p), "%s/%s/Movies/intro.bk2", su, base); writef(p, "movie");
        snprintf(p, sizeof(p), "%s/%s/Paks/ru.pak", su, base); writef(p, "pakdata");
        snprintf(p, sizeof(p), "%s/%s/Paks/.DS_Store", su, base); writef(p, "mac");
        snprintf(p, sizeof(p), "%s/%s/Paks/._ru.pak", su, base); writef(p, "mac");
        snprintf(p, sizeof(p), "%s/hogwarts_legacy_RUS SOUND_1.4_switch2_mod/.DS_Store", su); writef(p, "mac");
        snprintf(p, sizeof(p), "%s/hogwarts_legacy_RUS SOUND_1.4_switch2_mod/__MACOSX/x", su); writef(p, "mac");
        snprintf(p, sizeof(p), "%s/nx2-flow/04009570209f8000/mods/exefs/subsdk9", ss); writef(p, "subsdk");
        snprintf(p, sizeof(p), "%s/04009570209f8000/modsets/ru_voice/Phoenix/Content/Paks/set.pak", ss2); writef(p, "set");

        OvModInstallState *st2 = calloc(1, sizeof(*st2));
        OvModHomeTitle h2[1] = { { 0x04009570209F8000ULL, "Hogwarts Legacy (Switch 2)" } };
        ov_modinst_scan(st2, h2, 1);
        OvStagedMod *hw = find_staged(st2, "hogwarts_legacy_RUS SOUND_1.4_switch2_mod");
        CHECK(hw && hw->valid && hw->tid_known && strcmp(hw->tid_hex, "04009570209F8000") == 0, "hogwarts nx2 folder detected");
        CHECK(hw && hw->files == 2 && hw->has_romfs, "hogwarts nx2 files=%d (mac junk must be skipped)", hw ? hw->files : -1);
        CHECK(hw && strcmp(hw->game_name, "Hogwarts Legacy (Switch 2)") == 0, "hogwarts nx2 game match '%s'", hw ? hw->game_name : "");
        OvStagedMod *nf = find_staged(st2, "nx2-flow");
        CHECK(nf && nf->valid && nf->tid_known && strcmp(nf->tid_hex, "04009570209F8000") == 0 && nf->has_exefs, "staged nx2-flow folder");
        OvStagedMod *tf = find_staged(st2, "04009570209f8000");
        CHECK(tf && tf->valid && tf->tid_known && strcmp(tf->tid_hex, "04009570209F8000") == 0 && tf->files == 1, "staged TID folder with modsets");

        // Existing lowercase TID dir on disk must be reused, not duplicated.
        snprintf(p, sizeof(p), "%s/04009570209f8000/exefs.seedswap", contents); writef(p, "SS2");

        if (hw) {
            ok = ov_modinst_install(hw, hw->tid_hex, 0, false, prog, NULL, msg, sizeof(msg));
            printf("install nx2 hogwarts: %d %s\n", ok, msg);
            CHECK(ok, "nx2 hogwarts install: %s", msg);
        }
        snprintf(p, sizeof(p), "%s/04009570209f8000/romfs/Phoenix/Content/Movies/intro.bk2", contents);
        CHECK(exists(p) && strcmp(readf(p), "movie") == 0, "nx2 movie installed into lowercase TID dir romfs");
        snprintf(p, sizeof(p), "%s/04009570209f8000/romfs/Phoenix/Content/Paks/ru.pak", contents);
        CHECK(exists(p), "nx2 pak installed");
        snprintf(p, sizeof(p), "%s/04009570209f8000/romfs/Phoenix/Content/Paks/.DS_Store", contents);
        CHECK(!exists(p), ".DS_Store installed!");
        snprintf(p, sizeof(p), "%s/04009570209f8000/romfs/Phoenix/Content/Paks/._ru.pak", contents);
        CHECK(!exists(p), "._ru.pak installed!");
        snprintf(p, sizeof(p), "%s/04009570209F8000", contents);
        CHECK(!exists(p), "duplicate uppercase TID dir created next to lowercase one");

        if (nf) {
            ok = ov_modinst_install(nf, nf->tid_hex, 0, false, prog, NULL, msg, sizeof(msg));
            CHECK(ok, "nx2-flow folder install: %s", msg);
        }
        snprintf(p, sizeof(p), "%s/04009570209f8000/exefs/subsdk9", contents);
        CHECK(exists(p), "nx2 exefs installed");
        if (tf) {
            ok = ov_modinst_install(tf, tf->tid_hex, 0, false, prog, NULL, msg, sizeof(msg));
            CHECK(ok, "TID modsets folder install: %s", msg);
        }
        snprintf(p, sizeof(p), "%s/04009570209f8000/romfs/Phoenix/Content/Paks/set.pak", contents);
        CHECK(exists(p), "modsets file installed to romfs");

        // zip with nx2-flow layout
        ZW z3[3];
        z3[0] = mk("hogwarts_legacy_RUS SOUND_1.4_switch2_mod/nx2-flow/04009570209f8000/mods/Phoenix/Content/Paks/zip.pak", "zippak", 8);
        z3[1] = mk("__MACOSX/hogwarts_legacy_RUS SOUND_1.4_switch2_mod/._nx2-flow", "mac", 0);
        z3[2] = mk("hogwarts_legacy_RUS SOUND_1.4_switch2_mod/nx2-flow/04009570209f8000/mods/.DS_Store", "mac", 0);
        snprintf(zp, sizeof(zp), "%s/hogwarts_nx2.zip", su);
        zip_write(zp, z3, 3, true);
        ov_modinst_scan(st2, h2, 1);
        OvStagedMod *zf = find_staged(st2, "hogwarts_nx2.zip");
        CHECK(zf && zf->valid && strcmp(zf->tid_hex, "04009570209F8000") == 0 && zf->files == 1, "nx2 zip detected files=%d", zf ? zf->files : -1);
        if (zf) {
            ok = ov_modinst_install(zf, zf->tid_hex, 0, false, prog, NULL, msg, sizeof(msg));
            CHECK(ok, "nx2 zip install: %s", msg);
        }
        snprintf(p, sizeof(p), "%s/04009570209f8000/romfs/Phoenix/Content/Paks/zip.pak", contents);
        CHECK(exists(p) && strcmp(readf(p), "zippak") == 0, "nx2 zip file installed");

        CHECK(ov_modinst_manifest_count("04009570209f8000") == 4, "nx2 manifests=%d", ov_modinst_manifest_count("04009570209f8000"));
        ok = ov_modinst_uninstall_tid("04009570209F8000", msg, sizeof(msg));
        printf("uninstall nx2: %d %s\n", ok, msg);
        CHECK(ok, "nx2 uninstall");
        snprintf(p, sizeof(p), "%s/04009570209f8000/romfs/Phoenix/Content/Movies/intro.bk2", contents);
        CHECK(!exists(p), "nx2 movie not uninstalled");
        snprintf(p, sizeof(p), "%s/04009570209f8000/romfs/Phoenix/Content/Paks/zip.pak", contents);
        CHECK(!exists(p), "nx2 zip pak not uninstalled");
        snprintf(p, sizeof(p), "%s/04009570209f8000/exefs/subsdk9", contents);
        CHECK(!exists(p), "nx2 exefs not uninstalled");
        snprintf(p, sizeof(p), "%s/04009570209f8000/exefs.seedswap", contents);
        CHECK(exists(p) && strcmp(readf(p), "SS2") == 0, "nx2 uninstall touched SeedSwap");
        for (int i = 0; i < 3; i++) free(z3[i].data);
        free(st2);
    }

    free(st); for (int i = 0; i < 7; i++) free(z[i].data); free(z2[0].data); free(z2[1].data);
    printf("%d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
