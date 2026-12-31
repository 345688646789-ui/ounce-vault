#include "ov_turbo.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_checks = 0;
#define CHECK(cond, msg) do {     g_checks++;     if (!(cond)) {         fprintf(stderr, "FAIL [%d]: %s\n", __LINE__, (msg));         return 1;     } } while (0)

typedef struct {
    uint8_t *data;
    size_t   len;
    size_t   cap;
} Buf;

static void buf_push(Buf *b, const void *src, size_t n) {
    if (b->len + n > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 4096;
        while (nc < b->len + n) nc *= 2;
        b->data = (uint8_t *)realloc(b->data, nc);
        assert(b->data != NULL);
        b->cap = nc;
    }
    if (n > 0) memcpy(b->data + b->len, src, n);
    b->len += n;
}

static void push_u16(Buf *b, uint16_t v) {
    uint8_t tmp[2] = { (uint8_t)(v & 0xFF), (uint8_t)((v >> 8) & 0xFF) };
    buf_push(b, tmp, 2);
}

static void push_u32(Buf *b, uint32_t v) {
    uint8_t tmp[4] = {
        (uint8_t)(v & 0xFF), (uint8_t)((v >> 8) & 0xFF),
        (uint8_t)((v >> 16) & 0xFF), (uint8_t)((v >> 24) & 0xFF)
    };
    buf_push(b, tmp, 4);
}

static void push_u64(Buf *b, uint64_t v) {
    push_u32(b, (uint32_t)(v & 0xFFFFFFFFu));
    push_u32(b, (uint32_t)(v >> 32));
}

static void push_header(Buf *b, uint32_t nfiles, uint32_t ndirs, uint64_t nbytes) {
    static const uint8_t magic[8] = { 'O', 'V', 'P', 'K', '1', 0, 0, 0 };
    buf_push(b, magic, 8);
    push_u32(b, nfiles);
    push_u32(b, ndirs);
    push_u64(b, nbytes);
}

static void push_dir(Buf *b, const char *rel) {
    uint8_t t = OV_TURBO_TYPE_DIR;
    uint16_t plen = (uint16_t)strlen(rel);
    buf_push(b, &t, 1);
    push_u16(b, plen);
    push_u64(b, 0);
    buf_push(b, rel, plen);
}

static void push_file(Buf *b, const char *rel, const uint8_t *payload, size_t sz) {
    uint8_t t = OV_TURBO_TYPE_FILE;
    uint16_t plen = (uint16_t)strlen(rel);
    buf_push(b, &t, 1);
    push_u16(b, plen);
    push_u64(b, (uint64_t)sz);
    buf_push(b, rel, plen);
    if (sz > 0) buf_push(b, payload, sz);
}

static void push_eof(Buf *b) {
    uint8_t t = OV_TURBO_TYPE_EOF;
    buf_push(b, &t, 1);
    push_u16(b, 0);
    push_u64(b, 0);
}

static int feed_in_chunks(const char *base_dir, const uint8_t *stream, size_t len, size_t chunk_sz,
                          OvTurboUnpack *out_u) {
    if (!ov_turbo_init(out_u, base_dir)) return 0;
    size_t off = 0;
    while (off < len) {
        size_t take = (len - off < chunk_sz) ? (len - off) : chunk_sz;
        if (!ov_turbo_feed(out_u, stream + off, take)) {
            ov_turbo_finish(out_u);
            return 0;
        }
        off += take;
    }
    return ov_turbo_finish(out_u) ? 1 : 0;
}

static int verify_file_bytes(const char *path, const uint8_t *expected, size_t expected_len) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return 0;
    fseek(fp, 0, SEEK_END);
    long fsz = ftell(fp);
    if (fsz < 0 || (size_t)fsz != expected_len) { fclose(fp); return 0; }
    fseek(fp, 0, SEEK_SET);
    if (expected_len > 0) {
        uint8_t *got = (uint8_t *)malloc(expected_len);
        assert(got != NULL);
        size_t n = fread(got, 1, expected_len, fp);
        int eq = (n == expected_len && memcmp(got, expected, expected_len) == 0);
        free(got);
        fclose(fp);
        return eq;
    }
    fclose(fp);
    return 1;
}

static void make_pattern(uint8_t *out, size_t len, uint32_t seed) {
    for (size_t i = 0; i < len; ++i) {
        out[i] = (uint8_t)((seed * 31u + i * 17u) & 0xFFu);
    }
}

