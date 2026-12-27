#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define OV_BL_BACKUP_DIR       "sdmc:/switch/ouncevault/blacklist_backup"
#define OV_BL_BACKUP_ORIGINAL  OV_BL_BACKUP_DIR "/bcat_original_blacklist.json"
#define OV_BL_BACKUP_ABSENT    OV_BL_BACKUP_DIR "/bcat_was_absent.txt"
#define OV_BL_BACKUP_SNAPSHOT  OV_BL_BACKUP_DIR "/save_snapshot"

typedef struct {
    bool     sysdata_ok;
    uint64_t sysdata_version;
    int      sysdata_records;
    uint64_t sysdata_bytes;

    bool     bcat_save_found;
    uint64_t bcat_save_id;
    bool     bcat_has_file;
    uint64_t bcat_version;
    int      bcat_records;
    uint64_t bcat_bytes;
    bool     bcat_open_busy;

    bool     backup_exists;
    bool     backup_was_absent;
    uint64_t backup_bytes;

    bool     bcat_is_active;
    bool     bcat_is_cleared;
    uint64_t next_version;
} OvBlacklistStatus;

void ov_blacklist_probe(OvBlacklistStatus *st);
bool ov_blacklist_clear(char *msg, size_t msgn);
bool ov_blacklist_restore(char *msg, size_t msgn);

// Post-install auto-clear. Returns:
//   1  blacklist was newly cleared by this call (one reboot needed to apply);
//      `note` receives "FunctionBlackList auto-cleared (reboot once to apply)."
//   0  nothing to do (already cleared, or system list has no records / not applicable);
//  <0  non-fatal error (already logged via app_log()); the installation stays successful.
// Never writes to NAND when the BCAT override is already an active empty list.
int ov_blacklist_auto_clear_on_install(char *note, size_t note_size);
