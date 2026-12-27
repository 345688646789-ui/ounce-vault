#include "ov_gfx.h"
#include "ov_v2.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t *fb;

static void save(const char *name) {
    char p[256];
    snprintf(p, sizeof(p), "%s.ppm", name);
    FILE *f = fopen(p, "wb");
    fprintf(f, "P6\n%d %d\n255\n", OV_SCREEN_W, OV_SCREEN_H);
    for (int i = 0; i < OV_SCREEN_W * OV_SCREEN_H; i++) {
        uint32_t c = fb[i];
        fputc(c & 255, f);
        fputc((c >> 8) & 255, f);
        fputc((c >> 16) & 255, f);
    }
    fclose(f);
}

static void add_nup(OvNupState *ns, const char *rel, const char *name, uint64_t tid, const char *ver,
                    uint64_t sz, uint64_t est, bool split, bool on_home) {
    OvNupItem *it = &ns->items[ns->count++];
    memset(it, 0, sizeof(*it));
    snprintf(it->path, sizeof(it->path), "user:/project_spider/%s", rel);
    snprintf(it->rel_path, sizeof(it->rel_path), "%s", rel);
    snprintf(it->filename, sizeof(it->filename), "%s", rel);
    snprintf(it->name, sizeof(it->name), "%s", name);
    snprintf(it->version, sizeof(it->version), "%s", ver);
    it->title_id = tid;
    it->size = sz;
    it->est_nand_bytes = est;
    it->is_split = split;
    it->format = ov_nup_format_from_name(rel);
    snprintf(it->fmt_label, sizeof(it->fmt_label), "%s", ov_nup_format_label(it->format));
    it->needs_keys = (it->format != OV_DUMP_NUP);
    it->already_on_home = on_home;
    it->valid = true;
}

static void add_home(OvNupState *ns, const char *name, uint64_t app_id, const char *ver, uint64_t sz, bool ok) {
    OvHomeTitle *ht = &ns->home[ns->home_count++];
    memset(ht, 0, sizeof(*ht));
    snprintf(ht->name, sizeof(ht->name), "%s", name);
    snprintf(ht->display_version, sizeof(ht->display_version), "%s", ver);
    ht->app_id = app_id;
    ht->bytes = sz;
    ht->on_nand = true;
    ht->complete = ok;
}

int main(void) {
    ov_gfx_init();
    fb = calloc(OV_SCREEN_W * OV_SCREEN_H, 4);
    static V2State v;
    memset(&v, 0, sizeof(v));
    v.nextload_supported = true;
    v.fs.user_info.mounted = v.fs.sd_info.mounted = true;
    v.fs.user_info.total_bytes = 238ULL << 30;
    v.fs.user_info.free_bytes = 86ULL << 30;
    v.fs.sd_info.total_bytes = 30ULL << 30;
    v.fs.sd_info.free_bytes = 12ULL << 30;

    v.nup.engine_ready = true;
    v.nup.nand_home_ready = true;
    v.nup.nand_home_free = 86ULL << 30;
    v.nup.sig_status = OV_SIG_READY;
    snprintf(v.nup.sig_label, sizeof(v.nup.sig_label), "seedswap-sig v1.13.0: ACTIVE");

    add_nup(&v.nup, "games/The_Legend_of_Zelda_TOTK.nup", "The Legend of Zelda: Tears of the Kingdom",
            0x0100F2C0115B6000ULL, "v1.2.1", (uint64_t)(16.4 * (1ULL << 30)), (uint64_t)(16.7 * (1ULL << 30)), false, false);
    add_nup(&v.nup, "games/Super_Mario_Bros_Wonder.nup", "Super Mario Bros. Wonder",
            0x010015100B514000ULL, "v1.0.1", (uint64_t)(3.6 * (1ULL << 30)), (uint64_t)(3.8 * (1ULL << 30)), false, true);
    add_nup(&v.nup, "games/Metroid_Prime_Remastered.nup", "Metroid Prime Remastered",
            0x010012101468C000ULL, "v1.0.0", (uint64_t)(6.9 * (1ULL << 30)), (uint64_t)(7.1 * (1ULL << 30)), true, false);
    add_nup(&v.nup, "Hollow_Knight.nup", "Hollow Knight",
            0x0100633007D48000ULL, "v1.4.3.2", (uint64_t)(5.3 * (1ULL << 30)), (uint64_t)(5.5 * (1ULL << 30)), false, false);

    add_home(&v.nup, "Super Mario Bros. Wonder", 0x010015100B514000ULL, "v1.0.1", (uint64_t)(3.8 * (1ULL << 30)), true);
    add_home(&v.nup, "Hades", 0x0100535012974000ULL, "v1.0.38290", (uint64_t)(5.9 * (1ULL << 30)), true);

    // 1. NAND .nup tab
    v.tab = V2_TAB_NUP;
    v.nup.view_mode = OV_NUP_VIEW_DUMPS;
    v.nup_sel = 0;
    ov_v2_render(fb, OV_SCREEN_W, &v);
    save("preview_nup");

    // 2. Confirm install modal
    snprintf(v.pending_nup_name, sizeof(v.pending_nup_name), "%s", v.nup.items[0].name);
    snprintf(v.pending_nup_path, sizeof(v.pending_nup_path), "%s", v.nup.items[0].path);
    v.pending_nup_size = v.nup.items[0].size;
    v.pending_nup_need = v.nup.items[0].est_nand_bytes;
    ov_nup_preflight(&v.nup, v.pending_nup_path, &v.pending_pf);
    v.modal = V2_MODAL_CONFIRM_NUP_INSTALL;
    ov_v2_render(fb, OV_SCREEN_W, &v);
    save("preview_nup_confirm");
    v.modal = V2_MODAL_NONE;

    // 3. HOME Titles sub-view
    v.nup.view_mode = OV_NUP_VIEW_HOME;
    v.home_sel = 0;
    ov_v2_render(fb, OV_SCREEN_W, &v);
    save("preview_home_titles");

    // 4. USB OpenMTP tab transferring a >4 GB .nup
    v.tab = V2_TAB_USB;
    v.usb_running = true;
    v.fs.mtp.active = true;
    v.fs.mtp.user_exposed = v.fs.mtp.sd_exposed = true;
    v.fs.mtp.session_open = true;
    v.fs.mtp.transferring = true;
    snprintf(v.fs.mtp.op_label, 32, "RECEIVING");
    snprintf(v.fs.mtp.active_storage, 64, "1: Project Spider (NAND)");
    snprintf(v.fs.mtp.status_text, 160, "Connected to OpenMTP");
    snprintf(v.fs.mtp.current_file, 256, "games/The_Legend_of_Zelda_TOTK.nup");
    v.fs.mtp.file_bytes_total = (uint64_t)(16.4 * (1ULL << 30));
    v.fs.mtp.file_bytes_done = (uint64_t)(10.8 * (1ULL << 30));
    v.fs.mtp.speed_mbps = 46.8;
    v.fs.mtp.files_transferred = 1;
    ov_v2_render(fb, OV_SCREEN_W, &v);
    save("preview_usb");

    return 0;
}
