// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#include <exception>
#include <mutex>
#include <string>
#include <vector>

#include "common/logger.h"
#include "common/resource_profile.h"
#include "common/system_env.h"
#include "storage/storage_engine.h"
#include "storage/storage_internal.h"

namespace snowrevery {
namespace storage {

bool StorageEngine::DoOptimizeFtsIndex() {
  std::lock_guard<std::mutex> lock(writer_mutex_);
  if (!writer_db_) {
    SetLastError("Database not open");
    return false;
  }
  char *err = nullptr;
  int rc = sqlite3_exec(writer_db_, "INSERT INTO fts_docs(fts_docs) VALUES('optimize');", nullptr, nullptr, &err);
  if (rc != SQLITE_OK) {
    SetLastError(err ? err : "OptimizeFtsIndex failed");
    sqlite3_free(err);
    return false;
  }
  return true;
}

bool StorageEngine::DoCheckpointWal() {
  std::lock_guard<std::mutex> lock(writer_mutex_);
  return CheckpointWalUnlocked();
}

bool StorageEngine::CheckpointWalUnlocked() {
  if (!writer_db_) {
    SetLastError("Database not open");
    return false;
  }
  char *err = nullptr;
  int rc = sqlite3_exec(writer_db_, "PRAGMA wal_checkpoint(TRUNCATE);", nullptr, nullptr, &err);
  if (rc != SQLITE_OK) {
    SetLastError(err ? err : "PRAGMA wal_checkpoint failed");
    sqlite3_free(err);
    return false;
  }
  return true;
}

bool StorageEngine::DoRekey(const std::string &new_key) {
  std::lock_guard<std::mutex> lock(writer_mutex_);
  if (!writer_db_) {
    SetLastError("Database not open");
    return false;
  }
  if (IsInTransactionUnlocked()) {
    SetLastError("Cannot rekey while in active transaction");
    return false;
  }
  if (!CheckpointWalUnlocked()) {
    SetLastError("Checkpoint failed before rekey: " + LastErrorCopy());
    return false;
  }

  // Drain and close read connection pool before rekey
  reader_pool_.Close();

  LOG_INFO("[StorageEngine] Executing atomic database rekey with SQLite3MC...");
  int rc = sqlite3_rekey(writer_db_, new_key.c_str(), static_cast<int>(new_key.size()));
  if (rc != SQLITE_OK) {
    SetLastError(sqlite3_errmsg(writer_db_));
    LOG_ERROR("[StorageEngine] sqlite3_rekey failed: {}", LastErrorCopy());
    // Fallback: restore reader pool with old key
    const auto tuning = common::GetResourceTuning(resource_profile_);
    reader_pool_.Init(db_path_, key_, dict_dir_, tuning.reader_pool_size, tuning.reader_cache_kb, tuning.mmap_bytes);
    return false;
  }

  // Update current key and re-initialize reader connection pool with new key
  key_ = new_key;
  const auto tuning = common::GetResourceTuning(resource_profile_);
  if (!reader_pool_.Init(db_path_, new_key, dict_dir_, tuning.reader_pool_size, tuning.reader_cache_kb,
                         tuning.mmap_bytes)) {
    LOG_WARN("[StorageEngine] ReaderConnectionPool failed to re-init with new key: {}", reader_pool_.GetLastError());
  }

  LOG_INFO("[StorageEngine] Database successfully rekeyed to new key.");
  return true;
}

bool StorageEngine::DoGetFragmentation(StorageFragmentation *out_frag) {
  if (!out_frag) {
    return false;
  }

  ScopedReadConnection read_conn;
  std::unique_lock<std::mutex> fallback_lock;
  sqlite3 *target_db = AcquireReadTarget(&read_conn, &fallback_lock);
  if (!target_db) {
    return false;
  }

  int page_size = 4096;
  int64_t page_count = 0;
  int64_t free_count = 0;

  if (target_db == writer_db_ && writer_cpp_db_) {
    try {
      SQLite::Statement stmt_ps(*writer_cpp_db_, "PRAGMA page_size;");
      if (stmt_ps.executeStep()) page_size = stmt_ps.getColumn(0).getInt();

      SQLite::Statement stmt_pc(*writer_cpp_db_, "PRAGMA page_count;");
      if (stmt_pc.executeStep()) page_count = stmt_pc.getColumn(0).getInt64();

      SQLite::Statement stmt_fc(*writer_cpp_db_, "PRAGMA freelist_count;");
      if (stmt_fc.executeStep()) free_count = stmt_fc.getColumn(0).getInt64();
    } catch (const std::exception &e) {
      SetLastError(e.what());
      return false;
    }
  } else {
    internal::SqliteStmtScope stmt;
    if (sqlite3_prepare_v2(target_db, "PRAGMA page_size;", -1, stmt.address(), nullptr) == SQLITE_OK) {
      if (sqlite3_step(stmt) == SQLITE_ROW) {
        page_size = sqlite3_column_int(stmt, 0);
      }
    }
    if (sqlite3_prepare_v2(target_db, "PRAGMA page_count;", -1, stmt.address(), nullptr) == SQLITE_OK) {
      if (sqlite3_step(stmt) == SQLITE_ROW) {
        page_count = sqlite3_column_int64(stmt, 0);
      }
    }
    if (sqlite3_prepare_v2(target_db, "PRAGMA freelist_count;", -1, stmt.address(), nullptr) == SQLITE_OK) {
      if (sqlite3_step(stmt) == SQLITE_ROW) {
        free_count = sqlite3_column_int64(stmt, 0);
      }
    }
  }

  out_frag->page_size = page_size;
  out_frag->total_pages = page_count;
  out_frag->free_pages = free_count;
  out_frag->total_bytes = static_cast<uint64_t>(page_count * page_size);
  out_frag->free_bytes = static_cast<uint64_t>(free_count * page_size);
  out_frag->frag_ratio = (page_count > 0) ? (static_cast<double>(free_count) / static_cast<double>(page_count)) : 0.0;
  return true;
}

bool StorageEngine::DoIncrementalVacuum(int pages) {
  std::lock_guard<std::mutex> lock(writer_mutex_);
  if (!writer_db_) {
    SetLastError("Database not open");
    return false;
  }
  char *err = nullptr;
  std::string sql;
  if (pages > 0) {
    sql = "PRAGMA incremental_vacuum(" + std::to_string(pages) + ");";
  } else {
    sql = "PRAGMA incremental_vacuum;";
  }
  int rc = sqlite3_exec(writer_db_, sql.c_str(), nullptr, nullptr, &err);
  if (rc != SQLITE_OK) {
    SetLastError(err ? err : "PRAGMA incremental_vacuum failed");
    sqlite3_free(err);
    return false;
  }
  return true;
}

bool StorageEngine::DoVacuum() {
  std::lock_guard<std::mutex> lock(writer_mutex_);
  if (!writer_db_) {
    SetLastError("Database not open");
    return false;
  }
  if (IsInTransactionUnlocked()) {
    CommitTransactionUnlocked();
  }
  char *err = nullptr;
  int rc = sqlite3_exec(writer_db_, "VACUUM;", nullptr, nullptr, &err);
  if (rc != SQLITE_OK) {
    SetLastError(err ? err : "VACUUM failed");
    sqlite3_free(err);
    return false;
  }
  CheckpointWalUnlocked();
  return true;
}

void StorageEngine::ApplyWriterPragmasUnlocked(sqlite3 *db, int wal_autocheckpoint, int cache_kb, int64_t mmap_bytes) {
  if (!db) return;
  const std::string mmap_sql = "PRAGMA mmap_size = " + std::to_string(mmap_bytes) + ";";
  const std::string cache_sql = "PRAGMA cache_size = " + std::to_string(cache_kb) + ";";
  const std::string wal_sql = "PRAGMA wal_autocheckpoint = " + std::to_string(wal_autocheckpoint) + ";";
  sqlite3_exec(db, mmap_sql.c_str(), nullptr, nullptr, nullptr);
  sqlite3_exec(db, cache_sql.c_str(), nullptr, nullptr, nullptr);
  sqlite3_exec(db, wal_sql.c_str(), nullptr, nullptr, nullptr);
}

void StorageEngine::ShrinkIdleMemoryUnlocked() {
  if (compress_buf_.capacity() > 1024ULL * 1024ULL) {
    std::vector<uint8_t>().swap(compress_buf_);
  }
  if (writer_db_) {
    sqlite3_exec(writer_db_, "PRAGMA shrink_memory;", nullptr, nullptr, nullptr);
    sqlite3_db_release_memory(writer_db_);
  }
  reader_pool_.ShrinkMemory();
  common::SystemEnv::TrimHeap();
}

bool StorageEngine::DoSetBulkMode(bool enable) {
  std::lock_guard<std::mutex> lock(writer_mutex_);
  bulk_mode_active_ = enable;
  if (!writer_db_) {
    SetLastError("Database not open");
    return false;
  }
  const auto tuning = common::GetResourceTuning(resource_profile_);
  if (enable) {
    // Elevate autocheckpoint interval and page cache during bulk indexing
    ApplyWriterPragmasUnlocked(writer_db_, tuning.wal_autocheckpoint_bulk, tuning.cache_bulk_kb, tuning.mmap_bytes);
  } else {
    // Restore idle limits, truncate WAL, and return unused memory to the OS
    ApplyWriterPragmasUnlocked(writer_db_, tuning.wal_autocheckpoint_idle, tuning.cache_idle_kb, tuning.mmap_bytes);
    CheckpointWalUnlocked();
    ShrinkIdleMemoryUnlocked();
  }
  return true;
}

void StorageEngine::DoSetResourceProfile(common::ResourceProfile profile) {
  std::lock_guard<std::mutex> lock(writer_mutex_);
  resource_profile_ = profile;
  if (!writer_db_) {
    return;
  }
  const auto tuning = common::GetResourceTuning(resource_profile_);
  const int wal_limit = bulk_mode_active_ ? tuning.wal_autocheckpoint_bulk : tuning.wal_autocheckpoint_idle;
  const int cache_kb = bulk_mode_active_ ? tuning.cache_bulk_kb : tuning.cache_idle_kb;
  ApplyWriterPragmasUnlocked(writer_db_, wal_limit, cache_kb, tuning.mmap_bytes);

  if (reader_pool_.capacity() != tuning.reader_pool_size) {
    reader_pool_.Init(db_path_, key_, dict_dir_, tuning.reader_pool_size, tuning.reader_cache_kb, tuning.mmap_bytes);
  } else {
    reader_pool_.ConfigureTuning(tuning.reader_cache_kb, tuning.mmap_bytes);
  }
  if (!bulk_mode_active_) {
    ShrinkIdleMemoryUnlocked();
  }
}

}  // namespace storage
}  // namespace snowrevery
