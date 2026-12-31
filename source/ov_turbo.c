#include "ov_turbo.h"
#include "ov_protect.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static uint16_t rd_u16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_u32_le(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t rd_u64_le(const uint8_t *p) {
    return (uint64_t)rd_u32_le(p) | ((uint64_t)rd_u32_le(p + 4) << 32);
}

static bool set_err(OvTurboUnpack *u, const char *msg) {
    u->state = OV_TURBO_STATE_ERROR;
    if (u->cur_fp) {
        fclose(u->cur_fp);
        u->cur_fp = NULL;
    }
    snprintf(u->error_msg, sizeof(u->error_msg), "%s", msg ? msg : "unknown error");
    return false;
}

bool ov_turbo_is_protocol_filename(const char *path) {
    if (!path || !*path) return false;
    const char *slash = strrchr(path, '/');
    const char *base = slash ? slash + 1 : path;
    return strcasecmp(base, OV_TURBO_FILENAME) == 0;
}

bool ov_turbo_validate_relpath(const char *rel, size_t len) {
    if (!rel || len == 0 || len > OV_TURBO_MAX_RELPATH) return false;
    if (rel[0] == '/' || rel[0] == '\\' || rel[len - 1] == '/') return false;

    size_t seg_start = 0;
    for (size_t i = 0; i <= len; ++i) {
        unsigned char c = (i < len) ? (unsigned char)rel[i] : (unsigned char)'/';
        if (i < len) {
            if (c < 0x20 || c == 0x7F || c == '\\' || c == ':') return false;
        }
        if (c == '/') {
            size_t seg_len = i - seg_start;
            if (seg_len == 0) return false; /* empty segment / double slash */
            if (seg_len == 1 && rel[seg_start] == '.') return false;
            if (seg_len == 2 && rel[seg_start] == '.' && rel[seg_start + 1] == '.') return false;
            seg_start = i + 1;
        }
    }
    return true;
}

static bool join_path(const char *base_dir, const char *rel, char out[OV_TURBO_MAX_FULLPATH]) {
    size_t blen = strlen(base_dir);
    size_t rlen = strlen(rel);
    bool base_ends_slash = (blen > 0 && base_dir[blen - 1] == '/');
    size_t need = blen + (base_ends_slash ? 0 : 1) + rlen + 1;
    if (need > OV_TURBO_MAX_FULLPATH) return false;
    if (base_ends_slash) {
        snprintf(out, OV_TURBO_MAX_FULLPATH, "%s%s", base_dir, rel);
    } else {
        snprintf(out, OV_TURBO_MAX_FULLPATH, "%s/%s", base_dir, rel);
    }
    return true;
}

static bool is_protected_target(const char *full_path, bool is_dir, char *reason_out, size_t reason_sz) {
    if (!ov_path_is_delete_protected(full_path, reason_out, reason_sz)) {
        return false;
    }
    if (is_dir && reason_out && reason_sz > 0) {
        /* Creating or traversing an ancestor directory like sdmc:/switch or
           user:/project_spider is safe; files inside are still individually checked. */
        if (strstr(reason_out, "contains running OunceVault") != NULL ||
            strstr(reason_out, "root folder") != NULL ||
            strstr(reason_out, "storage root") != NULL) {
            return false;
        }
    }
    return true;
}

static bool ensure_dir_recursive(OvTurboUnpack *u, const char *dir_path) {
    if (!dir_path || !*dir_path) return true;
    if (u->last_parent_dir[0] != '\0' && strcmp(u->last_parent_dir, dir_path) == 0) {
        return true;
    }

    char tmp[OV_TURBO_MAX_FULLPATH];
    size_t len = strlen(dir_path);
    if (len >= sizeof(tmp)) return set_err(u, "directory path too long");
    memcpy(tmp, dir_path, len + 1);

    /* Find where to start creating intermediate directories (skip device root like "sdmc:/" or leading "/"). */
    size_t start = 0;
    const char *colon = strchr(tmp, ':');
    if (colon) {
        start = (size_t)(colon - tmp) + 1;
        while (tmp[start] == '/') ++start;
    } else if (tmp[0] == '/') {
        start = 1;
    }

    for (size_t i = start; i <= len; ++i) {
        if (tmp[i] == '/' || tmp[i] == '\0') {
            if (i > start) {
                char saved = tmp[i];
                tmp[i] = '\0';
                if (mkdir(tmp, 0777) != 0 && errno != EEXIST) {
                    char msg[192];
                    snprintf(msg, sizeof(msg), "mkdir failed for %.120s (errno=%d)", tmp, errno);
                    return set_err(u, msg);
                }
                tmp[i] = saved;
            }
        }
    }

    snprintf(u->last_parent_dir, sizeof(u->last_parent_dir), "%s", dir_path);
    return true;
}

