// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#include <algorithm>
#include <ctime>
#include <exception>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "storage/storage_engine.h"
#include "storage/storage_internal.h"
#include "zstd.h"

namespace snowrevery {
namespace storage {

bool StorageEngine::DoBeginTransaction() {
  std::lock_guard<std::mutex> lock(writer_mutex_);
  if (!writer_db_) {
    SetLastError("Database not open");
    return false;
  }
  if (IsInTransactionUnlocked()) {
    return true;  // Transaction already active
  }
  char *err = nullptr;
  // Use BEGIN IMMEDIATE to eliminate lock upgrade deadlocks in WAL mode
  int rc = sqlite3_exec(writer_db_, "BEGIN IMMEDIATE;", nullptr, nullptr, &err);
  if (rc != SQLITE_OK) {
    SetLastError(err ? err : "BEGIN IMMEDIATE failed");
    sqlite3_free(err);
    return false;
  }
  uncommitted_count_ = 0;
  return true;
}

bool StorageEngine::DoCommitTransaction() {
  std::lock_guard<std::mutex> lock(writer_mutex_);
  return CommitTransactionUnlocked();
}

bool StorageEngine::CommitTransactionUnlocked() {
  if (!writer_db_) {
    SetLastError("Database not open");
    return false;
  }
  if (!IsInTransactionUnlocked()) {
    return true;  // Nothing to commit
  }
  char *err = nullptr;
  int rc = sqlite3_exec(writer_db_, "COMMIT;", nullptr, nullptr, &err);
  uncommitted_count_ = 0;
  if (rc != SQLITE_OK) {
    SetLastError(err ? err : "COMMIT failed");
    sqlite3_free(err);
    return false;
  }
  return true;
}

bool StorageEngine::DoRollbackTransaction() {
  std::lock_guard<std::mutex> lock(writer_mutex_);
  if (!writer_db_) {
    SetLastError("Database not open");
    return false;
  }
  if (!IsInTransactionUnlocked()) {
    return true;
  }
  char *err = nullptr;
  int rc = sqlite3_exec(writer_db_, "ROLLBACK;", nullptr, nullptr, &err);
  uncommitted_count_ = 0;
  if (rc != SQLITE_OK) {
    SetLastError(err ? err : "ROLLBACK failed");
    sqlite3_free(err);
    return false;
  }
  return true;
}

bool StorageEngine::DoIsInTransaction() const {
  std::lock_guard<std::mutex> lock(writer_mutex_);
  return IsInTransactionUnlocked();
}

bool StorageEngine::IsInTransactionUnlocked() const {
  if (!writer_db_) {
    return false;
  }
  return sqlite3_get_autocommit(writer_db_) == 0;
}

bool StorageEngine::DoIndexDocument(const DocumentIndexEntry &entry) {
  std::lock_guard<std::mutex> lock(writer_mutex_);
  if (!writer_db_) {
    SetLastError("Database not open");
    return false;
  }

  // 1. Compress utf8_content with Zstd (level 3), reusing ZSTD_CCtx and member buffer
  size_t raw_size = entry.utf8_content.size();
  size_t max_compressed_size = ZSTD_compressBound(raw_size);
  compress_buf_.resize(max_compressed_size);

  if (!zstd_cctx_) {
    zstd_cctx_ = ZSTD_createCCtx();
  }
  size_t compressed_size =
      zstd_cctx_ ? ZSTD_compressCCtx(zstd_cctx_, compress_buf_.data(), max_compressed_size, entry.utf8_content.data(),
                                     raw_size, 3)
                 : ZSTD_compress(compress_buf_.data(), max_compressed_size, entry.utf8_content.data(), raw_size, 3);
  if (ZSTD_isError(compressed_size)) {
    SetLastError("Zstd compression error: " + std::string(ZSTD_getErrorName(compressed_size)));
    return false;
  }
  compress_buf_.resize(compressed_size);
  auto bind_destructor = SQLITE_STATIC;

  // Extract preliminary preview summary (up to first 400 bytes, UTF-8 safe)
  std::string summary = internal::SanitizeUtf8Bounded(entry.utf8_content, 400);

  bool is_outer_tx = IsInTransactionUnlocked();
  if (!is_outer_tx) {
    sqlite3_exec(writer_db_, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr);
  }

  const common::ParseStatus normalized_stat = common::ParseStatusFromInt(entry.parse_stat);
  const int effective_parse_stat = (normalized_stat == common::ParseStatus::kUnknown)
                                       ? static_cast<int>(common::ParseStatus::kOk)
                                       : static_cast<int>(normalized_stat);

  // 2. Insert into files table
  if (!stmt_files_insert_) {
    const char *files_sql = R"SQL(
      INSERT INTO files (doc_id, parent_id, file_name, file_path, ext, file_size, mtime, parse_level, parse_stat)
      VALUES (?1, ?9, ?2, ?3, ?4, ?5, ?6, ?7, ?8)
      ON CONFLICT(doc_id) DO UPDATE SET
          parent_id=excluded.parent_id,
          file_name=excluded.file_name,
          file_path=excluded.file_path,
          ext=excluded.ext,
          file_size=excluded.file_size,
          mtime=excluded.mtime,
          parse_level=excluded.parse_level,
          parse_stat=excluded.parse_stat;
    )SQL";
    if (sqlite3_prepare_v2(writer_db_, files_sql, -1, &stmt_files_insert_, nullptr) != SQLITE_OK) {
      SetLastError(sqlite3_errmsg(writer_db_));
      if (!is_outer_tx) sqlite3_exec(writer_db_, "ROLLBACK;", nullptr, nullptr, nullptr);
      return false;
    }
  }

