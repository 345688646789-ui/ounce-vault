#include "ov_kaihen.h"

#include <ctype.h>
#include <dirent.h>
#include <json-c/json.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

void app_log(const char *fmt, ...);

static bool path_exists(const char *p) {
    struct stat sb;
    return stat(p, &sb) == 0;
}

static bool dir_exists(const char *p) {
    struct stat sb;
    return stat(p, &sb) == 0 && S_ISDIR(sb.st_mode);
}

static bool is_hex16(const char *s) {
    if (!s || strlen(s) != 16) return false;
    for (int i = 0; i < 16; i++) {
        if (!isxdigit((unsigned char)s[i])) return false;
    }
    return true;
}

static void parse_toolbox_json(const char *path, OvKhPlugin *pl) {
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 32768) { fclose(f); return; }
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return; }
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[got] = 0;

    struct json_object *root = json_tokener_parse(buf);
    free(buf);
    if (!root) return;
    struct json_object *v = NULL;
    if (json_object_object_get_ex(root, "name", &v) && json_object_is_type(v, json_type_string)) {
        snprintf(pl->display_name, sizeof(pl->display_name), "%.95s", json_object_get_string(v));
    }
    if (json_object_object_get_ex(root, "description", &v) && json_object_is_type(v, json_type_string)) {
        snprintf(pl->description, sizeof(pl->description), "%.159s", json_object_get_string(v));
    }
    json_object_put(root);
}

#ifndef OV_SWITCH1
static void lookup_plugin_status(const char *status_buf, const char *name, char *out, size_t cap) {
    snprintf(out, cap, "Not in status file");
    if (!status_buf || !status_buf[0] || !name || !name[0]) return;
    const char *p = status_buf;
    size_t nlen = strlen(name);
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t llen = eol ? (size_t)(eol - p) : strlen(p);
        while (llen > 0 && (p[llen - 1] == '\r' || p[llen - 1] == ' ')) llen--;
        if (llen >= nlen && strncasecmp(p, name, nlen) == 0 &&
            (llen == nlen || p[nlen] == ':' || p[nlen] == '=' || p[nlen] == ' ' || p[nlen] == '\t')) {
            const char *val = p + nlen;
            while (val < p + llen && (*val == ':' || *val == '=' || *val == ' ' || *val == '\t')) val++;
            size_t vlen = (size_t)((p + llen) - val);
            if (vlen > 0) {
                if (vlen >= cap) vlen = cap - 1;
                memcpy(out, val, vlen);
                out[vlen] = 0;
            } else {
                snprintf(out, cap, "Listed");
            }
            return;
        }
        if (!eol) break;
        p = eol + 1;
    }
}

static bool has_nso_in_dir(const char *dir, const char *name) {
    char p[320];
    snprintf(p, sizeof(p), "%s/%s.nso", dir, name);
    if (path_exists(p)) return true;
    DIR *d = opendir(dir);
    if (!d) return false;
    bool found = false;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        size_t l = strlen(de->d_name);
        if (l > 4 && strcasecmp(de->d_name + l - 4, ".nso") == 0) { found = true; break; }
    }
    closedir(d);
    return found;
}
#endif

static int cmp_plugin(const void *a, const void *b) {
    return strcasecmp(((const OvKhPlugin *)a)->name, ((const OvKhPlugin *)b)->name);
}

static int cmp_mod(const void *a, const void *b) {
    return strcasecmp(((const OvKhMod *)a)->tid_hex, ((const OvKhMod *)b)->tid_hex);
}

