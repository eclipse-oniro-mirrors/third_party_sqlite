/*
 * Copyright (c) 2025 Huawei Device Co., Ltd.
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
 * Unit tests for the wearable "liteos" VFS port (src/sqlite3_os_liteos.c).
 *
 * The amalgamation and the OS port are compiled into this test binary with
 * SQLITE_OS_OTHER=1, exactly like the wearable mini (LiteOS-M) build:
 *   - sqlite3_os_init() (supplied by sqlite3_os_liteos.c) registers the
 *     POSIX-based VFS "liteos" as the default VFS;
 *   - sqlite3_liteos_mutex_install() installs the pthread recursive mutex
 *     methods before the first sqlite3_initialize().
 * The standard-system test host provides the same POSIX/pthread calls, so
 * the port logic (file CRUD, journal handling, locking_mode=EXCLUSIVE +
 * journal_mode=WAL heap wal-index path, mutex recursion) is exercised end
 * to end without an actual LiteOS-M device.
 */
#include <gtest/gtest.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <fcntl.h>
#include <unistd.h>

#include <cstdio>
#include <iostream>
#include <cstring>
#include <string>
#include <vector>

#include "sqlite3.h"
#include "securec.h"

/* sqlite3_os_liteos.c is not covered by the public headers. */
extern "C" int sqlite3_liteos_mutex_install(void);

using namespace testing::ext;
using namespace std;

#define TEST_DIR "./sqliteliteosvfstest"
#define TEST_DB TEST_DIR "/vfs_test.db"
#define VFS_NAME "liteos"
#define VFS_MAX_PATHNAME 512
#define TEST_COUNT 100
#define PLAIN_HEADER "SQLite format 3\000"

static void UtVfsLogPrint(void *data, int err, const char *msg)
{
    (void)data;
    std::cout << "LiteOsVfsTest SQLite xLog err:" << err << ", msg:" << msg << std::endl;
}

class LiteOsVfsTest : public testing::Test {
public:
    static void SetUpTestCase(void);
    static void TearDownTestCase(void);
    void SetUp();
    void TearDown();
};

void LiteOsVfsTest::SetUpTestCase(void)
{
    sqlite3_config(SQLITE_CONFIG_LOG, &UtVfsLogPrint, NULL);
    /* Install pthread recursive mutex methods before the first initialize. */
    EXPECT_EQ(sqlite3_liteos_mutex_install(), SQLITE_OK);
    EXPECT_EQ(sqlite3_initialize(), SQLITE_OK);
    mkdir(TEST_DIR, 0770);
}

void LiteOsVfsTest::TearDownTestCase(void)
{
    sqlite3_config(SQLITE_CONFIG_LOG, NULL, NULL);
}

void LiteOsVfsTest::SetUp(void)
{
    string command = "rm -rf ";
    command += TEST_DIR "/*";
    system(command.c_str());
}

void LiteOsVfsTest::TearDown(void)
{
}

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */
static void CreateAndInsert(sqlite3 *db, int count)
{
    const string sqlCreate = "CREATE TABLE vfs_test(id INTEGER PRIMARY KEY, "
                             "name TEXT NOT NULL);";
    ASSERT_EQ(sqlite3_exec(db, sqlCreate.c_str(), nullptr, nullptr, nullptr), SQLITE_OK)
        << "create table failed: " << sqlite3_errmsg(db);

    sqlite3_stmt *stmt = nullptr;
    ASSERT_EQ(sqlite3_prepare_v2(db, "INSERT INTO vfs_test(id, name) VALUES(?1, ?2);",
        -1, &stmt, nullptr), SQLITE_OK) << "prepare insert failed: " << sqlite3_errmsg(db);
    for (int i = 1; i <= count; i++) {
        ASSERT_EQ(sqlite3_bind_int(stmt, 1, i), SQLITE_OK);
        string name = "liteos_vfs_row_";
        name += to_string(i);
        ASSERT_EQ(sqlite3_bind_text(stmt, 2, name.c_str(), -1, SQLITE_TRANSIENT), SQLITE_OK);
        ASSERT_EQ(sqlite3_step(stmt), SQLITE_DONE) << "insert " << i << " failed";
        ASSERT_EQ(sqlite3_reset(stmt), SQLITE_OK);
    }
    sqlite3_finalize(stmt);
}

