// SPDX-License-Identifier: GPL-2.0-only
#include "ov_stream_probe.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t rd32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd64_le(const uint8_t *p) {
    return (uint64_t)rd32_le(p) | ((uint64_t)rd32_le(p + 4) << 32);
}

static void wr32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void wr64_le(uint8_t *p, uint64_t v) {
    wr32_le(p, (uint32_t)(v & 0xFFFFFFFFu));
    wr32_le(p + 4, (uint32_t)((v >> 32) & 0xFFFFFFFFu));
}

static bool ends_with_ci(const char *s, const char *suf) {
    if (!s || !suf) return false;
    size_t sl = strlen(s), fl = strlen(suf);
    if (sl < fl) return false;
    const char *p = s + (sl - fl);
    for (size_t i = 0; i < fl; i++) {
        if (tolower((unsigned char)p[i]) != tolower((unsigned char)suf[i])) return false;
    }
    return true;
}

static bool contains_ci(const char *s, const char *sub) {
    if (!s || !sub || !sub[0]) return false;
    size_t sl = strlen(s), fl = strlen(sub);
    if (sl < fl) return false;
    for (size_t i = 0; i + fl <= sl; i++) {
        size_t j = 0;
        for (; j < fl; j++) {
            if (tolower((unsigned char)s[i + j]) != tolower((unsigned char)sub[j])) break;
        }
        if (j == fl) return true;
    }
    return false;
}

static const char *fmt_tag(const char *filename) {
    if (ends_with_ci(filename, ".nup")) return "NUP";
    if (ends_with_ci(filename, ".nsz")) return "NSZ";
    if (ends_with_ci(filename, ".nsp")) return "NSP";
    if (ends_with_ci(filename, ".xcz")) return "XCZ";
    if (ends_with_ci(filename, ".xci")) return "XCI";
    return "FILE";
}

static void set_err(OvProbeResult *out, const char *fmt_label, const char *reason) {
    out->status = OV_PROBE_ERROR;
    out->range_count = 0;
    snprintf(out->message, sizeof(out->message), "Corrupted %s: %s", fmt_label, reason);
}

static bool read_from_slices(const OvProbeSlice *slices, size_t slice_count,
                             uint64_t off, uint8_t *dst, size_t len) {
    if (len == 0) return true;
    for (size_t i = 0; i < slice_count; i++) {
        const OvProbeSlice *s = &slices[i];
        if (!s->data || s->length == 0) continue;
        if (off >= s->offset && (off - s->offset) <= s->length &&
            len <= s->length - (size_t)(off - s->offset)) {
            if (dst) memcpy(dst, s->data + (off - s->offset), len);
            return true;
        }
    }
    uint64_t cur = off;
    size_t rem = len;
    while (rem > 0) {
        size_t best_take = 0;
        const uint8_t *best_ptr = NULL;
        for (size_t i = 0; i < slice_count; i++) {
            const OvProbeSlice *s = &slices[i];
            if (!s->data || s->length == 0) continue;
            if (cur >= s->offset && cur < s->offset + s->length) {
                size_t avail = (size_t)(s->offset + s->length - cur);
                if (avail > rem) avail = rem;
                if (avail > best_take) {
                    best_take = avail;
                    best_ptr = s->data + (cur - s->offset);
                }
            }
        }
        if (best_take == 0) return false;
        if (dst) {
            memcpy(dst, best_ptr, best_take);
            dst += best_take;
        }
        cur += best_take;
        rem -= best_take;
    }
    return true;
}

static int cmp_range(const void *a, const void *b) {
    const OvProbeRange *ra = (const OvProbeRange *)a;
    const OvProbeRange *rb = (const OvProbeRange *)b;
    if (ra->offset < rb->offset) return -1;
    if (ra->offset > rb->offset) return 1;
    if (ra->length > rb->length) return -1;
    if (ra->length < rb->length) return 1;
    return 0;
}

static uint32_t sort_and_merge_ranges(OvProbeRange *ranges, uint32_t count, uint32_t max_out) {
    if (count == 0) return 0;
    qsort(ranges, count, sizeof(OvProbeRange), cmp_range);
    uint32_t out = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (ranges[i].length == 0) continue;
        if (out == 0) {
            ranges[out++] = ranges[i];
            continue;
        }
        OvProbeRange *prev = &ranges[out - 1];
        uint64_t prev_end = prev->offset + prev->length;
        uint64_t cur_end = ranges[i].offset + ranges[i].length;
        if (cur_end <= prev_end) continue;
        if (ranges[i].offset <= prev_end) {
            prev->length = cur_end - prev->offset;
        } else {
            if (out < max_out) ranges[out++] = ranges[i];
        }
    }
    return out;
}

static void add_range(OvProbeRange *arr, uint32_t *count, uint32_t cap,
                      uint64_t off, uint64_t len, uint64_t file_size) {
    if (len == 0 || off >= file_size) return;
    if (len > file_size - off) len = file_size - off;
    if (*count < cap) {
        arr[*count].offset = off;
        arr[*count].length = len;
        (*count)++;
    }
}

