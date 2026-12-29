#define _FILE_OFFSET_BITS 64
#define _POSIX_C_SOURCE 200809L
// SPDX-License-Identifier: GPL-2.0-only
#include "nup_stream.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

void app_log(const char *fmt, ...);

#ifndef __SWITCH__
static void mutexInit(Mutex *m) { pthread_mutex_init(m, NULL); }
static void mutexLock(Mutex *m) { pthread_mutex_lock(m); }
static void mutexUnlock(Mutex *m) { pthread_mutex_unlock(m); }
static void condvarInit(CondVar *c) { pthread_cond_init(c, NULL); }
static void condvarWait(CondVar *c, Mutex *m) { pthread_cond_wait(c, m); }
static void condvarWakeAll(CondVar *c) { pthread_cond_broadcast(c); }
#endif

#ifndef NUP_STREAM_SPILL_PATH
#ifdef __SWITCH__
#define NUP_STREAM_SPILL_PATH "user:/project_spider/.ov_nup_stream.tmp"
#define NUP_STREAM_SPILL_FALLBACK "sdmc:/switch/ouncevault/.ov_nup_stream.tmp"
#else
#define NUP_STREAM_SPILL_PATH "/tmp/ov_nup_stream.tmp"
#define NUP_STREAM_SPILL_FALLBACK "/tmp/ov_nup_stream_sd.tmp"
#endif
#endif

static void wake(NupStream *s) { condvarWakeAll(&s->cv); }

static void spill_close_delete(NupStream *s) {
    if (s->spill) {
        fclose(s->spill);
        s->spill = NULL;
    }
    if (s->spill_path[0]) {
        remove(s->spill_path);
        s->spill_path[0] = 0;
    }
    free(s->spill_ranges);
    s->spill_ranges = NULL;
    s->spill_count = s->spill_cap = 0;
    s->spill_bytes = 0;
}

void nup_stream_cleanup_stale(void) {
    remove(NUP_STREAM_SPILL_PATH);
#ifdef NUP_STREAM_SPILL_FALLBACK
    remove(NUP_STREAM_SPILL_FALLBACK);
#endif
}

void nup_stream_init(NupStream *s, const char *name, uint64_t size) {
    memset(s, 0, sizeof(*s));
    mutexInit(&s->mutex);
    condvarInit(&s->cv);
    sha256_init(&s->sha_ctx);
    s->sha_bytes = 0;
    s->paused = false;
    snprintf(s->name, sizeof(s->name), "%s", name ? name : "stream.nup");
    {
        const char *dot = strrchr(s->name, '.');
        if (dot && (strcasecmp(dot, ".nsp") == 0 || strcasecmp(dot, ".nsz") == 0 ||
                    strcasecmp(dot, ".xci") == 0 || strcasecmp(dot, ".xcz") == 0)) {
            s->non_nup = true;
        }
    }
    s->size_known = size != 0 && size != NUP_STREAM_SIZE_UNKNOWN;
    s->size = s->size_known ? size : NUP_STREAM_SIZE_UNKNOWN;
    nup_stream_cleanup_stale();
    s->ring = malloc(NUP_STREAM_RING_SIZE);
    s->history = malloc(NUP_STREAM_HISTORY_SIZE);
    if (!s->ring || !s->history) nup_stream_fail(s, "Not enough memory for the NUP stream buffer.");
}

void nup_stream_destroy(NupStream *s) {
    if (!s) return;
    spill_close_delete(s);
    free(s->ring);
    free(s->history);
    free(s->toc_data);
    free(s->spans);
    if (s->preloads) {
        for (size_t i = 0; i < s->preload_count; i++) free(s->preloads[i].data);
        free(s->preloads);
    }
    memset(s, 0, sizeof(*s));
}

static void fail_locked(NupStream *s, const char *reason) {
    if (!s->error[0]) snprintf(s->error, sizeof(s->error), "%s", reason ? reason : "NUP stream failed.");
    s->failed = true;
    s->eof = true;
    wake(s);
}

void nup_stream_fail(NupStream *s, const char *reason) {
    mutexLock(&s->mutex);
    fail_locked(s, reason);
    mutexUnlock(&s->mutex);
}