static void VerifyData(sqlite3 *db, int count)
{
    sqlite3_stmt *stmt = nullptr;
    ASSERT_EQ(sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM vfs_test;", -1, &stmt, nullptr),
        SQLITE_OK) << "prepare count failed: " << sqlite3_errmsg(db);
    ASSERT_EQ(sqlite3_step(stmt), SQLITE_ROW);
    EXPECT_EQ(sqlite3_column_int(stmt, 0), count);
    sqlite3_finalize(stmt);

    ASSERT_EQ(sqlite3_prepare_v2(db, "SELECT name FROM vfs_test WHERE id = ?1;",
        -1, &stmt, nullptr), SQLITE_OK);
    ASSERT_EQ(sqlite3_bind_int(stmt, 1, count), SQLITE_OK);
    ASSERT_EQ(sqlite3_step(stmt), SQLITE_ROW);
    string expect = "liteos_vfs_row_";
    expect += to_string(count);
    EXPECT_STREQ(reinterpret_cast<const char *>(sqlite3_column_text(stmt, 0)), expect.c_str());
    sqlite3_finalize(stmt);
}

/**
 * @tc.name: LiteOsVfsRegisterTest001
 * @tc.desc: Test that sqlite3_os_init registers the "liteos" VFS as default
 * @tc.type: FUNC
 */
HWTEST_F(LiteOsVfsTest, LiteOsVfsRegisterTest001, TestSize.Level0)
{
    /**
     * @tc.steps: step1. look up the default VFS and the VFS by name
     * @tc.expected: step1. the default VFS is "liteos" and both lookups agree
     */
    sqlite3_vfs *defVfs = sqlite3_vfs_find(nullptr);
    ASSERT_NE(defVfs, nullptr);
    EXPECT_STREQ(defVfs->zName, VFS_NAME);

    sqlite3_vfs *liteosVfs = sqlite3_vfs_find(VFS_NAME);
    ASSERT_NE(liteosVfs, nullptr);
    EXPECT_EQ(defVfs, liteosVfs);

    /**
     * @tc.steps: step2. check the VFS attributes
     * @tc.expected: step2. mxPathname is 512, iVersion >= 2 (xShm-capable)
     */
    EXPECT_EQ(defVfs->mxPathname, VFS_MAX_PATHNAME);
    EXPECT_GE(defVfs->iVersion, 2);
    EXPECT_GT(defVfs->szOsFile, 0);
}

/**
 * @tc.name: LiteOsVfsMutexTest001
 * @tc.desc: Test the pthread mutex methods installed by sqlite3_liteos_mutex_install
 * @tc.type: FUNC
 */
HWTEST_F(LiteOsVfsTest, LiteOsVfsMutexTest001, TestSize.Level0)
{
    /**
     * @tc.steps: step1. allocate a recursive mutex and re-enter it twice
     * @tc.expected: step1. recursive re-entry does not deadlock, trylock
     *               from the owning thread succeeds
     */
    sqlite3_mutex *rec = sqlite3_mutex_alloc(SQLITE_MUTEX_RECURSIVE);
    ASSERT_NE(rec, nullptr);
    sqlite3_mutex_enter(rec);
    sqlite3_mutex_enter(rec);
    EXPECT_EQ(sqlite3_mutex_try(rec), SQLITE_OK);
    sqlite3_mutex_leave(rec);
    sqlite3_mutex_leave(rec);
    sqlite3_mutex_leave(rec);
    sqlite3_mutex_free(rec);

    /**
     * @tc.steps: step2. allocate and use a fast mutex
     * @tc.expected: step2. enter/try/leave/free work
     */
    sqlite3_mutex *fast = sqlite3_mutex_alloc(SQLITE_MUTEX_FAST);
    ASSERT_NE(fast, nullptr);
    sqlite3_mutex_enter(fast);
    /* Non-recursive mutex already held by this thread: try must report BUSY. */
    EXPECT_EQ(sqlite3_mutex_try(fast), SQLITE_BUSY);
    sqlite3_mutex_leave(fast);
    sqlite3_mutex_free(fast);

    /**
     * @tc.steps: step3. take a static mutex (must not be freed)
     * @tc.expected: step3. enter/leave work on the static slot
     */
    sqlite3_mutex *stat = sqlite3_mutex_alloc(SQLITE_MUTEX_STATIC_MASTER);
    ASSERT_NE(stat, nullptr);
    sqlite3_mutex_enter(stat);
    sqlite3_mutex_leave(stat);
}