/* ---------------- .nup probe + integrity validation ---------------- */
static void probe_nup(uint64_t file_size, const OvProbeSlice *slices, size_t slice_count, OvProbeResult *out) {
    if (file_size < 0x80u) {
        set_err(out, "NUP", "file is empty or too small (< 128 bytes)");
        return;
    }
    uint8_t head[0x80];
    if (!read_from_slices(slices, slice_count, 0, head, sizeof(head))) {
        out->status = OV_PROBE_NEED_MORE;
        add_range(out->ranges, &out->range_count, OV_PROBE_MAX_RANGES, 0, 0x10000u, file_size);
        return;
    }
    if (memcmp(head, "NUP\x01", 4) != 0) {
        set_err(out, "NUP", "invalid header magic (expected NUP\\x01)");
        return;
    }
    uint64_t toc_off = rd64_le(head + 0x08);
    uint64_t toc_size = rd64_le(head + 0x10);
    uint32_t ntitles = rd32_le(head + 0x48);

    if (toc_off < 0x80u || toc_size < 0x30u || toc_off > file_size || toc_size > file_size - toc_off) {
        set_err(out, "NUP", "TOC offset/size out of bounds (file truncated)");
        return;
    }
    if (toc_off > OV_PROBE_NUP_THRESHOLD && toc_size > OV_PROBE_MAX_BYTES) {
        out->status = OV_PROBE_ERROR;
        snprintf(out->message, sizeof(out->message),
                 "NUP TOC is too large to preload (%.1f MiB > 64 MiB). Copy to SD card and install from Games.",
                 (double)toc_size / (1024.0 * 1024.0));
        return;
    }

    uint32_t inspect_titles = ntitles > 256u ? 256u : ntitles;
    uint64_t toc_probe_len = 0x30ull + 0x40ull * (uint64_t)inspect_titles;
    if (toc_probe_len > toc_size) {
        set_err(out, "NUP", "TOC size smaller than declared title table (file truncated)");
        return;
    }

    uint8_t *toc_head = (uint8_t *)malloc((size_t)toc_probe_len);
    if (!toc_head) {
        out->status = OV_PROBE_ERROR;
        snprintf(out->message, sizeof(out->message), "Out of memory during NUP probe");
        return;
    }
    if (!read_from_slices(slices, slice_count, toc_off, toc_head, (size_t)toc_probe_len)) {
        free(toc_head);
        out->status = OV_PROBE_NEED_MORE;
        add_range(out->ranges, &out->range_count, OV_PROBE_MAX_RANGES, toc_off, toc_probe_len, file_size);
        return;
    }

    if (memcmp(toc_head, "TOC\x01", 4) != 0) {
        free(toc_head);
        set_err(out, "NUP", "invalid TOC magic (expected TOC\\x01)");
        return;
    }

    /* Validate every TOC title record's control blob bounds against file_size. */
    OvProbeRange raw[OV_PROBE_MAX_RANGES];
    uint32_t raw_count = 0;
    const bool need_preload = (toc_off > OV_PROBE_NUP_THRESHOLD);
    if (need_preload) {
        add_range(raw, &raw_count, OV_PROBE_MAX_RANGES, toc_off, toc_size, file_size);
    }
    uint64_t total_bytes = need_preload ? toc_size : 0;

    for (uint32_t i = 0; i < inspect_titles; i++) {
        size_t rec = 0x30u + 0x40u * i;
        uint64_t blob_off = rd64_le(toc_head + rec + 32);
        uint32_t blob_size = rd32_le(toc_head + rec + 40);
        if (blob_size > 0 && (blob_off > file_size || (uint64_t)blob_size > file_size - blob_off)) {
            free(toc_head);
            set_err(out, "NUP", "TOC control record exceeds file size (file truncated)");
            return;
        }
        if (need_preload && raw_count < OV_PROBE_MAX_RANGES &&
            blob_size >= 8u && blob_off > OV_PROBE_NUP_THRESHOLD) {
            bool covered = false;
            for (uint32_t j = 0; j < raw_count; j++) {
                if (blob_off >= raw[j].offset && blob_off + blob_size <= raw[j].offset + raw[j].length) {
                    covered = true;
                    break;
                }
            }
            if (!covered && total_bytes + blob_size <= OV_PROBE_MAX_BYTES) {
                add_range(raw, &raw_count, OV_PROBE_MAX_RANGES, blob_off, blob_size, file_size);
                total_bytes += blob_size;
            }
        }
    }
    free(toc_head);

    if (!need_preload) {
        out->status = OV_PROBE_DONE_NO_PRELOAD;
        return;
    }

    uint32_t merged = sort_and_merge_ranges(raw, raw_count, OV_PROBE_MAX_RANGES);
    out->status = OV_PROBE_DONE_PRELOAD;
    out->range_count = merged;
    memcpy(out->ranges, raw, merged * sizeof(OvProbeRange));
}

