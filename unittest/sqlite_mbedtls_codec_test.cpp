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
 * Unit tests for the wearable mbedTLS codec backend (hw_codec_mbedtls.c
 * inlined in the patched amalgamation).
 *
 * The amalgamation is compiled into this test binary with SQLITE_HAS_CODEC /
 * SQLITE_CODEC_ATTACH_CHANGED / SQLITE_USE_MBEDTLS, mirroring the wearable
 * mini codec build. The mbedTLS backend only implements aes-256-gcm (with
 * HMAC/KDF defaulting to SHA256), so every configuration here uses that
 * cipher. PBKDF2 (mbedtls_pkcs5) derives the page key from the user key,
 * and every page is authenticated with AES-GCM, so a wrong key must fail
 * loudly (SQLITE_NOTADB / SQLITE_CORRUPT) instead of returning garbage.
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

using namespace testing::ext;
using namespace std;

#define TEST_DIR "./sqlitembedtlscodectest"
#define TEST_DB TEST_DIR "/mbedtls_test.db"
#define MBED_CIPHER "aes-256-gcm"
#define MBED_HMAC "SHA256"
#define MBED_KDF "KDF_SHA256"
#define MBED_KDF_ITER 5000
#define MBED_PAGE_SIZE 1024
#define MBED_TEST_COUNT 100
#define PLAIN_HEADER "SQLite format 3\000"

static const char *MBED_TEST_KEY = "01234567890123456789012345678901";
static const char *MBED_WRONG_KEY = "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF";

static void UtMbedtlsLogPrint(void *data, int err, const char *msg)
{
    (void)data;
    std::cout << "MbedtlsCodecTest SQLite xLog err:" << err << ", msg:" << msg << std::endl;
}

class MbedtlsCodecTest : public testing::Test {
public:
    static void SetUpTestCase(void);
    static void TearDownTestCase(void);
    void SetUp();
    void TearDown();
};

void MbedtlsCodecTest::SetUpTestCase(void)
{
    sqlite3_config(SQLITE_CONFIG_LOG, &UtMbedtlsLogPrint, NULL);
    mkdir(TEST_DIR, 0770);
}

void MbedtlsCodecTest::TearDownTestCase(void)
{
    sqlite3_config(SQLITE_CONFIG_LOG, NULL, NULL);
}

static void RemoveDbFiles(const char *path)
{
    string base = path;
    unlink(base.c_str());
    unlink((base + "-wal").c_str());
    unlink((base + "-shm").c_str());
    unlink((base + "-journal").c_str());
}

void MbedtlsCodecTest::SetUp(void)
{
    RemoveDbFiles(TEST_DB);
}

void MbedtlsCodecTest::TearDown(void)
{
}

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */
static void SetCodecConfig(sqlite3 *db, const char *key, int nKey)
{
    ASSERT_EQ(sqlite3_key(db, key, nKey), SQLITE_OK);
    string sql = "PRAGMA codec_cipher='";
    sql += MBED_CIPHER;
    sql += "';PRAGMA codec_hmac_algo='";
    sql += MBED_HMAC;
    sql += "';PRAGMA codec_kdf_algo='";
    sql += MBED_KDF;
    sql += "';PRAGMA codec_page_size=";
    sql += to_string(MBED_PAGE_SIZE);
    sql += ";PRAGMA codec_kdf_iter=";
    sql += to_string(MBED_KDF_ITER);
    sql += ";";
    ASSERT_EQ(sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr), SQLITE_OK)
        << "execute " << sql << " failed: " << sqlite3_errmsg(db);
}