/**
 * @tc.name: LiteOsVfsDbBasicTest001
 * @tc.desc: Test basic database CRUD through the default "liteos" VFS
 * @tc.type: FUNC
 */
HWTEST_F(LiteOsVfsTest, LiteOsVfsDbBasicTest001, TestSize.Level0)
{
    /**
     * @tc.steps: step1. create a database, insert TEST_COUNT rows, close
     * @tc.expected: step1. all statements succeed, the db file exists and
     *               carries the plain sqlite header
     */
    sqlite3 *db = nullptr;
    ASSERT_EQ(sqlite3_open(TEST_DB, &db), SQLITE_OK);
    ASSERT_NE(db, nullptr);
    CreateAndInsert(db, TEST_COUNT);
    sqlite3_close(db);

    struct stat st = {};
    EXPECT_EQ(stat(TEST_DB, &st), 0);
    EXPECT_GT(st.st_size, 0);

    /**
     * @tc.steps: step2. reopen the database and verify the data
     * @tc.expected: step2. all rows survive the close/reopen cycle
     */
    ASSERT_EQ(sqlite3_open(TEST_DB, &db), SQLITE_OK);
    ASSERT_NE(db, nullptr);
    VerifyData(db, TEST_COUNT);
    sqlite3_close(db);
}

/**
 * @tc.name: LiteOsVfsJournalTest001
 * @tc.desc: Test rollback journal lifecycle through the "liteos" VFS
 * @tc.type: FUNC
 */
HWTEST_F(LiteOsVfsTest, LiteOsVfsJournalTest001, TestSize.Level1)
{
    const string journal = string(TEST_DB) + "-journal";
    sqlite3 *db = nullptr;
    ASSERT_EQ(sqlite3_open(TEST_DB, &db), SQLITE_OK);
    ASSERT_NE(db, nullptr);

    /**
     * @tc.steps: step1. start a transaction and insert one row
     * @tc.expected: step1. the rollback journal file exists while the
     *               transaction is open
     */
    ASSERT_EQ(sqlite3_exec(db, "BEGIN;", nullptr, nullptr, nullptr), SQLITE_OK);
    ASSERT_EQ(sqlite3_exec(db, "CREATE TABLE jrn(id INTEGER PRIMARY KEY, v TEXT);",
        nullptr, nullptr, nullptr), SQLITE_OK);
    ASSERT_EQ(sqlite3_exec(db, "INSERT INTO jrn VALUES(1, 'v');", nullptr, nullptr, nullptr),
        SQLITE_OK);
    struct stat st = {};
    EXPECT_EQ(stat(journal.c_str(), &st), 0) << "journal missing during transaction";

    /**
     * @tc.steps: step2. commit the transaction
     * @tc.expected: step2. the journal file is deleted after commit
     */
    ASSERT_EQ(sqlite3_exec(db, "COMMIT;", nullptr, nullptr, nullptr), SQLITE_OK);
    EXPECT_NE(stat(journal.c_str(), &st), 0) << "journal still present after commit";
    sqlite3_close(db);
}

/**
 * @tc.name: LiteOsVfsWalExclusiveTest001
 * @tc.desc: Test WAL mode with locking_mode=EXCLUSIVE (heap wal-index path)
 * @tc.type: FUNC
 */
