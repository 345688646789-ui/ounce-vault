#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define OV_SCREEN_W 1280
#define OV_SCREEN_H 720
#define OV_MAX_ENTRIES 1024
#define OV_MAX_PATH 512
#define OV_VISIBLE_ROWS 9

#define OV_SAFE_ZONE_ROOT "user:/project_spider"
#define OV_SAFE_ZONE_PREFIX "user:/project_spider/"

typedef enum {
    TAB_USER = 0,
    TAB_SD   = 1,
} StorageTab;

typedef enum {
    MODAL_NONE = 0,
    MODAL_CONFIRM_DELETE,
    MODAL_PROGRESS,
    MODAL_MTP,
    MODAL_NEW_FOLDER,
} ModalType;

typedef struct {
    bool     mounted;
    uint32_t mount_error; // 0 if OK, otherwise Horizon Result hex
    uint64_t total_bytes;
    uint64_t free_bytes;
} StorageInfo;

typedef struct {
    char     name[256];
    bool     is_dir;
    bool     is_safe_zone_root; // "project_spider" at user:/
    bool     is_protected;      // read-only NAND entry outside safe zone
    uint64_t size;
} FileEntry;

typedef struct {
    bool     active;
    bool     cancel_requested;
    char     title[128];
    char     current_file[256];
    uint64_t bytes_done;
    uint64_t bytes_total;
    double   speed_mbps;
    uint32_t files_done;
    uint32_t files_total;
} ProgressState;

typedef struct {
    bool     active;
    bool     session_open;
    bool     transferring;
    bool     stream_finalizing;
    bool     stream_done_ok;
    bool     has_error;
    bool     user_exposed;
    bool     sd_exposed;
    char     status_text[160];
    char     active_storage[64];
    char     op_label[32];      // "WRITING", "READING", "IDLE"
    char     current_file[256];
    uint64_t file_bytes_done;
    uint64_t file_bytes_total;
    uint64_t session_bytes;
    uint32_t files_transferred;
    double   speed_mbps;
} OvMtpState;

typedef struct {
    char     text[192];
    uint32_t accent_color;
    int      frames_left;
} ToastState;

typedef struct {
    StorageTab  active_tab;
    StorageInfo user_info;
    StorageInfo sd_info;

    char        cur_path[2][OV_MAX_PATH]; // [0]=user:, [1]=sdmc:
    FileEntry   entries[OV_MAX_ENTRIES];
    int         entry_count;
    int         selected;
    int         scroll_offset;

    ModalType     modal;
    char          confirm_target_path[OV_MAX_PATH];
    char          confirm_target_name[256];
    bool          confirm_target_is_dir;

    int           new_folder_preset_idx;

    ProgressState progress;
    OvMtpState    mtp;
    ToastState    toast;
    uint32_t      frame_counter;
} AppState;