void nup_stream_set_size(NupStream *s, uint64_t size) {
    if (!s || !size || size == NUP_STREAM_SIZE_UNKNOWN) return;
    mutexLock(&s->mutex);
    if (s->write_pos > size) {
        fail_locked(s, "The NUP transport sent more data than the declared file size.");
    } else {
        s->size = size;
        s->size_known = true;
    }
    wake(s);
    mutexUnlock(&s->mutex);
}

void nup_stream_finish(NupStream *s) {
    mutexLock(&s->mutex);
    s->eof = true;
    if (!s->size_known) {
        /* The host never declared a size: the transfer length is the file size. */
        s->size = s->write_pos;
        s->size_known = true;
    } else if (s->write_pos != s->size && !s->failed) {
        if (!s->error[0])
            snprintf(s->error, sizeof(s->error), "The NUP ended at %llu of %llu bytes.",
                     (unsigned long long)s->write_pos, (unsigned long long)s->size);
        s->failed = true;
    }
    wake(s);
    mutexUnlock(&s->mutex);
}

static bool spill_open(NupStream *s) {
    if (s->spill) return true;
    if (s->spill_disabled) return false;
    s->spill = fopen(NUP_STREAM_SPILL_PATH, "w+b");
    if (s->spill) {
        snprintf(s->spill_path, sizeof(s->spill_path), "%s", NUP_STREAM_SPILL_PATH);
        return true;
    }
#ifdef NUP_STREAM_SPILL_FALLBACK
    s->spill = fopen(NUP_STREAM_SPILL_FALLBACK, "w+b");
    if (s->spill) {
        snprintf(s->spill_path, sizeof(s->spill_path), "%s", NUP_STREAM_SPILL_FALLBACK);
        app_log("MTP stream: spill cache fell back to %s", s->spill_path);
        return true;
    }
#endif
    s->spill_disabled = true;
    app_log("MTP stream: could not create the temporary spill cache");
    return false;
}

static bool spill_add_range(NupStream *s, uint64_t off, uint64_t len, uint64_t tmp_off) {
    if (!len) return true;
    if (s->spill_count) {
        NupStreamSpillRange *last = &s->spill_ranges[s->spill_count - 1];
        if (last->off + last->len == off && last->tmp_off + last->len == tmp_off) {
            last->len += len;
            return true;
        }
    }
    if (s->spill_count == s->spill_cap) {
        size_t cap = s->spill_cap ? s->spill_cap * 2 : 16;
        NupStreamSpillRange *n = realloc(s->spill_ranges, cap * sizeof(*n));
        if (!n) return false;
        s->spill_ranges = n;
        s->spill_cap = cap;
    }
    s->spill_ranges[s->spill_count++] = (NupStreamSpillRange){off, len, tmp_off};
    return true;
}

static void ring_copy_out(NupStream *s, uint64_t off, uint8_t *dst, size_t n) {
    size_t ring_at = (size_t)((s->ring_head + (off - s->read_pos)) % NUP_STREAM_RING_SIZE);
    size_t first = n < NUP_STREAM_RING_SIZE - ring_at ? n : NUP_STREAM_RING_SIZE - ring_at;
    memcpy(dst, s->ring + ring_at, first);
    if (n > first) memcpy(dst + first, s->ring, n - first);
}

/* Save [off, off+n) which is currently in the ring, before it is dropped. */
static void spill_save(NupStream *s, uint64_t off, size_t n) {
    if (!n || s->spill_disabled) return;
    if (s->spill_bytes + n > NUP_STREAM_SPILL_MAX) {
        app_log("MTP stream: spill cache reached its %llu-byte cap; later backward reads may fail",
                (unsigned long long)NUP_STREAM_SPILL_MAX);
        return;
    }
    if (!spill_open(s)) return;
    const size_t chunk_sz = 256 * 1024;
    uint8_t *buf = malloc(chunk_sz);
    if (!buf) {
        app_log("MTP stream: not enough memory to spill stream bytes");
        return;
    }
    // Seek once, then write sequentially in large chunks (no per-chunk seek).
    uint64_t start_off = s->spill_bytes;
    if (fseeko(s->spill, (off_t)start_off, SEEK_SET) != 0) {
        free(buf);
        app_log("MTP stream: seeking the spill cache failed");
        s->spill_disabled = true;
        return;
    }
    size_t done = 0;
    while (done < n) {
        size_t take = n - done < chunk_sz ? n - done : chunk_sz;
        ring_copy_out(s, off + done, buf, take);
        if (fwrite(buf, 1, take, s->spill) != take) {
            free(buf);
            app_log("MTP stream: writing the spill cache failed");
            s->spill_disabled = true;
            return;
        }
        done += take;
    }
    free(buf);
    if (!spill_add_range(s, off, n, start_off)) {
        app_log("MTP stream: not enough memory for the spill index");
        return;
    }
    s->spill_bytes += n;
}

