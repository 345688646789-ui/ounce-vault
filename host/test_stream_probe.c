// SPDX-License-Identifier: GPL-2.0-only
#include "ov_stream_probe.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void w32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void w64(uint8_t *p, uint64_t v) {
    w32(p, (uint32_t)(v & 0xFFFFFFFFu));
    w32(p + 4, (uint32_t)((v >> 32) & 0xFFFFFFFFu));
}

static uint32_t r32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t r64(const uint8_t *p) {
    return (uint64_t)r32(p) | ((uint64_t)r32(p + 4) << 32);
}

typedef struct {
    const uint8_t *buf;
    size_t len;
} MemReader;

static bool mem_read(void *ctx, uint64_t off, void *dst, size_t len) {
    MemReader *m = (MemReader *)ctx;
    if (off > m->len || len > m->len - (size_t)off) return false;
    memcpy(dst, m->buf + off, len);
    return true;
}

static int g_pass = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL at line %d: %s\n", __LINE__, #cond); exit(1); } g_pass++; } while (0)

/* Build a minimal PFS0 buffer with given entries. */
static uint8_t *build_pfs0(const char **names, const size_t *sizes, size_t count,
                           size_t *out_len, size_t *out_hdr_len) {
    size_t strsize = 0;
    for (size_t i = 0; i < count; i++) strsize += strlen(names[i]) + 1;
    size_t hdr_len = 16 + 24 * count + strsize;
    size_t data_len = 0;
    for (size_t i = 0; i < count; i++) data_len += sizes[i];
    size_t total = hdr_len + data_len;
    uint8_t *buf = (uint8_t *)calloc(1, total);
    memcpy(buf, "PFS0", 4);
    w32(buf + 4, (uint32_t)count);
    w32(buf + 8, (uint32_t)strsize);
    size_t str_pos = 0, data_pos = 0;
    for (size_t i = 0; i < count; i++) {
        size_t rec = 16 + 24 * i;
        w64(buf + rec, data_pos);
        w64(buf + rec + 8, sizes[i]);
        w32(buf + rec + 16, (uint32_t)str_pos);
        size_t nl = strlen(names[i]) + 1;
        memcpy(buf + 16 + 24 * count + str_pos, names[i], nl);
        str_pos += nl;
        data_pos += sizes[i];
    }
    *out_len = total;
    if (out_hdr_len) *out_hdr_len = hdr_len;
    return buf;
}

/* Build a minimal XCI (optional 0x1000 prefix) with root HFS0 -> secure HFS0 -> entries. */
static uint8_t *build_xci(bool with_prefix, const char **names, const size_t *sizes, size_t count,
                          size_t *out_len, size_t *out_sec_data_off) {
    size_t base = with_prefix ? 0x1000 : 0;
    size_t root_off = base + 0x2000;
    const char *root_name = "secure";
    size_t root_str = strlen(root_name) + 1;
    size_t root_hdr = 16 + 0x40 + root_str;
    size_t sec_off = root_off + root_hdr;

    size_t sec_str = 0;
    for (size_t i = 0; i < count; i++) sec_str += strlen(names[i]) + 1;
    size_t sec_hdr = 16 + 0x40 * count + sec_str;
    size_t sec_data_len = 0;
    for (size_t i = 0; i < count; i++) sec_data_len += sizes[i];
    size_t total = sec_off + sec_hdr + sec_data_len;

    uint8_t *buf = (uint8_t *)calloc(1, total);
    memcpy(buf + base + 0x100, "HEAD", 4);
    w64(buf + base + 0x130, root_off - base);

    /* Root HFS0 */
    memcpy(buf + root_off, "HFS0", 4);
    w32(buf + root_off + 4, 1);
    w32(buf + root_off + 8, (uint32_t)root_str);
    w64(buf + root_off + 16, 0);
    w64(buf + root_off + 24, sec_hdr + sec_data_len);
    w32(buf + root_off + 32, 0);
    memcpy(buf + root_off + 16 + 0x40, root_name, root_str);

    /* Secure HFS0 */
    memcpy(buf + sec_off, "HFS0", 4);
    w32(buf + sec_off + 4, (uint32_t)count);
    w32(buf + sec_off + 8, (uint32_t)sec_str);
    size_t sp = 0, dp = 0;
    for (size_t i = 0; i < count; i++) {
        size_t rec = sec_off + 16 + 0x40 * i;
        w64(buf + rec, dp);
        w64(buf + rec + 8, sizes[i]);
        w32(buf + rec + 16, (uint32_t)sp);
        size_t nl = strlen(names[i]) + 1;
        memcpy(buf + sec_off + 16 + 0x40 * count + sp, names[i], nl);
        sp += nl;
        dp += sizes[i];
    }

    *out_len = total;
    if (out_sec_data_off) *out_sec_data_off = sec_off + sec_hdr;
    return buf;
}

