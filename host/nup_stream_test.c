/* Host test for seedswap_engine/source/nup_stream.c.
 * Build: see host/run_nup_stream_test.sh
 * Covers: unknown size, declared size > 1 GiB and > 4 GiB, sequential reads,
 * backward reads served from history/spill (prefix and registered code spans),
 * truncated transfer against a declared size, and abort while the producer waits. */
#define _FILE_OFFSET_BITS 64
#include "nup_stream.h"
#include "nup.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <pthread.h>
#include <unistd.h>

static int fails = 0;
#define CHECK(cond, ...) do { if (!(cond)) { fails++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } else { printf("ok: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

void app_log(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    fputs("  [log] ", stderr); vfprintf(stderr, fmt, ap); fputc('\n', stderr);
    va_end(ap);
}

/* Stub NUP index: one code span, registered through nup_stream_prepare(). */
static NupTitle g_title;
static uint64_t g_span_off, g_span_size;
static int g_have_span;
const NupTitle *nup_newest(const Nup *n) { (void)n; return g_have_span ? &g_title : NULL; }
const NupTitle *nup_base(const Nup *n) { (void)n; return NULL; }
uint32_t nup_exefs_span_count(const Nup *n, const NupTitle *t) { (void)n; (void)t; return g_have_span ? 1 : 0; }
bool nup_exefs_span(const Nup *n, const NupTitle *t, uint32_t i, uint64_t *off, uint64_t *stored) {
    (void)n; (void)t; (void)i;
    if (!g_have_span) return false;
    *off = g_span_off; *stored = g_span_size; return true;
}

static void fill(uint8_t *p, uint64_t off, size_t n) {
    for (size_t i = 0; i < n; i++) {
        uint64_t x = off + i + 0x9e3779b97f4a7c15ull;
        x ^= x >> 30; x *= 0xbf58476d1ce4e5b9ull;
        x ^= x >> 27; x *= 0x94d049bb133111ebull;
        x ^= x >> 31;
        p[i] = (uint8_t)x;
    }
}

typedef struct { NupStream *s; uint64_t size; uint64_t stop_at; int rc; int finished; } Prod;

static void *producer(void *arg) {
    Prod *p = arg;
    uint8_t *buf = malloc(1024 * 1024);
    uint64_t off = 0;
    uint64_t end = p->stop_at ? p->stop_at : p->size;
    p->rc = 0;
    while (off < end) {
        size_t n = end - off < 1024 * 1024 ? (size_t)(end - off) : 1024 * 1024;
        fill(buf, off, n);
        if (nup_stream_write(p->s, off, buf, n) != 0) { p->rc = -1; break; }
        off += n;
    }
    if (p->finished) nup_stream_finish(p->s);
    free(buf);
    return NULL;
}

static int read_matches(NupStream *s, uint64_t off, size_t n) {
    uint8_t *got = malloc(n), *exp = malloc(n);
    int rc = nup_stream_read(s, off, got, n);
    fill(exp, off, n);
    int ok = rc == 0 && memcmp(got, exp, n) == 0;
    free(got); free(exp);
    return ok;
}

static void test_unknown_then_large_declared(void) {
    NupStream s;
    nup_stream_init(&s, "unknown.nup", 0);
    CHECK(!s.size_known && nup_stream_size(&s) == NUP_STREAM_SIZE_UNKNOWN,
          "size 0 at init stays unknown (no 1 GiB default)");
    const uint64_t big = (5ull << 30) + 12345; /* > 4 GiB */
    nup_stream_set_size(&s, big);
    CHECK(s.size_known && nup_stream_size(&s) == big, "declared 64-bit size > 4 GiB is kept exactly (%llu)",
          (unsigned long long)nup_stream_size(&s));
    nup_stream_destroy(&s);

    nup_stream_init(&s, "unknown2.nup", 0);
    pthread_t th;
    Prod p = {&s, 3 * 1024 * 1024, 0, 0, 1};
    pthread_create(&th, NULL, producer, &p);
    int ok = read_matches(&s, 0, 4096) && read_matches(&s, 2 * 1024 * 1024, 1024 * 1024);
    pthread_join(th, NULL);
    CHECK(ok, "reads succeed while the size is unknown");
    CHECK(nup_stream_size(&s) == p.size && !nup_stream_failed(&s),
          "unknown size resolves to the received length at finish (%llu)", (unsigned long long)nup_stream_size(&s));
    nup_stream_destroy(&s);
}