  sqlite3_reset(stmt_files_insert_);
  sqlite3_clear_bindings(stmt_files_insert_);
  sqlite3_bind_int64(stmt_files_insert_, 1, entry.doc_id);
  sqlite3_bind_text(stmt_files_insert_, 2, entry.file_name.data(), static_cast<int>(entry.file_name.size()),
                    bind_destructor);
  std::string norm_file_path = entry.file_path;
  std::replace(norm_file_path.begin(), norm_file_path.end(), '\\', '/');
  sqlite3_bind_text(stmt_files_insert_, 3, norm_file_path.data(), static_cast<int>(norm_file_path.size()),
                    bind_destructor);
  sqlite3_bind_text(stmt_files_insert_, 4, entry.ext.data(), static_cast<int>(entry.ext.size()), bind_destructor);
  sqlite3_bind_int64(stmt_files_insert_, 5, static_cast<int64_t>(entry.file_size));
  sqlite3_bind_int64(stmt_files_insert_, 6, entry.mtime);
  sqlite3_bind_int(stmt_files_insert_, 7, entry.parse_level);
  sqlite3_bind_int(stmt_files_insert_, 8, effective_parse_stat);
  sqlite3_bind_int64(stmt_files_insert_, 9, entry.parent_id);

  if (sqlite3_step(stmt_files_insert_) != SQLITE_DONE) {
    SetLastError(sqlite3_errmsg(writer_db_));
    sqlite3_reset(stmt_files_insert_);
    sqlite3_clear_bindings(stmt_files_insert_);
    if (!is_outer_tx) sqlite3_exec(writer_db_, "ROLLBACK;", nullptr, nullptr, nullptr);
    return false;
  }
  sqlite3_reset(stmt_files_insert_);
  sqlite3_clear_bindings(stmt_files_insert_);

  // 3. Insert into doc_contents table
  if (!stmt_contents_insert_) {
    const char *contents_sql = R"SQL(
      INSERT INTO doc_contents (doc_id, raw_size, summary, zstd_body)
      VALUES (?1, ?2, ?3, ?4)
      ON CONFLICT(doc_id) DO UPDATE SET
          raw_size=excluded.raw_size,
          summary=excluded.summary,
          zstd_body=excluded.zstd_body;
    )SQL";
    if (sqlite3_prepare_v2(writer_db_, contents_sql, -1, &stmt_contents_insert_, nullptr) != SQLITE_OK) {
      SetLastError(sqlite3_errmsg(writer_db_));
      if (!is_outer_tx) sqlite3_exec(writer_db_, "ROLLBACK;", nullptr, nullptr, nullptr);
      return false;
    }
  }

  sqlite3_reset(stmt_contents_insert_);
  sqlite3_clear_bindings(stmt_contents_insert_);
  sqlite3_bind_int64(stmt_contents_insert_, 1, entry.doc_id);
  sqlite3_bind_int64(stmt_contents_insert_, 2, static_cast<int64_t>(raw_size));
  sqlite3_bind_text(stmt_contents_insert_, 3, summary.data(), static_cast<int>(summary.size()), bind_destructor);
  sqlite3_bind_blob(stmt_contents_insert_, 4, compress_buf_.data(), static_cast<int>(compress_buf_.size()),
                    bind_destructor);