static void test_nup(void) {
    /* 1) Valid header-TOC .nup -> DONE_NO_PRELOAD */
    uint8_t h_nup[4096];
    memset(h_nup, 0, sizeof(h_nup));
    memcpy(h_nup, "NUP\x01", 4);
    w64(h_nup + 0x08, 0x100); /* toc_off */
    w64(h_nup + 0x10, 0x70);  /* toc_size */
    w32(h_nup + 0x48, 1);     /* ntitles */
    memcpy(h_nup + 0x100, "TOC\x01", 4);
    w64(h_nup + 0x100 + 0x30 + 32, 0x200);
    w32(h_nup + 0x100 + 0x30 + 40, 64);

    OvProbeSlice sl = { 0, h_nup, sizeof(h_nup) };
    OvProbeResult res;
    ov_stream_probe_eval("game.nup", sizeof(h_nup), &sl, 1, &res);
    CHECK(res.status == OV_PROBE_DONE_NO_PRELOAD);

    char err[256] = "";
    MemReader mr = { h_nup, sizeof(h_nup) };
    CHECK(ov_validate_dump_reader("game.nup", sizeof(h_nup), mem_read, &mr, err, sizeof(err)));

    /* 2) Valid trailer-TOC .nup (Indiana Jones style: toc_off > 64 MiB) -> 2 rounds */
    uint64_t big_sz = 100ull * 1024 * 1024;
    uint64_t toc_off = 99ull * 1024 * 1024;
    uint64_t blob_off = 98ull * 1024 * 1024;
    uint8_t head[0x80];
    memset(head, 0, sizeof(head));
    memcpy(head, "NUP\x01", 4);
    w64(head + 0x08, toc_off);
    w64(head + 0x10, 0x1000);
    w32(head + 0x48, 1);

    OvProbeSlice r1 = { 0, head, sizeof(head) };
    ov_stream_probe_eval("indy.nup", big_sz, &r1, 1, &res);
    CHECK(res.status == OV_PROBE_NEED_MORE);
    CHECK(res.range_count == 1);
    CHECK(res.ranges[0].offset == toc_off);
    CHECK(res.ranges[0].length == 0x70);

    uint8_t toc[0x70];
    memset(toc, 0, sizeof(toc));
    memcpy(toc, "TOC\x01", 4);
    w64(toc + 0x30 + 32, blob_off);
    w32(toc + 0x30 + 40, 0x2000);
    OvProbeSlice r2[2] = { { 0, head, sizeof(head) }, { toc_off, toc, sizeof(toc) } };
    ov_stream_probe_eval("indy.nup", big_sz, r2, 2, &res);
    CHECK(res.status == OV_PROBE_DONE_PRELOAD);
    CHECK(res.range_count == 2);
    CHECK(res.ranges[0].offset == blob_off && res.ranges[0].length == 0x2000);
    CHECK(res.ranges[1].offset == toc_off && res.ranges[1].length == 0x1000);

    /* 3) Corrupted NUP cases */
    /* 3a: 0-byte */
    ov_stream_probe_eval("empty.nup", 0, NULL, 0, &res);
    CHECK(res.status == OV_PROBE_ERROR && strstr(res.message, "Corrupted NUP") != NULL);
    /* 3b: bad magic */
    h_nup[0] = 'X';
    ov_stream_probe_eval("bad.nup", sizeof(h_nup), &sl, 1, &res);
    CHECK(res.status == OV_PROBE_ERROR && strstr(res.message, "Corrupted NUP") != NULL);
    h_nup[0] = 'N';
    /* 3c: truncated TOC offset past EOF */
    w64(h_nup + 0x08, sizeof(h_nup) + 100);
    ov_stream_probe_eval("trunc.nup", sizeof(h_nup), &sl, 1, &res);
    CHECK(res.status == OV_PROBE_ERROR && strstr(res.message, "truncated") != NULL);
    w64(h_nup + 0x08, 0x100);
    /* 3d: bad TOC magic */
    h_nup[0x100] = 'Z';
    ov_stream_probe_eval("badtoc.nup", sizeof(h_nup), &sl, 1, &res);
    CHECK(res.status == OV_PROBE_ERROR && strstr(res.message, "TOC magic") != NULL);
    h_nup[0x100] = 'T';
    /* 3e: TOC control blob past EOF */
    w64(h_nup + 0x100 + 0x30 + 32, sizeof(h_nup) - 10);
    w32(h_nup + 0x100 + 0x30 + 40, 100);
    CHECK(!ov_validate_dump_reader("truncblob.nup", sizeof(h_nup), mem_read, &mr, err, sizeof(err)));
    CHECK(strstr(err, "Corrupted NUP") != NULL);
}