static bool handle_dir_record(OvTurboUnpack *u) {
    char full[OV_TURBO_MAX_FULLPATH];
    if (!join_path(u->base_dir, u->current_relpath, full)) {
        return set_err(u, "resolved directory path exceeds limit");
    }
    char reason[192];
    if (is_protected_target(full, true, reason, sizeof(reason))) {
        u->blocked_protected = true;
        return set_err(u, reason[0] ? reason : "protected directory blocked");
    }
    if (!ensure_dir_recursive(u, full)) return false;
    u->dirs_done++;
    u->state = OV_TURBO_STATE_REC_HDR;
    return true;
}

static bool handle_file_record(OvTurboUnpack *u) {
    char full[OV_TURBO_MAX_FULLPATH];
    if (!join_path(u->base_dir, u->current_relpath, full)) {
        return set_err(u, "resolved file path exceeds limit");
    }
    char reason[192];
    if (is_protected_target(full, false, reason, sizeof(reason))) {
        u->blocked_protected = true;
        return set_err(u, reason[0] ? reason : "protected file blocked");
    }

    /* Ensure parent directory exists (fast-path cached). */
    const char *slash = strrchr(full, '/');
    if (slash && slash > full) {
        char parent[OV_TURBO_MAX_FULLPATH];
        size_t plen = (size_t)(slash - full);
        /* Keep trailing slash for device roots like "sdmc:/" or "/" */
        if (plen > 0 && full[plen - 1] == ':') plen++;
        if (plen >= sizeof(parent)) return set_err(u, "parent path too long");
        memcpy(parent, full, plen);
        parent[plen] = '\0';
        if (!ensure_dir_recursive(u, parent)) return false;
    }

    FILE *fp = fopen(full, "wb");
    if (!fp) {
        char msg[192];
        snprintf(msg, sizeof(msg), "fopen failed for %.120s (errno=%d)", u->current_relpath, errno);
        return set_err(u, msg);
    }
    if (u->io_buf) {
        setvbuf(fp, (char *)u->io_buf, _IOFBF, OV_TURBO_IO_BUF_SIZE);
    }

    if (u->rec_size == 0) {
        if (fclose(fp) != 0) {
            return set_err(u, "fclose failed on empty file");
        }
        u->files_done++;
        u->state = OV_TURBO_STATE_REC_HDR;
        return true;
    }

    u->cur_fp = fp;
    u->rec_bytes_left = u->rec_size;
    u->state = OV_TURBO_STATE_FILE_DATA;
    return true;
}

bool ov_turbo_init(OvTurboUnpack *u, const char *base_dir) {
    if (!u || !base_dir || !*base_dir) return false;
    memset(u, 0, sizeof(*u));

    size_t len = strlen(base_dir);
    if (len >= sizeof(u->base_dir)) return false;
    memcpy(u->base_dir, base_dir, len + 1);

    /* Strip trailing slashes except for "/" or "<dev>:/" */
    while (len > 1 && u->base_dir[len - 1] == '/' && u->base_dir[len - 2] != ':') {
        u->base_dir[--len] = '\0';
    }

    u->io_buf = (uint8_t *)malloc(OV_TURBO_IO_BUF_SIZE);
    u->state = OV_TURBO_STATE_HEADER;
    return true;
}

