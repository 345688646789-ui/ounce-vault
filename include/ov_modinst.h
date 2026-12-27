#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define OV_MAX_STAGED_MODS 48
#define OV_MOD_STAGE_DIRS  3

// Staged mod found in one of the drop folders.
typedef struct {
    char     name[128];        // file/folder name (zip extension kept)
    char     path[512];        // full staging path
    char     src_label[24];    // "NAND USB" / "SD" / "SD /mods"
    bool     is_zip;
    uint64_t size;             // archive size or total folder bytes
    uint64_t unpacked;         // total uncompressed bytes of deployable files
    int      files;            // deployable file count
    bool     tid_known;
    bool     multi_tid;
    bool     needs_game_pick;  // raw romfs/exefs without Title ID
    bool     has_romfs, has_exefs, has_cheats;
    bool     valid;            // recognised LayeredFS layout
    int      rejected;         // unsafe / traversal entries skipped
    char     tid_hex[20];
    char     game_name[128];   // matched HOME title name (filled by UI)
    char     note[96];
} OvStagedMod;

typedef struct {
    OvStagedMod items[OV_MAX_STAGED_MODS];
    int  count;
    int  sel, scroll;
    bool scanned;
    int  subview;              // 0 = Plugins, 1 = Installed Mods, 2 = Install Mods
} OvModInstallState;

// Progress callback: return false to cancel.
typedef bool (*OvModProgressFn)(void *ctx, uint64_t done, uint64_t total,
                                int files_done, int files_total, const char *current);

typedef struct {
    uint64_t tid;
    char     name[128];
} OvModHomeTitle;

// Layout classification of a single archive/folder relative path.
typedef struct {
    bool unsafe;       // traversal / absolute path
    bool ignored;      // junk (__MACOSX, .DS_Store) or unrecognised
    bool has_tid;
    char tid_hex[20];
    char rel[512];     // path relative to contents/<TID>/ (e.g. "romfs/x/y.bin")
    bool protected_ss; // collides with a SeedSwap core file
} OvModPathInfo;

void ov_modinst_scan(OvModInstallState *st, const OvModHomeTitle *home, int home_count);
bool ov_modinst_install(const OvStagedMod *m, const char *tid_hex, uint64_t sd_free, bool sd_free_known,
                        OvModProgressFn cb, void *ctx, char *msg, size_t msgn);
int  ov_modinst_manifest_count(const char *tid_hex);
bool ov_modinst_uninstall_tid(const char *tid_hex, char *msg, size_t msgn);
bool ov_modinst_delete_source(const OvStagedMod *m, char *msg, size_t msgn);

// Pure helpers (also used by host tests)
bool ov_modinst_classify(const char *entry_path, OvModPathInfo *out);
bool ov_modinst_is_seedswap_protected(const char *rel_in_tid);

// Test hook: override roots (NULL keeps default). contents = LayeredFS root.
void ov_modinst_set_roots(const char *contents_root, const char *manifest_dir,
                          const char *stage_user, const char *stage_sd, const char *stage_sd2);