HWTEST_F(LiteOsVfsTest, LiteOsVfsWalExclusiveTest001, TestSize.Level0)
{
    /**
     * @tc.steps: step1. switch to exclusive locking mode, then enable WAL
     * @tc.expected: step1. WAL is enabled although the VFS provides no real
     *               shared memory (xShmMap returns SQLITE_NOTFOUND); the
     *               exclusive-mode heap wal-index shortcut is used
     */
    sqlite3 *db = nullptr;
    ASSERT_EQ(sqlite3_open(TEST_DB, &db), SQLITE_OK);
    ASSERT_NE(db, nullptr);
    ASSERT_EQ(sqlite3_exec(db, "PRAGMA locking_mode=EXCLUSIVE;", nullptr, nullptr, nullptr),
        SQLITE_OK);

    sqlite3_stmt *stmt = nullptr;
    ASSERT_EQ(sqlite3_prepare_v2(db, "PRAGMA journal_mode=WAL;", -1, &stmt, nullptr),
        SQLITE_OK) << sqlite3_errmsg(db);
    ASSERT_EQ(sqlite3_step(stmt), SQLITE_ROW);
    EXPECT_STREQ(reinterpret_cast<const char *>(sqlite3_column_text(stmt, 0)), "wal")
        << "WAL mode rejected by liteos VFS";
    sqlite3_finalize(stmt);

    /**
     * @tc.steps: step2. write data in WAL mode and close
     * @tc.expected: step2. all statements succeed
     */
    CreateAndInsert(db, TEST_COUNT);
    sqlite3_close(db);

    /**
     * @tc.steps: step3. reopen with exclusive locking mode and verify
     * @tc.expected: step3. WAL persists in the file, data is intact
     */
    ASSERT_EQ(sqlite3_open(TEST_DB, &db), SQLITE_OK);
    ASSERT_NE(db, nullptr);
    ASSERT_EQ(sqlite3_exec(db, "PRAGMA locking_mode=EXCLUSIVE;", nullptr, nullptr, nullptr),
        SQLITE_OK);
    ASSERT_EQ(sqlite3_prepare_v2(db, "PRAGMA journal_mode;", -1, &stmt, nullptr), SQLITE_OK);
    ASSERT_EQ(sqlite3_step(stmt), SQLITE_ROW);
    EXPECT_STREQ(reinterpret_cast<const char *>(sqlite3_column_text(stmt, 0)), "wal");
    sqlite3_finalize(stmt);
    VerifyData(db, TEST_COUNT);
    sqlite3_close(db);
}

/**
 * @tc.name: LiteOsVfsApiTest001
 * @tc.desc: Test the "liteos" VFS methods directly (xOpen validation and header read)
 * @tc.type: FUNC
 */
HWTEST_F(LiteOsVfsTest, LiteOsVfsApiTest001, TestSize.Level1)
{
    /* Create a database first so the raw VFS calls have a real file. */
    sqlite3 *db = nullptr;
    ASSERT_EQ(sqlite3_open(TEST_DB, &db), SQLITE_OK);
    ASSERT_NE(db, nullptr);
    CreateAndInsert(db, TEST_COUNT);
    sqlite3_close(db);

    sqlite3_vfs *vfs = sqlite3_vfs_find(VFS_NAME);
    ASSERT_NE(vfs, nullptr);

    /**
     * @tc.steps: step1. reject xOpen without a file name
     * @tc.expected: step1. SQLITE_CANTOPEN, the liteos port is single file
     *               name based and refuses unnamed temp files
     */
    std::vector<char> fileBuf(static_cast<size_t>(vfs->szOsFile));
    sqlite3_file *pFile = reinterpret_cast<sqlite3_file *>(fileBuf.data());
    EXPECT_EQ(vfs->xOpen(vfs, nullptr, pFile, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
        nullptr), SQLITE_CANTOPEN);

    /**
     * @tc.steps: step2. reject xOpen with the URI flag
     * @tc.expected: step2. SQLITE_CANTOPEN, URI filenames are unsupported
     */
    EXPECT_EQ(vfs->xOpen(vfs, TEST_DB, pFile,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_URI, nullptr), SQLITE_CANTOPEN);

    /**
     * @tc.steps: step3. open the db file through xOpen and read the header
     * @tc.expected: step3. SQLITE_OK, 16-byte header read matches the plain
     *               sqlite file header, size > 0, close succeeds
     */
    int outFlags = 0;
    ASSERT_EQ(vfs->xOpen(vfs, TEST_DB, pFile, SQLITE_OPEN_READWRITE, &outFlags), SQLITE_OK);
    ASSERT_NE(pFile->pMethods, nullptr);
    sqlite3_int64 fileSize = 0;
    EXPECT_EQ(pFile->pMethods->xFileSize(pFile, &fileSize), SQLITE_OK);
    EXPECT_GT(fileSize, 0);
    char header[16] = {0};
    EXPECT_EQ(pFile->pMethods->xRead(pFile, header, sizeof(header), 0), SQLITE_OK);
    EXPECT_EQ(memcmp(header, PLAIN_HEADER, sizeof(header)), 0)
        << "header mismatch, liteos VFS read corrupted data";
    EXPECT_EQ(pFile->pMethods->xClose(pFile), SQLITE_OK);
}