  if (sqlite3_step(stmt_contents_insert_) != SQLITE_DONE) {
    SetLastError(sqlite3_errmsg(writer_db_));
    sqlite3_reset(stmt_contents_insert_);
    sqlite3_clear_bindings(stmt_contents_insert_);
    if (!is_outer_tx) sqlite3_exec(writer_db_, "ROLLBACK;", nullptr, nullptr, nullptr);
    return false;
  }
  sqlite3_reset(stmt_contents_insert_);
  sqlite3_clear_bindings(stmt_contents_insert_);

  // 4. Update fts_docs table (delete old rowid if exists, then insert)
  if (!stmt_fts_del_) {
    const char *fts_del_sql = "DELETE FROM fts_docs WHERE rowid = ?1;";
    sqlite3_prepare_v2(writer_db_, fts_del_sql, -1, &stmt_fts_del_, nullptr);
  }
  if (stmt_fts_del_) {
    sqlite3_reset(stmt_fts_del_);
    sqlite3_clear_bindings(stmt_fts_del_);
    sqlite3_bind_int64(stmt_fts_del_, 1, entry.doc_id);
    sqlite3_step(stmt_fts_del_);
    sqlite3_reset(stmt_fts_del_);
  }

  if (!stmt_fts_ins_) {
    const char *fts_ins_sql = "INSERT INTO fts_docs (rowid, file_name, body) VALUES (?1, ?2, ?3);";
    if (sqlite3_prepare_v2(writer_db_, fts_ins_sql, -1, &stmt_fts_ins_, nullptr) != SQLITE_OK) {
      SetLastError(sqlite3_errmsg(writer_db_));
      if (!is_outer_tx) sqlite3_exec(writer_db_, "ROLLBACK;", nullptr, nullptr, nullptr);
      return false;
    }
  }

  sqlite3_reset(stmt_fts_ins_);
  sqlite3_clear_bindings(stmt_fts_ins_);
  sqlite3_bind_int64(stmt_fts_ins_, 1, entry.doc_id);
  sqlite3_bind_text(stmt_fts_ins_, 2, entry.file_name.data(), static_cast<int>(entry.file_name.size()),
                    bind_destructor);
  sqlite3_bind_text(stmt_fts_ins_, 3, entry.utf8_content.data(), static_cast<int>(entry.utf8_content.size()),
                    bind_destructor);

  if (sqlite3_step(stmt_fts_ins_) != SQLITE_DONE) {
    SetLastError(sqlite3_errmsg(writer_db_));
    sqlite3_reset(stmt_fts_ins_);
    sqlite3_clear_bindings(stmt_fts_ins_);
    if (!is_outer_tx) sqlite3_exec(writer_db_, "ROLLBACK;", nullptr, nullptr, nullptr);
    return false;
  }
  sqlite3_reset(stmt_fts_ins_);
  sqlite3_clear_bindings(stmt_fts_ins_);

