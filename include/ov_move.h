#pragma once
#include "ov_types.h"
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    OV_MOVE_OK = 0,             // moved (same-partition rename or verified cross-partition copy + delete)
    OV_MOVE_SAME_PARENT,        // destination folder is the item's current folder (nothing done)
    OV_MOVE_INTO_SELF,          // destination is the folder itself or one of its subfolders
    OV_MOVE_EXISTS,             // destination already has an item with this name (nothing overwritten)
    OV_MOVE_PROTECTED,          // source or destination is protected (read-only NAND, Contents/, save/)
    OV_MOVE_NOT_FOUND,          // source or destination folder missing
    OV_MOVE_BAD_PATH,           // traversal / unknown device / path too long
    OV_MOVE_NO_SPACE,           // not enough free space for a cross-partition copy
    OV_MOVE_CANCELLED,          // cross-partition copy cancelled; source untouched
    OV_MOVE_COPY_FAILED,        // cross-partition copy failed; source untouched, partial copy removed
    OV_MOVE_COPIED_SRC_KEPT,    // copy verified, but the source could not be deleted (both copies exist)
    OV_MOVE_FAILED,             // rename failed
} OvMoveResult;

typedef struct {
    uint64_t bytes_done;
    uint64_t bytes_total;
    uint32_t files_done;
    uint32_t files_total;
    double   speed_mbps;
    char     current_file[256];
} OvMoveProgress;

// Called while a cross-partition copy runs. Return false to cancel.
typedef bool (*OvMovePumpFn)(void *ctx, const OvMoveProgress *p);

// Root folder of a Files storage: TAB_USER -> user:/project_spider, TAB_SD -> sdmc:/, TAB_USER_ROOT -> user:/.
const char *ov_files_root_for_tab(StorageTab tab);

// Device of a path: 0 = sdmc:/, 1 = user:/, -1 = other/invalid.
int ov_move_device(const char *path);

// dst = dest_dir + "/" + basename(src).
bool ov_move_build_dest(const char *src, const char *dest_dir, char *dst, size_t dst_sz);

// True if dest_dir is src itself or lies inside src (folder moved into itself / descendant).
bool ov_move_is_into_self(const char *src, bool src_is_dir, const char *dest_dir);

// True if dest_dir is the folder that currently contains src.
bool ov_move_is_same_parent(const char *src, const char *dest_dir);

// Validate a move without touching anything. On success dst_out gets the destination path.
// Collision with an existing destination is reported as OV_MOVE_EXISTS.
OvMoveResult ov_move_check(const char *src, const char *dest_dir, bool root_user_unlocked,
                           char *dst_out, size_t dst_sz);

// Perform the move. Same device (sdmc->sdmc, user->user including project_spider) uses rename().
// Across sdmc <-> user: copy fully, verify sizes, then delete the source only if the copy is complete.
OvMoveResult ov_move_execute(const char *src, const char *dest_dir, bool root_user_unlocked,
                             OvMovePumpFn pump, void *pump_ctx, char *dst_out, size_t dst_sz);

const char *ov_move_result_text(OvMoveResult r);

#ifdef OV_MOVE_HOST
// Host tests: map "sdmc:/..." and "user:/..." onto directories below this root.
extern const char *ov_move_host_root;
#endif

#ifdef __cplusplus
}
#endif
