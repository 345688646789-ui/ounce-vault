#include "ov_saves.h"
#include "ov_safety.h"

#include <switch.h>
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

void app_log(const char *fmt, ...);

static bool g_acc_tried = false;
static bool g_acc_ok    = false;
static bool g_ns_tried  = false;
static bool g_ns_ok     = false;

static void ensure_account_init(void) {
    if (g_acc_tried) return;
    g_acc_tried = true;
    if (R_SUCCEEDED(accountInitialize(AccountServiceType_Application)) ||
        R_SUCCEEDED(accountInitialize(AccountServiceType_System)) ||
        R_SUCCEEDED(accountInitialize(AccountServiceType_Administrator))) {
        g_acc_ok = true;
    }
}

static void ensure_ns_init(void) {
    if (g_ns_tried) return;
    g_ns_tried = true;
    if (R_SUCCEEDED(nsInitialize())) {
        g_ns_ok = true;
    }
}

static void sanitize_name(const char *in, char *out, size_t cap) {
    size_t j = 0;
    for (const char *p = in ? in : ""; *p && j + 1 < cap; p++) {
        unsigned char c = (unsigned char)*p;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_') {
            out[j++] = (char)c;
        } else if (c == ' ') {
            out[j++] = '_';
        }
    }
    while (j > 0 && out[j - 1] == '_') j--;
    out[j] = 0;
    if (!out[0]) snprintf(out, cap, "Title");
}

static void make_timestamp(char *out, size_t cap) {
    time_t now = time(NULL);
    struct tm tmb;
    struct tm *tm = localtime_r(&now, &tmb);
    if (tm) {
        snprintf(out, cap, "%04d%02d%02d_%02d%02d%02d",
                 tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
                 tm->tm_hour, tm->tm_min, tm->tm_sec);
    } else {
        snprintf(out, cap, "%llu", (unsigned long long)now);
    }
}

static void mkdir_p_user(const char *path) {
    if (!ov_is_user_safe_zone_child(path)) return;
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%.511s", path);
    size_t start = strncmp(tmp, "user:/", 6) == 0 ? 6 : 0;
    for (char *p = tmp + start; *p; p++) {
        if (*p == '/') {
            *p = 0;
            if (ov_is_user_safe_zone_child(tmp)) mkdir(tmp, 0777);
            *p = '/';
        }
    }
    mkdir(tmp, 0777);
}

static void get_nickname(AccountUid uid, char *out, size_t cap) {
    if (!accountUidIsValid(&uid)) {
        snprintf(out, cap, "Device Save");
        return;
    }
    snprintf(out, cap, "User %08X", (unsigned)(uid.uid[0] & 0xFFFFFFFFu));
    ensure_account_init();
    if (!g_acc_ok) return;

    AccountProfile prof;
    if (R_SUCCEEDED(accountGetProfile(&prof, uid))) {
        AccountProfileBase base;
        memset(&base, 0, sizeof(base));
        if (R_SUCCEEDED(accountProfileGet(&prof, NULL, &base)) && base.nickname[0]) {
            snprintf(out, cap, "%.31s", base.nickname);
        }
        accountProfileClose(&prof);
    }
}

