#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
typedef uint32_t Result;
typedef int64_t s64;
typedef struct { int dummy; } FsFileSystem;
#define R_SUCCEEDED(r) ((r)==0)
#define R_FAILED(r) ((r)!=0)
FsFileSystem *fsdevGetDeviceFileSystem(const char *dev);
Result fsFsGetFreeSpace(FsFileSystem *fs, const char *p, s64 *out);
Result fsdevCommitDevice(const char *dev);
