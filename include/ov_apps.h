#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define OV_APPS_DIR      "user:/project_spider/apps"
#define OV_RUN_SLOT      "sdmc:/switch/.run.nro"
#define OV_RUN_SLOT_TMP  "sdmc:/switch/.run.nro.part"
#define OV_MAX_APPS      256

typedef struct {
    char     rel[400];      // path relative to OV_APPS_DIR
    char     path[512];     // full fs path
    char     file[256];     // file name
    char     title[256];
    char     author[256];
    char     version[20];
    uint64_t size;
    bool     valid_nro;     // NRO0 magic + sane size field
    bool     has_nacp;
} OvApp;

typedef struct {
    OvApp apps[OV_MAX_APPS];
    int   count;
    bool  dir_ok;           // apps folder exists / was created
    bool  user_mounted;
} OvAppList;

// Progress callback: return false to cancel.
typedef bool (*OvCopyPump)(void *ctx, uint64_t done, uint64_t total);

void ov_apps_scan(OvAppList *list, bool user_mounted);
bool ov_nro_read_meta(const char *path, OvApp *out);

// Copies src -> sdmc:/switch/.run.nro (via .part + rename), verifies sizes.
// err gets a human readable reason on failure.
bool ov_stage_run_slot(const char *src, OvCopyPump pump, void *ctx, char *err, size_t errn);

uint64_t ov_free_space(const char *device);   // "sdmc" or "user"; 0 if unknown
bool     ov_device_mounted(const char *device);
