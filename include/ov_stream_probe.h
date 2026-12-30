// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OV_PROBE_REQ_MAGIC        "OVPRBREQ"
#define OV_PROBE_RSP_MAGIC        "OVPRBRSP"
#define OV_PROBE_VERSION          1u
#define OV_PROBE_MAX_SLICES       256u
#define OV_PROBE_MAX_RANGES       256u
#define OV_PROBE_MAX_BYTES        (64u * 1024u * 1024u)
#define OV_PROBE_NUP_THRESHOLD    (64u * 1024u * 1024u)
#define OV_PROBE_SW1_SMALL_NCA    (24u * 1024u * 1024u)
#define OV_PROBE_MAX_MSG          256u

typedef enum {
    OV_PROBE_DONE_NO_PRELOAD = 0,
    OV_PROBE_NEED_MORE       = 1,
    OV_PROBE_DONE_PRELOAD    = 2,
    OV_PROBE_ERROR           = 3,
} OvProbeStatus;

typedef struct {
    uint64_t offset;
    uint64_t length;
} OvProbeRange;

typedef struct {
    uint64_t offset;
    const uint8_t *data;
    size_t length;
} OvProbeSlice;

typedef struct {
    OvProbeStatus status;
    uint32_t range_count;
    OvProbeRange ranges[OV_PROBE_MAX_RANGES];
    char message[OV_PROBE_MAX_MSG];
} OvProbeResult;

/* Callback used by ov_validate_dump_reader: return true if all len bytes at off were read. */
typedef bool (*OvProbeReadFn)(void *ctx, uint64_t off, void *dst, size_t len);

/*
 * Stateless Switch-side stream preload range negotiator + structural integrity validator.
 * Validates .nup, .nsp, .nsz, .xci, .xcz headers, tables, entry bounds, and NCZ headers.
 * Returns OV_PROBE_ERROR with a human-readable "Corrupted <FMT>: ..." message on broken files.
 */
void ov_stream_probe_eval(const char *filename,
                          uint64_t file_size,
                          const OvProbeSlice *slices,
                          size_t slice_count,
                          OvProbeResult *out);

/*
 * Wire-format wrapper for .ov_stream_probe.bin:
 * Parses an OVPRBREQ buffer, runs ov_stream_probe_eval(), and serializes an OVPRBRSP
 * buffer into out_buf (up to out_cap bytes). Returns serialized length, or 0 on error.
 */
size_t ov_stream_probe_handle_wire(const uint8_t *req_buf,
                                   size_t req_len,
                                   uint8_t *out_buf,
                                   size_t out_cap);

/*
 * Validate structural integrity of a dump (.nup/.nsp/.nsz/.xci/.xcz) via a random-access reader.
 * Returns true if structurally valid, or false with a human-readable reason in err_out.
 */
bool ov_validate_dump_reader(const char *filename,
                             uint64_t file_size,
                             OvProbeReadFn read_fn,
                             void *ctx,
                             char *err_out,
                             size_t err_cap);

/* Convenience stdio file wrapper around ov_validate_dump_reader(). */
bool ov_validate_dump_file(const char *path, char *err_out, size_t err_cap);

#ifdef __cplusplus
}
#endif