void ov_kaihen_scan(OvKaihenState *st, const OvNupState *nup) {
    if (!st) return;
    bool prev_view = st->view_mods;
    int prev_psel = st->plugin_sel, prev_pscroll = st->plugin_scroll;
    int prev_msel = st->mod_sel, prev_mscroll = st->mod_scroll;

    memset(st, 0, sizeof(*st));
    st->view_mods = prev_view;

#ifdef OV_SWITCH1
    // Switch 1 (Atmosphere): scan sdmc:/atmosphere/contents/ for Sysmodules & LayeredFS Mods
    DIR *ad = opendir("sdmc:/atmosphere/contents");
    if (ad) {
        struct dirent *de;
        while ((de = readdir(ad)) != NULL) {
            if (!is_hex16(de->d_name)) continue;
            char cdir[256];
            int n = snprintf(cdir, sizeof(cdir), "sdmc:/atmosphere/contents/%s", de->d_name);
            if (n <= 0 || (size_t)n >= sizeof(cdir)) continue;
            if (!dir_exists(cdir)) continue;

            char p[300], p2[300], p3[300];
            snprintf(p, sizeof(p), "%s/exefs.nsp", cdir);
            snprintf(p2, sizeof(p2), "%s/flags/boot2.flag", cdir);
            snprintf(p3, sizeof(p3), "%s/flags/boot2.flag.disabled", cdir);
            bool is_sysmod = path_exists(p) || path_exists(p2) || path_exists(p3);

            if (is_sysmod && st->plugin_count < OV_MAX_KH_PLUGINS) {
                OvKhPlugin *pl = &st->plugins[st->plugin_count++];
                memset(pl, 0, sizeof(*pl));
                snprintf(pl->name, sizeof(pl->name), "%.63s", de->d_name);
                snprintf(pl->display_name, sizeof(pl->display_name), "%.95s", de->d_name);
                snprintf(pl->dir_path, sizeof(pl->dir_path), "%.255s", cdir);
                pl->is_critical = false;
                char tb[300];
                snprintf(tb, sizeof(tb), "%s/toolbox.json", cdir);
                parse_toolbox_json(tb, pl);
                pl->boot_enabled = path_exists(p2);
                snprintf(pl->live_status, sizeof(pl->live_status), "%s", pl->boot_enabled ? "boot2.flag ON" : "boot2.flag OFF");
            }

            snprintf(p, sizeof(p), "%s/romfs", cdir);          bool has_romfs_on  = dir_exists(p);
            snprintf(p, sizeof(p), "%s/romfs.disabled", cdir); bool has_romfs_off = dir_exists(p);
            snprintf(p, sizeof(p), "%s/exefs", cdir);          bool has_exefs_on  = dir_exists(p);
            snprintf(p, sizeof(p), "%s/exefs.disabled", cdir); bool has_exefs_off = dir_exists(p);
            if ((has_romfs_on || has_romfs_off || has_exefs_on || has_exefs_off) && st->mod_count < OV_MAX_KH_MODS) {
                OvKhMod *m = &st->mods[st->mod_count++];
                memset(m, 0, sizeof(*m));
                m->tid = strtoull(de->d_name, NULL, 16);
                snprintf(m->tid_hex, sizeof(m->tid_hex), "%016llX", (unsigned long long)m->tid);
                snprintf(m->dir_path, sizeof(m->dir_path), "%.255s", cdir);
                if (nup) {
                    for (int i = 0; i < nup->home_count; i++) {
                        if (nup->home[i].app_id == m->tid) {
                            snprintf(m->title_name, sizeof(m->title_name), "%.127s", nup->home[i].name);
                            break;
                        }
                    }
                }
                if (!m->title_name[0]) snprintf(m->title_name, sizeof(m->title_name), "Title %016llX", (unsigned long long)m->tid);
                m->has_romfs_on = has_romfs_on;
                m->has_romfs_off = has_romfs_off;
                m->has_exefs_on = has_exefs_on;
                m->has_exefs_off = has_exefs_off;
                m->has_user_mod = true;
                m->mod_enabled = (has_romfs_on || has_exefs_on);
            }
        }
        closedir(ad);
    }
    if (st->plugin_count > 1) qsort(st->plugins, (size_t)st->plugin_count, sizeof(OvKhPlugin), cmp_plugin);
    if (st->mod_count > 1) qsort(st->mods, (size_t)st->mod_count, sizeof(OvKhMod), cmp_mod);
    st->plugin_sel = prev_psel < st->plugin_count ? prev_psel : (st->plugin_count > 0 ? st->plugin_count - 1 : 0);
    st->plugin_scroll = prev_pscroll;
    st->mod_sel = prev_msel < st->mod_count ? prev_msel : (st->mod_count > 0 ? st->mod_count - 1 : 0);
    st->mod_scroll = prev_mscroll;
    st->scanned = true;
    return;
#else
    // Read /kaihen/plugin-status.txt if present
    char *status_buf = NULL;
    {
        FILE *sf = fopen("sdmc:/kaihen/plugin-status.txt", "rb");
        if (sf) {
            fseek(sf, 0, SEEK_END);
            long sz = ftell(sf);
            fseek(sf, 0, SEEK_SET);
            if (sz > 0 && sz <= 65536) {
                status_buf = (char *)malloc((size_t)sz + 1);
                if (status_buf) {
                    size_t got = fread(status_buf, 1, (size_t)sz, sf);
                    status_buf[got] = 0;
                }
            }
            fclose(sf);
        }
    }

    // 1. Scan sdmc:/kaihen/plugins/
    DIR *pd = opendir("sdmc:/kaihen/plugins");
    if (pd) {
        struct dirent *de;
        while ((de = readdir(pd)) != NULL && st->plugin_count < OV_MAX_KH_PLUGINS) {
            if (de->d_name[0] == '.') continue;
            char pdir[256];
            int n = snprintf(pdir, sizeof(pdir), "sdmc:/kaihen/plugins/%s", de->d_name);
            if (n <= 0 || (size_t)n >= sizeof(pdir)) continue;

            struct stat sb;
            if (stat(pdir, &sb) != 0) continue;
            if (S_ISDIR(sb.st_mode)) {
                if (!has_nso_in_dir(pdir, de->d_name)) continue;
                OvKhPlugin *pl = &st->plugins[st->plugin_count++];
                memset(pl, 0, sizeof(*pl));
                snprintf(pl->name, sizeof(pl->name), "%.63s", de->d_name);
                snprintf(pl->display_name, sizeof(pl->display_name), "%.95s", de->d_name);
                snprintf(pl->dir_path, sizeof(pl->dir_path), "%.255s", pdir);
                pl->is_critical = (strcasecmp(pl->name, "seedswap-sig") == 0);

                char tb[300], mf[300];
                snprintf(tb, sizeof(tb), "%s/toolbox.json", pdir);
                parse_toolbox_json(tb, pl);
                snprintf(mf, sizeof(mf), "%s/flags/manual.flag", pdir);
                pl->boot_enabled = !path_exists(mf);
                lookup_plugin_status(status_buf, pl->name, pl->live_status, sizeof(pl->live_status));
            }
        }
        closedir(pd);
    }
    free(status_buf);
    if (st->plugin_count > 1) qsort(st->plugins, (size_t)st->plugin_count, sizeof(OvKhPlugin), cmp_plugin);

    // 2. Scan sdmc:/kaihen/contents/
    DIR *cd = opendir("sdmc:/kaihen/contents");
    if (cd) {
        struct dirent *de;
        while ((de = readdir(cd)) != NULL && st->mod_count < OV_MAX_KH_MODS) {
            if (!is_hex16(de->d_name)) continue;
            char cdir[256];
            int n = snprintf(cdir, sizeof(cdir), "sdmc:/kaihen/contents/%s", de->d_name);
            if (n <= 0 || (size_t)n >= sizeof(cdir)) continue;
            if (!dir_exists(cdir)) continue;

            OvKhMod *m = &st->mods[st->mod_count++];
            memset(m, 0, sizeof(*m));
            m->tid = strtoull(de->d_name, NULL, 16);
            snprintf(m->tid_hex, sizeof(m->tid_hex), "%016llX", (unsigned long long)m->tid);
            snprintf(m->dir_path, sizeof(m->dir_path), "%.255s", cdir);

            // Match title name from HOME list if available
            if (nup) {
                for (int i = 0; i < nup->home_count; i++) {
                    if (nup->home[i].app_id == m->tid) {
                        snprintf(m->title_name, sizeof(m->title_name), "%.127s", nup->home[i].name);
                        break;
                    }
                }
            }
            if (!m->title_name[0]) snprintf(m->title_name, sizeof(m->title_name), "Title %016llX", (unsigned long long)m->tid);

            char p[300];
            snprintf(p, sizeof(p), "%s/romfs", cdir);          m->has_romfs_on  = dir_exists(p);
            snprintf(p, sizeof(p), "%s/romfs.disabled", cdir); m->has_romfs_off = dir_exists(p);
            snprintf(p, sizeof(p), "%s/exefs", cdir);          m->has_exefs_on  = dir_exists(p);
            snprintf(p, sizeof(p), "%s/exefs.disabled", cdir); m->has_exefs_off = dir_exists(p);

            // Detect SeedSwap system entries (NEVER modified by mod toggle)
            snprintf(p, sizeof(p), "%s/exefs.seedswap", cdir);   if (path_exists(p)) m->has_seedswap = true;
            snprintf(p, sizeof(p), "%s/standin.seedswap", cdir); if (path_exists(p)) m->has_seedswap = true;
            snprintf(p, sizeof(p), "%s/romfs.replace", cdir);    if (path_exists(p)) m->has_seedswap = true;

            m->has_user_mod = (m->has_romfs_on || m->has_romfs_off || m->has_exefs_on || m->has_exefs_off);
            m->mod_enabled = (m->has_romfs_on || m->has_exefs_on);
        }
        closedir(cd);
    }
    if (st->mod_count > 1) qsort(st->mods, (size_t)st->mod_count, sizeof(OvKhMod), cmp_mod);

    st->plugin_sel = prev_psel < st->plugin_count ? prev_psel : (st->plugin_count > 0 ? st->plugin_count - 1 : 0);
    st->plugin_scroll = prev_pscroll;
    st->mod_sel = prev_msel < st->mod_count ? prev_msel : (st->mod_count > 0 ? st->mod_count - 1 : 0);
    st->mod_scroll = prev_mscroll;
    st->scanned = true;
#endif
}

