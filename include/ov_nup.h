#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define OV_MAX_NUPS 128
#define OV_MAX_HOME 64

#define OV_DEFAULT_KEYS_SD_PATH "/switch/ouncevault/prod.keys"
#define OV_DEFAULT_KEYS_DISPLAY "sdmc:/switch/ouncevault/prod.keys"
#define OV_LOGS_SD_DIR          "/switch/ouncevault/logs"
#define OV_LOGS_DISPLAY_DIR     "sdmc:/switch/ouncevault/logs"
#define OV_SPACE_HEADROOM       (128ULL << 20)

typedef enum {
    OV_SIG_UNKNOWN = 0,
    OV_SIG_READY,
    OV_SIG_NEED_DEPLOY,
    OV_SIG_OUTDATED,
    OV_SIG_NEED_RESTART,
    OV_SIG_OLD_HEN,
} OvNupSigStatus;

typedef enum {
    OV_DUMP_NUP = 0,
    OV_DUMP_NSP,
    OV_DUMP_NSZ,
    OV_DUMP_XCI,
    OV_DUMP_XCZ,
} OvDumpFormat;

typedef enum {
    OV_DUMP_KIND_BASE = 0,
    OV_DUMP_KIND_UPDATE,
    OV_DUMP_KIND_DLC,
} OvDumpKind;

typedef enum {
    OV_NUP_VIEW_DUMPS = 0,
    OV_NUP_VIEW_HOME,
    OV_NUP_VIEW_INCOMPLETE,
} OvNupView;

typedef struct {
    char         path[512];       // e.g. "user:/project_spider/games/Game.nup"
    char         rel_path[256];   // e.g. "games/Game.nup"
    char         filename[160];   // e.g. "Game.nup"
    char         name[128];       // Title name from control record / filename
    char         publisher[96];
    char         version[32];     // Display version
    uint64_t     title_id;
    uint64_t     size;            // Total dump bytes (single or split)
    uint64_t     est_nand_bytes;  // Estimated System Memory (NAND) needed
    int          addons;          // Bundled DLC count
    OvDumpFormat format;          // Container format (NUP/NSP/NSZ/XCI/XCZ)
    char         fmt_label[8];    // Badge text: "NUP", "NSP", "NSZ", "XCI", "XCZ"
    bool         needs_keys;      // True for encrypted containers (NSP/NSZ/XCI/XCZ)
    bool         keys_missing;    // True when needs_keys && prod.keys not found
    bool         empty_base;      // True for game-key card / empty-base .nup
    bool         is_split;        // Split directory or .00 part set
    bool         valid;           // Parsed cleanly
    bool         already_on_home; // Title ID already present in HOME list
    OvDumpKind   kind;            // Base game, standalone Update, or standalone DLC
    uint64_t     matched_home_tid;    // Matching installed HOME base TID (0 if none)
    char         matched_home_name[96];
    char         matched_base_path[512]; // For standalone Update: matching base dump in project_spider/
    bool         queued;          // Marked for batch install queue
    bool         on_sd;           // Source lives on the SD card (sdmc:/...), else NAND user:/project_spider/
    char         note[128];       // Diagnostic note if invalid, missing keys, or DLC
} OvNupItem;

typedef struct {
    uint64_t app_id;
    uint32_t version;
    char     name[128];
    char     display_version[32];
    uint64_t bytes;
    int      contents;
    bool     on_nand;
    bool     complete;
    int      dlc;
} OvHomeTitle;

typedef struct {
    bool         ready;
    OvDumpFormat format;
    bool         has_base;
    bool         has_update;
    bool         has_dlc;
    bool         patch_without_base;
    OvDumpKind   kind;
    uint64_t     target_base_tid;
    char         target_home_name[96];
    char         paired_base_path[512];
    char         content_type[48];

    bool         has_req_fw;
    uint32_t     req_fw_major, req_fw_minor, req_fw_micro;
    bool         has_console_fw;
    uint32_t     console_fw_major, console_fw_minor, console_fw_micro;
    bool         fw_too_high;

    bool         empty_base;
    bool         empty_base_has_update;

    int          dlc_count;
    uint64_t     base_bytes;
    uint64_t     update_bytes;
    uint64_t     dlc_bytes;

    uint64_t     required_bytes;
    uint64_t     headroom_bytes;
    uint64_t     free_bytes;
    bool         space_ok;
    char         storage_label[48];

    bool         needs_keys;
    bool         keys_ok;
    bool         journal_pending;

    bool         hard_blocked;
    char         hard_reason[196];
    int          warn_count;
    char         warns[5][148];
} OvPreflight;

