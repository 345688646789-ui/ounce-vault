// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#ifdef __SWITCH__
#include <switch.h>
#else
#include <pthread.h>
typedef pthread_mutex_t Mutex;
typedef pthread_cond_t CondVar;
#endif
#include <stdio.h>
#include "../../vendor/sha256.h"
#include "nup.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef NUP_STREAM_RING_SIZE
#define NUP_STREAM_RING_SIZE (16u * 1024 * 1024)
#endif
#ifndef NUP_STREAM_HISTORY_SIZE
#define NUP_STREAM_HISTORY_SIZE (8u * 1024 * 1024)
#endif
#define NUP_STREAM_TOC_MAX (64u * 1024 * 1024)
/* A forward skip larger than this is not copied wholesale (it would be a seek
   over game data). Code/control ranges inside such a skip are still saved. */
#define NUP_STREAM_SPILL_SKIP_MAX (1ull * 1024 * 1024 * 1024)
/* Hard cap on the temporary spill file. */
#define NUP_STREAM_SPILL_MAX (1ull * 1024 * 1024 * 1024)
#define NUP_STREAM_PREFIX_MAX (256ull * 1024 * 1024)
#define NUP_STREAM_PRELOAD_MAX_SLICES 256u
#define NUP_STREAM_PRELOAD_MAX_BYTES (64u * 1024 * 1024)
#ifndef NUP_STREAM_TRAILER_FAILFAST_OFF
#define NUP_STREAM_TRAILER_FAILFAST_OFF (64ull * 1024 * 1024)
#endif

typedef struct {
    uint64_t off;
    size_t len;
    uint8_t *data;
} NupStreamPreload;

/* A byte range of the .nup (an ExeFS file or a control record) that the converter
   may read again after the stream has moved past it. Such ranges are copied to the
   spill file when they leave the ring; they are never cached in RAM. */
typedef struct {
    uint64_t off, size;
} NupStreamSpan;

typedef struct {
    uint64_t off, len, tmp_off;
} NupStreamSpillRange;

typedef struct NupStream {
    Mutex mutex;
    CondVar cv;
    char name[160];
    uint64_t size, write_pos, read_pos;
    uint8_t *ring;
    uint8_t *history;
    size_t history_head, history_len;
    uint64_t history_start;
    uint8_t *toc_data;
    size_t toc_size, toc_filled;
    uint8_t head[0x80];
    size_t head_filled;
    size_t ring_head, ring_used;
    NupStreamSpan *spans;
    size_t span_count;
    bool prepared, eof, failed, consumer_done;
    char error[200];
    FILE *spill;
    char spill_path[160];
    NupStreamSpillRange *spill_ranges;
    size_t spill_count, spill_cap;
    uint64_t spill_bytes;
    bool spill_disabled;
    bool seen_skip;
    /* False until the transport reports the real object size. While false, size
       is only an upper bound and reads are limited by the bytes received / EOF. */
    bool size_known;
    /* True while a forward jump longer than NUP_STREAM_SPILL_SKIP_MAX is in progress. */
    bool long_skip;
    Sha256Ctx sha_ctx;
    uint64_t sha_bytes;
    bool paused;
    NupStreamPreload *preloads;
    size_t preload_count;
    size_t preload_bytes;
    bool header_checked;
    bool non_nup;
} NupStream;

/* Unknown object size: no bound until the size is declared or the transfer ends. */
#define NUP_STREAM_SIZE_UNKNOWN UINT64_MAX

void nup_stream_init(NupStream *s, const char *name, uint64_t size);
void nup_stream_destroy(NupStream *s);
bool nup_stream_prepare(NupStream *s, Nup *n, char *err, size_t errn);
int nup_stream_read(void *user, uint64_t off, void *buf, size_t n);
int nup_stream_write(NupStream *s, uint64_t off, const void *buf, size_t n);
void nup_stream_finish(NupStream *s);
void nup_stream_fail(NupStream *s, const char *reason);
bool nup_stream_is_ready(const NupStream *s);
uint64_t nup_stream_received(const NupStream *s);
const char *nup_stream_error(const NupStream *s);
void nup_stream_drain(NupStream *s);
uint64_t nup_stream_size(NupStream *s);
void nup_stream_cleanup_stale(void);
/* Records the exact object size declared by the host (0 = unknown). */
void nup_stream_set_size(NupStream *s, uint64_t size);
bool nup_stream_failed(NupStream *s);
void nup_stream_get_sha256(NupStream *s, uint8_t out_hash[32], uint64_t *out_bytes);
void nup_stream_set_paused(NupStream *s, bool paused);
bool nup_stream_is_paused(NupStream *s);
/* Pre-seed an arbitrary byte slice (e.g. a trailer/footer TOC) so nup_stream_read()
   can serve it immediately at byte 0 without advancing read_pos. */
bool nup_stream_preload(NupStream *s, uint64_t off, const void *data, size_t len);
/* Mark stream as a non-.nup container (e.g. Switch 1 .nsp/.nsz/.xci/.xcz). */
void nup_stream_set_non_nup(NupStream *s, bool non_nup);
/* Mark stream as prepared once metadata parsing is complete so large forward skips are allowed. */
void nup_stream_mark_prepared(NupStream *s);

#ifdef __cplusplus
}
#endif