bool ov_kaihen_toggle_plugin(OvKaihenState *st, int idx, char *out_msg, size_t msgn) {
    if (!st || idx < 0 || idx >= st->plugin_count) {
        snprintf(out_msg, msgn, "No plugin selected.");
        return false;
    }
    OvKhPlugin *pl = &st->plugins[idx];
    char flags_dir[300], mf[320];
    snprintf(flags_dir, sizeof(flags_dir), "%s/flags", pl->dir_path);
#ifdef OV_SWITCH1
    char mf_off[336];
    snprintf(mf, sizeof(mf), "%s/boot2.flag", flags_dir);
    snprintf(mf_off, sizeof(mf_off), "%s/boot2.flag.disabled", flags_dir);
    if (pl->boot_enabled) {
        if (rename(mf, mf_off) != 0 && unlink(mf) != 0 && path_exists(mf)) {
            snprintf(out_msg, msgn, "Failed to disable %s", mf);
            return false;
        }
        pl->boot_enabled = false;
        snprintf(pl->live_status, sizeof(pl->live_status), "boot2.flag OFF");
        snprintf(out_msg, msgn, "Disabled Atmosphere sysmodule '%s' (reboot to apply).", pl->display_name);
    } else {
        mkdir(flags_dir, 0777);
        if (path_exists(mf_off)) {
            if (rename(mf_off, mf) != 0) {
                snprintf(out_msg, msgn, "Failed to enable %s", mf);
                return false;
            }
        } else {
            FILE *f = fopen(mf, "wb");
            if (!f) {
                snprintf(out_msg, msgn, "Failed to create %s", mf);
                return false;
            }
            fclose(f);
        }
        pl->boot_enabled = true;
        snprintf(pl->live_status, sizeof(pl->live_status), "boot2.flag ON");
        snprintf(out_msg, msgn, "Enabled Atmosphere sysmodule '%s' (reboot to apply).", pl->display_name);
    }
    app_log("Atmosphere sysmodule toggle: %s", out_msg);
    return true;
#else
    snprintf(mf, sizeof(mf), "%s/manual.flag", flags_dir);

    if (pl->boot_enabled) {
        mkdir(flags_dir, 0777);
        FILE *f = fopen(mf, "wb");
        if (!f) {
            snprintf(out_msg, msgn, "Failed to create %s", mf);
            return false;
        }
        fclose(f);
        pl->boot_enabled = false;
        snprintf(out_msg, msgn, "Disabled boot auto-start for '%s' (reboot/relaunch kaiHEN to apply).", pl->display_name);
    } else {
        if (unlink(mf) != 0 && path_exists(mf)) {
            snprintf(out_msg, msgn, "Failed to remove %s", mf);
            return false;
        }
        pl->boot_enabled = true;
        snprintf(out_msg, msgn, "Enabled boot auto-start for '%s' (reboot/relaunch kaiHEN to apply).", pl->display_name);
    }
    app_log("kaiHEN plugin toggle: %s", out_msg);
    return true;
#endif
}

