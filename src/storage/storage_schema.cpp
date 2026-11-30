// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#include <cstring>

#include "storage/storage_engine.h"
#include "storage/storage_internal.h"

namespace snowrevery {
namespace storage {

bool StorageEngine::InitTables() {
  const char *tables_sql = R"SQL(
    -- 1. Metadata and quick file name lookup
    CREATE TABLE IF NOT EXISTS files (
        doc_id      INTEGER PRIMARY KEY,
        root_dir_id INTEGER NOT NULL DEFAULT 0,
        parent_id   INTEGER NOT NULL DEFAULT 0,
        file_name   TEXT NOT NULL,
        file_path   TEXT NOT NULL UNIQUE,
        ext         TEXT NOT NULL,
        file_size   INTEGER NOT NULL DEFAULT 0,
        mtime       INTEGER NOT NULL DEFAULT 0,
        parse_level INTEGER NOT NULL DEFAULT 0,
        parse_stat  INTEGER NOT NULL DEFAULT 0
    );

    -- 1b. Host archive container tracking (mtime/size incremental & cascade deletes)
    CREATE TABLE IF NOT EXISTS archive_containers (
        container_id   INTEGER PRIMARY KEY,
        container_path TEXT NOT NULL UNIQUE,
        file_size      INTEGER NOT NULL DEFAULT 0,
        mtime          INTEGER NOT NULL DEFAULT 0,
        status         INTEGER NOT NULL DEFAULT 0,
        item_count     INTEGER NOT NULL DEFAULT 0
    );

    -- 2. Compressed original content storage
    CREATE TABLE IF NOT EXISTS doc_contents (
        doc_id      INTEGER PRIMARY KEY,
        raw_size    INTEGER NOT NULL,
        summary     TEXT,
        zstd_body   BLOB NOT NULL
    );

    -- 3. FTS5 full-text inverted index using custom jieba tokenizer
    CREATE VIRTUAL TABLE IF NOT EXISTS fts_docs USING fts5(
        file_name,
        body,
        content='',
        contentless_delete=1,
        tokenize='jieba'
    );

    -- 4. Ext stats table
    CREATE TABLE IF NOT EXISTS ext_stats (
        ext          TEXT PRIMARY KEY NOT NULL,
        active_count INTEGER NOT NULL DEFAULT 0
    );

    -- 5. Persistent index metadata (e.g., rebuild_incomplete)
    CREATE TABLE IF NOT EXISTS index_meta (
        key   TEXT PRIMARY KEY NOT NULL,
        value TEXT NOT NULL
    );

    -- 6. Persistent parse issues & encryption status details
    CREATE TABLE IF NOT EXISTS parse_issues (
        doc_id      INTEGER PRIMARY KEY,
        file_path   TEXT NOT NULL,
        file_name   TEXT NOT NULL,
        ext         TEXT NOT NULL,
        file_size   INTEGER NOT NULL DEFAULT 0,
        mtime       INTEGER NOT NULL DEFAULT 0,
        status      INTEGER NOT NULL,
        reason      TEXT NOT NULL DEFAULT '',
        updated_at  INTEGER NOT NULL DEFAULT 0
    );
  )SQL";

  char *err_msg = nullptr;
  int rc = sqlite3_exec(writer_db_, tables_sql, nullptr, nullptr, &err_msg);
  if (rc != SQLITE_OK) {
    SetLastError(err_msg ? err_msg : "Schema table initialization failed");
    sqlite3_free(err_msg);
    return false;
  }

  // Upgrade pre-archive databases whose existing `files` table lacks `parent_id` or `root_dir_id`
  // before creating dependent indexes.
  bool has_root_dir_id = false;
  bool has_parent_id = false;
  {
    internal::SqliteStmtScope pragma_stmt;
    if (sqlite3_prepare_v2(writer_db_, "PRAGMA table_info(files);", -1, pragma_stmt.address(), nullptr) != SQLITE_OK) {
      SetLastError(sqlite3_errmsg(writer_db_));
      return false;
    }
    while (sqlite3_step(pragma_stmt) == SQLITE_ROW) {
      const char *col = reinterpret_cast<const char *>(sqlite3_column_text(pragma_stmt, 1));
      if (!col) continue;
      if (std::strcmp(col, "root_dir_id") == 0) has_root_dir_id = true;
      if (std::strcmp(col, "parent_id") == 0) has_parent_id = true;
    }
  }
  if (!has_root_dir_id) {
    rc = sqlite3_exec(writer_db_, "ALTER TABLE files ADD COLUMN root_dir_id INTEGER NOT NULL DEFAULT 0;", nullptr,
                      nullptr, &err_msg);
    if (rc != SQLITE_OK) {
      SetLastError(err_msg ? err_msg : "Failed migrating files.root_dir_id");
      sqlite3_free(err_msg);
      return false;
    }
  }
  if (!has_parent_id) {
    rc = sqlite3_exec(writer_db_, "ALTER TABLE files ADD COLUMN parent_id INTEGER NOT NULL DEFAULT 0;", nullptr,
                      nullptr, &err_msg);
    if (rc != SQLITE_OK) {
      SetLastError(err_msg ? err_msg : "Failed migrating files.parent_id");
      sqlite3_free(err_msg);
      return false;
    }
  }

  const char *indexes_sql = R"SQL(
    CREATE INDEX IF NOT EXISTS idx_files_ext_mtime ON files(ext, mtime);
    CREATE INDEX IF NOT EXISTS idx_files_name ON files(file_name COLLATE NOCASE);
    CREATE INDEX IF NOT EXISTS idx_files_path ON files(file_path);
    CREATE INDEX IF NOT EXISTS idx_files_parent ON files(parent_id);
    CREATE INDEX IF NOT EXISTS idx_archive_containers_path ON archive_containers(container_path);
    CREATE INDEX IF NOT EXISTS idx_parse_issues_status ON parse_issues(status, updated_at DESC);
  )SQL";

  rc = sqlite3_exec(writer_db_, indexes_sql, nullptr, nullptr, &err_msg);
  if (rc != SQLITE_OK) {
    SetLastError(err_msg ? err_msg : "Schema index initialization failed");
    sqlite3_free(err_msg);
    return false;
  }
  return true;
}

}  // namespace storage
}  // namespace snowrevery