static void CreateAndInsert(sqlite3 *db, int count)
{
    const string sqlCreate = "CREATE TABLE codec_test(id INTEGER PRIMARY KEY, "
                             "name TEXT NOT NULL);";
    ASSERT_EQ(sqlite3_exec(db, sqlCreate.c_str(), nullptr, nullptr, nullptr), SQLITE_OK)
        << "create table failed: " << sqlite3_errmsg(db);

    sqlite3_stmt *stmt = nullptr;
    ASSERT_EQ(sqlite3_prepare_v2(db, "INSERT INTO codec_test(id, name) VALUES(?1, ?2);",
        -1, &stmt, nullptr), SQLITE_OK) << "prepare insert failed: " << sqlite3_errmsg(db);
    for (int i = 1; i <= count; i++) {
        ASSERT_EQ(sqlite3_bind_int(stmt, 1, i), SQLITE_OK);
        string name = "mbedtls_row_";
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
    ASSERT_EQ(sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM codec_test;", -1, &stmt, nullptr),
        SQLITE_OK) << "prepare count failed: " << sqlite3_errmsg(db);
    ASSERT_EQ(sqlite3_step(stmt), SQLITE_ROW);
    EXPECT_EQ(sqlite3_column_int(stmt, 0), count);
    sqlite3_finalize(stmt);

    ASSERT_EQ(sqlite3_prepare_v2(db, "SELECT name FROM codec_test WHERE id = ?1;",
        -1, &stmt, nullptr), SQLITE_OK);
    ASSERT_EQ(sqlite3_bind_int(stmt, 1, count), SQLITE_OK);
    ASSERT_EQ(sqlite3_step(stmt), SQLITE_ROW);
    string expect = "mbedtls_row_";
    expect += to_string(count);
    EXPECT_STREQ(reinterpret_cast<const char *>(sqlite3_column_text(stmt, 0)), expect.c_str());
    sqlite3_finalize(stmt);
}

/* Returns true when the first 16 bytes of the file are the plain header. */
static bool HasPlainSqliteHeader(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return false;
    }
    char buf[16] = {0};
    ssize_t n = read(fd, buf, sizeof(buf));
    close(fd);
    return n == static_cast<ssize_t>(sizeof(buf)) &&
           memcmp(buf, PLAIN_HEADER, sizeof(buf)) == 0;
}

/**
 * @tc.name: MbedtlsCodecBasicTest001
 * @tc.desc: Test aes-256-gcm encryption round trip through the mbedTLS backend
 * @tc.type: FUNC
 */
HWTEST_F(MbedtlsCodecTest, MbedtlsCodecBasicTest001, TestSize.Level0)
{
    /**
     * @tc.steps: step1. create an encrypted database and insert rows
     * @tc.expected: step1. all statements succeed, the db file does not
     *               carry the plain sqlite header any more
     */
    sqlite3 *db = nullptr;
    ASSERT_EQ(sqlite3_open(TEST_DB, &db), SQLITE_OK);
    ASSERT_NE(db, nullptr);
    SetCodecConfig(db, MBED_TEST_KEY, strlen(MBED_TEST_KEY));
    CreateAndInsert(db, MBED_TEST_COUNT);
    sqlite3_close(db);
    EXPECT_FALSE(HasPlainSqliteHeader(TEST_DB)) << "database file is not encrypted";

    /**
     * @tc.steps: step2. reopen with the same key and verify
     * @tc.expected: step2. all rows decrypt correctly after reopen
     */
    ASSERT_EQ(sqlite3_open(TEST_DB, &db), SQLITE_OK);
    ASSERT_NE(db, nullptr);
    SetCodecConfig(db, MBED_TEST_KEY, strlen(MBED_TEST_KEY));
    VerifyData(db, MBED_TEST_COUNT);
    sqlite3_close(db);
}

/**
 * @tc.name: MbedtlsCodecWrongKeyTest001
 * @tc.desc: Test that a wrong key fails loudly (GCM authentication)
 * @tc.type: FUNC
 */
HWTEST_F(MbedtlsCodecTest, MbedtlsCodecWrongKeyTest001, TestSize.Level0)
{
    /**
     * @tc.steps: step1. create an encrypted database
     * @tc.expected: step1. ok
     */
    sqlite3 *db = nullptr;
    ASSERT_EQ(sqlite3_open(TEST_DB, &db), SQLITE_OK);
    ASSERT_NE(db, nullptr);
    SetCodecConfig(db, MBED_TEST_KEY, strlen(MBED_TEST_KEY));
    CreateAndInsert(db, MBED_TEST_COUNT);
    sqlite3_close(db);

    /**
     * @tc.steps: step2. reopen with a wrong key and try to read
     * @tc.expected: step2. the GCM page authentication rejects the derived
     *               key, the first schema read fails with NOTADB/CORRUPT
     *               and never returns decrypted data
     */
    ASSERT_EQ(sqlite3_open(TEST_DB, &db), SQLITE_OK);
    ASSERT_NE(db, nullptr);
    SetCodecConfig(db, MBED_WRONG_KEY, strlen(MBED_WRONG_KEY));
    sqlite3_stmt *stmt = nullptr;
    int rc = sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM codec_test;", -1, &stmt, nullptr);
    if (rc == SQLITE_OK) {
        rc = sqlite3_step(stmt);
    }
    sqlite3_finalize(stmt);
    EXPECT_TRUE(rc == SQLITE_NOTADB || rc == SQLITE_CORRUPT)
        << "wrong key must not yield readable data, rc=" << rc;
    sqlite3_close(db);
}