  // 5. Update parse_issues table (upsert on failure/encrypted, delete on clean recovery)
  if (common::IsIssueParseStatus(common::ParseStatusFromInt(effective_parse_stat))) {
    if (!stmt_issues_upsert_) {
      const char *issues_sql = R"SQL(
        INSERT INTO parse_issues (doc_id, file_path, file_name, ext, file_size, mtime, status, reason, updated_at)
        VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9)
        ON CONFLICT(doc_id) DO UPDATE SET
            file_path=excluded.file_path,
            file_name=excluded.file_name,
            ext=excluded.ext,
            file_size=excluded.file_size,
            mtime=excluded.mtime,
            status=excluded.status,
            reason=excluded.reason,
            updated_at=excluded.updated_at;
      )SQL";
      if (sqlite3_prepare_v2(writer_db_, issues_sql, -1, &stmt_issues_upsert_, nullptr) != SQLITE_OK) {
        SetLastError(sqlite3_errmsg(writer_db_));
        if (!is_outer_tx) sqlite3_exec(writer_db_, "ROLLBACK;", nullptr, nullptr, nullptr);
        return false;
      }
    }
    const int64_t now_epoch = static_cast<int64_t>(std::time(nullptr));
    const std::string safe_reason = internal::SanitizeUtf8Bounded(entry.error_reason, 2048);
    sqlite3_reset(stmt_issues_upsert_);
    sqlite3_clear_bindings(stmt_issues_upsert_);
    sqlite3_bind_int64(stmt_issues_upsert_, 1, entry.doc_id);
    sqlite3_bind_text(stmt_issues_upsert_, 2, norm_file_path.data(), static_cast<int>(norm_file_path.size()),
                      bind_destructor);
    sqlite3_bind_text(stmt_issues_upsert_, 3, entry.file_name.data(), static_cast<int>(entry.file_name.size()),
                      bind_destructor);
    sqlite3_bind_text(stmt_issues_upsert_, 4, entry.ext.data(), static_cast<int>(entry.ext.size()), bind_destructor);
    sqlite3_bind_int64(stmt_issues_upsert_, 5, static_cast<int64_t>(entry.file_size));
    sqlite3_bind_int64(stmt_issues_upsert_, 6, entry.mtime);
    sqlite3_bind_int(stmt_issues_upsert_, 7, effective_parse_stat);
    sqlite3_bind_text(stmt_issues_upsert_, 8, safe_reason.data(), static_cast<int>(safe_reason.size()),
                      bind_destructor);
    sqlite3_bind_int64(stmt_issues_upsert_, 9, now_epoch);
    if (sqlite3_step(stmt_issues_upsert_) != SQLITE_DONE) {
      SetLastError(sqlite3_errmsg(writer_db_));
      sqlite3_reset(stmt_issues_upsert_);
      sqlite3_clear_bindings(stmt_issues_upsert_);
      if (!is_outer_tx) sqlite3_exec(writer_db_, "ROLLBACK;", nullptr, nullptr, nullptr);
      return false;
    }
    sqlite3_reset(stmt_issues_upsert_);
    sqlite3_clear_bindings(stmt_issues_upsert_);
  } else {
    if (!stmt_issues_del_) {
      const char *issues_del_sql = "DELETE FROM parse_issues WHERE doc_id = ?1;";
      sqlite3_prepare_v2(writer_db_, issues_del_sql, -1, &stmt_issues_del_, nullptr);
    }
    if (stmt_issues_del_) {
      sqlite3_reset(stmt_issues_del_);
      sqlite3_clear_bindings(stmt_issues_del_);
      sqlite3_bind_int64(stmt_issues_del_, 1, entry.doc_id);
      sqlite3_step(stmt_issues_del_);
      sqlite3_reset(stmt_issues_del_);
    }
  }

  if (is_outer_tx) {
    uncommitted_count_++;
  } else {
    sqlite3_exec(writer_db_, "COMMIT;", nullptr, nullptr, nullptr);
  }
  return true;
}

bool StorageEngine::DoDeleteDocument(int64_t doc_id) {
  std::lock_guard<std::mutex> lock(writer_mutex_);
  if (!writer_db_) {
    return false;
  }

  bool is_outer_tx = IsInTransactionUnlocked();
  if (!is_outer_tx) {
    sqlite3_exec(writer_db_, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr);
  }

  if (writer_cpp_db_) {
    try {
      SQLite::Statement stmt1(*writer_cpp_db_, "DELETE FROM files WHERE doc_id = ?1;");
      stmt1.bind(1, doc_id);
      stmt1.exec();

      SQLite::Statement stmt2(*writer_cpp_db_, "DELETE FROM doc_contents WHERE doc_id = ?1;");
      stmt2.bind(1, doc_id);
      stmt2.exec();

      SQLite::Statement stmt3(*writer_cpp_db_, "DELETE FROM fts_docs WHERE rowid = ?1;");
      stmt3.bind(1, doc_id);
      stmt3.exec();

      SQLite::Statement stmt4(*writer_cpp_db_, "DELETE FROM parse_issues WHERE doc_id = ?1;");
      stmt4.bind(1, doc_id);
      stmt4.exec();
    } catch (const std::exception &e) {
      SetLastError(e.what());
      if (!is_outer_tx) sqlite3_exec(writer_db_, "ROLLBACK;", nullptr, nullptr, nullptr);
      return false;
    }
  } else {
    internal::SqliteStmtScope stmt;
    sqlite3_prepare_v2(writer_db_, "DELETE FROM files WHERE doc_id = ?1;", -1, stmt.address(), nullptr);
    if (stmt) {
      sqlite3_bind_int64(stmt, 1, doc_id);
      sqlite3_step(stmt);
    }

    sqlite3_prepare_v2(writer_db_, "DELETE FROM doc_contents WHERE doc_id = ?1;", -1, stmt.address(), nullptr);
    if (stmt) {
      sqlite3_bind_int64(stmt, 1, doc_id);
      sqlite3_step(stmt);
    }

    sqlite3_prepare_v2(writer_db_, "DELETE FROM fts_docs WHERE rowid = ?1;", -1, stmt.address(), nullptr);
    if (stmt) {
      sqlite3_bind_int64(stmt, 1, doc_id);
      sqlite3_step(stmt);
    }

    sqlite3_prepare_v2(writer_db_, "DELETE FROM parse_issues WHERE doc_id = ?1;", -1, stmt.address(), nullptr);
    if (stmt) {
      sqlite3_bind_int64(stmt, 1, doc_id);
      sqlite3_step(stmt);
    }
  }

  if (is_outer_tx) {
    uncommitted_count_++;
  } else {
    sqlite3_exec(writer_db_, "COMMIT;", nullptr, nullptr, nullptr);
  }
  return true;
}