static bool str_contains_ci(const char *haystack, const char *needle) {
    if (!haystack || !needle || !needle[0]) return false;
    size_t nlen = strlen(needle);
    for (const char *h = haystack; *h; h++) {
        size_t i = 0;
        while (i < nlen && h[i] &&
               tolower((unsigned char)h[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nlen) return true;
    }
    return false;
}

static bool is_stop_word(const char *w) {
    static const char *const stops[] = {
        "game", "save", "saves", "data", "backup", "backups", "edition",
        "demo", "switch", "nintendo", "version", "title", "user", "project",
        "spider", "with", "from", "that", "this", "into", "pack", "part",
        "complete", "deluxe", "ultimate", "definitive", "standard", "digital"
    };
    for (size_t i = 0; i < sizeof(stops) / sizeof(stops[0]); i++) {
        if (strcasecmp(w, stops[i]) == 0) return true;
    }
    return false;
}

static bool has_matching_word(const char *target_title, const char *haystack) {
    if (!target_title || !haystack || !haystack[0]) return false;
    const char *p = target_title;
    while (*p) {
        while (*p && !isalnum((unsigned char)*p)) p++;
        const char *start = p;
        while (*p && isalnum((unsigned char)*p)) p++;
        size_t len = (size_t)(p - start);
        if (len >= 4 && len < 48) {
            char word[48];
            memcpy(word, start, len);
            word[len] = 0;
            if (!is_stop_word(word) && str_contains_ci(haystack, word)) {
                return true;
            }
        }
    }
    return false;
}

static uint64_t parse_hex_tid_from_text(const char *s) {
    if (!s) return 0;
    for (const char *p = s; *p; p++) {
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
        int hex = 0;
        while (hex < 16 && isxdigit((unsigned char)p[hex])) hex++;
        if (hex == 16 && !isxdigit((unsigned char)p[16])) {
            char buf[17];
            memcpy(buf, p, 16);
            buf[16] = 0;
            uint64_t v = strtoull(buf, NULL, 16);
            if ((v >> 48) != 0) return v;
        }
    }
    return 0;
}

static int compute_match_score(uint64_t target_app_id, const char *target_title,
                               uint64_t cand_app_id, const char *cand_name,
                               const char *cand_path) {
    if (target_app_id != 0 && cand_app_id == target_app_id) return 100;

    char tid_hex[20];
    snprintf(tid_hex, sizeof(tid_hex), "%016llX", (unsigned long long)target_app_id);
    if (target_app_id != 0) {
        if (str_contains_ci(cand_path, tid_hex) || str_contains_ci(cand_name, tid_hex)) {
            return 90;
        }
    }

    if (target_title && strlen(target_title) >= 4) {
        if (str_contains_ci(cand_name, target_title) || str_contains_ci(cand_path, target_title)) {
            return 75;
        }
        if (cand_name && strlen(cand_name) >= 4 &&
            strncasecmp(cand_name, "Title ", 6) != 0 &&
            str_contains_ci(target_title, cand_name)) {
            return 70;
        }
        if (has_matching_word(target_title, cand_name) ||
            has_matching_word(target_title, cand_path)) {
            return 60;
        }
    }
    return 0;
}

static bool has_ext_ci(const char *name, const char *ext) {
    size_t nl = strlen(name), el = strlen(ext);
    return nl >= el && strcasecmp(name + nl - el, ext) == 0;
}

static bool is_ignored_save_file(const char *name) {
    if (!name || !name[0]) return true;
    if (name[0] == '.') return true; // ., .., .DS_Store, ._foo
    if (strcasecmp(name, "meta.txt") == 0) return true;
    if (strcasecmp(name, "Thumbs.db") == 0) return true;
    if (has_ext_ci(name, ".nsp") || has_ext_ci(name, ".nup") ||
        has_ext_ci(name, ".xci") || has_ext_ci(name, ".nsz") ||
        has_ext_ci(name, ".xcz") || has_ext_ci(name, ".nro")) {
        return true;
    }
    return false;
}

static bool is_skipped_scan_dir(const char *name) {
    static const char *const skip[] = {
        "Nintendo", "atmosphere", "bootloader", "emuMMC", "covers",
        "apps", "forwarders", "plugins", "mods", "contents", "themes",
        "overlays", "retroarch", "System Volume Information",
        "$RECYCLE.BIN", "logs", "log", "nro"
    };
    if (!name || !name[0] || name[0] == '.') return true;
    for (size_t i = 0; i < sizeof(skip) / sizeof(skip[0]); i++) {
        if (strcasecmp(name, skip[i]) == 0) return true;
    }
    return false;
}

static void parse_meta_txt(const char *meta_path, OvSaveFound *ent) {
    FILE *f = fopen(meta_path, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        size_t l = strlen(line);
        while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = 0;
        if (strncmp(line, "files=", 6) == 0) ent->file_count = atoi(line + 6);
        else if (strncmp(line, "bytes=", 6) == 0) ent->total_bytes = strtoull(line + 6, NULL, 10);
        else if (strncmp(line, "save_type=", 10) == 0) ent->save_type = (uint8_t)atoi(line + 10);
        else if (strncmp(line, "uid0=", 5) == 0) ent->uid[0] = strtoull(line + 5, NULL, 16);
        else if (strncmp(line, "uid1=", 5) == 0) ent->uid[1] = strtoull(line + 5, NULL, 16);
        else if (strncmp(line, "app_id=", 7) == 0) {
            uint64_t tid = strtoull(line + 7, NULL, 16);
            if (tid) ent->app_id = tid;
        } else if (strncmp(line, "title=", 6) == 0 && line[6]) {
            snprintf(ent->display_name, sizeof(ent->display_name), "%.127s", line + 6);
        }
    }
    fclose(f);
}

static void count_host_dir_stats(const char *dir_path, int depth,
                                 int *out_files, uint64_t *out_bytes, int max_files) {
    if (depth > 8 || *out_files >= max_files) return;
    DIR *d = opendir(dir_path);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && *out_files < max_files) {
        if (de->d_name[0] == '.') continue;
        char child[512];
        int n = snprintf(child, sizeof(child), "%s/%s", dir_path, de->d_name);
        if (n <= 0 || (size_t)n >= sizeof(child)) continue;
        struct stat sb;
        if (stat(child, &sb) != 0) continue;
        if (S_ISDIR(sb.st_mode)) {
            count_host_dir_stats(child, depth + 1, out_files, out_bytes, max_files);
        } else if (S_ISREG(sb.st_mode)) {
            if (is_ignored_save_file(de->d_name)) continue;
            (*out_files)++;
            *out_bytes += (uint64_t)sb.st_size;
        }
    }
    closedir(d);
}

static void count_fs_save_stats(FsFileSystem *sfs, const char *fs_dir, int depth,
                                int *out_files, uint64_t *out_bytes, int max_files) {
    if (depth > 8 || *out_files >= max_files) return;
    char fpath[FS_MAX_PATH];
    snprintf(fpath, sizeof(fpath), "%s", fs_dir);
    FsDir dir;
    if (R_FAILED(fsFsOpenDirectory(sfs, fpath, FsDirOpenMode_ReadDirs | FsDirOpenMode_ReadFiles, &dir)))
        return;

    FsDirectoryEntry *entries = (FsDirectoryEntry *)malloc(sizeof(FsDirectoryEntry) * 32);
    if (!entries) {
        fsDirClose(&dir);
        return;
    }

    while (*out_files < max_files) {
        s64 got = 0;
        if (R_FAILED(fsDirRead(&dir, &got, 32, entries)) || got <= 0) break;
        for (s64 i = 0; i < got && *out_files < max_files; i++) {
            const char *name = entries[i].name;
            if (!name[0] || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
            if (entries[i].type == FsDirEntryType_Dir) {
                char child[FS_MAX_PATH];
                if (strcmp(fs_dir, "/") == 0) snprintf(child, sizeof(child), "/%s", name);
                else snprintf(child, sizeof(child), "%s/%s", fs_dir, name);
                count_fs_save_stats(sfs, child, depth + 1, out_files, out_bytes, max_files);
            } else if (entries[i].type == FsDirEntryType_File) {
                (*out_files)++;
                *out_bytes += (uint64_t)entries[i].file_size;
            }
        }
    }
    free(entries);
    fsDirClose(&dir);
}

static void resolve_title_name(uint64_t app_id, const OvSaveKnownTitle *known, int known_count,
                               NsApplicationControlData *acd_buf,
                               char *out, size_t cap, bool *out_on_home) {
    if (out_on_home) *out_on_home = false;
    for (int i = 0; i < known_count; i++) {
        if (known[i].app_id == app_id) {
            if (out_on_home) *out_on_home = true;
            if (known[i].name && known[i].name[0]) {
                snprintf(out, cap, "%.*s", (int)(cap - 1), known[i].name);
                return;
            }
            break;
        }
    }

    ensure_ns_init();
    if (g_ns_ok && acd_buf) {
        memset(acd_buf, 0, sizeof(*acd_buf));
        u64 actual = 0;
        if (R_SUCCEEDED(nsGetApplicationControlData(NsApplicationControlSource_Storage,
                                                    app_id, acd_buf, sizeof(*acd_buf), &actual)) &&
            actual >= sizeof(NacpStruct)) {
            NacpLanguageEntry *lang = NULL;
            if (R_SUCCEEDED(nacpGetLanguageEntry(&acd_buf->nacp, &lang)) && lang && lang->name[0]) {
                snprintf(out, cap, "%.*s", (int)(cap - 1), lang->name);
                return;
            }
#ifdef OV_SWITCH1
            for (int i = 0; i < 16; i++) {
                if (acd_buf->nacp.lang[i].name[0]) {
                    snprintf(out, cap, "%.*s", (int)(cap - 1), acd_buf->nacp.lang[i].name);
                    return;
                }
            }
#else
            if (acd_buf->nacp.titles_data_format == 0) {
                for (int i = 0; i < 16; i++) {
                    if (acd_buf->nacp.lang_data.lang[i].name[0]) {
                        snprintf(out, cap, "%.*s", (int)(cap - 1), acd_buf->nacp.lang_data.lang[i].name);
                        return;
                    }
                }
            }
#endif
        }
    }

    snprintf(out, cap, "Title %016llX", (unsigned long long)app_id);
}

static bool found_list_contains(const OvSaveFound *arr, int count, const OvSaveFound *cand) {
    for (int i = 0; i < count; i++) {
        if (cand->is_sys_nand) {
            if (arr[i].is_sys_nand &&
                arr[i].app_id == cand->app_id &&
                arr[i].uid[0] == cand->uid[0] &&
                arr[i].uid[1] == cand->uid[1] &&
                arr[i].save_type == cand->save_type &&
                arr[i].save_index == cand->save_index) {
                return true;
            }
        } else {
            if (!arr[i].is_sys_nand && strcasecmp(arr[i].dir_path, cand->dir_path) == 0) {
                return true;
            }
        }
    }
    return false;
}

static void add_entry_capped(OvSaveFound *arr, int *count, int max_count, const OvSaveFound *cand) {
    if (found_list_contains(arr, *count, cand)) return;
    if (*count < max_count) {
        arr[(*count)++] = *cand;
        return;
    }
    // Replace lowest-scoring entry if this candidate scores higher
    int worst = -1;
    int worst_score = cand->match_score;
    for (int i = 0; i < max_count; i++) {
        if (arr[i].match_score < worst_score) {
            worst_score = arr[i].match_score;
            worst = i;
        }
    }
    if (worst >= 0) {
        arr[worst] = *cand;
    }
}

static int cmp_found_entries(const void *a, const void *b) {
    const OvSaveFound *fa = (const OvSaveFound *)a;
    const OvSaveFound *fb = (const OvSaveFound *)b;
    if (fa->is_match != fb->is_match) return fb->is_match - fa->is_match;
    if (fa->match_score != fb->match_score) return fb->match_score - fa->match_score;
    if (fa->is_orphan != fb->is_orphan) return fb->is_orphan - fa->is_orphan;
    if (fa->is_sys_nand != fb->is_sys_nand) return fb->is_sys_nand - fa->is_sys_nand;
    int dc = strcasecmp(fa->display_name, fb->display_name);
    if (dc != 0) return dc;
    return strcasecmp(fb->sub_label, fa->sub_label);
}

static int cmp_backup_entries(const void *a, const void *b) {
    const OvSaveFound *fa = (const OvSaveFound *)a;
    const OvSaveFound *fb = (const OvSaveFound *)b;
    if (fa->match_score != fb->match_score) return fb->match_score - fa->match_score;
    int sc = strcasecmp(fb->sub_label, fa->sub_label);
    if (sc != 0) return sc;
    return strcasecmp(fa->dir_path, fb->dir_path);
}

static bool inspect_save_folder(const OvSaveState *st, const char *dir_path,
                                const char *game_hint, const char *sub_hint,
                                OvSaveSource src, const char *tag,
                                OvSaveFound *out) {
    memset(out, 0, sizeof(*out));
    char norm[512];
    ov_normalize_path(dir_path, norm, sizeof(norm));

    char data_dir[540], meta_p[540];
    snprintf(data_dir, sizeof(data_dir), "%.500s/data", norm);
    snprintf(meta_p, sizeof(meta_p), "%.500s/meta.txt", norm);

    struct stat sb;
    bool has_data_dir = (stat(data_dir, &sb) == 0 && S_ISDIR(sb.st_mode));
    out->source = src;
    out->is_sys_nand = false;
    out->is_flat = !has_data_dir;
    snprintf(out->source_tag, sizeof(out->source_tag), "%.15s", tag);
    snprintf(out->dir_path, sizeof(out->dir_path), "%.511s", norm);
    snprintf(out->display_name, sizeof(out->display_name), "%.127s",
             (game_hint && game_hint[0]) ? game_hint : norm);
    snprintf(out->sub_label, sizeof(out->sub_label), "%.127s",
             (sub_hint && sub_hint[0]) ? sub_hint : norm);
    out->save_type = FsSaveDataType_Account;

    if (has_data_dir) {
        parse_meta_txt(meta_p, out);
    }

    int files = 0;
    uint64_t bytes = 0;
    count_host_dir_stats(has_data_dir ? data_dir : norm, 0, &files, &bytes, 2000);
    if (files <= 0) return false; // Skip empty folders

    out->file_count = files;
    out->total_bytes = bytes;

    if (out->app_id == 0) {
        out->app_id = parse_hex_tid_from_text(game_hint);
        if (out->app_id == 0) out->app_id = parse_hex_tid_from_text(norm);
    }

    out->match_score = compute_match_score(st->app_id, st->title_name,
                                           out->app_id, out->display_name, out->dir_path);
    out->is_match = (out->match_score >= 60);
    return true;
}

static void scan_structured_root(const OvSaveState *st, const char *root_path,
                                 OvSaveSource src, const char *tag,
                                 bool only_matches,
                                 OvSaveFound *dst, int *dst_count, int dst_max) {
    DIR *root = opendir(root_path);
    if (!root) return;

    struct dirent *de;
    while ((de = readdir(root)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char l1[512];
        int n = snprintf(l1, sizeof(l1), "%s/%s", root_path, de->d_name);
        if (n <= 0 || (size_t)n >= sizeof(l1)) continue;
        struct stat sb;
        if (stat(l1, &sb) != 0 || !S_ISDIR(sb.st_mode)) continue;

        // Check if L1 itself is an OunceVault backup (has data/)
        char l1_data[540];
        snprintf(l1_data, sizeof(l1_data), "%.500s/data", l1);
        struct stat dsb;
        if (stat(l1_data, &dsb) == 0 && S_ISDIR(dsb.st_mode)) {
            OvSaveFound ent;
            if (inspect_save_folder(st, l1, de->d_name, de->d_name, src, tag, &ent)) {
                if (!only_matches || ent.is_match) {
                    add_entry_capped(dst, dst_count, dst_max, &ent);
                }
            }
            continue;
        }

        // Check Level-2 backup subdirectories inside L1 (e.g. JKSV/<Game>/<Backup>, saves/<TID_Game>/<TS>)
        int sub_found = 0;
        DIR *d1 = opendir(l1);
        if (d1) {
            struct dirent *be;
            while ((be = readdir(d1)) != NULL) {
                if (be->d_name[0] == '.') continue;
                char l2[512];
                int bn = snprintf(l2, sizeof(l2), "%s/%s", l1, be->d_name);
                if (bn <= 0 || (size_t)bn >= sizeof(l2)) continue;
                struct stat bsb;
                if (stat(l2, &bsb) != 0 || !S_ISDIR(bsb.st_mode)) continue;

                OvSaveFound ent;
                if (inspect_save_folder(st, l2, de->d_name, be->d_name, src, tag, &ent)) {
                    sub_found++;
                    if (!only_matches || ent.is_match) {
                        add_entry_capped(dst, dst_count, dst_max, &ent);
                    }
                }
            }
            closedir(d1);
        }

        // If no Level-2 backup subdirs were found, check if L1 itself holds flat save files
        if (sub_found == 0) {
            OvSaveFound ent;
            if (inspect_save_folder(st, l1, de->d_name, root_path, src, tag, &ent)) {
                if (!only_matches || ent.is_match) {
                    add_entry_capped(dst, dst_count, dst_max, &ent);
                }
            }
        }
    }
    closedir(root);
}

static void scan_shallow_matching_dirs(const OvSaveState *st, const char *root_path,
                                       OvSaveSource src, const char *tag, int depth,
                                       OvSaveFound *dst, int *dst_count, int dst_max) {
    if (depth > 2) return;
    DIR *d = opendir(root_path);
    if (!d) return;

    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (is_skipped_scan_dir(de->d_name)) continue;

        char child[512];
        size_t rlen = strlen(root_path);
        int n;
        if (rlen > 0 && root_path[rlen - 1] == '/')
            n = snprintf(child, sizeof(child), "%s%s", root_path, de->d_name);
        else
            n = snprintf(child, sizeof(child), "%s/%s", root_path, de->d_name);
        if (n <= 0 || (size_t)n >= sizeof(child)) continue;

        struct stat sb;
        if (stat(child, &sb) != 0 || !S_ISDIR(sb.st_mode)) continue;

        int score = compute_match_score(st->app_id, st->title_name, 0, de->d_name, child);
        if (score >= 60) {
            // Inspect this matching folder directly AND any backup subdirs inside it
            OvSaveFound ent;
            if (inspect_save_folder(st, child, de->d_name, child, src, tag, &ent)) {
                add_entry_capped(dst, dst_count, dst_max, &ent);
            }
            DIR *sub = opendir(child);
            if (sub) {
                struct dirent *se;
                while ((se = readdir(sub)) != NULL) {
                    if (se->d_name[0] == '.') continue;
                    char sdir[512];
                    int sn = snprintf(sdir, sizeof(sdir), "%s/%s", child, se->d_name);
                    if (sn <= 0 || (size_t)sn >= sizeof(sdir)) continue;
                    struct stat ssb;
                    if (stat(sdir, &ssb) != 0 || !S_ISDIR(ssb.st_mode)) continue;
                    if (inspect_save_folder(st, sdir, de->d_name, se->d_name, src, tag, &ent)) {
                        add_entry_capped(dst, dst_count, dst_max, &ent);
                    }
                }
                closedir(sub);
            }
        } else if (depth < 2) {
            scan_shallow_matching_dirs(st, child, src, tag, depth + 1, dst, dst_count, dst_max);
        }
    }
    closedir(d);
}

static void scan_game_backups(OvSaveState *st) {
    st->backup_count = 0;
    scan_structured_root(st, OV_SAVES_ROOT, OV_SAVE_SRC_NAND_MTP, "MTP", true,
                         st->backups, &st->backup_count, OV_MAX_SAVE_BACKUPS);
    scan_structured_root(st, "sdmc:/switch/ouncevault/saves", OV_SAVE_SRC_SD, "SD", true,
                         st->backups, &st->backup_count, OV_MAX_SAVE_BACKUPS);
    scan_structured_root(st, "sdmc:/JKSV", OV_SAVE_SRC_JKSV, "JKSV", true,
                         st->backups, &st->backup_count, OV_MAX_SAVE_BACKUPS);
    scan_structured_root(st, "sdmc:/switch/Checkpoint/saves", OV_SAVE_SRC_CHECKPOINT, "CKPT", true,
                         st->backups, &st->backup_count, OV_MAX_SAVE_BACKUPS);

    if (st->backup_count > 1) {
        qsort(st->backups, (size_t)st->backup_count, sizeof(OvSaveFound), cmp_backup_entries);
    }
    if (st->backup_sel >= st->backup_count) {
        st->backup_sel = st->backup_count > 0 ? st->backup_count - 1 : 0;
    }
    st->backup_scroll = 0;
}

static void scan_all_sys_nand_saves(OvSaveState *st,
                                    const OvSaveKnownTitle *known, int known_count) {
    FsSaveDataInfoReader reader;
    memset(&reader, 0, sizeof(reader));
    Result rc = fsOpenSaveDataInfoReader(&reader, FsSaveDataSpaceId_User);
    if (R_FAILED(rc)) return;

    NsApplicationControlData *acd_buf =
        (NsApplicationControlData *)malloc(sizeof(NsApplicationControlData));

    FsSaveDataInfo buf[32];
    s64 total = 0;
    while (true) {
        total = 0;
        rc = fsSaveDataInfoReaderRead(&reader, buf, 32, &total);
        if (R_FAILED(rc) || total <= 0) break;
        for (s64 i = 0; i < total; i++) {
            uint64_t tid = buf[i].application_id;
            if (tid == 0 || tid == st->app_id) continue;
            if (buf[i].save_data_type != FsSaveDataType_Account &&
                buf[i].save_data_type != FsSaveDataType_Device) continue;

            OvSaveFound ent;
            memset(&ent, 0, sizeof(ent));
            ent.source      = OV_SAVE_SRC_SYS_NAND;
            ent.is_sys_nand = true;
            ent.app_id      = tid;
            ent.uid[0]      = buf[i].uid.uid[0];
            ent.uid[1]      = buf[i].uid.uid[1];
            ent.save_type   = buf[i].save_data_type;
            ent.save_rank   = buf[i].save_data_rank;
            ent.save_index  = buf[i].save_data_index;

            bool on_home = false;
            resolve_title_name(tid, known, known_count, acd_buf,
                               ent.display_name, sizeof(ent.display_name), &on_home);
            ent.is_orphan = !on_home;
            snprintf(ent.source_tag, sizeof(ent.source_tag), "%s",
                     ent.is_orphan ? "ORPHAN" : "NAND-SYS");

            char nick[48];
            if (ent.save_type == FsSaveDataType_Device) {
                snprintf(nick, sizeof(nick), "Device Save");
            } else {
                get_nickname(buf[i].uid, nick, sizeof(nick));
            }
            snprintf(ent.sub_label, sizeof(ent.sub_label), "%s  •  TID %016llX",
                     nick, (unsigned long long)tid);

            // Quickly count files & bytes read-only
            FsSaveDataAttribute attr;
            memset(&attr, 0, sizeof(attr));
            attr.application_id  = tid;
            attr.uid             = buf[i].uid;
            attr.save_data_type  = buf[i].save_data_type;
            attr.save_data_rank  = buf[i].save_data_rank;
            attr.save_data_index = buf[i].save_data_index;

            FsFileSystem sfs;
            memset(&sfs, 0, sizeof(sfs));
            if (R_SUCCEEDED(fsOpenReadOnlySaveDataFileSystem(&sfs, FsSaveDataSpaceId_User, &attr))) {
                count_fs_save_stats(&sfs, "/", 0, &ent.file_count, &ent.total_bytes, 2000);
                fsFsClose(&sfs);
            }

            ent.match_score = compute_match_score(st->app_id, st->title_name,
                                                  tid, ent.display_name, ent.sub_label);
            ent.is_match = (ent.match_score >= 60);
            add_entry_capped(st->found, &st->found_count, OV_MAX_SAVE_FOUND, &ent);
        }
    }

    if (acd_buf) free(acd_buf);
    fsSaveDataInfoReaderClose(&reader);
}

void ov_saves_scan_everywhere(OvSaveState *st,
                              const OvSaveKnownTitle *known, int known_count) {
    if (!st) return;
    st->found_count = 0;

    // A. All live HOS system NAND saves (other Title IDs + orphaned saves)
    scan_all_sys_nand_saves(st, known, known_count);

    // B. All known save roots across NAND safe zone and microSD
    scan_structured_root(st, OV_SAVES_ROOT, OV_SAVE_SRC_NAND_MTP, "MTP", false,
                         st->found, &st->found_count, OV_MAX_SAVE_FOUND);
    scan_structured_root(st, "sdmc:/switch/ouncevault/saves", OV_SAVE_SRC_SD, "SD", false,
                         st->found, &st->found_count, OV_MAX_SAVE_FOUND);
    scan_structured_root(st, "sdmc:/JKSV", OV_SAVE_SRC_JKSV, "JKSV", false,
                         st->found, &st->found_count, OV_MAX_SAVE_FOUND);
    scan_structured_root(st, "sdmc:/switch/Checkpoint/saves", OV_SAVE_SRC_CHECKPOINT, "CKPT", false,
                         st->found, &st->found_count, OV_MAX_SAVE_FOUND);
    scan_structured_root(st, "sdmc:/switch/saves", OV_SAVE_SRC_SD, "SD", false,
                         st->found, &st->found_count, OV_MAX_SAVE_FOUND);
    scan_structured_root(st, "sdmc:/saves", OV_SAVE_SRC_SD, "SD", false,
                         st->found, &st->found_count, OV_MAX_SAVE_FOUND);
    scan_structured_root(st, "sdmc:/Backup", OV_SAVE_SRC_SD, "SD", false,
                         st->found, &st->found_count, OV_MAX_SAVE_FOUND);
    scan_structured_root(st, "sdmc:/backup", OV_SAVE_SRC_SD, "SD", false,
                         st->found, &st->found_count, OV_MAX_SAVE_FOUND);
    scan_structured_root(st, "sdmc:/save", OV_SAVE_SRC_SD, "SD", false,
                         st->found, &st->found_count, OV_MAX_SAVE_FOUND);

    // C. Shallow scan (depth <= 2) of user:/project_spider/ and sdmc:/ for game-matching folders
    scan_shallow_matching_dirs(st, "user:/project_spider", OV_SAVE_SRC_NAND_MTP, "MTP", 0,
                               st->found, &st->found_count, OV_MAX_SAVE_FOUND);
    scan_shallow_matching_dirs(st, "sdmc:/", OV_SAVE_SRC_SD, "SD", 0,
                               st->found, &st->found_count, OV_MAX_SAVE_FOUND);

    if (st->found_count > 1) {
        qsort(st->found, (size_t)st->found_count, sizeof(OvSaveFound), cmp_found_entries);
    }
    st->found_sel = 0;
    st->found_scroll = 0;
    st->everywhere_scanned = true;
}

void ov_saves_scan_title(OvSaveState *st, uint64_t app_id, const char *title_name,
                         const OvSaveKnownTitle *known, int known_count) {
    (void)known;
    (void)known_count;
    if (!st) return;
    memset(st, 0, sizeof(*st));
    st->app_id = app_id;
    snprintf(st->title_name, sizeof(st->title_name), "%.127s",
             (title_name && title_name[0]) ? title_name : "Unknown Title");

    FsSaveDataInfoReader reader;
    memset(&reader, 0, sizeof(reader));
    Result rc = fsOpenSaveDataInfoReader(&reader, FsSaveDataSpaceId_User);
    if (R_SUCCEEDED(rc)) {
        FsSaveDataInfo buf[32];
        s64 total = 0;
        while (st->slot_count < OV_MAX_SAVE_SLOTS) {
            total = 0;
            rc = fsSaveDataInfoReaderRead(&reader, buf, 32, &total);
            if (R_FAILED(rc) || total <= 0) break;
            for (s64 i = 0; i < total && st->slot_count < OV_MAX_SAVE_SLOTS; i++) {
                if (buf[i].application_id != app_id) continue;
                if (buf[i].save_data_type != FsSaveDataType_Account &&
                    buf[i].save_data_type != FsSaveDataType_Device) continue;
                OvSaveSlot *sl = &st->slots[st->slot_count++];
                memset(sl, 0, sizeof(*sl));
                sl->app_id     = buf[i].application_id;
                sl->uid[0]     = buf[i].uid.uid[0];
                sl->uid[1]     = buf[i].uid.uid[1];
                sl->save_type  = buf[i].save_data_type;
                sl->save_rank  = buf[i].save_data_rank;
                sl->save_index = buf[i].save_data_index;
                if (sl->save_type == FsSaveDataType_Device) {
                    snprintf(sl->user_label, sizeof(sl->user_label), "Device Save");
                } else {
                    get_nickname(buf[i].uid, sl->user_label, sizeof(sl->user_label));
                }
            }
        }
        fsSaveDataInfoReaderClose(&reader);
    }

    scan_game_backups(st);
}

static bool copy_save_dir_out(FsFileSystem *sfs, const char *fs_dir, const char *dst_dir,
                              uint8_t *iobuf, size_t iosz, int depth,
                              int *out_files, uint64_t *out_bytes) {
    if (depth > 16) return true;
    mkdir_p_user(dst_dir);

    char fpath[FS_MAX_PATH];
    snprintf(fpath, sizeof(fpath), "%s", fs_dir);
    FsDir dir;
    Result rc = fsFsOpenDirectory(sfs, fpath, FsDirOpenMode_ReadDirs | FsDirOpenMode_ReadFiles, &dir);
    if (R_FAILED(rc)) return false;

    FsDirectoryEntry *entries = (FsDirectoryEntry *)malloc(sizeof(FsDirectoryEntry) * 32);
    if (!entries) {
        fsDirClose(&dir);
        return false;
    }

    bool ok = true;
    while (ok) {
        s64 got = 0;
        rc = fsDirRead(&dir, &got, 32, entries);
        if (R_FAILED(rc) || got <= 0) break;
        for (s64 i = 0; i < got && ok; i++) {
            const char *name = entries[i].name;
            if (!name[0] || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;

            char child_fs[FS_MAX_PATH];
            char child_dst[512];
            if (strcmp(fs_dir, "/") == 0)
                snprintf(child_fs, sizeof(child_fs), "/%s", name);
            else
                snprintf(child_fs, sizeof(child_fs), "%s/%s", fs_dir, name);
            int dn = snprintf(child_dst, sizeof(child_dst), "%s/%s", dst_dir, name);
            if (dn <= 0 || (size_t)dn >= sizeof(child_dst)) continue;
            if (!ov_is_user_safe_zone_child(child_dst)) continue;

            if (entries[i].type == FsDirEntryType_Dir) {
                ok = copy_save_dir_out(sfs, child_fs, child_dst, iobuf, iosz, depth + 1, out_files, out_bytes);
            } else if (entries[i].type == FsDirEntryType_File) {
                FsFile sf;
                if (R_FAILED(fsFsOpenFile(sfs, child_fs, FsOpenMode_Read, &sf))) { ok = false; break; }
                s64 fsize = 0;
                fsFileGetSize(&sf, &fsize);
                FILE *df = fopen(child_dst, "wb");
                if (!df) { fsFileClose(&sf); ok = false; break; }
                s64 off = 0;
                while (off < fsize) {
                    u64 chunk = (u64)((fsize - off) < (s64)iosz ? (fsize - off) : (s64)iosz);
                    u64 rgot = 0;
                    if (R_FAILED(fsFileRead(&sf, off, iobuf, chunk, FsReadOption_None, &rgot)) || rgot == 0) {
                        ok = false;
                        break;
                    }
                    if (fwrite(iobuf, 1, (size_t)rgot, df) != (size_t)rgot) { ok = false; break; }
                    off += (s64)rgot;
                }
                fclose(df);
                fsFileClose(&sf);
                if (ok) {
                    (*out_files)++;
                    *out_bytes += (uint64_t)fsize;
                }
            }
        }
    }

    free(entries);
    fsDirClose(&dir);
    return ok;
}

static bool copy_host_dir_to_user(const char *src_dir, const char *dst_dir,
                                  uint8_t *iobuf, size_t iosz, int depth,
                                  int *out_files, uint64_t *out_bytes) {
    if (depth > 16) return true;
    if (!ov_is_user_safe_zone_child(dst_dir)) return false;
    mkdir_p_user(dst_dir);

    DIR *d = opendir(src_dir);
    if (!d) return false;

    bool ok = true;
    struct dirent *de;
    while (ok && (de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char child_src[512], child_dst[512];
        int sn = snprintf(child_src, sizeof(child_src), "%s/%s", src_dir, de->d_name);
        int dn = snprintf(child_dst, sizeof(child_dst), "%s/%s", dst_dir, de->d_name);
        if (sn <= 0 || (size_t)sn >= sizeof(child_src)) continue;
        if (dn <= 0 || (size_t)dn >= sizeof(child_dst)) continue;
        if (!ov_is_user_safe_zone_child(child_dst)) continue;

        struct stat sb;
        if (stat(child_src, &sb) != 0) continue;
        if (S_ISDIR(sb.st_mode)) {
            ok = copy_host_dir_to_user(child_src, child_dst, iobuf, iosz, depth + 1, out_files, out_bytes);
        } else if (S_ISREG(sb.st_mode)) {
            if (is_ignored_save_file(de->d_name)) continue;
            FILE *sf = fopen(child_src, "rb");
            if (!sf) { ok = false; break; }
            FILE *df = fopen(child_dst, "wb");
            if (!df) { fclose(sf); ok = false; break; }
            size_t got;
            uint64_t fbytes = 0;
            while ((got = fread(iobuf, 1, iosz, sf)) > 0) {
                if (fwrite(iobuf, 1, got, df) != got) { ok = false; break; }
                fbytes += got;
            }
            fclose(df);
            fclose(sf);
            if (ok) {
                (*out_files)++;
                *out_bytes += fbytes;
            }
        }
    }
    closedir(d);
    return ok;
}

static bool backup_fs_to_nand_path(FsFileSystem *sfs, uint64_t app_id, const char *title_name,
                                   uint8_t save_type, uint64_t uid0, uint64_t uid1,
                                   const char *folder_tag, const char *source_note,
                                   uint8_t *iobuf, size_t iosz,
                                   int *out_files, uint64_t *out_bytes,
                                   char *out_rel, size_t reln) {
    char safe[64];
    sanitize_name(title_name, safe, sizeof(safe));

    char bdir[512], data_dir[540], meta_p[540];
    snprintf(bdir, sizeof(bdir), "%s/%016llX_%s/%s",
             OV_SAVES_ROOT, (unsigned long long)app_id, safe, folder_tag);
    snprintf(data_dir, sizeof(data_dir), "%.500s/data", bdir);
    snprintf(meta_p, sizeof(meta_p), "%.500s/meta.txt", bdir);

    if (!ov_is_user_safe_zone_child(data_dir)) return false;

    int files = 0;
    uint64_t bytes = 0;
    bool ok = copy_save_dir_out(sfs, "/", data_dir, iobuf, iosz, 0, &files, &bytes);
    if (!ok) return false;

    FILE *mf = fopen(meta_p, "w");
    if (mf) {
        fprintf(mf, "title=%s\napp_id=%016llX\nsave_type=%u\nuid0=%016llX\nuid1=%016llX\ntimestamp=%s\nsource=%s\nfiles=%d\nbytes=%llu\n",
                title_name, (unsigned long long)app_id, (unsigned)save_type,
                (unsigned long long)uid0, (unsigned long long)uid1,
                folder_tag, source_note ? source_note : "NAND-SYS",
                files, (unsigned long long)bytes);
        fclose(mf);
    }

    if (out_files) *out_files = files;
    if (out_bytes) *out_bytes = bytes;
    if (out_rel && reln > 0) {
        snprintf(out_rel, reln, "saves/%016llX_%s/%s", (unsigned long long)app_id, safe, folder_tag);
    }
    return true;
}

bool ov_saves_backup(OvSaveState *st, int slot_idx, char *out_msg, size_t msgn) {
    if (!st || slot_idx < 0 || slot_idx >= st->slot_count) {
        snprintf(out_msg, msgn, "No save slot selected.");
        return false;
    }
    const OvSaveSlot *sl = &st->slots[slot_idx];

    FsSaveDataAttribute attr;
    memset(&attr, 0, sizeof(attr));
    attr.application_id  = sl->app_id;
    attr.uid.uid[0]      = sl->uid[0];
    attr.uid.uid[1]      = sl->uid[1];
    attr.save_data_type  = sl->save_type;
    attr.save_data_rank  = sl->save_rank;
    attr.save_data_index = sl->save_index;

    FsFileSystem sfs;
    memset(&sfs, 0, sizeof(sfs));
    Result rc = fsOpenReadOnlySaveDataFileSystem(&sfs, FsSaveDataSpaceId_User, &attr);
    if (R_FAILED(rc)) {
        rc = fsOpenSaveDataFileSystem(&sfs, FsSaveDataSpaceId_User, &attr);
    }
    if (R_FAILED(rc)) {
        snprintf(out_msg, msgn, "Failed to mount save data (0x%08X).", (unsigned)rc);
        return false;
    }

    uint8_t *iobuf = (uint8_t *)malloc(65536);
    if (!iobuf) {
        fsFsClose(&sfs);
        snprintf(out_msg, msgn, "Out of memory allocating copy buffer.");
        return false;
    }

    char ts[32], rel[192] = "";
    make_timestamp(ts, sizeof(ts));
    int files = 0;
    uint64_t bytes = 0;
    bool ok = backup_fs_to_nand_path(&sfs, st->app_id, st->title_name,
                                     sl->save_type, sl->uid[0], sl->uid[1],
                                     ts, "LIVE-SLOT", iobuf, 65536,
                                     &files, &bytes, rel, sizeof(rel));
    free(iobuf);
    fsFsClose(&sfs);

    if (!ok) {
        snprintf(out_msg, msgn, "Save backup failed while copying files to NAND.");
        return false;
    }

    scan_game_backups(st);
    snprintf(out_msg, msgn, "Backed up %d file(s) (%llu B) -> user:/project_spider/%s",
             files, (unsigned long long)bytes, rel);
    app_log("Save backup: %s", out_msg);
    return true;
}

static bool clear_save_root(FsFileSystem *sfs) {
    char root_p[FS_MAX_PATH] = "/";
    FsDir dir;
    if (R_FAILED(fsFsOpenDirectory(sfs, root_p, FsDirOpenMode_ReadDirs | FsDirOpenMode_ReadFiles, &dir)))
        return false;
    FsDirectoryEntry *entries = (FsDirectoryEntry *)malloc(sizeof(FsDirectoryEntry) * 32);
    if (!entries) { fsDirClose(&dir); return false; }

    bool ok = true;
    while (ok) {
        s64 got = 0;
        if (R_FAILED(fsDirRead(&dir, &got, 32, entries)) || got <= 0) break;
        for (s64 i = 0; i < got; i++) {
            const char *name = entries[i].name;
            if (!name[0] || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
            char child[FS_MAX_PATH];
            snprintf(child, sizeof(child), "/%s", name);
            if (entries[i].type == FsDirEntryType_Dir) {
                if (R_FAILED(fsFsDeleteDirectoryRecursively(sfs, child))) ok = false;
            } else {
                if (R_FAILED(fsFsDeleteFile(sfs, child))) ok = false;
            }
        }
    }
    free(entries);
    fsDirClose(&dir);
    return ok;
}

static bool copy_save_dir_in(FsFileSystem *sfs, const char *src_dir, const char *fs_dir,
                             uint8_t *iobuf, size_t iosz, int depth,
                             int *out_files, uint64_t *out_bytes) {
    if (depth > 16) return true;
    DIR *d = opendir(src_dir);
    if (!d) return false;

    bool ok = true;
    struct dirent *de;
    while (ok && (de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char child_src[512];
        int sn = snprintf(child_src, sizeof(child_src), "%s/%s", src_dir, de->d_name);
        if (sn <= 0 || (size_t)sn >= sizeof(child_src)) continue;

        char child_fs[FS_MAX_PATH];
        if (strcmp(fs_dir, "/") == 0)
            snprintf(child_fs, sizeof(child_fs), "/%s", de->d_name);
        else
            snprintf(child_fs, sizeof(child_fs), "%s/%s", fs_dir, de->d_name);

        struct stat sb;
        if (stat(child_src, &sb) != 0) continue;
        if (S_ISDIR(sb.st_mode)) {
            fsFsCreateDirectory(sfs, child_fs);
            ok = copy_save_dir_in(sfs, child_src, child_fs, iobuf, iosz, depth + 1, out_files, out_bytes);
        } else if (S_ISREG(sb.st_mode)) {
            if (is_ignored_save_file(de->d_name)) continue;
            FILE *sf = fopen(child_src, "rb");
            if (!sf) { ok = false; break; }
            s64 fsize = (s64)sb.st_size;
            fsFsDeleteFile(sfs, child_fs);
            if (R_FAILED(fsFsCreateFile(sfs, child_fs, fsize, 0))) { fclose(sf); ok = false; break; }
            FsFile df;
            if (R_FAILED(fsFsOpenFile(sfs, child_fs, FsOpenMode_Write, &df))) { fclose(sf); ok = false; break; }
            s64 off = 0;
            while (off < fsize) {
                size_t want = (size_t)((fsize - off) < (s64)iosz ? (fsize - off) : (s64)iosz);
                size_t got = fread(iobuf, 1, want, sf);
                if (got == 0) { ok = false; break; }
                if (R_FAILED(fsFileWrite(&df, off, iobuf, got, FsWriteOption_None))) { ok = false; break; }
                off += (s64)got;
            }
            fsFileFlush(&df);
            fsFileClose(&df);
            fclose(sf);
            if (ok) {
                (*out_files)++;
                *out_bytes += (uint64_t)fsize;
            }
        }
    }
    closedir(d);
    return ok;
}

static bool copy_save_fs_to_fs(FsFileSystem *src_fs, FsFileSystem *dst_fs, const char *fs_dir,
                               uint8_t *iobuf, size_t iosz, int depth,
                               int *out_files, uint64_t *out_bytes) {
    if (depth > 16) return true;
    char fpath[FS_MAX_PATH];
    snprintf(fpath, sizeof(fpath), "%s", fs_dir);

    FsDir dir;
    if (R_FAILED(fsFsOpenDirectory(src_fs, fpath, FsDirOpenMode_ReadDirs | FsDirOpenMode_ReadFiles, &dir)))
        return false;

    FsDirectoryEntry *entries = (FsDirectoryEntry *)malloc(sizeof(FsDirectoryEntry) * 32);
    if (!entries) {
        fsDirClose(&dir);
        return false;
    }

    bool ok = true;
    while (ok) {
        s64 got = 0;
        if (R_FAILED(fsDirRead(&dir, &got, 32, entries)) || got <= 0) break;
        for (s64 i = 0; i < got && ok; i++) {
            const char *name = entries[i].name;
            if (!name[0] || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;

            char child_fs[FS_MAX_PATH];
            if (strcmp(fs_dir, "/") == 0) snprintf(child_fs, sizeof(child_fs), "/%s", name);
            else snprintf(child_fs, sizeof(child_fs), "%s/%s", fs_dir, name);

            if (entries[i].type == FsDirEntryType_Dir) {
                fsFsCreateDirectory(dst_fs, child_fs);
                ok = copy_save_fs_to_fs(src_fs, dst_fs, child_fs, iobuf, iosz, depth + 1, out_files, out_bytes);
            } else if (entries[i].type == FsDirEntryType_File) {
                FsFile sf;
                if (R_FAILED(fsFsOpenFile(src_fs, child_fs, FsOpenMode_Read, &sf))) { ok = false; break; }
                s64 fsize = 0;
                fsFileGetSize(&sf, &fsize);
                fsFsDeleteFile(dst_fs, child_fs);
                if (R_FAILED(fsFsCreateFile(dst_fs, child_fs, fsize, 0))) { fsFileClose(&sf); ok = false; break; }
                FsFile df;
                if (R_FAILED(fsFsOpenFile(dst_fs, child_fs, FsOpenMode_Write, &df))) { fsFileClose(&sf); ok = false; break; }
                s64 off = 0;
                while (off < fsize) {
                    u64 want = (u64)((fsize - off) < (s64)iosz ? (fsize - off) : (s64)iosz);
                    u64 rgot = 0;
                    if (R_FAILED(fsFileRead(&sf, off, iobuf, want, FsReadOption_None, &rgot)) || rgot == 0) {
                        ok = false;
                        break;
                    }
                    if (R_FAILED(fsFileWrite(&df, off, iobuf, rgot, FsWriteOption_None))) {
                        ok = false;
                        break;
                    }
                    off += (s64)rgot;
                }
                fsFileFlush(&df);
                fsFileClose(&df);
                fsFileClose(&sf);
                if (ok) {
                    (*out_files)++;
                    *out_bytes += (uint64_t)fsize;
                }
            }
        }
    }

    free(entries);
    fsDirClose(&dir);
    return ok;
}

static bool open_target_save_rw(const OvSaveState *st, const OvSaveFound *entry,
                                FsFileSystem *out_fs, FsSaveDataAttribute *out_attr,
                                char *out_msg, size_t msgn) {
    // 1. Prefer matching live slot on the selected title
    const OvSaveSlot *sl = NULL;
    for (int i = 0; i < st->slot_count; i++) {
        if (st->slots[i].save_type == entry->save_type &&
            (entry->save_type == FsSaveDataType_Device ||
             (st->slots[i].uid[0] == entry->uid[0] && st->slots[i].uid[1] == entry->uid[1]))) {
            sl = &st->slots[i];
            break;
        }
    }
    if (!sl && st->slot_count > 0) {
        int idx = (st->slot_sel >= 0 && st->slot_sel < st->slot_count) ? st->slot_sel : 0;
        sl = &st->slots[idx];
    }

    if (sl) {
        memset(out_attr, 0, sizeof(*out_attr));
        out_attr->application_id  = sl->app_id;
        out_attr->uid.uid[0]      = sl->uid[0];
        out_attr->uid.uid[1]      = sl->uid[1];
        out_attr->save_data_type  = sl->save_type;
        out_attr->save_data_rank  = sl->save_rank;
        out_attr->save_data_index = sl->save_index;
        Result rc = fsOpenSaveDataFileSystem(out_fs, FsSaveDataSpaceId_User, out_attr);
        if (R_SUCCEEDED(rc)) return true;
        snprintf(out_msg, msgn, "Failed to open target save read-write (0x%08X).", (unsigned)rc);
        return false;
    }

    // 2. No slot listed yet: try opening with last opened user / first local user / Device save
    ensure_account_init();
    AccountUid uid = {0};
    bool have_uid = false;
    if (g_acc_ok) {
        if (R_SUCCEEDED(accountGetLastOpenedUser(&uid)) && accountUidIsValid(&uid)) {
            have_uid = true;
        } else {
            AccountUid uids[8];
            s32 total = 0;
            if (R_SUCCEEDED(accountListAllUsers(uids, 8, &total)) && total > 0 &&
                accountUidIsValid(&uids[0])) {
                uid = uids[0];
                have_uid = true;
            }
        }
    }

    if (have_uid) {
        memset(out_attr, 0, sizeof(*out_attr));
        out_attr->application_id = st->app_id;
        out_attr->uid            = uid;
        out_attr->save_data_type = FsSaveDataType_Account;
        if (R_SUCCEEDED(fsOpenSaveDataFileSystem(out_fs, FsSaveDataSpaceId_User, out_attr))) {
            return true;
        }
    }

    memset(out_attr, 0, sizeof(*out_attr));
    out_attr->application_id = st->app_id;
    out_attr->save_data_type = FsSaveDataType_Device;
    if (R_SUCCEEDED(fsOpenSaveDataFileSystem(out_fs, FsSaveDataSpaceId_User, out_attr))) {
        return true;
    }

    snprintf(out_msg, msgn, "Launch the game once to initialize its save slot, then restore again.");
    return false;
}

bool ov_saves_restore_entry(OvSaveState *st, const OvSaveFound *entry,
                            char *out_msg, size_t msgn) {
    if (!st || !entry) {
        snprintf(out_msg, msgn, "No save entry selected.");
        return false;
    }

    char src_dir[540] = "";
    if (!entry->is_sys_nand) {
        if (entry->is_flat) snprintf(src_dir, sizeof(src_dir), "%.511s", entry->dir_path);
        else snprintf(src_dir, sizeof(src_dir), "%.500s/data", entry->dir_path);

        int chk_files = 0;
        uint64_t chk_bytes = 0;
        count_host_dir_stats(src_dir, 0, &chk_files, &chk_bytes, 10);
        if (chk_files <= 0) {
            snprintf(out_msg, msgn, "Selected folder has no save files to restore.");
            return false;
        }
    }

    FsFileSystem dst_fs;
    FsSaveDataAttribute dst_attr;
    memset(&dst_fs, 0, sizeof(dst_fs));
    memset(&dst_attr, 0, sizeof(dst_attr));
    if (!open_target_save_rw(st, entry, &dst_fs, &dst_attr, out_msg, msgn)) {
        return false;
    }

    if (entry->is_sys_nand &&
        entry->app_id == dst_attr.application_id &&
        entry->save_type == dst_attr.save_data_type &&
        entry->uid[0] == dst_attr.uid.uid[0] &&
        entry->uid[1] == dst_attr.uid.uid[1]) {
        fsFsClose(&dst_fs);
        snprintf(out_msg, msgn, "Source and destination are the same live save slot.");
        return false;
    }

    uint8_t *iobuf = (uint8_t *)malloc(65536);
    if (!iobuf) {
        fsFsClose(&dst_fs);
        snprintf(out_msg, msgn, "Out of memory allocating restore buffer.");
        return false;
    }

    // Safety pre-restore auto-backup if destination currently has any files
    int existing_files = 0;
    uint64_t existing_bytes = 0;
    count_fs_save_stats(&dst_fs, "/", 0, &existing_files, &existing_bytes, 10);
    bool did_pre_backup = false;
    if (existing_files > 0) {
        char ts[32], tag[48];
        make_timestamp(ts, sizeof(ts));
        snprintf(tag, sizeof(tag), "pre_restore_%s", ts);
        if (!backup_fs_to_nand_path(&dst_fs, st->app_id, st->title_name,
                                    dst_attr.save_data_type, dst_attr.uid.uid[0], dst_attr.uid.uid[1],
                                    tag, "AUTO-PRE-RESTORE", iobuf, 65536,
                                    NULL, NULL, NULL, 0)) {
            free(iobuf);
            fsFsClose(&dst_fs);
            snprintf(out_msg, msgn, "Safety pre-restore backup to NAND failed — original save untouched.");
            return false;
        }
        did_pre_backup = true;
    }

    int files = 0;
    uint64_t bytes = 0;
    bool ok = false;

    if (entry->is_sys_nand) {
        FsSaveDataAttribute src_attr;
        memset(&src_attr, 0, sizeof(src_attr));
        src_attr.application_id  = entry->app_id;
        src_attr.uid.uid[0]      = entry->uid[0];
        src_attr.uid.uid[1]      = entry->uid[1];
        src_attr.save_data_type  = entry->save_type;
        src_attr.save_data_rank  = entry->save_rank;
        src_attr.save_data_index = entry->save_index;

        FsFileSystem src_fs;
        memset(&src_fs, 0, sizeof(src_fs));
        Result rc = fsOpenReadOnlySaveDataFileSystem(&src_fs, FsSaveDataSpaceId_User, &src_attr);
        if (R_FAILED(rc)) {
            rc = fsOpenSaveDataFileSystem(&src_fs, FsSaveDataSpaceId_User, &src_attr);
        }
        if (R_FAILED(rc)) {
            free(iobuf);
            fsFsClose(&dst_fs);
            snprintf(out_msg, msgn, "Failed to mount source NAND save (0x%08X).", (unsigned)rc);
            return false;
        }
        ok = clear_save_root(&dst_fs) &&
             copy_save_fs_to_fs(&src_fs, &dst_fs, "/", iobuf, 65536, 0, &files, &bytes);
        fsFsClose(&src_fs);
    } else {
        ok = clear_save_root(&dst_fs) &&
             copy_save_dir_in(&dst_fs, src_dir, "/", iobuf, 65536, 0, &files, &bytes);
    }

    free(iobuf);

    if (ok) {
        Result rc = fsFsCommit(&dst_fs);
        if (R_FAILED(rc)) {
            ok = false;
            snprintf(out_msg, msgn, "Files copied, but fsFsCommit failed (0x%08X).", (unsigned)rc);
        }
    } else {
        snprintf(out_msg, msgn, "Failed while writing save files (commit skipped — original save preserved).");
    }
    fsFsClose(&dst_fs);

    if (ok) {
        scan_game_backups(st);
        snprintf(out_msg, msgn, "Imported %d file(s) (%llu B) from [%s] and committed!%s",
                 files, (unsigned long long)bytes, entry->source_tag,
                 did_pre_backup ? " (Old save backed up to NAND)" : "");
        app_log("Save restore: %s", out_msg);
    }
    return ok;
}

bool ov_saves_copy_to_nand(OvSaveState *st, const OvSaveFound *entry,
                           char *out_msg, size_t msgn) {
    if (!st || !entry) {
        snprintf(out_msg, msgn, "No discovered save selected.");
        return false;
    }

    uint64_t tid = entry->app_id ? entry->app_id : st->app_id;
    const char *name = entry->display_name[0] ? entry->display_name : st->title_name;
    char ts[32];
    make_timestamp(ts, sizeof(ts));

    uint8_t *iobuf = (uint8_t *)malloc(65536);
    if (!iobuf) {
        snprintf(out_msg, msgn, "Out of memory allocating copy buffer.");
        return false;
    }

    int files = 0;
    uint64_t bytes = 0;
    char rel[192] = "";
    bool ok = false;

    if (entry->is_sys_nand) {
        FsSaveDataAttribute src_attr;
        memset(&src_attr, 0, sizeof(src_attr));
        src_attr.application_id  = entry->app_id;
        src_attr.uid.uid[0]      = entry->uid[0];
        src_attr.uid.uid[1]      = entry->uid[1];
        src_attr.save_data_type  = entry->save_type;
        src_attr.save_data_rank  = entry->save_rank;
        src_attr.save_data_index = entry->save_index;

        FsFileSystem src_fs;
        memset(&src_fs, 0, sizeof(src_fs));
        Result rc = fsOpenReadOnlySaveDataFileSystem(&src_fs, FsSaveDataSpaceId_User, &src_attr);
        if (R_FAILED(rc)) {
            rc = fsOpenSaveDataFileSystem(&src_fs, FsSaveDataSpaceId_User, &src_attr);
        }
        if (R_FAILED(rc)) {
            free(iobuf);
            snprintf(out_msg, msgn, "Failed to mount source NAND save (0x%08X).", (unsigned)rc);
            return false;
        }
        ok = backup_fs_to_nand_path(&src_fs, tid, name, entry->save_type,
                                    entry->uid[0], entry->uid[1], ts, entry->source_tag,
                                    iobuf, 65536, &files, &bytes, rel, sizeof(rel));
        fsFsClose(&src_fs);
    } else {
        char src_dir[540];
        if (entry->is_flat) snprintf(src_dir, sizeof(src_dir), "%.511s", entry->dir_path);
        else snprintf(src_dir, sizeof(src_dir), "%.500s/data", entry->dir_path);

        char safe[64];
        sanitize_name(name, safe, sizeof(safe));
        char bdir[512], data_dir[540], meta_p[540];
        snprintf(bdir, sizeof(bdir), "%s/%016llX_%s/%s",
                 OV_SAVES_ROOT, (unsigned long long)tid, safe, ts);
        snprintf(data_dir, sizeof(data_dir), "%.500s/data", bdir);
        snprintf(meta_p, sizeof(meta_p), "%.500s/meta.txt", bdir);

        if (!ov_is_user_safe_zone_child(data_dir)) {
            free(iobuf);
            snprintf(out_msg, msgn, "Safety guard blocked NAND backup destination.");
            return false;
        }

        ok = copy_host_dir_to_user(src_dir, data_dir, iobuf, 65536, 0, &files, &bytes);
        if (ok) {
            FILE *mf = fopen(meta_p, "w");
            if (mf) {
                fprintf(mf, "title=%s\napp_id=%016llX\nsave_type=%u\nuid0=%016llX\nuid1=%016llX\ntimestamp=%s\nsource=%s\nfiles=%d\nbytes=%llu\n",
                        name, (unsigned long long)tid, (unsigned)entry->save_type,
                        (unsigned long long)entry->uid[0], (unsigned long long)entry->uid[1],
                        ts, entry->source_tag, files, (unsigned long long)bytes);
                fclose(mf);
            }
            snprintf(rel, sizeof(rel), "saves/%016llX_%s/%s", (unsigned long long)tid, safe, ts);
        }
    }

    free(iobuf);
    if (!ok) {
        snprintf(out_msg, msgn, "Failed to copy save to NAND user:/project_spider/saves/.");
        return false;
    }

    scan_game_backups(st);
    snprintf(out_msg, msgn, "Copied %d file(s) (%llu B) -> user:/project_spider/%s",
             files, (unsigned long long)bytes, rel);
    app_log("Save copy to NAND: %s", out_msg);
    return true;
}