/**
 * @tc.name: MbedtlsCodecNoKeyTest001
 * @tc.desc: Test that an encrypted database is not readable without any key
 * @tc.type: FUNC
 */
HWTEST_F(MbedtlsCodecTest, MbedtlsCodecNoKeyTest001, TestSize.Level1)
{
    /**
     * @tc.steps: step1. create an encrypted database
     * @tc.expected: step1. ok
     */
    sqlite3 *db = nullptr;
    ASSERT_EQ(sqlite3_open(TEST_DB, &db), SQLITE_OK);
    ASSERT_NE(db, nullptr);
    SetCodecConfig(db, MBED_TEST_KEY, strlen(MBED_TEST_KEY));
    CreateAndInsert(db, MBED_TEST_COUNT);
    sqlite3_close(db);

    /**
     * @tc.steps: step2. reopen without calling sqlite3_key
     * @tc.expected: step2. the encrypted header cannot be parsed, the first
     *               schema read fails with NOTADB
     */
    ASSERT_EQ(sqlite3_open(TEST_DB, &db), SQLITE_OK);
    ASSERT_NE(db, nullptr);
    sqlite3_stmt *stmt = nullptr;
    int rc = sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM codec_test;", -1, &stmt, nullptr);
    if (rc == SQLITE_OK) {
        rc = sqlite3_step(stmt);
    }
    sqlite3_finalize(stmt);
    EXPECT_TRUE(rc == SQLITE_NOTADB || rc == SQLITE_CORRUPT)
        << "encrypted db must not be readable without key, rc=" << rc;
    sqlite3_close(db);
}

/**
 * @tc.name: MbedtlsCodecDefaultsTest001
 * @tc.desc: Test the mbedTLS backend with default HMAC/KDF parameters
 * @tc.type: FUNC
 */
HWTEST_F(MbedtlsCodecTest, MbedtlsCodecDefaultsTest001, TestSize.Level1)
{
    /**
     * @tc.steps: step1. create a database using only sqlite3_key (no PRAGMA)
     * @tc.expected: step1. backend defaults (HMAC SHA256, KDF SHA256) work
     */
    sqlite3 *db = nullptr;
    ASSERT_EQ(sqlite3_open(TEST_DB, &db), SQLITE_OK);
    ASSERT_NE(db, nullptr);
    ASSERT_EQ(sqlite3_key(db, MBED_TEST_KEY, strlen(MBED_TEST_KEY)), SQLITE_OK);
    CreateAndInsert(db, MBED_TEST_COUNT);
    sqlite3_close(db);
    EXPECT_FALSE(HasPlainSqliteHeader(TEST_DB));

    /**
     * @tc.steps: step2. reopen with sqlite3_key only and verify
     * @tc.expected: step2. data decrypts with the same defaults
     */
    ASSERT_EQ(sqlite3_open(TEST_DB, &db), SQLITE_OK);
    ASSERT_NE(db, nullptr);
    ASSERT_EQ(sqlite3_key(db, MBED_TEST_KEY, strlen(MBED_TEST_KEY)), SQLITE_OK);
    VerifyData(db, MBED_TEST_COUNT);
    sqlite3_close(db);
}

/**
 * @tc.name: MbedtlsCodecWalTest001
 * @tc.desc: Test WAL mode together with the mbedTLS codec
 * @tc.type: FUNC
 */
HWTEST_F(MbedtlsCodecTest, MbedtlsCodecWalTest001, TestSize.Level1)
{
    /**
     * @tc.steps: step1. create an encrypted database in WAL mode
     * @tc.expected: step1. WAL is enabled, all statements succeed
     */
    sqlite3 *db = nullptr;
    ASSERT_EQ(sqlite3_open(TEST_DB, &db), SQLITE_OK);
    ASSERT_NE(db, nullptr);
    SetCodecConfig(db, MBED_TEST_KEY, strlen(MBED_TEST_KEY));
    ASSERT_EQ(sqlite3_exec(db, "PRAGMA journal_mode=WAL;", nullptr, nullptr, nullptr),
        SQLITE_OK) << sqlite3_errmsg(db);
    CreateAndInsert(db, MBED_TEST_COUNT);
    sqlite3_close(db);
    EXPECT_FALSE(HasPlainSqliteHeader(TEST_DB));

    /**
     * @tc.steps: step2. reopen with the key and verify
     * @tc.expected: step2. data written to WAL frames decrypts correctly
     */
    ASSERT_EQ(sqlite3_open(TEST_DB, &db), SQLITE_OK);
    ASSERT_NE(db, nullptr);
    SetCodecConfig(db, MBED_TEST_KEY, strlen(MBED_TEST_KEY));
    VerifyData(db, MBED_TEST_COUNT);
    sqlite3_close(db);
}