bool StorageEngine::DeleteDocDetailsUnlocked(const std::vector<int64_t> &doc_ids,
                                             const std::unordered_map<std::string, int> &ext_counts,
                                             bool delete_files_rows) {
  if (!writer_db_ || doc_ids.empty()) {
    return writer_db_ != nullptr;
  }

  internal::SqliteStmtScope stmt_del_files;
  internal::SqliteStmtScope stmt_del_content;
  internal::SqliteStmtScope stmt_del_fts;
  internal::SqliteStmtScope stmt_del_issues;
  if (delete_files_rows && sqlite3_prepare_v2(writer_db_, "DELETE FROM files WHERE doc_id = ?1;", -1,
                                              stmt_del_files.address(), nullptr) != SQLITE_OK) {
    SetLastError(sqlite3_errmsg(writer_db_));
    return false;
  }
  if (sqlite3_prepare_v2(writer_db_, "DELETE FROM doc_contents WHERE doc_id = ?1;", -1, stmt_del_content.address(),
                         nullptr) != SQLITE_OK ||
      sqlite3_prepare_v2(writer_db_, "DELETE FROM fts_docs WHERE rowid = ?1;", -1, stmt_del_fts.address(), nullptr) !=
          SQLITE_OK ||
      sqlite3_prepare_v2(writer_db_, "DELETE FROM parse_issues WHERE doc_id = ?1;", -1, stmt_del_issues.address(),
                         nullptr) != SQLITE_OK) {
    SetLastError(sqlite3_errmsg(writer_db_));
    return false;
  }

  for (int64_t id : doc_ids) {
    if (stmt_del_files) {
      sqlite3_bind_int64(stmt_del_files, 1, id);
      sqlite3_step(stmt_del_files);
      sqlite3_reset(stmt_del_files);
    }
    sqlite3_bind_int64(stmt_del_content, 1, id);
    sqlite3_step(stmt_del_content);
    sqlite3_reset(stmt_del_content);

    sqlite3_bind_int64(stmt_del_fts, 1, id);
    sqlite3_step(stmt_del_fts);
    sqlite3_reset(stmt_del_fts);

    sqlite3_bind_int64(stmt_del_issues, 1, id);
    sqlite3_step(stmt_del_issues);
    sqlite3_reset(stmt_del_issues);
  }

  if (!ext_counts.empty()) {
    internal::SqliteStmtScope stmt_update_stat;
    if (sqlite3_prepare_v2(writer_db_, "UPDATE ext_stats SET active_count = MAX(0, active_count - ?1) WHERE ext = ?2;",
                           -1, stmt_update_stat.address(), nullptr) == SQLITE_OK) {
      for (const auto &pair : ext_counts) {
        sqlite3_bind_int(stmt_update_stat, 1, pair.second);
        sqlite3_bind_text(stmt_update_stat, 2, pair.first.c_str(), -1, internal::SqliteTransient());
        sqlite3_step(stmt_update_stat);
        sqlite3_reset(stmt_update_stat);
      }
    }
  }
  return true;
}

bool StorageEngine::DoDeleteDocumentsBatch(const std::vector<int64_t> &doc_ids) {
  std::lock_guard<std::mutex> lock(writer_mutex_);
  if (!writer_db_) {
    return false;
  }
  if (doc_ids.empty()) {
    return true;
  }

  std::unordered_map<std::string, int> ext_counts;
  {
    internal::SqliteStmtScope stmt_ext;
    if (sqlite3_prepare_v2(writer_db_, "SELECT ext FROM files WHERE doc_id = ?1;", -1, stmt_ext.address(), nullptr) ==
        SQLITE_OK) {
      for (int64_t id : doc_ids) {
        sqlite3_bind_int64(stmt_ext, 1, id);
        if (sqlite3_step(stmt_ext) == SQLITE_ROW) {
          const char *ext = reinterpret_cast<const char *>(sqlite3_column_text(stmt_ext, 0));
          if (ext) {
            ext_counts[ext]++;
          }
        }
        sqlite3_reset(stmt_ext);
      }
    }
  }

  const bool is_outer_tx = IsInTransactionUnlocked();
  if (!is_outer_tx) {
    sqlite3_exec(writer_db_, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr);
  }

  const bool ok = DeleteDocDetailsUnlocked(doc_ids, ext_counts, /*delete_files_rows=*/true);
  if (!ok) {
    if (!is_outer_tx) sqlite3_exec(writer_db_, "ROLLBACK;", nullptr, nullptr, nullptr);
    return false;
  }

  if (is_outer_tx) {
    uncommitted_count_ += doc_ids.size();
  } else {
    sqlite3_exec(writer_db_, "COMMIT;", nullptr, nullptr, nullptr);
  }
  return true;
}

