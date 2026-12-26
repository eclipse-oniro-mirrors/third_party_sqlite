/*
 * Copyright (c) 2026 Huawei Device Co., Ltd.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/*
 * Minimal SQLite VFS for LiteOS-M / musl.
 *
 * SQLite is built with SQLITE_OS_OTHER=1, so the amalgamation does not provide
 * sqlite3_os_init()/sqlite3_os_end(); this file supplies them and registers a
 * POSIX-based VFS named "liteos".
 *
 * Locking is a no-op because the wearable DB is opened by a single connection
 * in a single process. If the DB is ever shared between threads/tasks, this
 * VFS must be extended with real locks (or SQLITE_THREADSAFE must be raised
 * and a mutex-based VFS implemented).
 */

#include "sqlite3.h"
#include "securec.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define LITEOS_VFS_NAME "liteos"
#define LITEOS_MAX_PATHNAME 512

typedef struct LiteOsFile {
    sqlite3_file base; /* Must be first */
    int fd;
    int deleteOnClose;
    char path[LITEOS_MAX_PATHNAME];
} LiteOsFile;

static int LiteOsClose(sqlite3_file *pFile)
{
    LiteOsFile *p = (LiteOsFile *)pFile;
    int rc = SQLITE_OK;

    if (p->fd >= 0) {
        if (close(p->fd) != 0) {
            rc = SQLITE_IOERR_CLOSE;
        }
        p->fd = -1;
    }
    if (p->deleteOnClose != 0 && p->path[0] != '\0') {
        (void)unlink(p->path);
    }
    return rc;
}

static int LiteOsRead(sqlite3_file *pFile, void *zBuf, int iAmt, sqlite3_int64 iOfst)
{
    LiteOsFile *p = (LiteOsFile *)pFile;
    char *buf = (char *)zBuf;
    int done = 0;

    if (lseek(p->fd, (off_t)iOfst, SEEK_SET) < 0) {
        return SQLITE_IOERR_READ;
    }
    while (done < iAmt) {
        ssize_t n = read(p->fd, buf + done, (size_t)(iAmt - done));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return SQLITE_IOERR_READ;
        }
        if (n == 0) {
            (void)memset_s(buf + done, (size_t)(iAmt - done), 0, (size_t)(iAmt - done));
            return SQLITE_IOERR_SHORT_READ;
        }
        done += (int)n;
    }
    return SQLITE_OK;
}

static int LiteOsWrite(sqlite3_file *pFile, const void *zBuf, int iAmt, sqlite3_int64 iOfst)
{
    LiteOsFile *p = (LiteOsFile *)pFile;
    const char *buf = (const char *)zBuf;
    int done = 0;

    if (lseek(p->fd, (off_t)iOfst, SEEK_SET) < 0) {
        return SQLITE_IOERR_WRITE;
    }
    while (done < iAmt) {
        ssize_t n = write(p->fd, buf + done, (size_t)(iAmt - done));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return SQLITE_IOERR_WRITE;
        }
        if (n == 0) {
            return SQLITE_IOERR_WRITE;
        }
        done += (int)n;
    }
    return SQLITE_OK;
}

static int LiteOsTruncate(sqlite3_file *pFile, sqlite3_int64 size)
{
    LiteOsFile *p = (LiteOsFile *)pFile;

    if (ftruncate(p->fd, (off_t)size) != 0) {
        return SQLITE_IOERR_TRUNCATE;
    }
    return SQLITE_OK;
}

static int LiteOsSync(sqlite3_file *pFile, int flags)
{
    LiteOsFile *p = (LiteOsFile *)pFile;
    int rc;

    (void)flags;
    rc = fsync(p->fd);
    if (rc == 0 || errno == EINVAL || errno == EROFS) {
        return SQLITE_OK;
    }
    return SQLITE_IOERR_FSYNC;
}

