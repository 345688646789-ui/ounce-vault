#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define OV_MAX_NUPS 64
#define OV_MAX_HOME 64

typedef enum {
    OV_SIG_UNKNOWN = 0,
    OV_SIG_READY,
    OV_SIG_NEED_DEPLOY,
    OV_SIG_OUTDATED,
    OV_SIG_NEED_RESTART,
    OV_SIG_OLD_HEN,
} OvNupSigStatus;

typedef struct {
    char     path[512];       // e.g. "user:/project_spider/games/Game.nup"
    char     rel_path[256];   // e.g. "games/Game.nup"
    char     filename[160];   // e.g. "Game.nup"
    char     name[128];       // Title name from NUP control record
    char     publisher[96];
    char     version[32];     // Display version
    uint64_t title_id;
    uint64_t size;            // Total .nup bytes (single or split)
    uint64_t est_nand_bytes;  // Estimated System Memory (NAND) needed
    int      addons;          // Bundled DLC count in .nup
    bool     is_split;        // Split .nup directory or part set
    bool     valid;           // Parsed cleanly by nup_open
    bool     already_on_home; // Title ID already present in HOME list
    char     note[128];       // Diagnostic note if invalid or bundled DLC
} OvNupItem;

typedef struct {
    uint64_t app_id;
    uint32_t version;
    char     name[128];
    char     display_version[32];
    uint64_t bytes;
    bool     on_nand;
    bool     complete;
    int      dlc;
} OvHomeTitle;

typedef struct {
    OvNupItem      items[OV_MAX_NUPS];
    int            count;
    OvHomeTitle    home[OV_MAX_HOME];
    int            home_count;

    bool           engine_ready;
    bool           nand_home_ready;
    uint64_t       nand_home_free;
    OvNupSigStatus sig_status;
    char           sig_label[96];
    bool           scanned;
    bool           view_home; // false = NAND .nup list, true = HOME Titles list
} OvNupState;

typedef bool (*OvNupProgressFn)(void *ctx, float frac, const char *stage);

bool ov_nup_init(OvNupState *st);
void ov_nup_exit(void);
void ov_nup_scan(OvNupState *st, bool user_mounted);
bool ov_nup_deploy_plugin(OvNupState *st, char *msg, size_t msgn);
bool ov_nup_install_to_home(OvNupState *st, int item_idx,
                            OvNupProgressFn cb, void *ctx,
                            bool *out_need_restart,
                            char *out_msg, size_t msgn);
bool ov_nup_install_path_to_home(OvNupState *st, const char *nup_path,
                                 OvNupProgressFn cb, void *ctx,
                                 bool *out_need_restart,
                                 char *out_msg, size_t msgn);
bool ov_nup_home_remove(OvNupState *st, int home_idx, char *msg, size_t msgn);
bool ov_nup_home_repair(OvNupState *st, int home_idx, char *msg, size_t msgn);
bool ov_nup_delete_source(const char *nup_path, char *err, size_t errn);
bool ov_nup_is_nup_name(const char *name);
