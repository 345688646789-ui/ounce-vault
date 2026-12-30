// OunceVault — offline Per-Game Extras Finder.
// Scans the SD card (sdmc:/) and NAND user:/project_spider/ for everything that belongs to one
// installed HOME game: updates, DLC, LayeredFS / nx2-flow mods, save backups and custom covers.
// Pure stdio + dirent, so the same file builds for Switch 2 (devkitA64) and the Linux host tests.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OV_EXTRAS_MAX_ITEMS   64
#define OV_EXTRAS_MAX_DEPTH   5
#define OV_EXTRAS_PATH_MAX    512

typedef enum {
    OV_EXTRA_UPDATE = 0,
    OV_EXTRA_DLC,
    OV_EXTRA_MOD,
    OV_EXTRA_SAVE,
    OV_EXTRA_COVER,
    OV_EXTRA_KIND_COUNT,
} OvExtraKind;

// Result of classifying one dump file name against a game.
typedef enum {
    OV_EXTRA_CLASS_NONE = 0,   // not related (or the base game itself)
    OV_EXTRA_CLASS_UPDATE,
    OV_EXTRA_CLASS_DLC,
} OvExtraClass;

typedef struct {
    OvExtraKind kind;
    char        path[OV_EXTRAS_PATH_MAX];  // full path, e.g. "sdmc:/games/Game [0100...0800][v1].nsp"
    char        name[160];                 // file / folder name
    char        note[64];                  // short status, e.g. "Enabled", "Disabled", "ZIP archive"
    uint64_t    size;                      // bytes (folder: bounded recursive sum)
    uint64_t    tid;                       // TitleID found in the name (0 if matched by game name)
    bool        is_dir;
    bool        disabled;                  // mods: currently disabled
    bool        can_toggle;                // mods: installed directory that can be renamed to/from .disabled
    bool        size_partial;              // folder size hit the walk budget
} OvExtraItem;

typedef struct {
    uint64_t    tid;        // HOME title id as listed
    uint64_t    base_tid;   // tid & ~0xFFFULL
    char        name[128];  // game display name
    OvExtraItem items[OV_EXTRAS_MAX_ITEMS];
    int         count;
    int         counts[OV_EXTRA_KIND_COUNT];
    bool        truncated;  // more matches existed than OV_EXTRAS_MAX_ITEMS
    bool        scanned;
} OvExtrasResult;

// Roots. Defaults: "sdmc:/" and "user:/project_spider". Host tests point them at temp dirs.
void ov_extras_set_roots(const char *sd_root, const char *user_root);
const char *ov_extras_sd_root(void);
const char *ov_extras_user_root(void);

uint64_t ov_extras_base_tid(uint64_t tid);
uint64_t ov_extras_update_tid(uint64_t tid);

// Find the first 16-hex-digit TitleID in a name. Returns false if none.
bool ov_extras_extract_tid(const char *name, uint64_t *out_tid);

// Classify a dump file name (.nsp/.nsz/.xci/.xcz/.nup) for the game with base_tid.
OvExtraClass ov_extras_classify_dump(const char *filename, uint64_t base_tid, uint64_t *out_found_tid);

const char *ov_extras_kind_label(OvExtraKind k);

// Full offline scan for one game. user_mounted = false skips the NAND root.
void ov_extras_scan(OvExtrasResult *r, uint64_t tid, const char *game_name, bool user_mounted);

// Toggle an installed mod directory between <path> and <path>.disabled with rename().
// On success the item is updated in place (path / name / disabled / note).
bool ov_extras_toggle_mod(OvExtraItem *it, char *msg, size_t msgn);

#ifdef __cplusplus
}
#endif