static void test_nsp_and_nsz(void) {
    /* Valid NSP */
    const char *names[3] = { "a.tik", "meta.cnmt.nca", "prog.nca" };
    const size_t sizes[3] = { 0x2C0, 0x2000, 0x10000 };
    size_t len = 0, hdr_len = 0;
    uint8_t *nsp = build_pfs0(names, sizes, 3, &len, &hdr_len);

    char err[256] = "";
    MemReader mr = { nsp, len };
    CHECK(ov_validate_dump_reader("game.nsp", len, mem_read, &mr, err, sizeof(err)));

    OvProbeSlice sl = { 0, nsp, len < 0x10000 ? len : 0x10000 };
    OvProbeResult res;
    ov_stream_probe_eval("game.nsp", len, &sl, 1, &res);
    CHECK(res.status == OV_PROBE_DONE_PRELOAD);
    CHECK(res.range_count >= 1);

    /* Corrupted NSP: bad magic */
    nsp[0] = 'X';
    CHECK(!ov_validate_dump_reader("bad.nsp", len, mem_read, &mr, err, sizeof(err)));
    CHECK(strstr(err, "Corrupted NSP") != NULL);
    nsp[0] = 'P';

    /* Corrupted NSP: truncated file (entry past EOF) */
    MemReader mr_trunc = { nsp, len - 100 };
    CHECK(!ov_validate_dump_reader("trunc.nsp", len - 100, mem_read, &mr_trunc, err, sizeof(err)));
    CHECK(strstr(err, "Corrupted NSP") != NULL && strstr(err, "truncated") != NULL);

    /* Corrupted NSP: no .nca/.ncz entries */
    const char *only_tik[1] = { "only.tik" };
    const size_t only_sz[1] = { 0x2C0 };
    size_t tlen = 0;
    uint8_t *bad_nsp = build_pfs0(only_tik, only_sz, 1, &tlen, NULL);
    MemReader mr_no_nca = { bad_nsp, tlen };
    CHECK(!ov_validate_dump_reader("nonca.nsp", tlen, mem_read, &mr_no_nca, err, sizeof(err)));
    CHECK(strstr(err, "no .nca/.ncz") != NULL);
    free(bad_nsp);
    free(nsp);

    /* Valid NSZ with NCZSECTN + NCZBLOCK */
    const char *nsz_names[2] = { "meta.cnmt.nca", "prog.ncz" };
    const size_t nsz_sizes[2] = { 0x1000, 0x6000 };
    size_t nsz_len = 0, nsz_hdr = 0;
    uint8_t *nsz = build_pfs0(nsz_names, nsz_sizes, 2, &nsz_len, &nsz_hdr);
    size_t ncz_off = nsz_hdr + 0x1000;
    memcpy(nsz + ncz_off + 0x4000, "NCZSECTN", 8);
    w64(nsz + ncz_off + 0x4008, 2); /* 2 sections -> body = 0x4000 + 16 + 0x80 = 0x4090 */
    memcpy(nsz + ncz_off + 0x4090, "NCZBLOCK", 8);
    w32(nsz + ncz_off + 0x4090 + 12, 4); /* 4 blocks */

    MemReader mr_nsz = { nsz, nsz_len };
    CHECK(ov_validate_dump_reader("game.nsz", nsz_len, mem_read, &mr_nsz, err, sizeof(err)));

    /* Corrupted NSZ: bad NCZSECTN magic */
    nsz[ncz_off + 0x4000] = 'B';
    CHECK(!ov_validate_dump_reader("bad.nsz", nsz_len, mem_read, &mr_nsz, err, sizeof(err)));
    CHECK(strstr(err, "Corrupted NSZ") != NULL && strstr(err, "NCZSECTN") != NULL);
    nsz[ncz_off + 0x4000] = 'N';

    /* Corrupted NSZ: NCZBLOCK claims 50000 blocks > entry size */
    w32(nsz + ncz_off + 0x4090 + 12, 50000);
    CHECK(!ov_validate_dump_reader("badblk.nsz", nsz_len, mem_read, &mr_nsz, err, sizeof(err)));
    CHECK(strstr(err, "NCZBLOCK") != NULL);
    free(nsz);
}