/* ---------------- Switch 1 (.nsp/.nsz/.xci/.xcz) probe + validation ---------------- */
typedef struct {
    char name[128];
    uint64_t off;
    uint64_t size;
    uint64_t sel_len;
} Sw1Entry;

typedef struct {
    int prio;
    uint64_t size;
    size_t idx;
} Sw1SmallCand;

static int cmp_small_cand(const void *a, const void *b) {
    const Sw1SmallCand *ca = (const Sw1SmallCand *)a;
    const Sw1SmallCand *cb = (const Sw1SmallCand *)b;
    if (ca->prio != cb->prio) return ca->prio - cb->prio;
    if (ca->size < cb->size) return -1;
    if (ca->size > cb->size) return 1;
    return 0;
}

static bool parse_table_entries(const uint8_t *hdr, size_t hdr_len,
                                uint64_t data_base, uint64_t file_size,
                                uint32_t count, uint32_t strsize, size_t rec_stride,
                                const char *fmt_label,
                                Sw1Entry **out_entries, size_t *out_count,
                                OvProbeResult *err_out) {
    size_t str_base = 16u + rec_stride * (size_t)count;
    if (str_base + strsize > hdr_len) {
        set_err(err_out, fmt_label, "entry table truncated inside header");
        return false;
    }
    Sw1Entry *list = (Sw1Entry *)calloc(count, sizeof(Sw1Entry));
    if (!list) {
        err_out->status = OV_PROBE_ERROR;
        snprintf(err_out->message, sizeof(err_out->message), "Out of memory parsing %s table", fmt_label);
        return false;
    }
    size_t n = 0;
    for (uint32_t i = 0; i < count; i++) {
        size_t rec = 16u + rec_stride * (size_t)i;
        uint64_t e_off = rd64_le(hdr + rec);
        uint64_t e_sz = rd64_le(hdr + rec + 8);
        uint32_t name_at = rd32_le(hdr + rec + 16);
        if (name_at >= strsize) {
            free(list);
            set_err(err_out, fmt_label, "entry filename offset outside string table");
            return false;
        }
        const uint8_t *np = hdr + str_base + name_at;
        size_t max_nl = strsize - name_at;
        size_t nl = 0;
        while (nl < max_nl && np[nl] != 0) nl++;
        if (nl >= sizeof(list[n].name)) nl = sizeof(list[n].name) - 1;
        memcpy(list[n].name, np, nl);
        list[n].name[nl] = '\0';

        if (data_base > file_size || e_off > file_size - data_base) {
            char msg[192];
            snprintf(msg, sizeof(msg), "entry '%.64s' offset exceeds file size (file truncated)", list[n].name);
            free(list);
            set_err(err_out, fmt_label, msg);
            return false;
        }
        uint64_t abs_off = data_base + e_off;
        if (e_sz > file_size - abs_off) {
            char msg[192];
            snprintf(msg, sizeof(msg), "entry '%.64s' exceeds file size (file truncated)", list[n].name);
            free(list);
            set_err(err_out, fmt_label, msg);
            return false;
        }
        list[n].off = abs_off;
        list[n].size = e_sz;
        list[n].sel_len = 0;
        n++;
    }
    *out_entries = list;
    *out_count = n;
    return true;
}

