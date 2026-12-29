#pragma once

#ifdef __cplusplus
extern "C" {
#endif
#include <stdbool.h>
#include <stddef.h>

// Returns true if path is null, empty, has backslashes, control chars, or ".." segment.
bool ov_path_has_traversal(const char *path);

// Normalizes trailing slashes (except keeping "user:/" and "sdmc:/").
void ov_normalize_path(const char *in, char *out, size_t out_sz);

// True ONLY if dir_path is "user:/project_spider" or inside "user:/project_spider/..."
bool ov_is_user_safe_zone_dir(const char *dir_path);

// True ONLY if path is strictly INSIDE "user:/project_spider/..." (not the folder itself!)
bool ov_is_user_safe_zone_child(const char *path);

// True if creating files/folders or writing is permitted in dir_path.
bool ov_can_write_in_dir(const char *dir_path);

// True if deleting full_path is permitted (never root, never user:/ outside project_spider/*).
bool ov_can_delete_path(const char *full_path);

// True if an entry displayed in dir_path is on user: and protected (read-only).
bool ov_is_protected_user_entry(const char *dir_path, const char *name);

// Builds "user:/project_spider/<rel_path>" safely. Rejects traversal, absolute paths, etc.
bool ov_build_usb_dest_path(const char *rel_path, char *out, size_t out_sz);

// Joins dir + name cleanly into out.
void ov_join_path(const char *dir, const char *name, char *out, size_t out_sz);

// Root USER NAND (user:/) path checks. Never refers to SYSTEM.
// True if full_path is strictly inside user:/ (a child), not user:/ itself, no traversal.
bool ov_is_root_user_nand_child(const char *full_path);

// Build a filesystem path under the USER partition root from an MTP path.
// Accepts "/foo", "foo", "user:/foo", "/user:/foo". Rejects "..", ".", empty
// segments, backslashes, colons and control characters. Output is "/" or "/foo".
bool ov_root_user_nand_safe_path(const char *in, char *out, size_t out_sz);

// Opt-in gate: storage 5 is exposed only when the user unlocked it this session
// AND the USER partition is mounted.
bool ov_root_user_usb_should_expose(bool opted_in, bool user_mounted);

// Gets parent directory (clamped at "user:/" or "sdmc:/"). Returns true if moved up.
bool ov_parent_path(const char *dir, char *out, size_t out_sz);

#ifdef __cplusplus
}
#endif