static void test_over_1gib_sequential_and_backward(void) {
    /* Virtual file of 1 GiB + 96 MiB. Only the prefix and one code span are kept. */
    const uint64_t size = (1ull << 30) + 96ull * 1024 * 1024;
    NupStream s;
    remove("/tmp/ov_nup_stream.tmp");
    nup_stream_init(&s, "big.nup", 0);
    nup_stream_set_size(&s, size);
    CHECK(nup_stream_size(&s) == size, "declared size > 1 GiB kept (%llu)", (unsigned long long)size);

    g_have_span = 1;
    g_span_off = 2ull * 1024 * 1024;
    g_span_size = 6ull * 1024 * 1024;
    char err[200] = "";
    CHECK(nup_stream_prepare(&s, (Nup *)&s, err, sizeof err), "prepare registers the code span");

    pthread_t th;
    Prod p = {&s, size, 0, 0, 1};
    pthread_create(&th, NULL, producer, &p);

    int ok = read_matches(&s, 0, 0x80);
    CHECK(ok, "header read");

    /* Jump forward past 1 GiB, like the converter jumping to RomFS. */
    uint64_t at = (1ull << 30) + 16ull * 1024 * 1024;
    int seq = 1;
    while (at < size) {
        size_t n = size - at < 4 * 1024 * 1024 ? (size_t)(size - at) : 4 * 1024 * 1024;
        if (!read_matches(&s, at, n)) { seq = 0; break; }
        at += n;
    }
    CHECK(seq, "sequential reads past the 1 GiB boundary match");

    CHECK(read_matches(&s, g_span_off + 1000, 3 * 1024 * 1024), "backward read of the code span is served from the spill file");
    CHECK(read_matches(&s, 0, 0x80), "backward read of the header/prefix");
    CHECK(read_matches(&s, 64 * 1024, 200 * 1024), "backward read inside the saved prefix");
    CHECK(s.spill_bytes > 0 && s.spill_bytes < 300ull * 1024 * 1024,
          "spill stayed bounded (%llu bytes)", (unsigned long long)s.spill_bytes);

    pthread_join(th, NULL);
    CHECK(p.rc == 0 && !nup_stream_failed(&s), "producer completed and stream did not fail");
    nup_stream_destroy(&s);
    CHECK(access("/tmp/ov_nup_stream.tmp", F_OK) != 0, "spill file removed after destroy");
    g_have_span = 0;
}

static void test_truncated(void) {
    NupStream s;
    nup_stream_init(&s, "short.nup", 0);
    nup_stream_set_size(&s, 8ull * 1024 * 1024);
    pthread_t th;
    Prod p = {&s, 8ull * 1024 * 1024, 5ull * 1024 * 1024, 0, 1};
    pthread_create(&th, NULL, producer, &p);
    int ok = read_matches(&s, 0, 4 * 1024 * 1024);
    pthread_join(th, NULL);
    CHECK(ok, "data before the cut is readable");
    CHECK(nup_stream_failed(&s), "short transfer against a declared size is reported as failure: %s", s.error);
    uint8_t buf[16];
    CHECK(nup_stream_read(&s, 6ull * 1024 * 1024, buf, sizeof buf) != 0, "read past the received data fails instead of hanging");
    nup_stream_destroy(&s);
}

static void test_abort_unblocks_producer(void) {
    NupStream s;
    nup_stream_init(&s, "abort.nup", 64ull * 1024 * 1024);
    pthread_t th;
    Prod p = {&s, 64ull * 1024 * 1024, 0, 0, 0};
    pthread_create(&th, NULL, producer, &p);
    /* Let the producer fill the ring and block. */
    usleep(300 * 1000);
    nup_stream_fail(&s, "installer failed");
    pthread_join(th, NULL);
    CHECK(p.rc == -1, "producer blocked on a full ring returns an error after the stream fails");
    nup_stream_drain(&s);
    uint8_t b[8] = {0};
    CHECK(nup_stream_write(&s, s.write_pos, b, sizeof b) != 0, "after a failure, later writes return an error so the host stops");
    nup_stream_destroy(&s);
}

static void test_oversize_write(void) {
    NupStream s;
    nup_stream_init(&s, "over.nup", 1024);
    uint8_t b[2048];
    fill(b, 0, sizeof b);
    int rc = nup_stream_write(&s, 0, b, sizeof b);
    nup_stream_finish(&s);
    CHECK(rc != 0 || nup_stream_failed(&s), "more data than the declared size is rejected");
    nup_stream_destroy(&s);
}