static void plan_sw1_entries(const char *fmt_label,
                             uint64_t file_size,
                             const OvProbeSlice *slices, size_t slice_count,
                             const OvProbeRange *base_ranges, uint32_t base_count,
                             Sw1Entry *entries, size_t entry_count,
                             OvProbeResult *out) {
    if (entry_count == 0) {
        set_err(out, fmt_label, "container has no entries");
        return;
    }

    size_t content_count = 0;
    for (size_t i = 0; i < entry_count; i++) {
        if (ends_with_ci(entries[i].name, ".nca") || ends_with_ci(entries[i].name, ".ncz")) {
            content_count++;
        }
    }
    if (content_count == 0) {
        set_err(out, fmt_label, "container has no .nca/.ncz content entries");
        return;
    }

    /* Step 1: check if any .ncz entry needs its NCZSECTN / NCZBLOCK header probed & validated. */
    OvProbeRange need[OV_PROBE_MAX_RANGES];
    uint32_t need_count = 0;

    for (size_t i = 0; i < entry_count; i++) {
        Sw1Entry *e = &entries[i];
        if (!ends_with_ci(e->name, ".ncz")) continue;
        if (e->size < 0x4010u) {
            char msg[192];
            snprintf(msg, sizeof(msg), ".ncz entry '%.64s' is too small (truncated)", e->name);
            set_err(out, fmt_label, msg);
            return;
        }
        uint64_t sh_off = e->off + 0x4000u;
        uint64_t sh_avail = e->size - 0x4000u;
        uint8_t sh[16];
        if (!read_from_slices(slices, slice_count, sh_off, sh, 16)) {
            uint64_t want = sh_avail < 4096u ? sh_avail : 4096u;
            add_range(need, &need_count, OV_PROBE_MAX_RANGES, sh_off, want, file_size);
            continue;
        }
        if (memcmp(sh, "NCZSECTN", 8) != 0) {
            char msg[192];
            snprintf(msg, sizeof(msg), "missing NCZSECTN header in '%.64s'", e->name);
            set_err(out, fmt_label, msg);
            return;
        }
        uint64_t nsec = rd64_le(sh + 8);
        if (nsec == 0 || nsec > 100000u) {
            char msg[192];
            snprintf(msg, sizeof(msg), "invalid NCZ section count in '%.64s'", e->name);
            set_err(out, fmt_label, msg);
            return;
        }
        uint64_t body = 0x4000ull + 16ull + 0x40ull * nsec;
        if (body > e->size) {
            char msg[192];
            snprintf(msg, sizeof(msg), "NCZ section table truncated in '%.64s'", e->name);
            set_err(out, fmt_label, msg);
            return;
        }
        if (body < e->size) {
            uint64_t bh_off = e->off + body;
            uint64_t bh_avail = e->size - body;
            size_t bh_need = bh_avail < 24u ? (size_t)bh_avail : 24u;
            uint8_t bh[24];
            if (!read_from_slices(slices, slice_count, bh_off, bh, bh_need)) {
                add_range(need, &need_count, OV_PROBE_MAX_RANGES, bh_off, bh_need, file_size);
            } else if (bh_need == 24u && memcmp(bh, "NCZBLOCK", 8) == 0) {
                uint32_t nblocks = rd32_le(bh + 12);
                uint64_t blk_end = body + 24ull + 4ull * (uint64_t)nblocks;
                if (nblocks == 0 || blk_end > e->size) {
                    char msg[192];
                    snprintf(msg, sizeof(msg), "NCZBLOCK table truncated in '%.64s'", e->name);
                    set_err(out, fmt_label, msg);
                    return;
                }
            }
        }
    }

    if (need_count > 0) {
        uint32_t m = sort_and_merge_ranges(need, need_count, OV_PROBE_MAX_RANGES);
        out->status = OV_PROBE_NEED_MORE;
        out->range_count = m;
        memcpy(out->ranges, need, m * sizeof(OvProbeRange));
        return;
    }

    /* Step 2: Priority 1 — container headers + all .tik + every .nca/.ncz header. */
    uint64_t used_bytes = 0;
    for (uint32_t i = 0; i < base_count; i++) used_bytes += base_ranges[i].length;

    Sw1SmallCand *cands = (Sw1SmallCand *)calloc(entry_count, sizeof(Sw1SmallCand));
    size_t cand_count = 0;

    for (size_t i = 0; i < entry_count; i++) {
        Sw1Entry *e = &entries[i];
        if (ends_with_ci(e->name, ".tik")) {
            uint64_t want = e->size < 65536u ? e->size : 65536u;
            if (want > 0 && used_bytes + want <= OV_PROBE_MAX_BYTES) {
                e->sel_len = want;
                used_bytes += want;
            }
        } else if (ends_with_ci(e->name, ".nca") || ends_with_ci(e->name, ".ncz")) {
            uint64_t hdr_len = e->size < 0xC00u ? e->size : 0xC00u;
            if (ends_with_ci(e->name, ".ncz")) {
                hdr_len = 0x4000u;
                uint8_t sh[16];
                if (read_from_slices(slices, slice_count, e->off + 0x4000u, sh, 16) &&
                    memcmp(sh, "NCZSECTN", 8) == 0) {
                    uint64_t nsec = rd64_le(sh + 8);
                    uint64_t body = 0x4000ull + 16ull + 0x40ull * nsec;
                    if (body >= e->size) {
                        hdr_len = e->size;
                    } else {
                        uint8_t bh[24];
                        if (e->size - body >= 24u &&
                            read_from_slices(slices, slice_count, e->off + body, bh, 24) &&
                            memcmp(bh, "NCZBLOCK", 8) == 0) {
                            uint32_t nblocks = rd32_le(bh + 12);
                            uint64_t end = body + 24ull + 4ull * (uint64_t)nblocks;
                            hdr_len = end < e->size ? end : e->size;
                        } else {
                            uint64_t end = body + 24ull;
                            hdr_len = end < e->size ? end : e->size;
                        }
                    }
                }
            }
            if (used_bytes < OV_PROBE_MAX_BYTES) {
                uint64_t room = OV_PROBE_MAX_BYTES - used_bytes;
                if (hdr_len > room) hdr_len = room;
            } else {
                hdr_len = 0;
            }
            if (hdr_len > 0) {
                e->sel_len = hdr_len;
                used_bytes += hdr_len;
            }
            if (cands && e->size <= OV_PROBE_SW1_SMALL_NCA && e->size > hdr_len) {
                cands[cand_count].prio = contains_ci(e->name, ".cnmt.") ? 0 : 1;
                cands[cand_count].size = e->size;
                cands[cand_count].idx = i;
                cand_count++;
            }
        }
    }

    /* Step 3: Priority 2 — upgrade small NCAs (.cnmt.nca first, then smallest). */
    if (cands && cand_count > 0) {
        qsort(cands, cand_count, sizeof(Sw1SmallCand), cmp_small_cand);
        for (size_t k = 0; k < cand_count; k++) {
            Sw1Entry *e = &entries[cands[k].idx];
            if (e->size <= e->sel_len) continue;
            uint64_t extra = e->size - e->sel_len;
            if (used_bytes + extra <= OV_PROBE_MAX_BYTES) {
                e->sel_len = e->size;
                used_bytes += extra;
            }
        }
    }
    free(cands);

    /* Step 4: Collect, sort, merge, cap at OV_PROBE_MAX_RANGES. */
    size_t cap = (size_t)base_count + entry_count;
    OvProbeRange *all = (OvProbeRange *)calloc(cap ? cap : 1u, sizeof(OvProbeRange));
    if (!all) {
        out->status = OV_PROBE_ERROR;
        snprintf(out->message, sizeof(out->message), "Out of memory building preload plan");
        return;
    }
    uint32_t all_count = 0;
    for (uint32_t i = 0; i < base_count; i++) {
        add_range(all, &all_count, (uint32_t)cap, base_ranges[i].offset, base_ranges[i].length, file_size);
    }
    for (size_t i = 0; i < entry_count; i++) {
        if (entries[i].sel_len > 0) {
            add_range(all, &all_count, (uint32_t)cap, entries[i].off, entries[i].sel_len, file_size);
        }
    }
    uint32_t merged = sort_and_merge_ranges(all, all_count, OV_PROBE_MAX_RANGES);
    if (merged == 0) {
        out->status = OV_PROBE_DONE_NO_PRELOAD;
    } else {
        out->status = OV_PROBE_DONE_PRELOAD;
        out->range_count = merged;
        memcpy(out->ranges, all, merged * sizeof(OvProbeRange));
    }
    free(all);
}