static bool overlaps_span(NupStream *s, uint64_t off, uint64_t end) {
    for (size_t i = 0; i < s->span_count; i++) {
        NupStreamSpan *sp = &s->spans[i];
        if (!sp->size) continue;
        if (off < sp->off + sp->size && end > sp->off) return true;
    }
    return false;
}

/* Bytes [from, to) are about to leave the ring. Save skipped gaps and any
   registered code/control ranges so a later backward read can be served. */
static void spill_leaving(NupStream *s, uint64_t from, uint64_t to, bool skipped) {
    if (to <= from || s->spill_disabled) return;
    uint64_t len = to - from;
    if (skipped && len <= NUP_STREAM_SPILL_SKIP_MAX) {
        spill_save(s, from, (size_t)len);
        s->seen_skip = true;
        return;
    }
    if (skipped) s->seen_skip = true;
    /* Header/TOC bytes are consumed before the jump to RomFS. Keep that
       prefix, but stop once a forward skip has happened so RomFS itself
       is not written to the spill file. */
    if (!skipped && !s->seen_skip && from < NUP_STREAM_PREFIX_MAX) {
        uint64_t end = to < NUP_STREAM_PREFIX_MAX ? to : NUP_STREAM_PREFIX_MAX;
        if (end > from) spill_save(s, from, (size_t)(end - from));
        if (to <= NUP_STREAM_PREFIX_MAX) return;
    }
    if (!s->span_count || !overlaps_span(s, from, to)) return;
    /* Save only the span intersections, merged when adjacent. */
    uint64_t cursor = from;
    while (cursor < to) {
        uint64_t best = to, best_end = 0;
        bool found = false;
        for (size_t i = 0; i < s->span_count; i++) {
            NupStreamSpan *sp = &s->spans[i];
            uint64_t a = sp->off > cursor ? sp->off : cursor;
            uint64_t b = sp->off + sp->size < to ? sp->off + sp->size : to;
            if (!sp->size || a >= b) continue;
            if (!found || a < best) {
                best = a;
                best_end = b;
                found = true;
            } else if (a == best && b > best_end) {
                best_end = b;
            }
        }
        if (!found) break;
        /* extend through overlapping/adjacent spans */
        bool grew = true;
        while (grew) {
            grew = false;
            for (size_t i = 0; i < s->span_count; i++) {
                NupStreamSpan *sp = &s->spans[i];
                if (!sp->size) continue;
                uint64_t a = sp->off, b = sp->off + sp->size;
                /* Clamp to the range being dropped before comparing. Otherwise a span
                   that ends after `to` kept setting best_end = to without growing it,
                   and this loop spun forever while holding the stream mutex (freeze). */
                uint64_t nb = b < to ? b : to;
                if (a <= best_end && nb > best_end && a < to) {
                    best_end = nb;
                    grew = true;
                }
            }
        }
        spill_save(s, best, (size_t)(best_end - best));
        cursor = best_end;
    }
}

static bool prepare_span(NupStream *s, size_t index, uint64_t off, uint64_t size) {
    NupStreamSpan *sp = &s->spans[index];
    sp->off = off;
    sp->size = size;
    return true;
}

