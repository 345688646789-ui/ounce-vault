#define _GNU_SOURCE
#include "ov_keyscan.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int checks;
static void put(const char *env, const char *rel, const char *data) {
    char p[1024];
    snprintf(p, sizeof(p), "%s%s", getenv(env), rel);
    for (char *c=p+1; *c; ++c) if (*c=='/') { *c=0; mkdir(p,0755); *c='/'; }
    FILE *f=fopen(p,"wb"); assert(f); fputs(data,f); fclose(f);
}
static void del(const char *env,const char *rel) {
    char p[1024]; snprintf(p,sizeof(p),"%s%s",getenv(env),rel); assert(remove(p)==0);
}
static void dir(const char *rel) {
    char p[1024]; snprintf(p,sizeof(p),"%s%s",getenv("OV_KEYSCAN_SD"),rel); assert(mkdir(p,0755)==0);
}
static void expect(const char *want) {
    char out[OV_KEYSCAN_PATH_MAX];
    bool ok=ov_keyscan_find(out,sizeof(out),"/switch/seedswap");
    checks++;
    if (strcmp(out,want ? want : "") || ok != (want != NULL)) {
        fprintf(stderr,"expected [%s], got [%s]\n",want?want:"",out); exit(1);
    }
}
#define SD "OV_KEYSCAN_SD"
#define USER "OV_KEYSCAN_USER"
int main(void) {
    expect(NULL);
    put(SD,"/aa/._prod.keys","junk");
    put(SD,"/aa/prod.keys.bak","junk");
    put(SD,"/__MACOSX/prod.keys","junk");
    put(SD,"/.Trashes/prod.keys","junk");
    put(SD,"/Nintendo/Contents/registered/0001/prod.keys","junk");
    put(SD,"/Nintendo/Contents/placehld/prod.keys","junk");
    put(SD,"/emuMMC/SD00/Nintendo/Contents/registered/prod.keys","junk");
    put(SD,"/empty/prod.keys","");
    dir("/directory"); dir("/directory/prod.keys");
    char linkpath[1024];
    snprintf(linkpath,sizeof(linkpath),"%s/loop",getenv(SD));
    assert(symlink(getenv(SD),linkpath)==0);
    put(SD,"/1/2/3/4/5/6/7/8/9/prod.keys","deep");
    expect(NULL);

    // Live addition without restarting or notifying.
    put(SD,"/1/2/3/4/5/6/7/8/PROD.KEYS","key");
    expect("/1/2/3/4/5/6/7/8/PROD.KEYS");
    del(SD,"/1/2/3/4/5/6/7/8/PROD.KEYS");
    expect(NULL);

    put(SD,"/Nintendo/Album/Prod.Keys","key");
    expect("/Nintendo/Album/Prod.Keys");

    const char *priority[]={
      "/switch/ouncevault/prod.keys","/switch/prod.keys","/switch/seedswap/prod.keys",
      "/prod.keys","/kaihen/prod.keys","/atmosphere/prod.keys"
    };
    put(USER,"/project_spider/prod.keys","key");
    expect("user:/project_spider/prod.keys");
    for(int i=5;i>=0;--i) {
       put(SD,priority[i],"key");
       expect(priority[i]);
    }
    for(int i=0;i<6;++i) {
       del(SD,priority[i]);
       expect(i<5 ? priority[i+1] : "user:/project_spider/prod.keys");
    }
    del(USER,"/project_spider/prod.keys");
    expect("/Nintendo/Album/Prod.Keys");

    // A shallow file is preferred after an MTP change.
    put(SD,"/backups/PROD.keys","key");
    unsigned g=ov_keyscan_generation();
    ov_keyscan_notify("/backups/._prod.keys");
    assert(g==ov_keyscan_generation());
    ov_keyscan_notify("/backups/PROD.keys");
    assert(g!=ov_keyscan_generation());
    expect("/backups/PROD.keys");
    del(SD,"/backups/PROD.keys");
    del(SD,"/Nintendo/Album/Prod.Keys");

    char longdir[400]="";
    for(int i=0;i<4;++i) { strcat(longdir,"/"); memset(longdir+strlen(longdir),'x',50); }
    char longkey[512];
    snprintf(longkey,sizeof(longkey),"%s/prod.keys",longdir);
    put(SD,longkey,"key");
    expect(longkey);

    char big[1024];
    snprintf(big,sizeof(big),"%s/prod.keys",getenv(SD));
    FILE *f=fopen(big,"wb"); assert(f); assert(ftruncate(fileno(f),256*1024+1)==0); fclose(f);
    expect(longkey);
    del(SD,"/prod.keys");
    del(SD,longkey);
    expect(NULL);
    char out[OV_KEYSCAN_PATH_MAX];
    assert(!ov_keyscan_find_passive(out,sizeof(out),"/switch/seedswap"));
    put(SD,"/switch/OtherApp/prod.keys","key");
    expect("/switch/OtherApp/prod.keys");
    printf("keyscan: %d checks passed\n",checks);
    return 0;
}