static void probe_pfs0(const char *fmt_label, uint64_t file_size,
                       const OvProbeSlice *slices, size_t slice_count, OvProbeResult *out) {
    if (file_size < 16u) {
        set_err(out, fmt_label, "file is empty or too small (< 16 bytes)");
        return;
    }
    uint8_t hdr16[16];
    if (!read_from_slices(slices, slice_count, 0, hdr16, 16)) {
        out->status = OV_PROBE_NEED_MORE;
        add_range(out->ranges, &out->range_count, OV_PROBE_MAX_RANGES, 0, 0x10000u, file_size);
        return;
    }
    if (memcmp(hdr16, "PFS0", 4) != 0) {
        set_err(out, fmt_label, "invalid magic (expected PFS0)");
        return;
    }
    uint32_t count = rd32_le(hdr16 + 4);
    uint32_t strsize = rd32_le(hdr16 + 8);
    if (count == 0 || count > 4096u || strsize > 4u * 1024u * 1024u) {
        set_err(out, fmt_label, "invalid PFS0 entry count or string table size");
        return;
    }
    uint64_t hdr_total = 16ull + 24ull * (uint64_t)count + (uint64_t)strsize;
    if (hdr_total > file_size) {
        set_err(out, fmt_label, "PFS0 header exceeds file size (file truncated)");
        return;
    }
    uint8_t *full_hdr = (uint8_t *)malloc((size_t)hdr_total);
    if (!full_hdr) {
        out->status = OV_PROBE_ERROR;
        snprintf(out->message, sizeof(out->message), "Out of memory during PFS0 probe");
        return;
    }
    if (!read_from_slices(slices, slice_count, 0, full_hdr, (size_t)hdr_total)) {
        free(full_hdr);
        out->status = OV_PROBE_NEED_MORE;
        add_range(out->ranges, &out->range_count, OV_PROBE_MAX_RANGES, 0, hdr_total, file_size);
        return;
    }
    Sw1Entry *entries = NULL;
    size_t entry_count = 0;
    bool ok = parse_table_entries(full_hdr, (size_t)hdr_total, hdr_total, file_size,
                                  count, strsize, 24u, fmt_label, &entries, &entry_count, out);
    free(full_hdr);
    if (!ok) {
        free(entries);
        return;
    }
    OvProbeRange base = { 0, hdr_total };
    plan_sw1_entries(fmt_label, file_size, slices, slice_count, &base, 1, entries, entry_count, out);
    free(entries);
}

