#pragma once
#include "ov_apps.h"
#include "ov_fwd.h"
#include "ov_nup.h"
#include "ov_blacklist.h"
#include "ov_saves.h"
#include "ov_cover.h"
#include "ov_kaihen.h"
#include "ov_modinst.h"
#include "ov_types.h"
#include "ov_move.h"
#include "ov_arcade.h"
#include "ov_extras.h"

typedef enum {
    V2_TAB_USB = 0,
    V2_TAB_NUP,
    V2_TAB_LAUNCHER,
    V2_TAB_FORWARDERS,
    V2_TAB_KAIHEN,
    V2_TAB_FILES,
    V2_TAB_THEMES,
    V2_TAB_LOG,
    V2_TAB_COUNT,
} V2Tab;

typedef enum {
    V2_MODAL_NONE = 0,
    V2_MODAL_PROGRESS,
    V2_MODAL_CONFIRM_DELETE,
    V2_MODAL_CONFIRM_LAUNCH,
    V2_MODAL_CONFIRM_NUP_INSTALL,
    V2_MODAL_POST_NUP_INSTALL,
    V2_MODAL_CONFIRM_HOME_REMOVE,
    V2_MODAL_BLACKLIST,
    V2_MODAL_CONFIRM_FWD_INSTALL,
    V2_MODAL_SAVES,
    V2_MODAL_COVER,
    V2_MODAL_CONFIRM_KAIHEN_CRIT,
    V2_MODAL_INFO,
    V2_MODAL_MOD_CONFIRM,
    V2_MODAL_MOD_PICK,
    V2_MODAL_MOD_POST,
    V2_MODAL_CONFIRM_MOD_UNINSTALL,
    V2_MODAL_CONFIRM_USER_ROOT,
    V2_MODAL_CONFIRM_USER_ROOT_USB,
    V2_MODAL_EXTRAS,          // Per-game Extras Finder (HOME)
} V2Modal;

typedef struct {
    V2Tab      tab;
    AppState   fs;
    OvAppList  apps;
    OvFwdState fwd;
    OvNupState nup;

    int  app_sel, app_scroll;
    int  fwd_sel, fwd_scroll;
    int  nup_sel, nup_scroll;
    int  home_sel, home_scroll;
    int  inc_sel, inc_scroll;
    int  log_scroll;
    int  theme_focus_sec; // 0 = Color Themes, 1 = UI Layout, 2 = Music
    int  bgm_sel;
    int  theme_sel;
    int  layout_sel;
    int  pending_remove_home_idx;

    bool usb_running;
    bool files_root_user_confirmed; // Files tab: warning accepted this session
    bool usb_root_user_on;          // USB tab opt-in, OFF every boot
    int  files_root_return_tab;     // Files storage to restore if warning is cancelled
    bool files_move_active;         // Files tab: an item is picked up for moving
    bool files_move_is_dir;
    char files_move_src[OV_MAX_PATH];
    char files_move_name[256];
    bool usb_failed;
    bool nextload_supported;

    V2Modal modal;
    char     prog_title[96];
    char     prog_file[256];
    char     prog_stage[160];
    uint64_t prog_done;
    uint64_t prog_total;
    int      prog_pct;
    double   prog_speed;
    bool     prog_cancel;
    bool     prog_cancellable;

    // Pending game dump install target + cached Preflight results (computed once on selection)
    char         pending_nup_path[512];
    char         pending_nup_name[128];
    uint64_t     pending_nup_tid;
    uint64_t     pending_nup_size;
    uint64_t     pending_nup_need;
    OvDumpFormat pending_nup_fmt;
    int          pending_nup_addons;
    bool         pending_nup_keys_missing;
    OvPreflight  pending_pf;
    bool         post_nup_need_restart;
    char         post_nup_msg[400];

    char info_title[96];
    char info_lines[8][180];
    int  info_count;
    bool info_bad;

    char         fwd_last[256];
    bool         fwd_last_ok;
    OvFwdApp     pending_fwd_app;
    OvFwdOptions pending_fwd_opts;
    uint64_t     pending_fwd_salt;

    OvBlacklistStatus bl_status;
    OvSaveState       saves;
    OvCoverState      cover;
    OvKaihenState     kaihen;
    int               pending_kh_plugin_idx;

    bool              pending_auto_delete;
    bool              install_to_sd;      // Games tab target: false = NAND (HOME), true = SD Card (HOME)
    bool              pending_is_queue;
    int               pending_queue_count;
    uint64_t          pending_queue_need;
    uint64_t          pending_queue_size;

    OvModInstallState modinst;
    int               mod_pick_sel, mod_pick_scroll;
    char              mod_target_tid[20];
    char              mod_target_name[128];
    bool              mod_pick_then_confirm;
    OvStagedMod       mod_last_installed;
    bool              mod_last_source_exists;
    char              mod_result_msg[300];

    bool             arcade_open;
    bool             arcade_install_done;
    char             arcade_install_title[128];
    OvArcadeState    arcade;
    OvArcadeProgress arcade_prog;

    // Per-game Extras Finder (Games -> HOME, [L3] / touch "Extras")
    OvExtrasResult   extras;
    int              extras_filter;   // 0 = All, 1..5 = OV_EXTRA_* + 1
    int              extras_sel;      // index within the filtered view
    int              extras_scroll;
    int              extras_home_idx; // HOME entry the finder was opened for
    bool             extras_info;     // showing the full path / info page for the selected item
    bool             extras_return;   // reopen the finder after the install confirm / cover / saves modal closes

    ToastState toast;
    uint32_t   frame_counter;
} V2State;

void ov_v2_render(uint32_t *fb_pixels, int stride_px, const V2State *v);