bool StorageEngine::DoSetMetaValue(const std::string &key, const std::string &value) {
  std::lock_guard<std::mutex> lock(writer_mutex_);
  if (!writer_db_) {
    return false;
  }
  internal::SqliteStmtScope stmt;
  if (sqlite3_prepare_v2(writer_db_, "INSERT OR REPLACE INTO index_meta (key, value) VALUES (?1, ?2);", -1,
                         stmt.address(), nullptr) != SQLITE_OK) {
    SetLastError(sqlite3_errmsg(writer_db_));
    return false;
  }
  sqlite3_bind_text(stmt, 1, key.c_str(), -1, internal::SqliteTransient());
  sqlite3_bind_text(stmt, 2, value.c_str(), -1, internal::SqliteTransient());
  const int rc = sqlite3_step(stmt);
  if (rc != SQLITE_DONE) {
    SetLastError(sqlite3_errmsg(writer_db_));
    return false;
  }
  return true;
}

int64_t StorageEngine::DoDeleteDirectory(const std::string &dir_path, std::vector<int64_t> *out_deleted_doc_ids) {
  std::lock_guard<std::mutex> lock(writer_mutex_);
  if (!writer_db_) {
    SetLastError("Database not open");
    return -1;
  }
  if (dir_path.empty()) {
    return 0;
  }

  std::string normalized = dir_path;
  std::replace(normalized.begin(), normalized.end(), '\\', '/');
  while (normalized.size() > 1 && (normalized.back() == '/' || normalized.back() == '\\')) {
    normalized.pop_back();
  }
  std::string escaped = internal::EscapeLikePattern(normalized);
  std::string prefix_slash = escaped + "/%";
  std::string prefix_bslash = escaped + "\\%";

  // 1. Query all matching doc_ids and extensions with ESCAPE clause
  const char *query_sql =
      "SELECT doc_id, ext FROM files WHERE file_path = ?1 OR file_path LIKE ?2 ESCAPE '^' OR file_path LIKE ?3 ESCAPE "
      "'^';";
  internal::SqliteStmtScope stmt_select;
  int rc = sqlite3_prepare_v2(writer_db_, query_sql, -1, stmt_select.address(), nullptr);
  if (rc != SQLITE_OK) {
    SetLastError(sqlite3_errmsg(writer_db_));
    return -1;
  }

  sqlite3_bind_text(stmt_select, 1, normalized.c_str(), -1, internal::SqliteTransient());
  sqlite3_bind_text(stmt_select, 2, prefix_slash.c_str(), -1, internal::SqliteTransient());
  sqlite3_bind_text(stmt_select, 3, prefix_bslash.c_str(), -1, internal::SqliteTransient());

  std::vector<int64_t> doc_ids;
  std::unordered_map<std::string, int> ext_counts;
  while (sqlite3_step(stmt_select) == SQLITE_ROW) {
    int64_t id = sqlite3_column_int64(stmt_select, 0);
    doc_ids.push_back(id);
    const char *ext = reinterpret_cast<const char *>(sqlite3_column_text(stmt_select, 1));
    if (ext) {
      ext_counts[ext]++;
    }
  }
  stmt_select.Reset();

  if (doc_ids.empty()) {
    if (out_deleted_doc_ids) {
      out_deleted_doc_ids->clear();
    }
    return 0;
  }

  // 2. Cascade delete within a single transaction
  bool is_outer_tx = IsInTransactionUnlocked();
  if (!is_outer_tx) {
    sqlite3_exec(writer_db_, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr);
  }

  // 3. Batch delete from doc_contents, fts_docs, ext_stats, then prefix-delete files table
  DeleteDocDetailsUnlocked(doc_ids, ext_counts, /*delete_files_rows=*/false);

  const char *del_files_sql =
      "DELETE FROM files WHERE file_path = ?1 OR file_path LIKE ?2 ESCAPE '^' OR file_path LIKE ?3 ESCAPE '^';";
  internal::SqliteStmtScope stmt_del_files;
  if (sqlite3_prepare_v2(writer_db_, del_files_sql, -1, stmt_del_files.address(), nullptr) == SQLITE_OK) {
    sqlite3_bind_text(stmt_del_files, 1, normalized.c_str(), -1, internal::SqliteTransient());
    sqlite3_bind_text(stmt_del_files, 2, prefix_slash.c_str(), -1, internal::SqliteTransient());
    sqlite3_bind_text(stmt_del_files, 3, prefix_bslash.c_str(), -1, internal::SqliteTransient());
    sqlite3_step(stmt_del_files);
  }

  const char *del_containers_sql =
      "DELETE FROM archive_containers WHERE container_path = ?1 OR container_path LIKE ?2 ESCAPE '^' OR "
      "container_path LIKE ?3 ESCAPE '^';";
  internal::SqliteStmtScope stmt_del_containers;
  if (sqlite3_prepare_v2(writer_db_, del_containers_sql, -1, stmt_del_containers.address(), nullptr) == SQLITE_OK) {
    sqlite3_bind_text(stmt_del_containers, 1, normalized.c_str(), -1, internal::SqliteTransient());
    sqlite3_bind_text(stmt_del_containers, 2, prefix_slash.c_str(), -1, internal::SqliteTransient());
    sqlite3_bind_text(stmt_del_containers, 3, prefix_bslash.c_str(), -1, internal::SqliteTransient());
    sqlite3_step(stmt_del_containers);
  }

  if (is_outer_tx) {
    uncommitted_count_ += doc_ids.size();
  } else {
    sqlite3_exec(writer_db_, "COMMIT;", nullptr, nullptr, nullptr);
  }

  if (out_deleted_doc_ids) {
    *out_deleted_doc_ids = std::move(doc_ids);
    return static_cast<int64_t>(out_deleted_doc_ids->size());
  }
  return static_cast<int64_t>(doc_ids.size());
}