static bool probe_hfs0_at(const char *fmt_label, const char *part_label,
                          uint64_t off, uint64_t file_size,
                          const OvProbeSlice *slices, size_t slice_count,
                          uint64_t *out_hdr_total,
                          Sw1Entry **out_entries, size_t *out_count,
                          OvProbeResult *out) {
    if (off + 16u > file_size) {
        char msg[160];
        snprintf(msg, sizeof(msg), "%s HFS0 offset exceeds file size (file truncated)", part_label);
        set_err(out, fmt_label, msg);
        return false;
    }
    uint8_t hdr16[16];
    if (!read_from_slices(slices, slice_count, off, hdr16, 16)) {
        out->status = OV_PROBE_NEED_MORE;
        add_range(out->ranges, &out->range_count, OV_PROBE_MAX_RANGES, off, 0x10000u, file_size);
        return false;
    }
    if (memcmp(hdr16, "HFS0", 4) != 0) {
        char msg[160];
        snprintf(msg, sizeof(msg), "invalid %s HFS0 magic (expected HFS0)", part_label);
        set_err(out, fmt_label, msg);
        return false;
    }
    uint32_t count = rd32_le(hdr16 + 4);
    uint32_t strsize = rd32_le(hdr16 + 8);
    if (count == 0 || count > 4096u || strsize > 4u * 1024u * 1024u) {
        char msg[160];
        snprintf(msg, sizeof(msg), "invalid %s HFS0 entry count or string table", part_label);
        set_err(out, fmt_label, msg);
        return false;
    }
    uint64_t hdr_total = 16ull + 0x40ull * (uint64_t)count + (uint64_t)strsize;
    if (hdr_total > file_size - off) {
        char msg[160];
        snprintf(msg, sizeof(msg), "%s HFS0 header exceeds file size (file truncated)", part_label);
        set_err(out, fmt_label, msg);
        return false;
    }
    uint8_t *full_hdr = (uint8_t *)malloc((size_t)hdr_total);
    if (!full_hdr) {
        out->status = OV_PROBE_ERROR;
        snprintf(out->message, sizeof(out->message), "Out of memory during HFS0 probe");
        return false;
    }
    if (!read_from_slices(slices, slice_count, off, full_hdr, (size_t)hdr_total)) {
        free(full_hdr);
        out->status = OV_PROBE_NEED_MORE;
        add_range(out->ranges, &out->range_count, OV_PROBE_MAX_RANGES, off, hdr_total, file_size);
        return false;
    }
    bool ok = parse_table_entries(full_hdr, (size_t)hdr_total, off + hdr_total, file_size,
                                  count, strsize, 0x40u, fmt_label, out_entries, out_count, out);
    free(full_hdr);
    if (!ok) return false;
    *out_hdr_total = hdr_total;
    return true;
}

static void probe_xci(const char *fmt_label, uint64_t file_size,
                      const OvProbeSlice *slices, size_t slice_count, OvProbeResult *out) {
    if (file_size < 0x200u) {
        set_err(out, fmt_label, "file is empty or too small (< 512 bytes)");
        return;
    }
    size_t want = file_size < 0x1200u ? (size_t)file_size : 0x1200u;
    uint8_t head_buf[0x1200];
    if (!read_from_slices(slices, slice_count, 0, head_buf, want)) {
        out->status = OV_PROBE_NEED_MORE;
        add_range(out->ranges, &out->range_count, OV_PROBE_MAX_RANGES, 0, 0x10000u, file_size);
        return;
    }
    uint64_t base = 0;
    if (memcmp(head_buf + 0x100, "HEAD", 4) == 0) {
        base = 0;
    } else if (want >= 0x1200u && memcmp(head_buf + 0x1100, "HEAD", 4) == 0) {
        base = 0x1000u;
    } else {
        set_err(out, fmt_label, "invalid XCI header (missing HEAD magic)");
        return;
    }
    uint64_t raw_root = rd64_le(head_buf + base + 0x130);
    if (raw_root > file_size - base || base + raw_root + 16u > file_size) {
        set_err(out, fmt_label, "root HFS0 offset exceeds file size (file truncated)");
        return;
    }
    uint64_t root_off = base + raw_root;

    uint64_t root_hdr_total = 0;
    Sw1Entry *root_entries = NULL;
    size_t root_count = 0;
    if (!probe_hfs0_at(fmt_label, "root", root_off, file_size, slices, slice_count,
                       &root_hdr_total, &root_entries, &root_count, out)) {
        return;
    }

    bool found_sec = false;
    uint64_t sec_off = 0;
    for (size_t i = 0; i < root_count; i++) {
        if (strcmp(root_entries[i].name, "secure") == 0) {
            sec_off = root_entries[i].off;
            found_sec = true;
            break;
        }
    }
    free(root_entries);
    if (!found_sec) {
        set_err(out, fmt_label, "missing 'secure' HFS0 partition");
        return;
    }

    uint64_t sec_hdr_total = 0;
    Sw1Entry *sec_entries = NULL;
    size_t sec_count = 0;
    if (!probe_hfs0_at(fmt_label, "secure", sec_off, file_size, slices, slice_count,
                       &sec_hdr_total, &sec_entries, &sec_count, out)) {
        return;
    }

    OvProbeRange bases[4];
    uint32_t base_count = 0;
    add_range(bases, &base_count, 4, 0, 0x200u, file_size);
    if (base != 0) add_range(bases, &base_count, 4, base, 0x200u, file_size);
    add_range(bases, &base_count, 4, root_off, root_hdr_total, file_size);
    add_range(bases, &base_count, 4, sec_off, sec_hdr_total, file_size);

    plan_sw1_entries(fmt_label, file_size, slices, slice_count, bases, base_count, sec_entries, sec_count, out);
    free(sec_entries);
}

