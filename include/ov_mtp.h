#pragma once
#include "ov_types.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Starts native USB MTP Responder (OpenMTP / libmtp compatible, VID 0x057E, PID 0x201D).
// Exposes ONLY:
//   1: Project Spider (NAND) -> strictly sandboxed to user:/project_spider/
//   2: SD Card               -> sdmc:/
bool ov_mtp_start(AppState *st);

// Stops MTP Responder cleanly, flushes filesystems, and refreshes UI space/listings.
void ov_mtp_stop(AppState *st);

// Copies thread-safe snapshot of live MTP status/transfer progress into st->mtp.
void ov_mtp_sync_ui(AppState *st);

// Returns true while a Direct NUP Install stream is receiving or finalizing to HOME.
bool ov_mtp_is_stream_busy(void);

// Returns true while any USB MTP file transfer or Direct NUP Install stream is active.
bool ov_mtp_is_busy(void);

// Opt-in exposure of "5: Root USER NAND (user:/)". OFF by default on every boot.
void ov_mtp_set_root_user_enabled(bool enabled);
bool ov_mtp_root_user_enabled(void);

#ifdef __cplusplus
}
#endif