bool StorageEngine::DoUpsertArchiveContainer(const ArchiveContainerMeta &meta) {
  std::lock_guard<std::mutex> lock(writer_mutex_);
  if (!writer_db_) {
    SetLastError("Database not open");
    return false;
  }
  std::string norm_path = meta.container_path;
  std::replace(norm_path.begin(), norm_path.end(), '\\', '/');

  const char *sql = R"SQL(
    INSERT INTO archive_containers (container_id, container_path, file_size, mtime, status, item_count)
    VALUES (?1, ?2, ?3, ?4, ?5, ?6)
    ON CONFLICT(container_id) DO UPDATE SET
        container_path=excluded.container_path,
        file_size=excluded.file_size,
        mtime=excluded.mtime,
        status=excluded.status,
        item_count=excluded.item_count;
  )SQL";
  internal::SqliteStmtScope stmt;
  if (sqlite3_prepare_v2(writer_db_, sql, -1, stmt.address(), nullptr) != SQLITE_OK) {
    SetLastError(sqlite3_errmsg(writer_db_));
    return false;
  }
  sqlite3_bind_int64(stmt, 1, meta.container_id);
  sqlite3_bind_text(stmt, 2, norm_path.data(), static_cast<int>(norm_path.size()), internal::SqliteTransient());
  sqlite3_bind_int64(stmt, 3, static_cast<int64_t>(meta.file_size));
  sqlite3_bind_int64(stmt, 4, meta.mtime);
  sqlite3_bind_int(stmt, 5, meta.status);
  sqlite3_bind_int(stmt, 6, meta.item_count);
  if (sqlite3_step(stmt) != SQLITE_DONE) {
    SetLastError(sqlite3_errmsg(writer_db_));
    return false;
  }
  return true;
}