bool ov_turbo_feed(OvTurboUnpack *u, const uint8_t *buf, size_t len) {
    if (!u) return false;
    if (u->state == OV_TURBO_STATE_ERROR) return false;
    if (len == 0) return true;
    if (!buf) return set_err(u, "null buffer passed to ov_turbo_feed");

    size_t off = 0;
    u->stream_bytes_fed += (uint64_t)len;

    while (off < len) {
        switch (u->state) {
            case OV_TURBO_STATE_HEADER: {
                size_t need = OV_TURBO_HEADER_LEN - u->hdr_pos;
                size_t take = (len - off < need) ? (len - off) : need;
                memcpy(u->hdr_buf + u->hdr_pos, buf + off, take);
                u->hdr_pos += take;
                off += take;
                if (u->hdr_pos == OV_TURBO_HEADER_LEN) {
                    static const uint8_t kMagic[OV_TURBO_MAGIC_LEN] = {
                        'O', 'V', 'P', 'K', '1', 0, 0, 0
                    };
                    if (memcmp(u->hdr_buf, kMagic, OV_TURBO_MAGIC_LEN) != 0) {
                        return set_err(u, "invalid OVPK1 magic header");
                    }
                    u->total_files = rd_u32_le(u->hdr_buf + 8);
                    u->total_dirs = rd_u32_le(u->hdr_buf + 12);
                    u->total_payload_bytes = rd_u64_le(u->hdr_buf + 16);
                    u->hdr_pos = 0;
                    u->state = OV_TURBO_STATE_REC_HDR;
                }
                break;
            }

            case OV_TURBO_STATE_REC_HDR: {
                size_t need = OV_TURBO_REC_HDR_LEN - u->hdr_pos;
                size_t take = (len - off < need) ? (len - off) : need;
                memcpy(u->hdr_buf + u->hdr_pos, buf + off, take);
                u->hdr_pos += take;
                off += take;
                if (u->hdr_pos == OV_TURBO_REC_HDR_LEN) {
                    u->rec_type = u->hdr_buf[0];
                    u->rec_path_len = rd_u16_le(u->hdr_buf + 1);
                    u->rec_size = rd_u64_le(u->hdr_buf + 3);
                    u->hdr_pos = 0;

                    if (u->rec_type == OV_TURBO_TYPE_EOF) {
                        if (u->rec_path_len != 0 || u->rec_size != 0) {
                            return set_err(u, "malformed OVPK1 EOF record");
                        }
                        u->state = OV_TURBO_STATE_DONE;
                    } else if (u->rec_type == OV_TURBO_TYPE_DIR) {
                        if (u->rec_path_len == 0 || u->rec_path_len > OV_TURBO_MAX_RELPATH || u->rec_size != 0) {
                            return set_err(u, "malformed OVPK1 directory record");
                        }
                        u->path_pos = 0;
                        u->state = OV_TURBO_STATE_REC_PATH;
                    } else if (u->rec_type == OV_TURBO_TYPE_FILE) {
                        if (u->rec_path_len == 0 || u->rec_path_len > OV_TURBO_MAX_RELPATH) {
                            return set_err(u, "malformed OVPK1 file record");
                        }
                        u->path_pos = 0;
                        u->state = OV_TURBO_STATE_REC_PATH;
                    } else {
                        return set_err(u, "unknown OVPK1 record type");
                    }
                }
                break;
            }

            case OV_TURBO_STATE_REC_PATH: {
                size_t need = (size_t)u->rec_path_len - u->path_pos;
                size_t take = (len - off < need) ? (len - off) : need;
                memcpy(u->current_relpath + u->path_pos, buf + off, take);
                u->path_pos += take;
                off += take;
                if (u->path_pos == (size_t)u->rec_path_len) {
                    u->current_relpath[u->rec_path_len] = '\0';
                    if (!ov_turbo_validate_relpath(u->current_relpath, (size_t)u->rec_path_len)) {
                        return set_err(u, "unsafe relative path rejected");
                    }
                    if (u->rec_type == OV_TURBO_TYPE_DIR) {
                        if (!handle_dir_record(u)) return false;
                    } else {
                        if (!handle_file_record(u)) return false;
                    }
                }
                break;
            }

            case OV_TURBO_STATE_FILE_DATA: {
                size_t avail = len - off;
                size_t take = ((uint64_t)avail < u->rec_bytes_left) ? avail : (size_t)u->rec_bytes_left;
                if (fwrite(buf + off, 1, take, u->cur_fp) != take) {
                    return set_err(u, "fwrite failed during Turbo unpack");
                }
                off += take;
                u->rec_bytes_left -= (uint64_t)take;
                u->bytes_done += (uint64_t)take;
                if (u->rec_bytes_left == 0) {
                    FILE *fp = u->cur_fp;
                    u->cur_fp = NULL;
                    if (fclose(fp) != 0) {
                        return set_err(u, "fclose failed after writing file");
                    }
                    u->files_done++;
                    u->state = OV_TURBO_STATE_REC_HDR;
                }
                break;
            }

            case OV_TURBO_STATE_DONE:
                return set_err(u, "unexpected trailing bytes after OVPK1 EOF");

            case OV_TURBO_STATE_ERROR:
            default:
                return false;
        }
    }
    return true;
}

bool ov_turbo_finish(OvTurboUnpack *u) {
    if (!u) return false;
    if (u->cur_fp) {
        fclose(u->cur_fp);
        u->cur_fp = NULL;
    }
    if (u->io_buf) {
        free(u->io_buf);
        u->io_buf = NULL;
    }
    if (u->state == OV_TURBO_STATE_DONE) {
        return true;
    }
    if (u->state != OV_TURBO_STATE_ERROR) {
        u->state = OV_TURBO_STATE_ERROR;
        snprintf(u->error_msg, sizeof(u->error_msg), "truncated OVPK1 stream (missing EOF record)");
    }
    return false;
}
