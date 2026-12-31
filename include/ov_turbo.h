#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OV_TURBO_MAGIC         "OVPK1\0\0\0"
#define OV_TURBO_MAGIC_LEN     8
#define OV_TURBO_HEADER_LEN    24
#define OV_TURBO_REC_HDR_LEN   11
#define OV_TURBO_MAX_RELPATH   512
#define OV_TURBO_MAX_FULLPATH  1024
#define OV_TURBO_IO_BUF_SIZE   (128 * 1024)
#define OV_TURBO_FILENAME      ".ov_turbo_upload.ovpack"

#define OV_TURBO_TYPE_EOF      0
#define OV_TURBO_TYPE_DIR      1
#define OV_TURBO_TYPE_FILE     2

typedef enum {
    OV_TURBO_STATE_HEADER = 0,
    OV_TURBO_STATE_REC_HDR,
    OV_TURBO_STATE_REC_PATH,
    OV_TURBO_STATE_FILE_DATA,
    OV_TURBO_STATE_DONE,
    OV_TURBO_STATE_ERROR,
} OvTurboState;

typedef struct {
    OvTurboState state;
    char         base_dir[OV_TURBO_MAX_FULLPATH];

    /* Header totals */
    uint32_t     total_files;
    uint32_t     total_dirs;
    uint64_t     total_payload_bytes;

    /* Live progress */
    uint32_t     files_done;
    uint32_t     dirs_done;
    uint64_t     bytes_done;
    uint64_t     stream_bytes_fed;
    char         current_relpath[OV_TURBO_MAX_RELPATH + 1];

    /* Current record staging */
    uint8_t      hdr_buf[OV_TURBO_HEADER_LEN];
    size_t       hdr_pos;
    uint8_t      rec_type;
    uint16_t     rec_path_len;
    uint64_t     rec_size;
    uint64_t     rec_bytes_left;
    size_t       path_pos;

    /* Active file handle, reusable write buffer, and parent-dir cache */
    FILE        *cur_fp;
    uint8_t     *io_buf;
    char         last_parent_dir[OV_TURBO_MAX_FULLPATH];

    /* Diagnostics */
    bool         blocked_protected;
    char         error_msg[192];
} OvTurboUnpack;

/* True if path's basename is ".ov_turbo_upload.ovpack" (case-insensitive). */
bool ov_turbo_is_protocol_filename(const char *path);

/* Validate a relative path from an OVPK1 record. */
bool ov_turbo_validate_relpath(const char *rel, size_t len);

/* Initialize a streaming unpacker targeting base_dir. */
bool ov_turbo_init(OvTurboUnpack *u, const char *base_dir);

/* Feed an arbitrary chunk of OVPK1 stream bytes. Returns false on error. */
bool ov_turbo_feed(OvTurboUnpack *u, const uint8_t *buf, size_t len);

/* Finalize unpacking, verify EOF record was seen, and free resources. */
bool ov_turbo_finish(OvTurboUnpack *u);

#ifdef __cplusplus
}
#endif