bool StorageEngine::DoDeleteArchiveContainer(int64_t container_id, std::vector<int64_t> *out_deleted_doc_ids) {
  std::lock_guard<std::mutex> lock(writer_mutex_);
  if (out_deleted_doc_ids) {
    out_deleted_doc_ids->clear();
  }
  if (!writer_db_) {
    SetLastError("Database not open");
    return false;
  }

  std::vector<int64_t> child_ids;
  std::unordered_map<std::string, int> ext_counts;
  {
    internal::SqliteStmtScope stmt;
    if (sqlite3_prepare_v2(writer_db_, "SELECT doc_id, ext FROM files WHERE parent_id = ?1;", -1, stmt.address(),
                           nullptr) != SQLITE_OK) {
      SetLastError(sqlite3_errmsg(writer_db_));
      return false;
    }
    sqlite3_bind_int64(stmt, 1, container_id);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
      child_ids.push_back(sqlite3_column_int64(stmt, 0));
      const char *ext = reinterpret_cast<const char *>(sqlite3_column_text(stmt, 1));
      if (ext) {
        ext_counts[ext]++;
      }
    }
  }

  const bool is_outer_tx = IsInTransactionUnlocked();
  if (!is_outer_tx) {
    sqlite3_exec(writer_db_, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr);
  }

  if (!child_ids.empty() && !DeleteDocDetailsUnlocked(child_ids, ext_counts, /*delete_files_rows=*/true)) {
    if (!is_outer_tx) sqlite3_exec(writer_db_, "ROLLBACK;", nullptr, nullptr, nullptr);
    return false;
  }

  {
    internal::SqliteStmtScope stmt_del;
    if (sqlite3_prepare_v2(writer_db_, "DELETE FROM archive_containers WHERE container_id = ?1;", -1,
                           stmt_del.address(), nullptr) != SQLITE_OK) {
      SetLastError(sqlite3_errmsg(writer_db_));
      if (!is_outer_tx) sqlite3_exec(writer_db_, "ROLLBACK;", nullptr, nullptr, nullptr);
      return false;
    }
    sqlite3_bind_int64(stmt_del, 1, container_id);
    if (sqlite3_step(stmt_del) != SQLITE_DONE) {
      SetLastError(sqlite3_errmsg(writer_db_));
      if (!is_outer_tx) sqlite3_exec(writer_db_, "ROLLBACK;", nullptr, nullptr, nullptr);
      return false;
    }
  }

  if (is_outer_tx) {
    uncommitted_count_ += child_ids.size() + 1;
  } else {
    sqlite3_exec(writer_db_, "COMMIT;", nullptr, nullptr, nullptr);
  }
  if (out_deleted_doc_ids) {
    *out_deleted_doc_ids = std::move(child_ids);
  }
  return true;
}

bool StorageEngine::DoClearAll() {
  std::lock_guard<std::mutex> lock(writer_mutex_);
  if (!writer_db_) {
    return false;
  }

  FinalizeCachedStatements();

  struct TempStoreFileGuard {
    explicit TempStoreFileGuard(sqlite3 *db) : db_(db) {
      if (db_) sqlite3_exec(db_, "PRAGMA temp_store = FILE;", nullptr, nullptr, nullptr);
    }
    ~TempStoreFileGuard() {
      if (db_) sqlite3_exec(db_, "PRAGMA temp_store = MEMORY;", nullptr, nullptr, nullptr);
    }
    sqlite3 *db_;
  };

  bool tables_ok = false;
  if (writer_cpp_db_) {
    try {
      SQLite::Transaction transaction(*writer_cpp_db_);
      writer_cpp_db_->exec("DELETE FROM files;");
      writer_cpp_db_->exec("DELETE FROM archive_containers;");
      writer_cpp_db_->exec("DELETE FROM doc_contents;");
      writer_cpp_db_->exec("DELETE FROM ext_stats;");
      writer_cpp_db_->exec("DELETE FROM parse_issues;");
      writer_cpp_db_->exec("DROP TABLE IF EXISTS fts_docs;");
      transaction.commit();
      uncommitted_count_ = 0;
      {
        // Avoid anonymous RAM spikes during VACUUM on large databases
        TempStoreFileGuard temp_guard(writer_db_);
        writer_cpp_db_->exec("VACUUM;");
      }
      tables_ok = InitTables();
    } catch (const std::exception &e) {
      SetLastError(e.what());
      return false;
    }
  } else {
    sqlite3_exec(writer_db_, "BEGIN IMMEDIATE;", nullptr, nullptr, nullptr);

    char *err_msg = nullptr;
    const char *sql = R"SQL(
      DELETE FROM files;
      DELETE FROM archive_containers;
      DELETE FROM doc_contents;
      DELETE FROM ext_stats;
      DELETE FROM parse_issues;
      DROP TABLE IF EXISTS fts_docs;
    )SQL";

    int rc = sqlite3_exec(writer_db_, sql, nullptr, nullptr, &err_msg);
    if (rc != SQLITE_OK) {
      SetLastError(err_msg ? err_msg : "ClearAll failed");
      sqlite3_free(err_msg);
      sqlite3_exec(writer_db_, "ROLLBACK;", nullptr, nullptr, nullptr);
      return false;
    }

    sqlite3_exec(writer_db_, "COMMIT;", nullptr, nullptr, nullptr);
    uncommitted_count_ = 0;

    {
      TempStoreFileGuard temp_guard(writer_db_);
      sqlite3_exec(writer_db_, "VACUUM;", nullptr, nullptr, nullptr);
    }
    tables_ok = InitTables();
  }

  if (!tables_ok) {
    return false;
  }

  CheckpointWalUnlocked();
  ShrinkIdleMemoryUnlocked();
  return true;
}

}  // namespace storage
}  // namespace snowrevery