static int LiteOsFileSize(sqlite3_file *pFile, sqlite3_int64 *pSize)
{
    LiteOsFile *p = (LiteOsFile *)pFile;
    struct stat st;

    if (fstat(p->fd, &st) != 0) {
        return SQLITE_IOERR_FSTAT;
    }
    *pSize = (sqlite3_int64)st.st_size;
    return SQLITE_OK;
}

static int LiteOsLock(sqlite3_file *pFile, int lock)
{
    (void)pFile;
    (void)lock;
    return SQLITE_OK;
}

static int LiteOsUnlock(sqlite3_file *pFile, int lock)
{
    (void)pFile;
    (void)lock;
    return SQLITE_OK;
}

static int LiteOsCheckReservedLock(sqlite3_file *pFile, int *pResOut)
{
    (void)pFile;
    *pResOut = 0;
    return SQLITE_OK;
}

static int LiteOsFileControl(sqlite3_file *pFile, int op, void *pArg)
{
    (void)pFile;
    (void)op;
    (void)pArg;
    return SQLITE_NOTFOUND;
}

static int LiteOsSectorSize(sqlite3_file *pFile)
{
    (void)pFile;
    return 4096;
}

static int LiteOsDeviceCharacteristics(sqlite3_file *pFile)
{
    (void)pFile;
    return 0;
}

static int LiteOsAccess(sqlite3_vfs *vfs, const char *zName, int flags, int *pResOut)
{
    struct stat st;

    (void)vfs;
    if (stat(zName, &st) != 0) {
        *pResOut = 0;
        return SQLITE_OK;
    }
    if (flags == SQLITE_ACCESS_READWRITE && (st.st_mode & S_IWUSR) == 0) {
        *pResOut = 0;
        return SQLITE_OK;
    }
    if (flags == SQLITE_ACCESS_READ && (st.st_mode & S_IRUSR) == 0) {
        *pResOut = 0;
        return SQLITE_OK;
    }
    *pResOut = 1;
    return SQLITE_OK;
}

static int LiteOsDelete(sqlite3_vfs *vfs, const char *zName, int syncDir)
{
    (void)vfs;
    (void)syncDir;
    if (unlink(zName) != 0 && errno != ENOENT) {
        return SQLITE_IOERR_DELETE;
    }
    return SQLITE_OK;
}

static int LiteOsFullPathname(sqlite3_vfs *vfs, const char *zName, int nOut, char *zOut)
{
    int n;

    (void)vfs;
    n = snprintf_s(zOut, (size_t)nOut, (size_t)(nOut - 1), "%s", zName);
    if (n < 0 || n >= nOut) {
        return SQLITE_CANTOPEN;
    }
    return SQLITE_OK;
}

static int LiteOsRandomness(sqlite3_vfs *vfs, int nByte, char *zOut)
{
    int i;
    unsigned int seed;

    (void)vfs;
    seed = (unsigned int)time(NULL) ^ (unsigned int)(size_t)zOut;
    for (i = 0; i < nByte; i++) {
        seed = seed * 1103515245u + 12345u;
        zOut[i] = (char)((seed >> 16) & 0xFF);
    }
    return nByte;
}

static int LiteOsSleep(sqlite3_vfs *vfs, int microseconds)
{
    (void)vfs;
    if (microseconds > 0) {
        (void)usleep((useconds_t)microseconds);
    }
    return SQLITE_OK;
}

static int LiteOsCurrentTime(sqlite3_vfs *vfs, double *pTime)
{
    struct timeval tv;

    (void)vfs;
    if (gettimeofday(&tv, 0) != 0) {
        return SQLITE_ERROR;
    }
    *pTime = 2440587.5 + ((double)tv.tv_sec + (double)tv.tv_usec / 1000000.0) / 86400.0;
    return SQLITE_OK;
}

static int LiteOsCurrentTimeInt64(sqlite3_vfs *vfs, sqlite3_int64 *pTime)
{
    struct timeval tv;

    (void)vfs;
    if (gettimeofday(&tv, 0) != 0) {
        return SQLITE_ERROR;
    }
    *pTime = (sqlite3_int64)24405875 * 8640000
             + (sqlite3_int64)tv.tv_sec * 1000
             + (sqlite3_int64)tv.tv_usec / 1000;
    return SQLITE_OK;
}

