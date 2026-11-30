// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#include "storage/storage_engine.h"

#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "common/encoding_utils.h"
#include "common/logger.h"
#include "common/resource_profile.h"
#include "storage/fts5_jieba_tokenizer.h"
#include "zstd.h"

namespace snowrevery {
namespace storage {

StorageEngine::StorageEngine() = default;

StorageEngine::~StorageEngine() {
  CloseInternal();
}

void StorageEngine::FinalizeCachedStatements() {
  if (stmt_files_insert_) {
    sqlite3_finalize(stmt_files_insert_);
    stmt_files_insert_ = nullptr;
  }
  if (stmt_contents_insert_) {
    sqlite3_finalize(stmt_contents_insert_);
    stmt_contents_insert_ = nullptr;
  }
  if (stmt_fts_del_) {
    sqlite3_finalize(stmt_fts_del_);
    stmt_fts_del_ = nullptr;
  }
  if (stmt_fts_ins_) {
    sqlite3_finalize(stmt_fts_ins_);
    stmt_fts_ins_ = nullptr;
  }
  if (stmt_meta_select_) {
    sqlite3_finalize(stmt_meta_select_);
    stmt_meta_select_ = nullptr;
  }
  if (stmt_issues_upsert_) {
    sqlite3_finalize(stmt_issues_upsert_);
    stmt_issues_upsert_ = nullptr;
  }
  if (stmt_issues_del_) {
    sqlite3_finalize(stmt_issues_del_);
    stmt_issues_del_ = nullptr;
  }
}

void StorageEngine::CloseInternal() {
  std::lock_guard<std::mutex> lock(writer_mutex_);
  CloseUnlocked();
}

void StorageEngine::DoClose() {
  CloseInternal();
}

bool StorageEngine::DoIsOpen() const {
  std::lock_guard<std::mutex> lock(writer_mutex_);
  return writer_db_ != nullptr;
}

void StorageEngine::CloseUnlocked() {
  FinalizeCachedStatements();
  if (zstd_cctx_) {
    ZSTD_freeCCtx(zstd_cctx_);
    zstd_cctx_ = nullptr;
  }
  std::vector<uint8_t>().swap(compress_buf_);
  reader_pool_.Close();
  writer_cpp_db_.reset();
  writer_db_ = nullptr;
  uncommitted_count_ = 0;
}

void StorageEngine::SetLastError(std::string msg) {
  std::lock_guard<std::mutex> lock(error_mutex_);
  last_error_ = std::move(msg);
}

std::string StorageEngine::LastErrorCopy() const {
  std::lock_guard<std::mutex> lock(error_mutex_);
  return last_error_;
}

void StorageEngine::ClearLastError() {
  std::lock_guard<std::mutex> lock(error_mutex_);
  last_error_.clear();
}

std::string StorageEngine::DoGetLastError() const {
  std::lock_guard<std::mutex> lock(writer_mutex_);
  std::string error = LastErrorCopy();
  if (!error.empty()) {
    return error;
  }
  if (writer_db_) {
    return sqlite3_errmsg(writer_db_);
  }
  return "Database not open";
}

bool StorageEngine::DoOpen(const std::string &db_path, const std::string &key, const std::string &dict_dir) {
  std::lock_guard<std::mutex> lock(writer_mutex_);
  CloseUnlocked();
  ClearLastError();
  db_path_ = db_path;
  key_ = key;
  dict_dir_ = dict_dir;

  try {
    writer_cpp_db_ = std::make_unique<SQLite::Database>(db_path, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
    writer_db_ = writer_cpp_db_->getHandle();
  } catch (const std::exception &e) {
    SetLastError(e.what());
    CloseUnlocked();
    return false;
  }

  if (!ExecutePragmas(writer_db_, key)) {
    CloseUnlocked();
    return false;
  }

  // Register FTS5 Jieba tokenizer before compiling FTS5 tables
  int rc = RegisterFts5JiebaTokenizer(writer_db_, dict_dir);
  if (rc != SQLITE_OK) {
    SetLastError("Failed to register FTS5 Jieba tokenizer on writer: " + std::string(sqlite3_errmsg(writer_db_)));
    CloseUnlocked();
    return false;
  }

  if (!InitTables()) {
    CloseUnlocked();
    return false;
  }

  bulk_mode_active_ = false;
  const auto tuning = common::GetResourceTuning(resource_profile_);
  if (!reader_pool_.Init(db_path, key, dict_dir, tuning.reader_pool_size, tuning.reader_cache_kb, tuning.mmap_bytes)) {
    LOG_WARN("[StorageEngine] ReaderConnectionPool failed to initialize: {}. Falling back to single-writer read.",
             reader_pool_.GetLastError());
  }

  return true;
}

bool StorageEngine::OpenWithLegacyMigration(const std::string &db_path, const std::string &primary_key,
                                            const std::string &legacy_key, const std::string &dict_dir) {
  if (Open(db_path, primary_key, dict_dir)) {
    return true;
  }

  uint64_t existing_size = 0;
  int64_t existing_mtime = 0;
  if (!common::EncodingUtils::GetFileStat(db_path, &existing_size, &existing_mtime) || existing_size == 0) {
    return false;
  }

  if (legacy_key.empty() || legacy_key == primary_key) {
    return false;
  }

  LOG_INFO("[StorageEngine] Database exists but cannot be decrypted with primary key. Attempting legacy migration...");
  if (!Open(db_path, legacy_key, dict_dir)) {
    return false;
  }

  LOG_INFO("[StorageEngine] Opened legacy database. Performing atomic rekey to machine-bound key...");
  if (!Rekey(primary_key)) {
    LOG_ERROR("[StorageEngine] Failed to rekey legacy database: {}", GetLastError());
    Close();
    return false;
  }

  LOG_INFO("[StorageEngine] Legacy database successfully migrated to machine-bound key.");
  return true;
}

bool StorageEngine::ExecutePragmas(sqlite3 *db, const std::string &key) {
  char *err_msg = nullptr;

  if (sqlite3_exec(db, "PRAGMA cipher = 'aes128cbc';", nullptr, nullptr, &err_msg) != SQLITE_OK) {
    SetLastError(err_msg ? err_msg : "PRAGMA cipher failed");
    sqlite3_free(err_msg);
    return false;
  }

  if (sqlite3_exec(db, "PRAGMA kdf_iter = 1;", nullptr, nullptr, &err_msg) != SQLITE_OK) {
    SetLastError(err_msg ? err_msg : "PRAGMA kdf_iter failed");
    sqlite3_free(err_msg);
    return false;
  }

  std::string escaped_key;
  escaped_key.reserve(key.size());
  for (char c : key) {
    if (c == '\'') escaped_key.push_back('\'');
    escaped_key.push_back(c);
  }
  std::string key_sql = "PRAGMA key = '" + escaped_key + "';";
  if (sqlite3_exec(db, key_sql.c_str(), nullptr, nullptr, &err_msg) != SQLITE_OK) {
    SetLastError(err_msg ? err_msg : "PRAGMA key failed");
    sqlite3_free(err_msg);
    return false;
  }

  sqlite3_exec(db, "PRAGMA page_size = 32768;", nullptr, nullptr, nullptr);
  sqlite3_exec(db, "PRAGMA auto_vacuum = INCREMENTAL;", nullptr, nullptr, nullptr);

  sqlite3_stmt *check_stmt = nullptr;
  int rc = sqlite3_prepare_v2(db, "SELECT count(*) FROM sqlite_master;", -1, &check_stmt, nullptr);
  if (rc != SQLITE_OK) {
    SetLastError("Database key verification failed: " + std::string(sqlite3_errmsg(db)));
    return false;
  }
  sqlite3_step(check_stmt);
  sqlite3_finalize(check_stmt);

  const auto tuning = common::GetResourceTuning(resource_profile_);
  sqlite3_exec(db, "PRAGMA journal_mode = WAL;", nullptr, nullptr, nullptr);
  sqlite3_exec(db, "PRAGMA synchronous = NORMAL;", nullptr, nullptr, nullptr);
  sqlite3_exec(db, "PRAGMA temp_store = MEMORY;", nullptr, nullptr, nullptr);
  ApplyWriterPragmasUnlocked(db, tuning.wal_autocheckpoint_idle, tuning.cache_idle_kb, tuning.mmap_bytes);
  sqlite3_busy_timeout(db, 5000);

  return true;
}

ScopedReadConnection StorageEngine::DoAcquireReadConnection() {
  return reader_pool_.Acquire(5000);
}

sqlite3 *StorageEngine::AcquireReadTarget(ScopedReadConnection *out_lease, std::unique_lock<std::mutex> *out_fallback) {
  if (!out_lease || !out_fallback) {
    return nullptr;
  }
  *out_lease = AcquireReadConnection();
  sqlite3 *target_db = out_lease->get();
  if (!target_db) {
    *out_fallback = std::unique_lock<std::mutex>(writer_mutex_);
    target_db = writer_db_;
  }
  if (!target_db) {
    SetLastError("Database not open");
  }
  return target_db;
}

}  // namespace storage
}  // namespace snowrevery