bool nup_stream_prepare(NupStream *s, Nup *n, char *err, size_t errn) {
    if (!s || !n) return false;
    mutexLock(&s->mutex);
    if (s->prepared) { mutexUnlock(&s->mutex); return true; }
    const NupTitle *t = nup_newest(n), *base = nup_base(n);
    size_t count = t ? nup_exefs_span_count(n, t) : 0;
    size_t records = 0;
    if (t && t->record_size) records++;
    if (base && base != t && base->record_size) records++;
    s->spans = calloc(count + records ? count + records : 1, sizeof(*s->spans));
    if (!s->spans) {
        snprintf(err, errn, "Not enough memory for the NUP stream index.");
        mutexUnlock(&s->mutex);
        return false;
    }
    s->span_count = count + records;
    bool ok = true;
    for (size_t i = 0; i < count && ok; i++) {
        uint64_t off = 0, stored = 0;
        if (!nup_exefs_span(n, t, i, &off, &stored)) {
            snprintf(err, errn, "The NUP's code index is damaged.");
            ok = false;
            break;
        }
        ok = prepare_span(s, i, off, stored);
    }
    size_t at = count;
    if (ok && t && t->record_size) ok = prepare_span(s, at++, t->record_offset, t->record_size);
    if (ok && base && base != t && base->record_size) ok = prepare_span(s, at++, base->record_offset, base->record_size);
    if (ok) {
        s->prepared = true;
        app_log("MTP stream: tracking %zu code/control range(s) for backward reads", s->span_count);
    }
    mutexUnlock(&s->mutex);
    return ok;
}

static void drop_locked(NupStream *s, uint64_t to, bool skipped) {
    if (to > s->read_pos) spill_leaving(s, s->read_pos, to, skipped);
    uint64_t take = to - s->read_pos;
    s->ring_head = (s->ring_head + (size_t)take) % NUP_STREAM_RING_SIZE;
    s->ring_used -= (size_t)take;
    s->read_pos = to;
}

static uint64_t stream_rd64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v |= (uint64_t)p[i] << (8 * i);
    return v;
}

static bool preload_read_locked(const NupStream *s, uint64_t off, void *buf, size_t n) {
    if (!s || !s->preload_count || !n) return false;
    size_t done = 0;
    while (done < n) {
        uint64_t cur = off + done;
        const NupStreamPreload *hit = NULL;
        for (size_t i = 0; i < s->preload_count; i++) {
            const NupStreamPreload *p = &s->preloads[i];
            if (cur >= p->off && cur < p->off + p->len) {
                hit = p;
                break;
            }
        }
        if (!hit) return false;
        uint64_t avail = (hit->off + hit->len) - cur;
        size_t take = (n - done < avail) ? (n - done) : (size_t)avail;
        if (buf) memcpy((uint8_t *)buf + done, hit->data + (cur - hit->off), take);
        done += take;
    }
    return true;
}

static bool preload_covers_locked(const NupStream *s, uint64_t off, uint64_t len) {
    if (!len || len > NUP_STREAM_PRELOAD_MAX_BYTES) return false;
    return preload_read_locked(s, off, NULL, (size_t)len);
}

static void check_trailer_failfast_locked(NupStream *s) {
    if (s->non_nup || s->header_checked || s->head_filled < 0x18 || s->failed) return;
    s->header_checked = true;
    if (memcmp(s->head, "NUP\x01", 4) != 0) return;
    uint64_t toc_off = stream_rd64(s->head + 8);
    uint64_t toc_bytes = stream_rd64(s->head + 0x10);
    if (toc_off > NUP_STREAM_TRAILER_FAILFAST_OFF && toc_bytes >= 0x30) {
        if (!preload_covers_locked(s, toc_off, toc_bytes)) {
            app_log("MTP stream: trailer-TOC .nup detected (toc_off=%llu, toc_size=%llu) without pre-seeded trailer; failing fast",
                    (unsigned long long)toc_off, (unsigned long long)toc_bytes);
            fail_locked(s, "This .nup has its file table at the end of the file. Stream it with the OunceVault MTP companion app, or copy it to the SD card and install from there.");
        }
    }
}

