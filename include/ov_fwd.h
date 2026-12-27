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
    bool     sw2;           // RSA-3072 ACID (Switch 2 donor)
} OvDonor;

typedef struct {
    OvFwdApp apps[OV_MAX_FWD_APPS];
    int count;
    OvDonor donors[OV_MAX_DONORS];
    int donor_count;
    int donor_sel;
    int built_count;        // .nsp files already in OV_FWD_DIR
} OvFwdState;

typedef void (*OvFwdProgress)(void *ctx, int pct, const char *stage);

void ov_fwd_scan(OvFwdState *fs);
bool ov_fwd_build(OvFwdState *fs, int app_idx, OvFwdProgress cb, void *ctx,
                  char *out_path, size_t out_cap, char *err, size_t errn);
