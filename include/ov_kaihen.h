#pragma once
#include "ov_nup.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define OV_MAX_KH_PLUGINS 32
#define OV_MAX_KH_MODS    64

typedef struct {
    char name[64];
    char display_name[96];
    char description[160];
    char dir_path[256];
    char live_status[64];
    bool boot_enabled;   // true = flags/manual.flag absent
    bool is_critical;    // true = seedswap-sig (warn before disabling!)
} OvKhPlugin;

typedef struct {
    uint64_t tid;
    char     tid_hex[20];
    char     title_name[128];
    char     dir_path[256];
    bool     has_romfs_on;
    bool     has_romfs_off;
    bool     has_exefs_on;
    bool     has_exefs_off;
    bool     has_seedswap;   // contains exefs.seedswap / standin.seedswap / romfs.replace (never touched)
    bool     mod_enabled;    // true if user romfs/ or user exefs/ is currently active
    bool     has_user_mod;   // true if any toggleable user mod exists
} OvKhMod;

typedef struct {
    OvKhPlugin plugins[OV_MAX_KH_PLUGINS];
    int        plugin_count;
    int        plugin_sel;
    int        plugin_scroll;

    OvKhMod    mods[OV_MAX_KH_MODS];
    int        mod_count;
    int        mod_sel;
    int        mod_scroll;

    bool       view_mods;    // false = Plugins, true = LayeredFS Mods
    bool       scanned;
} OvKaihenState;

void ov_kaihen_scan(OvKaihenState *st, const OvNupState *nup);
bool ov_kaihen_toggle_plugin(OvKaihenState *st, int idx, char *out_msg, size_t msgn);
bool ov_kaihen_toggle_mod(OvKaihenState *st, int idx, char *out_msg, size_t msgn);
