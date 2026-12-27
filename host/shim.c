#include "shim_switch.h"
#include <sys/statvfs.h>
#include <string.h>
static FsFileSystem fs;
FsFileSystem *fsdevGetDeviceFileSystem(const char *dev) { (void)dev; return &fs; }
Result fsFsGetFreeSpace(FsFileSystem *f, const char *p, s64 *out) { (void)f; struct statvfs v; if (statvfs(".", &v)) return 1; *out = (int64_t)v.f_bavail * v.f_frsize; (void)p; return 0; }
Result fsdevCommitDevice(const char *dev) { (void)dev; return 0; }
