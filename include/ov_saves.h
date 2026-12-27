#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define OV_SAVES_ROOT       "user:/project_spider/saves"
#define OV_MAX_SAVE_SLOTS   16
#define OV_MAX_SAVE_BACKUPS 32
#define OV_MAX_SAVE_FOUND   128

typedef enum {
    OV_SAVE_MODE_BACKUP     = 0, // Current title's live console slots -> NAND user:/project_spider/saves/
    OV_SAVE_MODE_RESTORE    = 1, // Backups matching this game (NAND + SD + JKSV + Checkpoint)
    OV_SAVE_MODE_EVERYWHERE = 2, // All live HOS system saves (incl. orphans) + SD/NAND/JKSV/Checkpoint
    OV_SAVE_MODE_COUNT      = 3
} OvSaveMode;

typedef enum {
    OV_SAVE_SRC_NAND_MTP   = 0, // user:/project_spider/...
    OV_SAVE_SRC_SD         = 1, // sdmc:/switch/ouncevault/saves/, sdmc:/saves/, loose SD dir
    OV_SAVE_SRC_JKSV       = 2, // sdmc:/JKSV/...
    OV_SAVE_SRC_CHECKPOINT = 3, // sdmc:/switch/Checkpoint/saves/...
    OV_SAVE_SRC_SYS_NAND   = 4  // Live HOS system NAND save (FsSaveDataSpaceId_User)
} OvSaveSource;

typedef struct {
    uint64_t    app_id;
    const char *name;
} OvSaveKnownTitle;

typedef struct {
    uint64_t app_id;
    uint64_t uid[2];          // AccountUid (0,0 for Device save)
    uint8_t  save_type;       // 1 = Account, 3 = Device
    uint8_t  save_rank;
    uint16_t save_index;
    char     user_label[48];  // Account nickname or "Device Save"
} OvSaveSlot;

typedef struct {
    OvSaveSource source;
    bool         is_sys_nand;       // true => live HOS save (read via FsSaveDataAttribute)
    bool         is_flat;           // true => files directly in dir_path; false => dir_path/data/
    bool         is_match;          // true => matches selected game's Title ID or significant name word
    bool         is_orphan;         // true => live HOS save whose Title ID is not in HOME list
    char         source_tag[16];    // "ORPHAN", "NAND-SYS", "JKSV", "CKPT", "SD", "MTP"
    char         dir_path[512];     // Filesystem path (empty for live NAND-SYS)
    char         display_name[128]; // Title or game folder name
    char         sub_label[128];    // Timestamp / user nickname / backup subfolder
    uint64_t     app_id;            // Title ID (0 if unknown)
    uint64_t     uid[2];
    uint8_t      save_type;         // 1 = Account, 3 = Device
    uint8_t      save_rank;
    uint16_t     save_index;
    int          file_count;
    uint64_t     total_bytes;
    int          match_score;
} OvSaveFound;

typedef struct {
    uint64_t    app_id;
    char        title_name[128];

    OvSaveSlot  slots[OV_MAX_SAVE_SLOTS];
    int         slot_count;
    int         slot_sel;
    int         slot_scroll;

    OvSaveFound backups[OV_MAX_SAVE_BACKUPS];
    int         backup_count;
    int         backup_sel;
    int         backup_scroll;

    OvSaveFound found[OV_MAX_SAVE_FOUND];
    int         found_count;
    int         found_sel;
    int         found_scroll;

    int         mode;               // OvSaveMode (0, 1, 2)
    bool        everywhere_scanned;
    char        last_msg[256];
    bool        last_ok;
} OvSaveState;

void ov_saves_scan_title(OvSaveState *st, uint64_t app_id, const char *title_name,
                         const OvSaveKnownTitle *known, int known_count);
void ov_saves_scan_everywhere(OvSaveState *st,
                              const OvSaveKnownTitle *known, int known_count);
bool ov_saves_backup(OvSaveState *st, int slot_idx, char *out_msg, size_t msgn);
bool ov_saves_restore_entry(OvSaveState *st, const OvSaveFound *entry,
                            char *out_msg, size_t msgn);
bool ov_saves_copy_to_nand(OvSaveState *st, const OvSaveFound *entry,
                           char *out_msg, size_t msgn);