static int LiteOsGetLastError(sqlite3_vfs *vfs, int nBuf, char *zBuf)
{
    int err = errno;

    (void)vfs;
    if (nBuf > 0 && zBuf != 0) {
        int nErr = snprintf_s(zBuf, (size_t)nBuf, (size_t)(nBuf - 1), "%s", strerror(err));
        if (nErr < 0) {
            zBuf[0] = '\0';
        }
    }
    return err;
}


/*
 * WAL + EXCLUSIVE locking_mode xShm* stubs.
 *
 * xShm* belong to sqlite3_io_methods (iVersion>=2). With
 * locking_mode=EXCLUSIVE the pager takes the "exclusiveMode" shortcut in
 * sqlite3PagerWalSupported() and keeps the wal-index in heap memory, so
 * these methods are not actually invoked. They are provided so that the VFS
 * remains WAL-capable if a caller ever opens the db without EXCLUSIVE mode,
 * and they must NOT be treated as real cross-process shared memory.
 */
static int LiteOsShmMap(sqlite3_file *pFile, int iPg, int pgsz, int bExtend,
                        void volatile **pp)
{
    (void)pFile;
    (void)iPg;
    (void)pgsz;
    (void)bExtend;
    (void)pp;
    return SQLITE_NOTFOUND;
}

static int LiteOsShmLock(sqlite3_file *pFile, int offset, int n, int flags)
{
    (void)pFile;
    (void)offset;
    (void)n;
    (void)flags;
    return SQLITE_OK;
}

static void LiteOsShmBarrier(sqlite3_file *pFile)
{
    (void)pFile;
}

static int LiteOsShmUnmap(sqlite3_file *pFile, int deleteFlag)
{
    (void)pFile;
    (void)deleteFlag;
    return SQLITE_OK;
}

static const sqlite3_io_methods g_liteOsIoMethods = {
    2,                              /* iVersion */
    LiteOsClose,                    /* xClose */
    LiteOsRead,                     /* xRead */
    LiteOsWrite,                    /* xWrite */
    LiteOsTruncate,                 /* xTruncate */
    LiteOsSync,                     /* xSync */
    LiteOsFileSize,                 /* xFileSize */
    LiteOsLock,                     /* xLock */
    LiteOsUnlock,                   /* xUnlock */
    LiteOsCheckReservedLock,        /* xCheckReservedLock */
    LiteOsFileControl,              /* xFileControl */
    LiteOsSectorSize,               /* xSectorSize */
    LiteOsDeviceCharacteristics,    /* xDeviceCharacteristics */
    LiteOsShmMap,                   /* xShmMap */
    LiteOsShmLock,                  /* xShmLock */
    LiteOsShmBarrier,               /* xShmBarrier */
    LiteOsShmUnmap,                 /* xShmUnmap */
};

static int LiteOsOpen(sqlite3_vfs *vfs, sqlite3_filename zName, sqlite3_file *pFile,
                      int flags, int *pOutFlags)
{
    LiteOsFile *p = (LiteOsFile *)pFile;
    int oflags = 0;
    int fd;

    (void)vfs;
    if (zName == 0) {
        return SQLITE_CANTOPEN;
    }
    if ((flags & SQLITE_OPEN_URI) != 0) {
        return SQLITE_CANTOPEN;
    }

    (void)memset_s(p, sizeof(*p), 0, sizeof(*p));
    p->fd = -1;

    if (snprintf_s(p->path, sizeof(p->path), sizeof(p->path) - 1, "%s", zName) < 0) {
        return SQLITE_CANTOPEN;
    }

    if ((flags & SQLITE_OPEN_READWRITE) != 0) {
        oflags = O_RDWR;
    } else {
        oflags = O_RDONLY;
    }
    if ((flags & SQLITE_OPEN_CREATE) != 0) {
        oflags |= O_CREAT;
    }
    if ((flags & SQLITE_OPEN_EXCLUSIVE) != 0) {
        oflags |= O_EXCL;
    }

    fd = open(zName, oflags, 0600);
    if (fd < 0) {
        return SQLITE_CANTOPEN;
    }

    p->fd = fd;
    p->deleteOnClose = (flags & SQLITE_OPEN_DELETEONCLOSE) != 0;
    p->base.pMethods = &g_liteOsIoMethods;
    if (pOutFlags != 0) {
        *pOutFlags = flags;
    }
    return SQLITE_OK;
}