bool ov_kaihen_toggle_mod(OvKaihenState *st, int idx, char *out_msg, size_t msgn) {
    if (!st || idx < 0 || idx >= st->mod_count) {
        snprintf(out_msg, msgn, "No mod entry selected.");
        return false;
    }
    OvKhMod *m = &st->mods[idx];
    if (!m->has_user_mod) {
        snprintf(out_msg, msgn, "SeedSwap system entry only (no user romfs/ or exefs/ mod to toggle).");
        return false;
    }

    char on_p[300], off_p[300];
    bool changed = false;

    if (m->mod_enabled) {
        // Turn OFF: rename romfs -> romfs.disabled, exefs -> exefs.disabled (leaving SeedSwap files untouched)
        if (m->has_romfs_on && !m->has_romfs_off) {
            snprintf(on_p, sizeof(on_p), "%s/romfs", m->dir_path);
            snprintf(off_p, sizeof(off_p), "%s/romfs.disabled", m->dir_path);
            if (rename(on_p, off_p) == 0) { m->has_romfs_on = false; m->has_romfs_off = true; changed = true; }
        }
        if (m->has_exefs_on && !m->has_exefs_off) {
            snprintf(on_p, sizeof(on_p), "%s/exefs", m->dir_path);
            snprintf(off_p, sizeof(off_p), "%s/exefs.disabled", m->dir_path);
            if (rename(on_p, off_p) == 0) { m->has_exefs_on = false; m->has_exefs_off = true; changed = true; }
        }
        m->mod_enabled = (m->has_romfs_on || m->has_exefs_on);
        if (changed) {
            snprintf(out_msg, msgn, "Disabled LayeredFS mod for %s (SeedSwap files untouched).", m->title_name);
        } else {
            snprintf(out_msg, msgn, "Could not disable mod (check for conflicting .disabled folder).");
            return false;
        }
    } else {
        // Turn ON: rename romfs.disabled -> romfs, exefs.disabled -> exefs
        if (m->has_romfs_off && !m->has_romfs_on) {
            snprintf(off_p, sizeof(off_p), "%s/romfs.disabled", m->dir_path);
            snprintf(on_p, sizeof(on_p), "%s/romfs", m->dir_path);
            if (rename(off_p, on_p) == 0) { m->has_romfs_off = false; m->has_romfs_on = true; changed = true; }
        }
        if (m->has_exefs_off && !m->has_exefs_on) {
            snprintf(off_p, sizeof(off_p), "%s/exefs.disabled", m->dir_path);
            snprintf(on_p, sizeof(on_p), "%s/exefs", m->dir_path);
            if (rename(off_p, on_p) == 0) { m->has_exefs_off = false; m->has_exefs_on = true; changed = true; }
        }
        m->mod_enabled = (m->has_romfs_on || m->has_exefs_on);
        if (changed) {
            snprintf(out_msg, msgn, "Enabled LayeredFS mod for %s.", m->title_name);
        } else {
            snprintf(out_msg, msgn, "Could not enable mod.");
            return false;
        }
    }
    app_log("kaiHEN mod toggle: %s", out_msg);
    return true;
}