bool nup_stream_preload(NupStream *s, uint64_t off, const void *data, size_t len) {
    if (!s || !data || !len) return false;
    mutexLock(&s->mutex);
    if (s->preload_count >= NUP_STREAM_PRELOAD_MAX_SLICES ||
        len > NUP_STREAM_PRELOAD_MAX_BYTES ||
        s->preload_bytes > NUP_STREAM_PRELOAD_MAX_BYTES - len) {
        mutexUnlock(&s->mutex);
        return false;
    }
    uint8_t *copy = malloc(len);
    if (!copy) {
        mutexUnlock(&s->mutex);
        return false;
    }
    memcpy(copy, data, len);
    NupStreamPreload *next = realloc(s->preloads, (s->preload_count + 1) * sizeof(*next));
    if (!next) {
        free(copy);
        mutexUnlock(&s->mutex);
        return false;
    }
    s->preloads = next;
    s->preloads[s->preload_count].off = off;
    s->preloads[s->preload_count].len = len;
    s->preloads[s->preload_count].data = copy;
    s->preload_count++;
    s->preload_bytes += len;
    mutexUnlock(&s->mutex);
    return true;
}

static void cache_toc(NupStream *s, uint64_t off, const void *buf, size_t n) {
    if (off < 0x80) {
        size_t take = n < 0x80 - off ? n : (size_t)(0x80 - off);
        memcpy(s->head + off, buf, take);
        if (off + take > s->head_filled) s->head_filled = (size_t)(off + take);
    }
    if (s->non_nup) return;
    if (false) {
        size_t take = n < 0x80 - off ? n : (size_t)(0x80 - off);
        memcpy(s->head + off, buf, take);
        if (off + take > s->head_filled) s->head_filled = (size_t)(off + take);
    }
    if (!s->toc_data && s->head_filled >= 0x18) {
        uint64_t toc_off = stream_rd64(s->head + 8), toc_bytes = stream_rd64(s->head + 0x10);
        if (toc_off == 0x80 && toc_bytes && toc_bytes <= s->size - toc_off && toc_off + toc_bytes <= NUP_STREAM_TOC_MAX) {
            s->toc_size = (size_t)(toc_off + toc_bytes);
            s->toc_data = malloc(s->toc_size);
            if (s->toc_data) memcpy(s->toc_data, s->head, s->head_filled < s->toc_size ? s->head_filled : s->toc_size);
        }
    }
    if (s->toc_data && off < s->toc_size) {
        size_t take = n < s->toc_size - off ? n : s->toc_size - (size_t)off;
        memcpy(s->toc_data + off, buf, take);
        if (off + take > s->toc_filled) s->toc_filled = (size_t)(off + take);
    }
}

static size_t history_read(NupStream *s, uint64_t off, void *buf, size_t n) {
    if (!s->history_len || off < s->history_start || off >= s->history_start + s->history_len || off >= s->read_pos) return 0;
    uint64_t available64 = s->history_start + s->history_len - off;
    size_t take = n;
    if (available64 < take) take = (size_t)available64;
    if (s->read_pos - off < take) take = (size_t)(s->read_pos - off);
    if (!take) return 0;
    size_t at = (size_t)((s->history_head + (off - s->history_start)) % NUP_STREAM_HISTORY_SIZE);
    size_t first = take < NUP_STREAM_HISTORY_SIZE - at ? take : NUP_STREAM_HISTORY_SIZE - at;
    memcpy(buf, s->history + at, first);
    if (take > first) memcpy((uint8_t *)buf + first, s->history, take - first);
    return take;
}

static void history_push(NupStream *s, uint64_t off, const void *buf, size_t n) {
    if (!s->history || !n) return;
    if (n >= NUP_STREAM_HISTORY_SIZE) {
        s->history_start = off + n - NUP_STREAM_HISTORY_SIZE;
        s->history_head = 0;
        s->history_len = NUP_STREAM_HISTORY_SIZE;
        memcpy(s->history, (const uint8_t *)buf + n - NUP_STREAM_HISTORY_SIZE, NUP_STREAM_HISTORY_SIZE);
        return;
    }
    if (!s->history_len || off != s->history_start + s->history_len) {
        s->history_start = off;
        s->history_head = 0;
        s->history_len = 0;
    }
    size_t overflow = s->history_len + n > NUP_STREAM_HISTORY_SIZE ? s->history_len + n - NUP_STREAM_HISTORY_SIZE : 0;
    if (overflow) {
        s->history_head = (s->history_head + overflow) % NUP_STREAM_HISTORY_SIZE;
        s->history_start += overflow;
        s->history_len -= overflow;
    }
    size_t at = (s->history_head + s->history_len) % NUP_STREAM_HISTORY_SIZE;
    size_t first = n < NUP_STREAM_HISTORY_SIZE - at ? n : NUP_STREAM_HISTORY_SIZE - at;
    memcpy(s->history + at, buf, first);
    if (n > first) memcpy(s->history, (const uint8_t *)buf + first, n - first);
    s->history_len += n;
}