static sqlite3_vfs g_liteOsVfs = {
    3,                              /* iVersion */    (int)sizeof(LiteOsFile),        /* szOsFile */
    LITEOS_MAX_PATHNAME,            /* mxPathname */
    0,                              /* pNext */
    LITEOS_VFS_NAME,                /* zName */
    0,                              /* pAppData */
    LiteOsOpen,                     /* xOpen */
    LiteOsDelete,                   /* xDelete */
    LiteOsAccess,                   /* xAccess */
    LiteOsFullPathname,             /* xFullPathname */
    0,                              /* xDlOpen */
    0,                              /* xDlError */
    0,                              /* xDlSym */
    0,                              /* xDlClose */
    LiteOsRandomness,               /* xRandomness */
    LiteOsSleep,                    /* xSleep */
    LiteOsCurrentTime,              /* xCurrentTime */
    LiteOsGetLastError,             /* xGetLastError */
    LiteOsCurrentTimeInt64,         /* xCurrentTimeInt64 */
    0,                              /* xSetSystemCall */
    0,                              /* xGetSystemCall */
    0,                              /* xNextSystemCall */
};

int sqlite3_os_init(void)
{
    return sqlite3_vfs_register(&g_liteOsVfs, 1);
}

int sqlite3_os_end(void)
{
    return sqlite3_vfs_unregister(&g_liteOsVfs);
}

/* ---------------------------------------------------------------------------
** Mutex portage for LiteOS-M.
**
** SQLite is built with SQLITE_OS_OTHER=1. With that flag the amalgamation
** always takes the "no mutexes known for this OS" fallback and defines
** SQLITE_MUTEX_NOOP (see the block
**   #if SQLITE_THREADSAFE && !defined(SQLITE_MUTEX_NOOP) ... #else
**       #define SQLITE_MUTEX_NOOP
** in sqlite3.c). Defining SQLITE_MUTEX_PTHREADS on the compiler command line
** does not disable that fallback; the NOOP and PTHREADS implementations then
** coexist in one translation unit and collide (sqlite3MemoryBarrier turns
** into a macro while its function definition is still compiled, and
** sqlite3DefaultMutex is defined twice).
**
** For SQLITE_OS_OTHER the documented escape hatch is to install an
** application-provided implementation at run time with
**   sqlite3_config(SQLITE_CONFIG_MUTEX, &methods)
** before sqlite3_initialize(). That is what this section does. The mutexes
** are LiteOS POSIX mutexes: pthread_mutex_t embeds a LiteOS MuxBaseCB and the
** liteos_libc POSIX layer maps them onto LiteOS scheduler primitives, so no
** kernel mux pool entry (LOSCFG_BASE_IPC_MUX_LIMIT) is consumed.
**
** Semantics mirror SQLite's unix pthread implementation: static mutexes use
** the compile-time PTHREAD_MUTEX_INITIALIZER (non-recursive, as on unix),
** SQLITE_MUTEX_RECURSIVE is created with a recursive attributes object.
** ------------------------------------------------------------------------- */

#include <pthread.h>

#define LITEOS_STATIC_MUTEX_COUNT 12

static pthread_mutex_t g_liteOsStaticMutexes[LITEOS_STATIC_MUTEX_COUNT] = {
    PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER,
    PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER,
    PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER,
    PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER,
    PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER,
    PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER
};

static int LiteOsMutexInit(void)
{
    return SQLITE_OK;
}

static int LiteOsMutexEnd(void)
{
    return SQLITE_OK;
}