static void test_prefetch_past_end_after_unknown_open(void) {
    /* Models nup.c rd(): a NUP opened while the size was still unknown keeps
       n->size = UINT64_MAX, so a small read near EOF prefetches 4 MiB and asks
       past the real end. The exact requested bytes are inside the file. */
    const uint64_t size = 6ull * 1024 * 1024;
    NupStream s;
    nup_stream_init(&s, "prefetch.nup", 0);
    pthread_t th;
    Prod p = {&s, size, 0, 0, 1};
    pthread_create(&th, NULL, producer, &p);
    /* Size becomes known only after the open snapshot. */
    nup_stream_set_size(&s, size);
    uint64_t off = size - 64 * 1024;
    size_t want = 4u * 1024 * 1024;
    uint8_t *buf = malloc(want);
    int past = nup_stream_read(&s, off, buf, want);
    int exact = nup_stream_read(&s, off, buf, 64 * 1024);
    uint8_t *exp = malloc(64 * 1024);
    fill(exp, off, 64 * 1024);
    int match = exact == 0 && memcmp(buf, exp, 64 * 1024) == 0;
    CHECK(past != 0, "prefetch that runs past the declared end is rejected");
    CHECK(match, "the exact bytes before EOF are still readable after that rejected prefetch");
    pthread_join(th, NULL);
    free(buf); free(exp);
    nup_stream_destroy(&s);
}


static void test_pause_resume_and_sha256(void) {
    const size_t total = 2 * 1024 * 1024;
    const size_t split = 1100 * 1024;
    uint8_t *src = malloc(total);
    uint8_t *dst = malloc(total);
    for (size_t i = 0; i < total; ++i) src[i] = (uint8_t)((i * 131 + 17) & 0xFF);

    uint8_t expect_prefix[32], expect_full[32];
    sha256_oneshot(src, split, expect_prefix);
    sha256_oneshot(src, total, expect_full);

    NupStream s;
    nup_stream_init(&s, "resume_game.nup", total);
    CHECK(nup_stream_write(&s, 0, src, split) == 0, "pause/resume: first 55%% write succeeds");
    nup_stream_set_paused(&s, true);
    CHECK(nup_stream_is_paused(&s), "pause/resume: stream enters paused state");

    uint8_t got_prefix[32];
    uint64_t got_bytes = 0;
    nup_stream_get_sha256(&s, got_prefix, &got_bytes);
    CHECK(got_bytes == split && memcmp(got_prefix, expect_prefix, 32) == 0,
          "pause/resume: prefix SHA-256 matches at pause point");

    CHECK(nup_stream_read(&s, 0, dst, 512 * 1024) == 0 && memcmp(dst, src, 512 * 1024) == 0,
          "pause/resume: buffered bytes readable while paused");

    nup_stream_set_paused(&s, false);
    CHECK(!nup_stream_is_paused(&s), "pause/resume: stream unpaused on reconnect");
    CHECK(nup_stream_write(&s, split, src + split, total - split) == 0,
          "pause/resume: resumed write from exact offset succeeds");
    nup_stream_finish(&s);

    CHECK(nup_stream_read(&s, 512 * 1024, dst + 512 * 1024, total - 512 * 1024) == 0 &&
          memcmp(dst, src, total) == 0,
          "pause/resume: full stream bytes match after resume");

    uint8_t got_full[32];
    nup_stream_get_sha256(&s, got_full, &got_bytes);
    CHECK(got_bytes == total && memcmp(got_full, expect_full, 32) == 0,
          "pause/resume: full SHA-256 matches after resume");

    nup_stream_destroy(&s);
    free(src);
    free(dst);
}

