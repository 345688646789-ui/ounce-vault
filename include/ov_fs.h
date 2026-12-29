#pragma once
#include "ov_types.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef bool (*OvProgressPumpFn)(void *user_ctx);

void ov_fs_init(AppState *st);
void ov_fs_exit(AppState *st);
void ov_fs_refresh_space(AppState *st);
void ov_fs_list_dir(AppState *st);
bool ov_fs_ensure_safe_zone(void);
bool ov_fs_mkdir_p_safe(const char *dir_path);
bool ov_fs_delete_safe(const char *full_path);
// Delete a child of root user:/ after the session warning. Never deletes user:/ itself.
bool ov_fs_delete_user_root(const char *full_path);
bool ov_fs_copy_to_safe_zone(AppState *st, const char *src_path, const char *dst_path,
                             OvProgressPumpFn pump_fn, void *pump_ctx);

#ifdef __cplusplus
}
#endif