static const NupStreamSpillRange *spill_find(NupStream *s, uint64_t off) {
    for (size_t i = 0; i < s->spill_count; i++) {
        const NupStreamSpillRange *r = &s->spill_ranges[i];
        if (off >= r->off && off < r->off + r->len) return r;
    }
    return NULL;
}

/* Copy as much of [off, off+n) as the spill file holds, stopping at the first gap.
   Returns bytes copied from the start. */
static size_t spill_read(NupStream *s, uint64_t off, void *buf, size_t n) {
    size_t done = 0;
    if (!s->spill || !n) return 0;
    if (fflush(s->spill) != 0) return 0;
    while (done < n) {
        const NupStreamSpillRange *r = spill_find(s, off + done);
        if (!r) break;
        uint64_t avail = r->off + r->len - (off + done);
        size_t take = n - done < avail ? n - done : (size_t)avail;
        uint64_t tmp = r->tmp_off + ((off + done) - r->off);
        if (take > 2u * 1024 * 1024) take = 2u * 1024 * 1024;
        if (fseeko(s->spill, (off_t)tmp, SEEK_SET) != 0) break;
        if (fread((uint8_t *)buf + done, 1, take, s->spill) != take) break;
        done += take;
    }
    return done;
}

int nup_stream_read(void *user, uint64_t off, void *buf, size_t n) {
    NupStream *s = user;
    if (!s) return -1;
    mutexLock(&s->mutex);
    /* Overflow-safe bound check against the (possibly not yet known) size. */
    if (off > s->size || n > s->size - off) {
        app_log("MTP stream: read past end off=%llu len=%zu size=%llu known=%d write=%llu read=%llu spill=%llu",
                (unsigned long long)off, n, (unsigned long long)s->size, s->size_known,
                (unsigned long long)s->write_pos, (unsigned long long)s->read_pos,
                (unsigned long long)s->spill_bytes);
        mutexUnlock(&s->mutex);
        return -1;
    }
    if (s->toc_data && off + n <= s->toc_filled) {
        memcpy(buf, s->toc_data + off, n);
        mutexUnlock(&s->mutex);
        return 0;
    }
    if (off < 0x80 && n <= 0x80 - off && off + n <= s->head_filled) {
        memcpy(buf, s->head + off, n);
        mutexUnlock(&s->mutex);
        return 0;
    }
    if (preload_read_locked(s, off, buf, n)) {
        mutexUnlock(&s->mutex);
        return 0;
    }
    if (off < s->read_pos) {
        size_t prefix = history_read(s, off, buf, n);
        if (prefix == n) {
            mutexUnlock(&s->mutex);
            return 0;
        }
        if (prefix) {
            off += prefix;
            buf = (uint8_t *)buf + prefix;
            n -= prefix;
        }
        if (off < s->read_pos) {
            uint64_t behind = s->read_pos - off;
            size_t want = n < behind ? n : (size_t)behind;
            size_t got = spill_read(s, off, buf, want);
            if (got == n) {
                mutexUnlock(&s->mutex);
                return 0;
            }
            if (got) {
                off += got;
                buf = (uint8_t *)buf + got;
                n -= got;
            }
        }
    }
    if (off < s->read_pos) {
            char backward[220];
            snprintf(backward, sizeof(backward), "The NUP converter asked for an uncached backward read (off=%llu, read=%llu, len=%zu); the stream was stopped instead of risking corrupt output.",
                     (unsigned long long)off, (unsigned long long)s->read_pos, n);
            app_log("MTP stream: %s", backward);
            fail_locked(s, "This .nup's files are in an order that can't be installed while it arrives. Copy it to the "
                           "SD card and convert it there.");
        } else {
            size_t done = 0;
            while (done < n && !s->failed) {
                uint64_t target = off + done;
                while (s->read_pos < target && !s->failed) {
                    uint64_t skip_to = target < s->write_pos ? target : s->write_pos;
                    /* A long forward jump arrives as many small drops (the ring holds at
                       most 16 MiB), so judge the whole jump, not each drop: otherwise a
                       jump over 1 GiB of game data was still copied into the spill file. */
                    /* Judge the jump by the distance it started with. The remaining
                       distance shrinks as data arrives, so a jump that began larger
                       than the limit would otherwise start being copied wholesale. */
                    if (!s->prepared && target - s->read_pos > NUP_STREAM_TRAILER_FAILFAST_OFF) {
                        app_log("MTP stream: unpreloaded metadata jump (off=%llu, read=%llu, len=%zu); failing fast",
                                (unsigned long long)target, (unsigned long long)s->read_pos, n);
                        if (s->non_nup) {
                            fail_locked(s, "This Switch 1 game has metadata near the end of the file. Stream it with the OunceVault MTP companion app, or copy it to user:/project_spider/ and install from the Games tab.");
                        } else {
                            fail_locked(s, "This .nup has its file table at the end of the file. Stream it with the OunceVault MTP companion app, or copy it to the SD card and install from there.");
                        }
                        break;
                    }
                    if (target - s->read_pos > NUP_STREAM_SPILL_SKIP_MAX) s->long_skip = true;
                    bool wholesale = !s->long_skip;
                    drop_locked(s, skip_to, wholesale);
                    if (s->long_skip) s->seen_skip = true;
                    if (s->read_pos >= target) s->long_skip = false;
                    wake(s);
                    if (s->read_pos < target && !s->eof) condvarWait(&s->cv, &s->mutex);
                    else if (s->read_pos < target) break;
                }
                while (s->read_pos == s->write_pos && !s->failed && !s->eof) condvarWait(&s->cv, &s->mutex);
                if (s->failed || s->read_pos > target) break;
                if (s->read_pos < target || s->read_pos == s->write_pos) break;
                size_t available = (size_t)(s->write_pos - s->read_pos);
                size_t take = n - done < available ? n - done : available;
                size_t ring_at = (size_t)(s->read_pos % NUP_STREAM_RING_SIZE);
                size_t first = take < NUP_STREAM_RING_SIZE - ring_at ? take : NUP_STREAM_RING_SIZE - ring_at;
                memcpy((uint8_t *)buf + done, s->ring + ring_at, first);
                if (take > first) memcpy((uint8_t *)buf + done + first, s->ring, take - first);
                cache_toc(s, target, (uint8_t *)buf + done, take);
                history_push(s, target, (uint8_t *)buf + done, take);
                drop_locked(s, target + take, false);
                wake(s);
                done += take;
            }
            if (done == n) {
                mutexUnlock(&s->mutex);
                return 0;
            }
            if (!s->error[0]) fail_locked(s, "The NUP stream ended before the requested data arrived.");
            app_log("MTP stream: read failed off=%llu len=%zu size=%llu known=%d write=%llu read=%llu eof=%d spill=%llu err=%s",
                    (unsigned long long)off, n, (unsigned long long)s->size, s->size_known,
                    (unsigned long long)s->write_pos, (unsigned long long)s->read_pos, s->eof,
                    (unsigned long long)s->spill_bytes, s->error[0] ? s->error : "none");
        }
    mutexUnlock(&s->mutex);
    return -1;
}