int main(void) {
    /* 1. Protocol filename detection */
    CHECK(ov_turbo_is_protocol_filename(".ov_turbo_upload.ovpack"), "exact protocol filename");
    CHECK(ov_turbo_is_protocol_filename("/games/.ov_turbo_upload.ovpack"), "nested protocol filename");
    CHECK(ov_turbo_is_protocol_filename("sdmc:/foo/.OV_TURBO_UPLOAD.OVPACK"), "case-insensitive protocol filename");
    CHECK(!ov_turbo_is_protocol_filename("/games/normal.nsp"), "normal file is not protocol filename");
    CHECK(!ov_turbo_is_protocol_filename(""), "empty string is not protocol filename");

    /* 2. Relative path validation */
    CHECK(ov_turbo_validate_relpath("mod/romfs/data.bin", 18), "valid nested path");
    CHECK(ov_turbo_validate_relpath("single.txt", 10), "valid single file");
    CHECK(!ov_turbo_validate_relpath("", 0), "empty relpath rejected");
    CHECK(!ov_turbo_validate_relpath("/abs/path", 9), "leading slash rejected");
    CHECK(!ov_turbo_validate_relpath("\\win\\path", 9), "backslash rejected");
    CHECK(!ov_turbo_validate_relpath("a/b/", 4), "trailing slash rejected");
    CHECK(!ov_turbo_validate_relpath("../evil", 7), "leading .. rejected");
    CHECK(!ov_turbo_validate_relpath("a/../b", 6), "middle .. rejected");
    CHECK(!ov_turbo_validate_relpath("a/../../b", 9), "nested .. rejected");
    CHECK(!ov_turbo_validate_relpath("a/./b", 5), "dot segment rejected");
    CHECK(!ov_turbo_validate_relpath("a//b", 4), "double slash rejected");
    CHECK(!ov_turbo_validate_relpath("sdmc:foo", 8), "colon rejected");
    CHECK(!ov_turbo_validate_relpath("bad\x00name", 8), "NUL byte rejected");

    /* 3. Build a 120-file nested OVPK1 stream (with empty files, nested dirs, empty dir) */
    const uint32_t kNumFiles = 120;
    const uint32_t kNumDirs = 12;
    uint64_t total_payload = 0;
    for (uint32_t i = 0; i < kNumFiles; ++i) {
        size_t sz = (i % 10 == 0) ? 0 : (size_t)(17 + (i * 53) % 4096);
        total_payload += (uint64_t)sz;
    }

    Buf stream = {0};
    push_header(&stream, kNumFiles, kNumDirs, total_payload);
    push_dir(&stream, "pack_root");
    push_dir(&stream, "pack_root/empty_sub");
    for (uint32_t d = 0; d < 10; ++d) {
        char dpath[128];
        snprintf(dpath, sizeof(dpath), "pack_root/sub_%02u/deep", d);
        push_dir(&stream, dpath);
    }
    for (uint32_t i = 0; i < kNumFiles; ++i) {
        char fpath[128];
        snprintf(fpath, sizeof(fpath), "pack_root/sub_%02u/deep/file_%03u.bin", i % 10, i);
        size_t sz = (i % 10 == 0) ? 0 : (size_t)(17 + (i * 53) % 4096);
        uint8_t *payload = sz ? (uint8_t *)malloc(sz) : NULL;
        if (sz) make_pattern(payload, sz, i + 1);
        push_file(&stream, fpath, payload, sz);
        free(payload);
    }
    push_eof(&stream);

    /* Unpack across 1-byte, 13-byte, 4096-byte, and full-buffer chunks */
    const size_t chunk_sizes[] = { 1, 13, 4096, stream.len };
    for (size_t ci = 0; ci < sizeof(chunk_sizes) / sizeof(chunk_sizes[0]); ++ci) {
        char tmpdir[] = "/tmp/ov_turbo_test_XXXXXX";
        CHECK(mkdtemp(tmpdir) != NULL, "mkdtemp");

        OvTurboUnpack u;
        int ok = feed_in_chunks(tmpdir, stream.data, stream.len, chunk_sizes[ci], &u);
        CHECK(ok == 1, "unpack succeeded for chunk size");
        CHECK(u.files_done == kNumFiles, "files_done matches 120");
        CHECK(u.dirs_done == kNumDirs, "dirs_done matches 12");
        CHECK(u.bytes_done == total_payload, "bytes_done matches total_payload");

        /* Check empty subdir exists */
        char edir[256];
        snprintf(edir, sizeof(edir), "%s/pack_root/empty_sub", tmpdir);
        struct stat st;
        CHECK(stat(edir, &st) == 0 && S_ISDIR(st.st_mode), "empty_sub directory created");

        /* Verify every single file byte-for-byte */
        for (uint32_t i = 0; i < kNumFiles; ++i) {
            char fpath[256];
            snprintf(fpath, sizeof(fpath), "%s/pack_root/sub_%02u/deep/file_%03u.bin", tmpdir, i % 10, i);
            size_t sz = (i % 10 == 0) ? 0 : (size_t)(17 + (i * 53) % 4096);
            uint8_t *expected = sz ? (uint8_t *)malloc(sz) : NULL;
            if (sz) make_pattern(expected, sz, i + 1);
            CHECK(verify_file_bytes(fpath, expected, sz), "file content byte-exact");
            free(expected);
        }

        char rmcmd[300];
        snprintf(rmcmd, sizeof(rmcmd), "rm -rf %s", tmpdir);
        (void)system(rmcmd);
    }

    /* 4. Reject invalid magic */
    {
        char tmpdir[] = "/tmp/ov_turbo_bad_XXXXXX";
        CHECK(mkdtemp(tmpdir) != NULL, "mkdtemp bad magic");
        Buf bad = {0};
        uint8_t junk[24] = "NOTOVPK1";
        buf_push(&bad, junk, sizeof(junk));
        OvTurboUnpack u;
        CHECK(feed_in_chunks(tmpdir, bad.data, bad.len, 7, &u) == 0, "invalid magic rejected");
        free(bad.data);
        char rmcmd[300]; snprintf(rmcmd, sizeof(rmcmd), "rm -rf %s", tmpdir); (void)system(rmcmd);
    }

    /* 5. Reject path traversal records (../evil, /abs/path, a/../../b) */
    const char *bad_paths[] = { "../evil.txt", "/abs/path.txt", "a/../../b.txt" };
    for (size_t bi = 0; bi < 3; ++bi) {
        char tmpdir[] = "/tmp/ov_turbo_trav_XXXXXX";
        CHECK(mkdtemp(tmpdir) != NULL, "mkdtemp traversal");
        Buf bad = {0};
        push_header(&bad, 1, 0, 3);
        push_file(&bad, bad_paths[bi], (const uint8_t *)"abc", 3);
        push_eof(&bad);
        OvTurboUnpack u;
        CHECK(feed_in_chunks(tmpdir, bad.data, bad.len, 5, &u) == 0, "traversal path rejected");
        free(bad.data);
        char rmcmd[300]; snprintf(rmcmd, sizeof(rmcmd), "rm -rf %s", tmpdir); (void)system(rmcmd);
    }

    /* 6. Reject truncated stream (missing EOF) */
    {
        char tmpdir[] = "/tmp/ov_turbo_trunc_XXXXXX";
        CHECK(mkdtemp(tmpdir) != NULL, "mkdtemp truncated");
        OvTurboUnpack u;
        CHECK(feed_in_chunks(tmpdir, stream.data, stream.len - 11, 256, &u) == 0, "missing EOF rejected");
        CHECK(feed_in_chunks(tmpdir, stream.data, stream.len / 2, 256, &u) == 0, "mid-stream truncation rejected");
        char rmcmd[300]; snprintf(rmcmd, sizeof(rmcmd), "rm -rf %s", tmpdir); (void)system(rmcmd);
    }

    /* 7. Reject trailing bytes after EOF */
    {
        char tmpdir[] = "/tmp/ov_turbo_trail_XXXXXX";
        CHECK(mkdtemp(tmpdir) != NULL, "mkdtemp trailing");
        Buf extra = {0};
        buf_push(&extra, stream.data, stream.len);
        uint8_t b = 0x42;
        buf_push(&extra, &b, 1);
        OvTurboUnpack u;
        CHECK(feed_in_chunks(tmpdir, extra.data, extra.len, 1024, &u) == 0, "trailing bytes after EOF rejected");
        free(extra.data);
        char rmcmd[300]; snprintf(rmcmd, sizeof(rmcmd), "rm -rf %s", tmpdir); (void)system(rmcmd);
    }

    /* 8. Reject protected system path (sdmc:/kaihen/..., user:/Contents/...) */
    {
        Buf prot = {0};
        push_header(&prot, 1, 0, 3);
        push_file(&prot, "kaihen/evil.bin", (const uint8_t *)"xyz", 3);
        push_eof(&prot);
        OvTurboUnpack u;
        CHECK(feed_in_chunks("sdmc:/", prot.data, prot.len, 64, &u) == 0, "protected sdmc:/kaihen blocked");
        CHECK(u.blocked_protected == true, "blocked_protected flag set for kaihen");
        free(prot.data);
    }
    {
        Buf prot = {0};
        push_header(&prot, 1, 0, 3);
        push_file(&prot, "Contents/evil.nca", (const uint8_t *)"xyz", 3);
        push_eof(&prot);
        OvTurboUnpack u;
        CHECK(feed_in_chunks("user:/", prot.data, prot.len, 64, &u) == 0, "protected user:/Contents blocked");
        CHECK(u.blocked_protected == true, "blocked_protected flag set for user:/Contents");
        free(prot.data);
    }

    free(stream.data);
    printf("PASS: test_turbo (%d checks passed)\n", g_checks);
    return 0;
}