void ov_stream_probe_eval(const char *filename,
                          uint64_t file_size,
                          const OvProbeSlice *slices,
                          size_t slice_count,
                          OvProbeResult *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->status = OV_PROBE_DONE_NO_PRELOAD;
    if (!filename || !filename[0]) {
        set_err(out, "FILE", "missing filename");
        return;
    }
    const char *tag = fmt_tag(filename);
    if (file_size == 0) {
        set_err(out, tag, "file is empty (0 bytes)");
        return;
    }

    if (ends_with_ci(filename, ".nup")) {
        probe_nup(file_size, slices, slice_count, out);
    } else if (ends_with_ci(filename, ".nsp") || ends_with_ci(filename, ".nsz")) {
        probe_pfs0(tag, file_size, slices, slice_count, out);
    } else if (ends_with_ci(filename, ".xci") || ends_with_ci(filename, ".xcz")) {
        probe_xci(tag, file_size, slices, slice_count, out);
    }
}

size_t ov_stream_probe_handle_wire(const uint8_t *req_buf,
                                   size_t req_len,
                                   uint8_t *out_buf,
                                   size_t out_cap) {
    if (!out_buf || out_cap < 24u) return 0;

    OvProbeResult res;
    memset(&res, 0, sizeof(res));

    if (!req_buf || req_len < 32u || memcmp(req_buf, OV_PROBE_REQ_MAGIC, 8) != 0) {
        res.status = OV_PROBE_ERROR;
        snprintf(res.message, sizeof(res.message), "Invalid probe request header");
    } else {
        uint32_t ver = rd32_le(req_buf + 8);
        uint64_t file_size = rd64_le(req_buf + 16);
        uint32_t name_len = rd32_le(req_buf + 24);
        uint32_t slice_count = rd32_le(req_buf + 28);
        size_t pos = 32u;

        if (ver != OV_PROBE_VERSION || name_len == 0 || name_len >= 256u ||
            slice_count > OV_PROBE_MAX_SLICES || pos + name_len > req_len) {
            res.status = OV_PROBE_ERROR;
            snprintf(res.message, sizeof(res.message), "Malformed probe request parameters");
        } else {
            char filename[256];
            memcpy(filename, req_buf + pos, name_len);
            filename[name_len] = '\0';
            pos += name_len;

            OvProbeSlice slices[OV_PROBE_MAX_SLICES];
            bool ok = true;
            for (uint32_t i = 0; i < slice_count; i++) {
                if (pos + 16u > req_len) { ok = false; break; }
                uint64_t off = rd64_le(req_buf + pos);
                uint32_t len = rd32_le(req_buf + pos + 8);
                pos += 16u;
                if (len > req_len - pos) { ok = false; break; }
                slices[i].offset = off;
                slices[i].data = req_buf + pos;
                slices[i].length = len;
                pos += len;
            }
            if (!ok) {
                res.status = OV_PROBE_ERROR;
                snprintf(res.message, sizeof(res.message), "Truncated probe slice payload");
            } else {
                ov_stream_probe_eval(filename, file_size, slices, slice_count, &res);
            }
        }
    }

    uint32_t msg_len = (uint32_t)strlen(res.message);
    if (msg_len > OV_PROBE_MAX_MSG - 1u) msg_len = OV_PROBE_MAX_MSG - 1u;
    uint32_t rcount = res.range_count <= OV_PROBE_MAX_RANGES ? res.range_count : OV_PROBE_MAX_RANGES;
    size_t total = 24u + (size_t)msg_len + 16u * (size_t)rcount;
    if (total > out_cap) return 0;

    memcpy(out_buf, OV_PROBE_RSP_MAGIC, 8);
    wr32_le(out_buf + 8, OV_PROBE_VERSION);
    wr32_le(out_buf + 12, (uint32_t)res.status);
    wr32_le(out_buf + 16, rcount);
    wr32_le(out_buf + 20, msg_len);
    size_t wp = 24u;
    if (msg_len > 0) {
        memcpy(out_buf + wp, res.message, msg_len);
        wp += msg_len;
    }
    for (uint32_t i = 0; i < rcount; i++) {
        wr64_le(out_buf + wp, res.ranges[i].offset);
        wr64_le(out_buf + wp + 8, res.ranges[i].length);
        wp += 16u;
    }
    return wp;
}