int nup_stream_write(NupStream *s, uint64_t off, const void *buf, size_t n) {
    if (!s || !n) return 0;
    mutexLock(&s->mutex);
    if (off != s->write_pos) {
        fail_locked(s, "The NUP transport wrote data out of order.");
        mutexUnlock(&s->mutex);
        return -1;
    }
    if (off < 0x80) {
        size_t take = n < (size_t)(0x80 - off) ? n : (size_t)(0x80 - off);
        memcpy(s->head + off, buf, take);
        if (off + take > s->head_filled) s->head_filled = (size_t)(off + take);
        check_trailer_failfast_locked(s);
        if (s->failed) {
            mutexUnlock(&s->mutex);
            return -1;
        }
    }
    const uint8_t *in = buf;
    size_t left = n;
    while (left && !s->failed) {
        if (s->consumer_done) {
            sha256_update(&s->sha_ctx, in, left);
            s->sha_bytes += left;
            s->write_pos += left;
            left = 0;
            break;
        }
        size_t free_bytes = NUP_STREAM_RING_SIZE - s->ring_used;
        while (!free_bytes && !s->failed && !s->consumer_done) {
            condvarWait(&s->cv, &s->mutex);
            free_bytes = NUP_STREAM_RING_SIZE - s->ring_used;
        }
        if (s->failed) break;
        if (s->consumer_done) {
            sha256_update(&s->sha_ctx, in, left);
            s->sha_bytes += left;
            s->write_pos += left;
            left = 0;
            break;
        }
        size_t tail = NUP_STREAM_RING_SIZE - ((s->write_pos) % NUP_STREAM_RING_SIZE);
        size_t take = left < free_bytes ? left : free_bytes;
        if (take > tail) take = tail;
        size_t ring_at = (size_t)(s->write_pos % NUP_STREAM_RING_SIZE);
        memcpy(s->ring + ring_at, in, take);
        sha256_update(&s->sha_ctx, in, take);
        s->sha_bytes += take;
        s->write_pos += take;
        s->ring_used += take;
        off += take;
        in += take;
        left -= take;
        wake(s);
    }
    mutexUnlock(&s->mutex);
    return left ? -1 : 0;
}

