#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define OV_FWD_DIR      "sdmc:/switch/ouncevault/forwarders"
#define OV_MAX_FWD_APPS 512
#define OV_MAX_DONORS   16

typedef struct {
    char     path[512];     // fs path on sdmc:
    char     sd_path[512];  // path as the loader sees it: /switch/...
    char     file[256];
    char     title[256];
    char     author[256];
    char     version[20];
    uint64_t size;
    bool     valid_nro;
    bool     has_icon;
    bool     has_spaces;    // loader cannot handle spaces in paths
} OvFwdApp;

typedef struct {
    char     path[512];
    char     label[96];
    uint64_t host_pid;
    uint64_t pid_min;
    uint64_t pid_max;
    bool     sw2;           // RSA-3072 ACID (Switch 2 donor)
    bool     has_codeinfo;  // has sibling 0x1a4 codeinfo.bin in HOSTS_DIR (ready for HOME install)
} OvDonor;

typedef struct {
    OvFwdApp apps[OV_MAX_FWD_APPS];
    int count;
    OvDonor donors[OV_MAX_DONORS];
    int donor_count;
    int donor_sel;
    int built_count;        // .nsp files already in OV_FWD_DIR
    int harvested_count;    // Switch 2 donors auto-harvested from console
    bool scanned;           // true after first local SD scan
} OvFwdState;

typedef struct {
    uint64_t title_id;        // 0 = deterministic from sd_path
    bool     no_user_select;  // skip Switch user profile picker on launch
    bool     return_to_menu;  // exit back to hbmenu instead of HOME
    bool     install_to_home; // true = build .nsp + install directly to HOME (NAND); false = build .nsp only
} OvFwdOptions;

typedef void (*OvFwdProgress)(void *ctx, int pct, const char *stage);

void ov_fwd_scan(OvFwdState *fs);
void ov_fwd_rescan_donors(OvFwdState *fs);
int  ov_fwd_harvest_console_donors(int max_to_harvest);
bool ov_fwd_inspect_nro(const char *fs_path, OvFwdApp *out);
uint64_t ov_fwd_compute_tid(const OvDonor *dn, const char *sd_path, uint64_t salt);

bool ov_fwd_build(OvFwdState *fs, int app_idx, OvFwdProgress cb, void *ctx,
                  char *out_path, size_t out_cap, char *err, size_t errn);

bool ov_fwd_build_and_install(OvFwdState *fs, const OvFwdApp *app, const OvFwdOptions *opts,
                              const char *keys_path, OvFwdProgress cb, void *ctx,
                              bool *out_need_restart, uint64_t *out_tid,
                              char *out_nsp_path, size_t nsp_cap,
                              char *out_msg, size_t msgn);
