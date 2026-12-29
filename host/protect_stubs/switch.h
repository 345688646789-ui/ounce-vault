// Minimal host stub of libnx types used by ov_mtp.cpp / haze.h for regression tests.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>

typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int8_t s8; typedef int16_t s16; typedef int32_t s32; typedef int64_t s64;
typedef unsigned int uint;
typedef struct { uint64_t v[2]; } u128;
typedef uint32_t Result;

#define R_SUCCEEDED(r) ((r) == 0)
#define R_FAILED(r) ((r) != 0)
#define MAKERESULT(m, d) ((Result)(((m) & 0x1FF) | (((d) & 0x1FFF) << 9)))
#define R_MODULE(r) ((r) & 0x1FF)
#define R_DESCRIPTION(r) (((r) >> 9) & 0x1FFF)
enum { Module_Libnx = 345 };
enum {
    LibnxError_BadInput = 3,
    LibnxError_NotFound = 5,
    LibnxError_AlreadyInitialized = 11,
    LibnxError_IoError = 25,
    LibnxError_ShouldNotHappen = 2,
};
#define FS_MAX_PATH 0x301

typedef struct FsFile { void *impl; } FsFile;
typedef struct FsDir { void *impl; } FsDir;
typedef struct FsFileSystem { void *impl; } FsFileSystem;
typedef enum { FsDirEntryType_Dir = 0, FsDirEntryType_File = 1 } FsDirEntryType;
typedef struct FsDirectoryEntry {
    char name[FS_MAX_PATH];
    int8_t pad[3];
    int8_t type;
    uint8_t pad2[3];
    int64_t file_size;
} FsDirectoryEntry;
enum {
    FsOpenMode_Read = 1, FsOpenMode_Write = 2, FsOpenMode_Append = 4,
    FsCreateOption_BigFile = 1,
};

typedef pthread_mutex_t Mutex;
typedef pthread_cond_t CondVar;
static inline void mutexInit(Mutex *m) { pthread_mutex_init(m, NULL); }
static inline void mutexLock(Mutex *m) { pthread_mutex_lock(m); }
static inline void mutexUnlock(Mutex *m) { pthread_mutex_unlock(m); }
static inline void condvarInit(CondVar *c) { pthread_cond_init(c, NULL); }

typedef struct Thread { pthread_t t; void (*entry)(void *); void *arg; bool started; } Thread;
#ifdef __cplusplus
extern "C" {
#endif
Result threadCreate(Thread *t, void (*entry)(void *), void *arg, void *stack, size_t stack_sz, int prio, int core);
Result threadStart(Thread *t);
Result threadWaitForExit(Thread *t);
Result threadClose(Thread *t);
int svcGetCurrentProcessorNumber(void);
#define CUR_PROCESS_HANDLE 0xFFFF8001
typedef enum { InfoType_CoreMask = 0 } InfoType;
Result svcGetInfo(uint64_t *out, InfoType id, uint32_t handle, uint64_t sub);
uint64_t armGetSystemTick(void);
uint64_t armTicksToNs(uint64_t t);

Result fsFsCreateFile(FsFileSystem *fs, const char *p, int64_t size, uint32_t opt);
Result fsFsDeleteFile(FsFileSystem *fs, const char *p);
Result fsFsOpenFile(FsFileSystem *fs, const char *p, uint32_t mode, FsFile *out);
Result fsFileRead(FsFile *f, int64_t off, void *buf, uint64_t size, uint32_t opt, uint64_t *out);
Result fsFsCreateDirectory(FsFileSystem *fs, const char *p);
Result fsFsDeleteDirectoryRecursively(FsFileSystem *fs, const char *p);
Result fsFsRenameDirectory(FsFileSystem *fs, const char *a, const char *b);
Result fsFsRenameFile(FsFileSystem *fs, const char *a, const char *b);
Result fsFsGetEntryType(FsFileSystem *fs, const char *p, FsDirEntryType *t);
Result fsFsOpenDirectory(FsFileSystem *fs, const char *p, uint32_t mode, FsDir *d);
Result fsFsGetFreeSpace(FsFileSystem *fs, const char *p, int64_t *out);
Result fsFsGetTotalSpace(FsFileSystem *fs, const char *p, int64_t *out);
Result fsFsCommit(FsFileSystem *fs);
#ifdef __cplusplus
}
#endif
#ifdef __cplusplus
extern "C" {
#endif
void fsFileClose(FsFile *f);
Result fsFileGetSize(FsFile *f, int64_t *out);
Result fsFileSetSize(FsFile *f, int64_t size);
Result fsFileWrite(FsFile *f, int64_t off, const void *buf, uint64_t size, uint32_t opt);
Result fsDirRead(FsDir *d, int64_t *total, size_t max, FsDirectoryEntry *buf);
Result fsDirGetEntryCount(FsDir *d, int64_t *out);
void fsDirClose(FsDir *d);
FsFileSystem *fsdevGetDeviceFileSystem(const char *dev);
enum { FsReadOption_None = 0, FsWriteOption_None = 0, FsDirOpenMode_ReadDirs = 1, FsDirOpenMode_ReadFiles = 2 };
#ifdef __cplusplus
}
#endif
#define LibnxError_OutOfMemory 7