void nup_stream_drain(NupStream *s) {
    if (!s) return;
    mutexLock(&s->mutex);
    s->consumer_done = true;
    wake(s);
    mutexUnlock(&s->mutex);
}

bool nup_stream_failed(NupStream *s) {
    if (!s) return true;
    mutexLock(&s->mutex);
    bool f = s->failed;
    mutexUnlock(&s->mutex);
    return f;
}

uint64_t nup_stream_size(NupStream *s) {
    if (!s) return 0;
    mutexLock(&s->mutex);
    uint64_t sz = s->size;
    mutexUnlock(&s->mutex);
    return sz;
}

bool nup_stream_is_ready(const NupStream *s) { return s && s->eof && !s->failed && s->write_pos == s->size; }
uint64_t nup_stream_received(const NupStream *s) { return s ? s->write_pos : 0; }
const char *nup_stream_error(const NupStream *s) { return s && s->error[0] ? s->error : NULL; }

void nup_stream_get_sha256(NupStream *s, uint8_t out_hash[32], uint64_t *out_bytes) {
    if (!s) {
        if (out_hash) memset(out_hash, 0, 32);
        if (out_bytes) *out_bytes = 0;
        return;
    }
    mutexLock(&s->mutex);
    Sha256Ctx snap = s->sha_ctx;
    uint64_t bytes = s->sha_bytes;
    mutexUnlock(&s->mutex);
    if (out_hash) sha256_final(&snap, out_hash);
    if (out_bytes) *out_bytes = bytes;
}

void nup_stream_set_paused(NupStream *s, bool paused) {
    if (!s) return;
    mutexLock(&s->mutex);
    s->paused = paused;
    wake(s);
    mutexUnlock(&s->mutex);
}

bool nup_stream_is_paused(NupStream *s) {
    if (!s) return false;
    mutexLock(&s->mutex);
    bool p = s->paused;
    mutexUnlock(&s->mutex);
    return p;
}

void nup_stream_set_non_nup(NupStream *s, bool non_nup) {
    if (!s) return;
    mutexLock(&s->mutex);
    s->non_nup = non_nup;
    mutexUnlock(&s->mutex);
}

void nup_stream_mark_prepared(NupStream *s) {
    if (!s) return;
    mutexLock(&s->mutex);
    s->prepared = true;
    mutexUnlock(&s->mutex);
}