static void test_xci_and_xcz(void) {
    const char *names[2] = { "meta.cnmt.nca", "prog.nca" };
    const size_t sizes[2] = { 0x1000, 0x8000 };
    size_t len = 0, sec_data = 0;
    uint8_t *xci = build_xci(true, names, sizes, 2, &len, &sec_data);

    char err[256] = "";
    MemReader mr = { xci, len };
    CHECK(ov_validate_dump_reader("game.xci", len, mem_read, &mr, err, sizeof(err)));

    /* Multi-round negotiation when host only sends first 0x1200 bytes first */
    OvProbeSlice s1 = { 0, xci, 0x1200 };
    OvProbeResult res;
    ov_stream_probe_eval("game.xci", len, &s1, 1, &res);
    CHECK(res.status == OV_PROBE_NEED_MORE);
    CHECK(res.range_count == 1 && res.ranges[0].offset == 0x3000);

    /* Corrupted XCI: missing HEAD magic */
    xci[0x1100] = 'Z';
    CHECK(!ov_validate_dump_reader("bad.xci", len, mem_read, &mr, err, sizeof(err)));
    CHECK(strstr(err, "Corrupted XCI") != NULL && strstr(err, "HEAD") != NULL);
    xci[0x1100] = 'H';

    /* Corrupted XCI: truncated file */
    MemReader mr_tr = { xci, len - 500 };
    CHECK(!ov_validate_dump_reader("trunc.xci", len - 500, mem_read, &mr_tr, err, sizeof(err)));
    CHECK(strstr(err, "Corrupted XCI") != NULL && strstr(err, "truncated") != NULL);

    /* Corrupted XCI: missing secure partition */
    memcpy(xci + 0x3000 + 16 + 0x40, "normal", 6);
    CHECK(!ov_validate_dump_reader("nosec.xci", len, mem_read, &mr, err, sizeof(err)));
    CHECK(strstr(err, "secure") != NULL);
    free(xci);

    /* Valid + Corrupted XCZ */
    const char *xcz_names[2] = { "meta.cnmt.nca", "prog.ncz" };
    const size_t xcz_sizes[2] = { 0x1000, 0x5000 };
    uint8_t *xcz = build_xci(false, xcz_names, xcz_sizes, 2, &len, &sec_data);
    size_t ncz_off = sec_data + 0x1000;
    memcpy(xcz + ncz_off + 0x4000, "NCZSECTN", 8);
    w64(xcz + ncz_off + 0x4008, 1);

    MemReader mr_xcz = { xcz, len };
    CHECK(ov_validate_dump_reader("game.xcz", len, mem_read, &mr_xcz, err, sizeof(err)));

    /* Corrupt XCZ NCZSECTN */
    xcz[ncz_off + 0x4000] = '!';
    CHECK(!ov_validate_dump_reader("bad.xcz", len, mem_read, &mr_xcz, err, sizeof(err)));
    CHECK(strstr(err, "Corrupted XCZ") != NULL && strstr(err, "NCZSECTN") != NULL);
    free(xcz);
}

static void test_wire_roundtrip(void) {
    const char *names[2] = { "a.tik", "prog.nca" };
    const size_t sizes[2] = { 0x2C0, 0x4000 };
    size_t len = 0;
    uint8_t *nsp = build_pfs0(names, sizes, 2, &len, NULL);

    const char *fname = "demo.nsp";
    uint32_t fn_len = (uint32_t)strlen(fname);
    size_t req_len = 32 + fn_len + 16 + len;
    uint8_t *req = (uint8_t *)calloc(1, req_len);
    memcpy(req, OV_PROBE_REQ_MAGIC, 8);
    w32(req + 8, OV_PROBE_VERSION);
    w32(req + 12, 0);
    w64(req + 16, len);
    w32(req + 24, fn_len);
    w32(req + 28, 1);
    memcpy(req + 32, fname, fn_len);
    size_t p = 32 + fn_len;
    w64(req + p, 0);
    w32(req + p + 8, (uint32_t)len);
    w32(req + p + 12, 0);
    memcpy(req + p + 16, nsp, len);

    uint8_t rsp[4096];
    size_t rlen = ov_stream_probe_handle_wire(req, req_len, rsp, sizeof(rsp));
    CHECK(rlen >= 24);
    CHECK(memcmp(rsp, OV_PROBE_RSP_MAGIC, 8) == 0);
    CHECK(r32(rsp + 8) == OV_PROBE_VERSION);
    CHECK(r32(rsp + 12) == OV_PROBE_DONE_PRELOAD);
    CHECK(r32(rsp + 16) >= 1);
    CHECK(r64(rsp + 24 + r32(rsp + 20)) == 0);

    free(req);
    free(nsp);
}

int main(void) {
    test_nup();
    test_nsp_and_nsz();
    test_xci_and_xcz();
    test_wire_roundtrip();
    printf("stream_probe_test: ALL %d CHECKS PASSED\n", g_pass);
    return 0;
}