/**
 * @tc.name: LiteOsVfsApiTest002
 * @tc.desc: Test the "liteos" VFS helper methods (path/access/randomness/delete)
 * @tc.type: FUNC
 */
HWTEST_F(LiteOsVfsTest, LiteOsVfsApiTest002, TestSize.Level1)
{
    /* Create a database first so the raw VFS calls have a real file. */
    sqlite3 *db = nullptr;
    ASSERT_EQ(sqlite3_open(TEST_DB, &db), SQLITE_OK);
    ASSERT_NE(db, nullptr);
    CreateAndInsert(db, TEST_COUNT);
    sqlite3_close(db);

    sqlite3_vfs *vfs = sqlite3_vfs_find(VFS_NAME);
    ASSERT_NE(vfs, nullptr);

    /**
     * @tc.steps: step1. check xFullPathname / xAccess helpers
     * @tc.expected: step1. SQLITE_OK with the documented results
     */
    char path[VFS_MAX_PATHNAME] = {0};
    EXPECT_EQ(vfs->xFullPathname(vfs, TEST_DB, sizeof(path), path), SQLITE_OK);
    EXPECT_STREQ(path, TEST_DB);
    int exists = -1;
    EXPECT_EQ(vfs->xAccess(vfs, TEST_DB, SQLITE_ACCESS_EXISTS, &exists), SQLITE_OK);
    EXPECT_EQ(exists, 1);
    int rw = -1;
    EXPECT_EQ(vfs->xAccess(vfs, TEST_DB, SQLITE_ACCESS_READWRITE, &rw), SQLITE_OK);
    EXPECT_EQ(rw, 1);
    int missing = 1;
    EXPECT_EQ(vfs->xAccess(vfs, TEST_DIR "/no_such_file", SQLITE_ACCESS_EXISTS, &missing),
        SQLITE_OK);
    EXPECT_EQ(missing, 0);

    /**
     * @tc.steps: step2. check randomness / time / sleep helpers
     * @tc.expected: step2. sane return codes and values
     */
    char randBuf[32];
    (void)memset_s(randBuf, sizeof(randBuf), 0, sizeof(randBuf));
    EXPECT_EQ(vfs->xRandomness(vfs, sizeof(randBuf), randBuf), static_cast<int>(sizeof(randBuf)));
    double now = 0.0;
    EXPECT_EQ(vfs->xCurrentTime(vfs, &now), SQLITE_OK);
    EXPECT_GT(now, 2440587.5);
    sqlite3_int64 nowMs = 0;
    EXPECT_EQ(vfs->xCurrentTimeInt64(vfs, &nowMs), SQLITE_OK);
    EXPECT_GT(nowMs, 24405875LL * 8640000LL);
    EXPECT_EQ(vfs->xSleep(vfs, 1), SQLITE_OK);

    /**
     * @tc.steps: step3. delete a file through xDelete
     * @tc.expected: step3. SQLITE_OK and the file is gone
     */
    const string tmpFile = string(TEST_DIR) + "/vfs_api_tmp";
    int fd = open(tmpFile.c_str(), O_CREAT | O_RDWR, 0600);
    ASSERT_GE(fd, 0);
    close(fd);
    EXPECT_EQ(vfs->xDelete(vfs, tmpFile.c_str(), 1), SQLITE_OK);
    struct stat st = {};
    EXPECT_NE(stat(tmpFile.c_str(), &st), 0);
}