static void wr64_le(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static void test_trailer_toc_failfast_without_preload(void) {
    const uint64_t total = 80ull * 1024 * 1024;
    const uint64_t toc_off = total - 4096;
    const uint64_t toc_size = 4096;

    NupStream s;
    nup_stream_init(&s, "IndianaJones.nup", total);

    uint8_t chunk[64 * 1024];
    memset(chunk, 0x55, sizeof(chunk));
    memcpy(chunk, "NUP\x01", 4);
    wr64_le(chunk + 8, toc_off);
    wr64_le(chunk + 0x10, toc_size);

    int rc = nup_stream_write(&s, 0, chunk, sizeof(chunk));
    const char *err = nup_stream_error(&s);
    CHECK(rc != 0 && nup_stream_failed(&s),
          "trailer-TOC without preload fails fast on first chunk");
    CHECK(nup_stream_received(&s) == 0,
          "trailer-TOC fail-fast stops before accepting any bytes (received=%llu)",
          (unsigned long long)nup_stream_received(&s));
    CHECK(err && strstr(err, "end of the file") != NULL,
          "trailer-TOC fail-fast gives clear user message");
    nup_stream_destroy(&s);
}

typedef struct {
    NupStream *s;
    uint64_t total;
    uint64_t toc_off;
    size_t toc_size;
    uint64_t ctrl_off;
    size_t ctrl_size;
    const uint8_t *head;
    const uint8_t *toc;
    const uint8_t *ctrl;
    uint8_t expected_sha[32];
    int rc;
} TrailerProd;

static void *trailer_producer(void *arg) {
    TrailerProd *p = arg;
    const size_t chunk_sz = 1024 * 1024;
    uint8_t *buf = malloc(chunk_sz);
    Sha256Ctx sha;
    sha256_init(&sha);
    uint64_t off = 0;
    p->rc = 0;
    while (off < p->total) {
        size_t n = p->total - off < chunk_sz ? (size_t)(p->total - off) : chunk_sz;
        fill(buf, off, n);
        if (off < 0x80) {
            size_t k = n < (size_t)(0x80 - off) ? n : (size_t)(0x80 - off);
            memcpy(buf, p->head + off, k);
        }
        /* Overlay control record and trailer TOC when the stream reaches them */
        if (off + n > p->ctrl_off && off < p->ctrl_off + p->ctrl_size) {
            uint64_t a = off > p->ctrl_off ? off : p->ctrl_off;
            uint64_t b = off + n < p->ctrl_off + p->ctrl_size ? off + n : p->ctrl_off + p->ctrl_size;
            memcpy(buf + (a - off), p->ctrl + (a - p->ctrl_off), (size_t)(b - a));
        }
        if (off + n > p->toc_off && off < p->toc_off + p->toc_size) {
            uint64_t a = off > p->toc_off ? off : p->toc_off;
            uint64_t b = off + n < p->toc_off + p->toc_size ? off + n : p->toc_off + p->toc_size;
            memcpy(buf + (a - off), p->toc + (a - p->toc_off), (size_t)(b - a));
        }
        sha256_update(&sha, buf, n);
        if (nup_stream_write(p->s, off, buf, n) != 0) {
            p->rc = -1;
            break;
        }
        off += n;
    }
    sha256_final(&sha, p->expected_sha);
    nup_stream_finish(p->s);
    free(buf);
    return NULL;
}

static void test_trailer_toc_preseeded_single_pass(void) {
    /* 70 MiB (> 64 MiB fail-fast threshold) trailer-TOC .nup with:
       - header at 0..0x80
       - code span at 1 MiB..2 MiB
       - RomFS game data at 2 MiB..69 MiB
       - control record at 69.5 MiB..69.5 MiB + 8 KiB
       - TOC at 70 MiB - 16 KiB..70 MiB */
    const uint64_t total = 70ull * 1024 * 1024;
    const size_t toc_size = 16 * 1024;
    const uint64_t toc_off = total - toc_size;
    const size_t ctrl_size = 8 * 1024;
    const uint64_t ctrl_off = 69ull * 1024 * 1024 + 512 * 1024;
    const uint64_t code_off = 1ull * 1024 * 1024;
    const size_t code_size = 1024 * 1024;

    uint8_t head[0x80];
    memset(head, 0, sizeof(head));
    memcpy(head, "NUP\x01", 4);
    wr64_le(head + 8, toc_off);
    wr64_le(head + 0x10, toc_size);

    uint8_t *toc = malloc(toc_size);
    uint8_t *ctrl = malloc(ctrl_size);
    fill(toc, toc_off ^ 0xA5A5A5A5ull, toc_size);
    memcpy(toc, "TOC\x01", 4);
    fill(ctrl, ctrl_off ^ 0x5A5A5A5Aull, ctrl_size);

    NupStream s;
    nup_stream_init(&s, "IndianaJones.nup", total);
    CHECK(nup_stream_preload(&s, toc_off, toc, toc_size), "trailer preload: TOC slice accepted");
    CHECK(nup_stream_preload(&s, ctrl_off, ctrl, ctrl_size), "trailer preload: control slice accepted");

    g_have_span = 1;
    g_span_off = code_off;
    g_span_size = code_size;
    memset(&g_title, 0, sizeof(g_title));

    pthread_t th;
    TrailerProd p = {&s, total, toc_off, toc_size, ctrl_off, ctrl_size, head, toc, ctrl, {0}, 0};
    pthread_create(&th, NULL, trailer_producer, &p);

    /* Simulate convert_plan_stream() -> nup_open #1 */
    uint8_t got_head[0x80];
    uint8_t *got_toc = malloc(toc_size);
    uint8_t *got_ctrl = malloc(ctrl_size);
    int r1 = nup_stream_read(&s, 0, got_head, sizeof(got_head));
    int r2 = nup_stream_read(&s, toc_off, got_toc, toc_size);
    CHECK(r1 == 0 && memcmp(got_head, head, sizeof(head)) == 0,
          "trailer preload: nup_open #1 reads header at byte 0");
    CHECK(r2 == 0 && memcmp(got_toc, toc, toc_size) == 0,
          "trailer preload: nup_open #1 reads trailer TOC from preload without advancing read_pos");
    CHECK(s.read_pos == 0x80,
          "trailer preload: read_pos stays at 0x80 after reading 70 MiB trailer TOC (read_pos=%llu)",
          (unsigned long long)s.read_pos);

    char perr[128] = "";
    CHECK(nup_stream_prepare(&s, (Nup *)1, perr, sizeof(perr)),
          "trailer preload: nup_stream_prepare succeeds at byte 0");

    /* Simulate convert_program() -> nup_open #2 */
    memset(got_head, 0, sizeof(got_head));
    memset(got_toc, 0, toc_size);
    int r3 = nup_stream_read(&s, 0, got_head, sizeof(got_head));
    int r4 = nup_stream_read(&s, toc_off, got_toc, toc_size);
    int r5 = nup_stream_read(&s, ctrl_off, got_ctrl, ctrl_size);
    CHECK(r3 == 0 && memcmp(got_head, head, sizeof(head)) == 0 &&
          r4 == 0 && memcmp(got_toc, toc, toc_size) == 0 &&
          r5 == 0 && memcmp(got_ctrl, ctrl, ctrl_size) == 0,
          "trailer preload: nup_open #2 + control record read succeed at byte 0");

    /* Stream RomFS forward from 2 MiB to 69 MiB (code span at 1..2 MiB gets spilled!) */
    int romfs_ok = 1;
    for (uint64_t off = 2ull * 1024 * 1024; off < 69ull * 1024 * 1024; off += 4ull * 1024 * 1024) {
        size_t len = (off + 4ull * 1024 * 1024 <= 69ull * 1024 * 1024)
                         ? (4u * 1024 * 1024)
                         : (size_t)(69ull * 1024 * 1024 - off);
        if (!read_matches(&s, off, len)) {
            romfs_ok = 0;
            break;
        }
    }
    CHECK(romfs_ok, "trailer preload: single-pass RomFS read (2 MiB..69 MiB) succeeds with zero backward-read errors");

    /* Now read the code span backward from spill (after RomFS finished!) */
    CHECK(read_matches(&s, code_off, code_size),
          "trailer preload: backward read of ExeFS code span served cleanly from spill");

    /* Drain remaining trailer bytes so producer finishes and SHA-256 covers full 70 MiB */
    nup_stream_drain(&s);
    pthread_join(th, NULL);

    CHECK(p.rc == 0 && !nup_stream_failed(&s),
          "trailer preload: producer completed cleanly (rc=%d, err=%s)",
          p.rc, nup_stream_error(&s) ? nup_stream_error(&s) : "none");

    uint8_t got_sha[32];
    uint64_t hashed = 0;
    nup_stream_get_sha256(&s, got_sha, &hashed);
    CHECK(hashed == total && memcmp(got_sha, p.expected_sha, 32) == 0,
          "trailer preload: full 70 MiB SHA-256 matches exactly");

    g_have_span = 0;
    free(got_toc);
    free(got_ctrl);
    free(toc);
    free(ctrl);
    nup_stream_destroy(&s);
}


static void test_sw1_256_preload_slices(void) {
    NupStream s;
    nup_stream_init(&s, "SuperGame.xci", 128ull * 1024 * 1024);
    CHECK(s.non_nup == true, "sw1: .xci auto-detected as non_nup");

    uint8_t buf[64];
    int accepted = 0;
    for (uint32_t i = 0; i < 200; i++) {
        memset(buf, (int)(i & 0xFF), sizeof(buf));
        if (nup_stream_preload(&s, (uint64_t)i * 4096ull, buf, sizeof(buf))) accepted++;
    }
    CHECK(accepted == 200, "sw1: 200 preload slices accepted (exceeds legacy 16-slice limit)");

    uint8_t got[64];
    int all_ok = 1;
    for (uint32_t i = 0; i < 200; i++) {
        if (nup_stream_read(&s, (uint64_t)i * 4096ull, got, sizeof(got)) != 0 || got[0] != (uint8_t)(i & 0xFF)) {
            all_ok = 0;
            break;
        }
    }
    CHECK(all_ok, "sw1: all 200 preload slices read back accurately at byte 0");
    nup_stream_destroy(&s);
}

static void test_sw1_failfast_unpreloaded_metadata(void) {
    const uint64_t total = 80ull * 1024 * 1024;
    NupStream s;
    nup_stream_init(&s, "BigGame.nsp", total);
    CHECK(s.non_nup == true, "sw1 failfast: .nsp auto-detected as non_nup");

    /* Producer feeds first 64 KiB (PFS0 header, not NUP\x01) */
    uint8_t pfs[64 * 1024];
    memset(pfs, 0, sizeof(pfs));
    memcpy(pfs, "PFS0", 4);
    CHECK(nup_stream_write(&s, 0, pfs, sizeof(pfs)) == 0,
          "sw1 failfast: PFS0 header write accepted without NUP\x01 check");

    /* Consumer attempts unpreloaded jump past 64 MiB while !prepared -> must fail fast */
    uint8_t tmp[64];
    int rc = nup_stream_read(&s, 72ull * 1024 * 1024, tmp, sizeof(tmp));
    const char *err = nup_stream_error(&s);
    CHECK(rc != 0 && nup_stream_failed(&s), "sw1 failfast: unpreloaded jump > 64 MiB fails fast");
    CHECK(err && strstr(err, "Switch 1") != NULL && strstr(err, "OunceVault MTP") != NULL,
          "sw1 failfast: error message mentions Switch 1 and OunceVault MTP companion");
    nup_stream_destroy(&s);
}

static void test_sw1_offset_sorted_forward_stream(void) {
    const uint64_t total = 72ull * 1024 * 1024;
    const uint64_t tail_off = 70ull * 1024 * 1024;
    const size_t tail_sz = 4096;

    uint8_t tail_meta[4096];
    fill(tail_meta, tail_off, tail_sz);

    NupStream s;
    nup_stream_init(&s, "Zelda.nsz", total);
    CHECK(nup_stream_preload(&s, tail_off, tail_meta, tail_sz), "sw1 forward: tail CNMT preload accepted");

    pthread_t th;
    Prod p = {&s, total, 0, 0, 1};
    pthread_create(&th, NULL, producer, &p);

    /* Read preloaded tail CNMT at byte 0 without advancing read_pos */
    uint8_t got_tail[4096];
    CHECK(nup_stream_read(&s, tail_off, got_tail, tail_sz) == 0 && memcmp(got_tail, tail_meta, tail_sz) == 0,
          "sw1 forward: tail CNMT served from preload at byte 0");

    /* Mark stream prepared (just like sw1_stream_on_prepared after pkg_open) */
    nup_stream_mark_prepared(&s);
    CHECK(s.prepared == true, "sw1 forward: nup_stream_mark_prepared sets prepared=true");

    /* Read sorted NCA offsets forward across >64 MiB jump */
    CHECK(read_matches(&s, 0x1000, 64 * 1024), "sw1 forward: NCA #1 at 0x1000 matches");
    CHECK(read_matches(&s, 68ull * 1024 * 1024, 1024 * 1024), "sw1 forward: NCA #2 at 68 MiB matches after prepared skip");

    nup_stream_drain(&s);
    pthread_join(th, NULL);
    CHECK(p.rc == 0 && !nup_stream_failed(&s), "sw1 forward: producer finished cleanly");
    nup_stream_destroy(&s);
}

int main(void) {
    test_unknown_then_large_declared();
    test_over_1gib_sequential_and_backward();
    test_truncated();
    test_abort_unblocks_producer();
    test_oversize_write();
    test_prefetch_past_end_after_unknown_open();
    test_pause_resume_and_sha256();
    test_trailer_toc_failfast_without_preload();
    test_trailer_toc_preseeded_single_pass();
    test_sw1_256_preload_slices();
    test_sw1_failfast_unpreloaded_metadata();
    test_sw1_offset_sorted_forward_stream();
    printf(fails ? "FAILED %d\n" : "ALL PASSED\n", fails);
    return fails ? 1 : 0;
}
