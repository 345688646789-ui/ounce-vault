#pragma once
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Capture and normalize the running NRO. Empty or unusual arguments enable the fallback.
void ov_protect_capture_running_nro(int argc, char *const *argv);

// In fallback mode, discover OunceVault NROs after storage is mounted.
void ov_protect_discover_fallback(bool user_mounted);

// Canonical running path, or the default sdmc:/switch/OunceVault_v2b.nro in fallback mode.
const char *ov_protect_running_nro(void);
bool ov_protect_using_fallback(void);

// True if deleting or moving path would remove/relocate the running app or critical data.
// Does not restrict uploads: USB uploads may still overwrite the running NRO in place.
bool ov_path_is_delete_protected(const char *path, char *reason_out, size_t reason_size);

// Existing OunceVault NRO files that may be replaced by an MTP upload.
bool ov_path_is_mtp_updatable(const char *path);

#ifdef __cplusplus
}
#endif
