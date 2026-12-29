#include "ov_safety.h"
#include "ov_types.h"
#include <stdio.h>
#include <string.h>

bool ov_path_has_traversal(const char *path) {
    if (!path || path[0] == '\0') return true;
    for (const char *p = path; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20 || c == '\\') return true;
    }
    // Check every '/'-delimited segment for ".."
    const char *p = path;
    while (*p) {
        const char *slash = strchr(p, '/');
        size_t len = slash ? (size_t)(slash - p) : strlen(p);
        if (len == 2 && p[0] == '.' && p[1] == '.') {
            return true;
        }
        if (!slash) break;
        p = slash + 1;
    }
    return false;
}

void ov_normalize_path(const char *in, char *out, size_t out_sz) {
    if (!in || !out || out_sz == 0) return;
    snprintf(out, out_sz, "%s", in);
    size_t len = strlen(out);
    // Keep "user:/" and "sdmc:/" intact, strip trailing '/' from deeper paths
    while (len > 1 && out[len - 1] == '/') {
        if (len >= 2 && out[len - 2] == ':') break;
        out[--len] = '\0';
    }
}

bool ov_is_user_safe_zone_dir(const char *dir_path) {
    if (ov_path_has_traversal(dir_path)) return false;
    char norm[OV_MAX_PATH];
    ov_normalize_path(dir_path, norm, sizeof(norm));
    if (strcmp(norm, OV_SAFE_ZONE_ROOT) == 0) return true;
    size_t plen = strlen(OV_SAFE_ZONE_PREFIX);
    if (strncmp(norm, OV_SAFE_ZONE_PREFIX, plen) == 0 && norm[plen] != '\0') {
        return true;
    }
    return false;
}

bool ov_is_user_safe_zone_child(const char *path) {
    if (ov_path_has_traversal(path)) return false;
    char norm[OV_MAX_PATH];
    ov_normalize_path(path, norm, sizeof(norm));
    size_t plen = strlen(OV_SAFE_ZONE_PREFIX);
    if (strncmp(norm, OV_SAFE_ZONE_PREFIX, plen) == 0 && norm[plen] != '\0') {
        return true;
    }
    return false;
}

bool ov_can_write_in_dir(const char *dir_path) {
    if (ov_path_has_traversal(dir_path)) return false;
    char norm[OV_MAX_PATH];
    ov_normalize_path(dir_path, norm, sizeof(norm));
    if (strncmp(norm, "sdmc:/", 6) == 0) {
        return true;
    }
    if (strncmp(norm, "user:/", 6) == 0) {
        return ov_is_user_safe_zone_dir(norm);
    }
    return false;
}

bool ov_can_delete_path(const char *full_path) {
    if (ov_path_has_traversal(full_path)) return false;
    char norm[OV_MAX_PATH];
    ov_normalize_path(full_path, norm, sizeof(norm));
    if (strncmp(norm, "sdmc:/", 6) == 0) {
        // Never allow deleting sdmc:/ root itself
        return norm[6] != '\0';
    }
    if (strncmp(norm, "user:/", 6) == 0) {
        // Strictly only children inside user:/project_spider/ (never project_spider itself!)
        return ov_is_user_safe_zone_child(norm);
    }
    return false;
}

bool ov_is_protected_user_entry(const char *dir_path, const char *name) {
    if (!dir_path || !name) return true;
    if (strncmp(dir_path, "user:/", 6) != 0) return false;
    char full[OV_MAX_PATH];
    ov_join_path(dir_path, name, full, sizeof(full));
    if (ov_is_user_safe_zone_dir(full)) return false;
    return true;
}

bool ov_build_usb_dest_path(const char *rel_path, char *out, size_t out_sz) {
    if (!rel_path || !out || out_sz == 0) return false;
    if (rel_path[0] == '\0' || rel_path[0] == '/' || rel_path[0] == '\\') return false;
    if (strchr(rel_path, ':') != NULL) return false;
    if (ov_path_has_traversal(rel_path)) return false;

    // Also reject "." segments or double slashes
    const char *p = rel_path;
    while (*p) {
        const char *slash = strchr(p, '/');
        size_t len = slash ? (size_t)(slash - p) : strlen(p);
        if (len == 0) return false;
        if (len == 1 && p[0] == '.') return false;
        if (len == 2 && p[0] == '.' && p[1] == '.') return false;
        if (!slash) break;
        p = slash + 1;
    }

    int n = snprintf(out, out_sz, "%s/%s", OV_SAFE_ZONE_ROOT, rel_path);
    if (n <= 0 || (size_t)n >= out_sz) return false;
    return ov_is_user_safe_zone_child(out);
}

void ov_join_path(const char *dir, const char *name, char *out, size_t out_sz) {
    if (!dir || !name || !out || out_sz == 0) return;
    size_t dlen = strlen(dir);
    if (dlen > 0 && dir[dlen - 1] == '/') {
        snprintf(out, out_sz, "%s%s", dir, name);
    } else {
        snprintf(out, out_sz, "%s/%s", dir, name);
    }
}

bool ov_parent_path(const char *dir, char *out, size_t out_sz) {
    if (!dir || !out || out_sz == 0) return false;
    char norm[OV_MAX_PATH];
    ov_normalize_path(dir, norm, sizeof(norm));

    if (strcmp(norm, "user:/") == 0 || strcmp(norm, "sdmc:/") == 0) {
        snprintf(out, out_sz, "%s", norm);
        return false;
    }
    char *last = strrchr(norm, '/');
    if (!last) {
        snprintf(out, out_sz, "%s", norm);
        return false;
    }
    if (last > norm && *(last - 1) == ':') {
        *(last + 1) = '\0';
    } else {
        *last = '\0';
    }
    snprintf(out, out_sz, "%s", norm);
    return true;
}

bool ov_is_root_user_nand_child(const char *full_path) {
    if (!full_path || ov_path_has_traversal(full_path)) return false;
    char norm[OV_MAX_PATH];
    ov_normalize_path(full_path, norm, sizeof(norm));
    if (strncmp(norm, "user:/", 6) != 0) return false;
    return norm[6] != '\0';
}

bool ov_root_user_nand_safe_path(const char *in, char *out, size_t out_sz) {
    if (!in || !out || out_sz == 0) return false;
    const char *p = in;
    if (*p == '/') ++p;
    if ((p[0] == 'u' || p[0] == 'U') &&
        (p[1] == 's' || p[1] == 'S') &&
        (p[2] == 'e' || p[2] == 'E') &&
        (p[3] == 'r' || p[3] == 'R') &&
        p[4] == ':') {
        p += 5;
    }
    while (*p == '/') ++p;

    for (const char *q = p; *q; ++q) {
        unsigned char c = (unsigned char)*q;
        if (c < 0x20 || c == '\\' || c == ':') return false;
    }
    const char *seg = p;
    while (*seg) {
        const char *slash = strchr(seg, '/');
        size_t len = slash ? (size_t)(slash - seg) : strlen(seg);
        if (len == 0) return false;
        if (len == 1 && seg[0] == '.') return false;
        if (len == 2 && seg[0] == '.' && seg[1] == '.') return false;
        if (!slash) break;
        seg = slash + 1;
    }

    int n = (*p == '\0') ? snprintf(out, out_sz, "/") : snprintf(out, out_sz, "/%s", p);
    if (n <= 0 || (size_t)n >= out_sz) return false;
    size_t len = strlen(out);
    while (len > 1 && out[len - 1] == '/') out[--len] = '\0';
    return out[0] == '/';
}

bool ov_root_user_usb_should_expose(bool opted_in, bool user_mounted) {
    return opted_in && user_mounted;
}