static sqlite3_mutex *LiteOsMutexAlloc(int iType)
{
    pthread_mutex_t *pMutex = NULL;

    switch (iType) {
        case SQLITE_MUTEX_FAST:
        case SQLITE_MUTEX_RECURSIVE: {
            pMutex = (pthread_mutex_t *)malloc(sizeof(pthread_mutex_t));
            if (pMutex == NULL) {
                return NULL;
            }
            if (iType == SQLITE_MUTEX_RECURSIVE) {
                pthread_mutexattr_t recursiveAttr;
                (void)pthread_mutexattr_init(&recursiveAttr);
                (void)pthread_mutexattr_settype(&recursiveAttr, PTHREAD_MUTEX_RECURSIVE);
                (void)pthread_mutex_init(pMutex, &recursiveAttr);
                (void)pthread_mutexattr_destroy(&recursiveAttr);
            } else {
                (void)pthread_mutex_init(pMutex, NULL);
            }
            return (sqlite3_mutex *)pMutex;
        }
        default: {
            int idx = iType - 2;
            if (idx < 0 || idx >= LITEOS_STATIC_MUTEX_COUNT) {
                return NULL;
            }
            return (sqlite3_mutex *)&g_liteOsStaticMutexes[idx];
        }
    }
}

static void LiteOsMutexFree(sqlite3_mutex *p)
{
    pthread_mutex_t *pMutex = (pthread_mutex_t *)p;

    if (pMutex == NULL) {
        return;
    }
    (void)pthread_mutex_destroy(pMutex);
    free(pMutex);
}

static void LiteOsMutexEnter(sqlite3_mutex *p)
{
    (void)pthread_mutex_lock((pthread_mutex_t *)p);
}

static int LiteOsMutexTry(sqlite3_mutex *p)
{
    return (pthread_mutex_trylock((pthread_mutex_t *)p) == 0) ? SQLITE_OK : SQLITE_BUSY;
}

static void LiteOsMutexLeave(sqlite3_mutex *p)
{
    (void)pthread_mutex_unlock((pthread_mutex_t *)p);
}

static const sqlite3_mutex_methods g_liteOsMutexMethods = {
    LiteOsMutexInit,
    LiteOsMutexEnd,
    LiteOsMutexAlloc,
    LiteOsMutexFree,
    LiteOsMutexEnter,
    LiteOsMutexTry,
    LiteOsMutexLeave,
    0,                                  /* xMutexHeld: only needed for SQLITE_DEBUG */
    0                                   /* xMutexNotheld */
};

/*
 * Install the mutex implementation above. Must be called before the first
 * sqlite3_initialize() (and therefore before any other SQLite API), one time
 * per process. Returns SQLITE_OK on success.
 */
int sqlite3_liteos_mutex_install(void)
{
    pthread_mutexattr_t recursiveAttr;
    int mutexType = -1;

    /*
     * Self-check: some LiteOS product configurations do not enable
     * OS_OPTION_SEM_RECUR_PV. In that case
     * pthread_mutexattr_settype(..., PTHREAD_MUTEX_RECURSIVE) fails and
     * SQLite's connection mutex (which must be re-entrant) would silently
     * degrade to a plain mutex and self-deadlock later. Verify up front and
     * fail loudly instead.
     */
    if (pthread_mutexattr_init(&recursiveAttr) != 0) {
        return SQLITE_ERROR;
    }
    if (pthread_mutexattr_settype(&recursiveAttr, PTHREAD_MUTEX_RECURSIVE) != 0 ||
        pthread_mutexattr_gettype(&recursiveAttr, &mutexType) != 0 ||
        mutexType != PTHREAD_MUTEX_RECURSIVE) {
        (void)pthread_mutexattr_destroy(&recursiveAttr);
        return SQLITE_ERROR;
    }
    (void)pthread_mutexattr_destroy(&recursiveAttr);

    return sqlite3_config(SQLITE_CONFIG_MUTEX, &g_liteOsMutexMethods);
}