/**
 * @tc.name: MbedtlsCodecBlobTest001
 * @tc.desc: Test multi-page blob encryption with the mbedTLS codec
 * @tc.type: FUNC
 */
HWTEST_F(MbedtlsCodecTest, MbedtlsCodecBlobTest001, TestSize.Level1)
{
    const int blobSizes[] = { 1024, 64 * 1024 };

    /**
     * @tc.steps: step1. insert blobs larger than one page and close
     * @tc.expected: step1. blobs span several encrypted pages without error
     */
    sqlite3 *db = nullptr;
    ASSERT_EQ(sqlite3_open(TEST_DB, &db), SQLITE_OK);
    ASSERT_NE(db, nullptr);
    SetCodecConfig(db, MBED_TEST_KEY, strlen(MBED_TEST_KEY));
    ASSERT_EQ(sqlite3_exec(db, "CREATE TABLE blob_test(id INTEGER PRIMARY KEY, data BLOB);",
        nullptr, nullptr, nullptr), SQLITE_OK) << sqlite3_errmsg(db);
    for (size_t k = 0; k < sizeof(blobSizes) / sizeof(blobSizes[0]); k++) {
        vector<char> blob(static_cast<size_t>(blobSizes[k]));
        for (size_t i = 0; i < blob.size(); i++) {
            blob[i] = static_cast<char>((i + k) % 251);
        }
        sqlite3_stmt *stmt = nullptr;
        ASSERT_EQ(sqlite3_prepare_v2(db, "INSERT INTO blob_test(id, data) VALUES(?1, ?2);",
            -1, &stmt, nullptr), SQLITE_OK);
        ASSERT_EQ(sqlite3_bind_int(stmt, 1, static_cast<int>(k + 1)), SQLITE_OK);
        ASSERT_EQ(sqlite3_bind_blob(stmt, 2, blob.data(), static_cast<int>(blob.size()),
            SQLITE_TRANSIENT), SQLITE_OK);
        ASSERT_EQ(sqlite3_step(stmt), SQLITE_DONE);
        sqlite3_finalize(stmt);
    }
    sqlite3_close(db);

    /**
     * @tc.steps: step2. reopen and compare the blobs byte by byte
     * @tc.expected: step2. every blob decrypts to the original bytes
     */
    ASSERT_EQ(sqlite3_open(TEST_DB, &db), SQLITE_OK);
    ASSERT_NE(db, nullptr);
    SetCodecConfig(db, MBED_TEST_KEY, strlen(MBED_TEST_KEY));
    for (size_t k = 0; k < sizeof(blobSizes) / sizeof(blobSizes[0]); k++) {
        vector<char> expect(static_cast<size_t>(blobSizes[k]));
        for (size_t i = 0; i < expect.size(); i++) {
            expect[i] = static_cast<char>((i + k) % 251);
        }
        sqlite3_stmt *stmt = nullptr;
        ASSERT_EQ(sqlite3_prepare_v2(db, "SELECT data FROM blob_test WHERE id = ?1;",
            -1, &stmt, nullptr), SQLITE_OK);
        ASSERT_EQ(sqlite3_bind_int(stmt, 1, static_cast<int>(k + 1)), SQLITE_OK);
        ASSERT_EQ(sqlite3_step(stmt), SQLITE_ROW);
        ASSERT_EQ(sqlite3_column_bytes(stmt, 0), blobSizes[k]);
        const void *got = sqlite3_column_blob(stmt, 0);
        ASSERT_NE(got, nullptr);
        EXPECT_EQ(memcmp(got, expect.data(), expect.size()), 0)
            << "blob " << blobSizes[k] << " bytes mismatch after decrypt";
        sqlite3_finalize(stmt);
    }
    sqlite3_close(db);
}