typedef struct {
    OvNupItem      items[OV_MAX_NUPS];
    int            count;
    OvHomeTitle    home[OV_MAX_HOME];
    int            home_count;
    int            incomplete_count;

    bool           engine_ready;
    bool           nand_home_ready;
    uint64_t       nand_home_free;
    bool           keys_present;
    char           keys_path[512];
    bool           journal_pending;
    char           journal_summary[160];
    OvNupSigStatus sig_status;
    char           sig_label[96];
    bool           scanned;
    OvNupView      view_mode;
} OvNupState;

typedef bool (*OvNupProgressFn)(void *ctx, float frac, const char *stage);

#ifdef __cplusplus
extern "C" {
#endif
struct NupStream;
bool ov_nup_install_stream_to_home(struct NupStream *stream,
                                   OvNupProgressFn cb, void *ctx,
                                   char *out_msg, size_t msgn);
bool ov_nup_nand_home_free(uint64_t *out_free);
/* Same as ov_nup_install_stream_to_home(), but to_sd selects SD Card (HOME) instead of
   System Memory (NAND). The game still appears on the HOME menu either way. */
bool ov_nup_install_stream_to_home_target(struct NupStream *stream, bool to_sd,
                                         OvNupProgressFn cb, void *ctx,
                                         char *out_msg, size_t msgn);
/* Free space of the HOME title storage: SD Card (HOME) when to_sd, else NAND. */
bool ov_nup_home_free_for(bool to_sd, uint64_t *out_free);
bool ov_nup_init(OvNupState *st);
void ov_nup_exit(void);
/* Re-run live key discovery and update encrypted game entries if the keys changed. */
bool ov_nup_refresh_keys(OvNupState *st, bool force);
void ov_nup_scan(OvNupState *st, bool user_mounted);
void ov_nup_preflight(const OvNupState *st, const char *dump_path, OvPreflight *out);
bool ov_nup_deploy_plugin(OvNupState *st, char *msg, size_t msgn);
bool ov_nup_install_to_home(OvNupState *st, int item_idx,
                            OvNupProgressFn cb, void *ctx,
                            bool *out_need_restart,
                            char *out_msg, size_t msgn);
bool ov_nup_install_path_to_home(OvNupState *st, const char *nup_path,
                                 OvNupProgressFn cb, void *ctx,
                                 bool *out_need_restart,
                                 char *out_msg, size_t msgn);
/* Same, but to_sd installs to SD Card (HOME) instead of System Memory (NAND).
   nup_path may be "user:/...", "sdmc:/..." or an SD-relative "/..." path. */
bool ov_nup_install_path_to_home_target(OvNupState *st, const char *nup_path, bool to_sd,
                                       OvNupProgressFn cb, void *ctx,
                                       bool *out_need_restart,
                                       char *out_msg, size_t msgn);
/* Preflight against the chosen HOME target (to_sd = SD Card HOME). */
void ov_nup_preflight_target(const OvNupState *st, const char *dump_path, bool to_sd, OvPreflight *out);

/* Portable dump discovery (source/ov_dumpscan.c). */
typedef struct {
    char path[512];       // stdio path: "user:/project_spider/..." or "sdmc:/..."
    char rel_path[256];
    char filename[160];
    bool on_sd;
    bool is_split;
} OvDumpFound;
int  ov_dumpscan_nand(const char *root, OvDumpFound *out, int cap, int count);
int  ov_dumpscan_sd(const char *sd_root, OvDumpFound *out, int cap, int count);
bool ov_dump_name_is_dump(const char *name);
bool ov_dump_split_base(const char *name, char *base_out, size_t outn);
bool ov_sd_scan_skip_dir(const char *name, int parent_depth);
bool ov_nup_is_appledouble(const char *name);
/* "sdmc:/x" -> "/x" (installer vfs SD path); other paths unchanged. */
void ov_nup_to_vfs_path(const char *in, char *out, size_t n);
/* True for "sdmc:..." or SD-relative "/..." paths. */
bool ov_nup_path_is_sd(const char *path);
/* SD-relative "/x" -> "sdmc:/x"; other paths unchanged. */
void ov_nup_display_path(const char *path, char *out, size_t n);
bool ov_nup_home_remove(OvNupState *st, int home_idx, char *msg, size_t msgn);
bool ov_nup_home_repair(OvNupState *st, int home_idx, char *msg, size_t msgn);
bool ov_nup_clear_journal(OvNupState *st, char *msg, size_t msgn);
bool ov_nup_delete_source(const char *nup_path, char *err, size_t errn);
const char *ov_nup_get_log(void);
bool ov_nup_save_log(char *out_path, size_t pathn, char *out_msg, size_t msgn);
bool ov_nup_is_nup_name(const char *name);
bool ov_nup_is_dump_name(const char *name);
OvDumpFormat ov_nup_format_from_name(const char *name);
const char *ov_nup_format_label(OvDumpFormat fmt);

#ifdef __cplusplus
}
#endif
