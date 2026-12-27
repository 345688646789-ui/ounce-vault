#include "ov_apps.h"
#include "ov_fwd.h"
#include "nsp_core.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
int main(int argc, char **argv) {
    static OvAppList L;
    ov_apps_scan(&L, true);
    printf("NAND apps: %d dir_ok=%d\n", L.count, L.dir_ok);
    for (int i = 0; i < L.count; i++) printf("  %s | %s | %s | %s | valid=%d nacp=%d size=%llu\n", L.apps[i].rel, L.apps[i].title, L.apps[i].author, L.apps[i].version, L.apps[i].valid_nro, L.apps[i].has_nacp, (unsigned long long)L.apps[i].size);
    if (argc > 1) {
        char err[200];
        bool ok = ov_stage_run_slot(argv[1], NULL, NULL, err, sizeof(err));
        printf("stage %s -> %d %s\n", argv[1], ok, err);
    }
    static OvFwdState F;
    ov_fwd_scan(&F);
    printf("SD nro: %d donors: %d sel=%d built=%d\n", F.count, F.donor_count, F.donor_sel, F.built_count);
    for (int i = 0; i < F.count; i++) printf("  %s sd=%s | %s | icon=%d valid=%d spaces=%d\n", F.apps[i].path, F.apps[i].sd_path, F.apps[i].title, F.apps[i].has_icon, F.apps[i].valid_nro, F.apps[i].has_spaces);
    for (int i = 0; i < F.donor_count; i++) printf("  donor %s %s pid=%016llX sw2=%d\n", F.donors[i].label, F.donors[i].path, (unsigned long long)F.donors[i].host_pid, F.donors[i].sw2);
    if (argc > 2) {
        int idx = atoi(argv[2]);
        char out[512], err[300];
        bool ok = ov_fwd_build(&F, idx, NULL, NULL, out, sizeof(out), err, sizeof(err));
        printf("build idx %d -> %d out=%s err=%s\n", idx, ok, out, err);
    }
    return 0;
}