bool ov_validate_dump_reader(const char *filename,
                             uint64_t file_size,
                             OvProbeReadFn read_fn,
                             void *ctx,
                             char *err_out,
                             size_t err_cap) {
    if (err_out && err_cap > 0) err_out[0] = '\0';
    if (!filename || !filename[0] || !read_fn) {
        if (err_out && err_cap > 0) snprintf(err_out, err_cap, "Invalid validator arguments");
        return false;
    }
    if (file_size == 0) {
        if (err_out && err_cap > 0) snprintf(err_out, err_cap, "Corrupted %s: file is empty (0 bytes)", fmt_tag(filename));
        return false;
    }

    OvProbeSlice slices[OV_PROBE_MAX_SLICES];
    uint8_t *owned[OV_PROBE_MAX_SLICES];
    size_t scount = 0;
    bool valid = false;

    /* Initial 64 KiB slice */
    size_t init_len = file_size < 0x10000u ? (size_t)file_size : 0x10000u;
    uint8_t *buf0 = (uint8_t *)malloc(init_len);
    if (!buf0) {
        if (err_out && err_cap > 0) snprintf(err_out, err_cap, "Out of memory validating file");
        return false;
    }
    if (!read_fn(ctx, 0, buf0, init_len)) {
        free(buf0);
        if (err_out && err_cap > 0) snprintf(err_out, err_cap, "Corrupted %s: failed to read header", fmt_tag(filename));
        return false;
    }
    owned[scount] = buf0;
    slices[scount].offset = 0;
    slices[scount].data = buf0;
    slices[scount].length = init_len;
    scount++;

    OvProbeResult res;
    for (int round = 0; round < 8; round++) {
        ov_stream_probe_eval(filename, file_size, slices, scount, &res);
        if (res.status == OV_PROBE_DONE_NO_PRELOAD || res.status == OV_PROBE_DONE_PRELOAD) {
            valid = true;
            break;
        }
        if (res.status == OV_PROBE_ERROR) {
            /* Note: a huge NUP TOC (>64 MiB) is only a streaming preload limit, not file corruption! */
            if (strstr(res.message, "too large to preload") != NULL) {
                valid = true;
            } else if (err_out && err_cap > 0) {
                snprintf(err_out, err_cap, "%s", res.message);
            }
            break;
        }
        if (res.status == OV_PROBE_NEED_MORE) {
            bool added = false;
            for (uint32_t i = 0; i < res.range_count && scount < OV_PROBE_MAX_SLICES; i++) {
                uint64_t off = res.ranges[i].offset;
                uint64_t len = res.ranges[i].length;
                if (len == 0 || len > 8u * 1024u * 1024u || off > file_size || len > file_size - off) {
                    if (err_out && err_cap > 0) {
                        snprintf(err_out, err_cap, "Corrupted %s: table offset out of bounds", fmt_tag(filename));
                    }
                    goto done;
                }
                uint8_t *b = (uint8_t *)malloc((size_t)len);
                if (!b) {
                    if (err_out && err_cap > 0) snprintf(err_out, err_cap, "Out of memory validating file");
                    goto done;
                }
                if (!read_fn(ctx, off, b, (size_t)len)) {
                    free(b);
                    if (err_out && err_cap > 0) {
                        snprintf(err_out, err_cap, "Corrupted %s: unexpected EOF reading table at 0x%llX",
                                 fmt_tag(filename), (unsigned long long)off);
                    }
                    goto done;
                }
                owned[scount] = b;
                slices[scount].offset = off;
                slices[scount].data = b;
                slices[scount].length = (size_t)len;
                scount++;
                added = true;
            }
            if (!added) break;
        }
    }

done:
    for (size_t i = 0; i < scount; i++) free(owned[i]);
    return valid;
}

static bool stdio_read_cb(void *ctx, uint64_t off, void *dst, size_t len) {
    FILE *f = (FILE *)ctx;
    if (fseeko(f, (off_t)off, SEEK_SET) != 0) return false;
    return fread(dst, 1, len, f) == len;
}

bool ov_validate_dump_file(const char *path, char *err_out, size_t err_cap) {
    if (err_out && err_cap > 0) err_out[0] = '\0';
    if (!path || !path[0]) {
        if (err_out && err_cap > 0) snprintf(err_out, err_cap, "Empty path");
        return false;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        if (err_out && err_cap > 0) snprintf(err_out, err_cap, "Cannot open file");
        return false;
    }
    if (fseeko(f, 0, SEEK_END) != 0) {
        fclose(f);
        if (err_out && err_cap > 0) snprintf(err_out, err_cap, "Cannot determine file size");
        return false;
    }
    off_t sz = ftello(f);
    if (sz < 0) sz = 0;
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    bool ok = ov_validate_dump_reader(base, (uint64_t)sz, stdio_read_cb, f, err_out, err_cap);
    fclose(f);
    return ok;
}
