// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#include <algorithm>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/logger.h"
#include "storage/storage_engine.h"
#include "storage/storage_internal.h"
#include "zstd.h"

namespace snowrevery {
namespace storage {

bool StorageEngine::DoGetMetaValue(const std::string &key, std::string *out_value) {
  if (out_value) {
    out_value->clear();
  }
  ScopedReadConnection read_conn;
  std::unique_lock<std::mutex> fallback_lock;
  sqlite3 *target_db = AcquireReadTarget(&read_conn, &fallback_lock);
  if (!target_db) {
    return false;
  }
  internal::SqliteStmtScope stmt;
  if (sqlite3_prepare_v2(target_db, "SELECT value FROM index_meta WHERE key = ?1;", -1, stmt.address(), nullptr) !=
      SQLITE_OK) {
    return false;
  }
  sqlite3_bind_text(stmt, 1, key.c_str(), -1, internal::SqliteTransient());
  if (sqlite3_step(stmt) == SQLITE_ROW) {
    const char *val = reinterpret_cast<const char *>(sqlite3_column_text(stmt, 0));
    if (out_value && val) {
      *out_value = val;
    }
    return true;
  }
  return false;
}

std::vector<SearchResultItem> StorageEngine::DoSearch(const std::string &query, int limit, int offset,
                                                      const std::string &path_prefix, int *out_total_count) {
  std::vector<SearchResultItem> results;
  if (out_total_count) {
    *out_total_count = 0;
  }
  if (query.empty()) {
    return results;
  }

  ScopedReadConnection read_conn;
  std::unique_lock<std::mutex> fallback_lock;
  sqlite3 *target_db = AcquireReadTarget(&read_conn, &fallback_lock);
  if (!target_db) {
    return results;
  }

  bool has_prefix = !path_prefix.empty();
  std::string prefix_pattern;
  if (has_prefix) {
    std::string norm_prefix = path_prefix;
    std::replace(norm_prefix.begin(), norm_prefix.end(), '\\', '/');
    prefix_pattern = internal::EscapeLikePattern(norm_prefix) + "%";
  }

  const char *search_sql = has_prefix ? R"SQL(
          SELECT fts.rowid, f.file_name, f.file_path, f.ext, f.file_size, f.mtime, bm25(fts_docs) AS score,
                 COALESCE(ac.container_path, '') AS container_path
          FROM fts_docs AS fts
          JOIN files AS f ON f.doc_id = fts.rowid
          LEFT JOIN archive_containers AS ac ON f.parent_id != 0 AND ac.container_id = f.parent_id
          WHERE fts_docs MATCH ?1 AND f.file_path LIKE ?4 ESCAPE '^'
          ORDER BY score ASC
          LIMIT ?2 OFFSET ?3;
        )SQL"
                                      : R"SQL(
          SELECT fts.rowid, f.file_name, f.file_path, f.ext, f.file_size, f.mtime, bm25(fts_docs) AS score,
                 COALESCE(ac.container_path, '') AS container_path
          FROM fts_docs AS fts
          JOIN files AS f ON f.doc_id = fts.rowid
          LEFT JOIN archive_containers AS ac ON f.parent_id != 0 AND ac.container_id = f.parent_id
          WHERE fts_docs MATCH ?1
          ORDER BY score ASC
          LIMIT ?2 OFFSET ?3;
        )SQL";

  auto execute_search = [&](const std::string &q, bool is_retry) -> bool {
    if (out_total_count) {
      const char *count_sql = has_prefix
                                  ? "SELECT count(*) FROM fts_docs AS fts JOIN files AS f ON f.doc_id = fts.rowid "
                                    "WHERE fts_docs MATCH ?1 AND f.file_path LIKE ?2 ESCAPE '^';"
                                  : "SELECT count(*) FROM fts_docs WHERE fts_docs MATCH ?1;";
      internal::SqliteStmtScope count_stmt;
      if (sqlite3_prepare_v2(target_db, count_sql, -1, count_stmt.address(), nullptr) == SQLITE_OK) {
        sqlite3_bind_text(count_stmt, 1, q.c_str(), -1, internal::SqliteTransient());
        if (has_prefix) {
          sqlite3_bind_text(count_stmt, 2, prefix_pattern.c_str(), -1, internal::SqliteTransient());
        }
        int rc = sqlite3_step(count_stmt);
        if (rc == SQLITE_ROW) {
          *out_total_count = sqlite3_column_int(count_stmt, 0);
        } else if (rc != SQLITE_DONE && !is_retry) {
          return false;
        }
      } else if (!is_retry) {
        return false;
      }
    }

    internal::SqliteStmtScope stmt;
    if (sqlite3_prepare_v2(target_db, search_sql, -1, stmt.address(), nullptr) != SQLITE_OK) {
      if (!is_retry) return false;
      SetLastError(sqlite3_errmsg(target_db));
      return true;
    }

    sqlite3_bind_text(stmt, 1, q.c_str(), -1, internal::SqliteTransient());
    sqlite3_bind_int(stmt, 2, limit);
    sqlite3_bind_int(stmt, 3, offset);
    if (has_prefix) {
      sqlite3_bind_text(stmt, 4, prefix_pattern.c_str(), -1, internal::SqliteTransient());
    }

    while (true) {
      int rc = sqlite3_step(stmt);
      if (rc == SQLITE_ROW) {
        SearchResultItem item;
        item.doc_id = sqlite3_column_int64(stmt, 0);
        item.file_name = internal::SafeColumnText(stmt, 1);
        item.file_path = internal::SafeColumnText(stmt, 2);
        item.ext = internal::SafeColumnText(stmt, 3);
        item.file_size = static_cast<uint64_t>(sqlite3_column_int64(stmt, 4));
        item.mtime = sqlite3_column_int64(stmt, 5);
        item.rank = sqlite3_column_double(stmt, 6);
        item.container_path = internal::SafeColumnText(stmt, 7);
        results.push_back(std::move(item));
      } else if (rc == SQLITE_DONE) {
        break;
      } else {
        if (!is_retry) {
          results.clear();
          return false;
        }
        SetLastError(sqlite3_errmsg(target_db));
        break;
      }
    }
    return true;
  };

  if (!execute_search(query, false)) {
    std::string fallback_query = internal::BuildSanitizedFtsQuery(query);
    if (!fallback_query.empty() && fallback_query != query) {
      results.clear();
      if (out_total_count) *out_total_count = 0;
      execute_search(fallback_query, true);
    }
  }

  return results;
}

bool StorageEngine::DoGetDocumentContent(int64_t doc_id, std::string *out_content) {
  ScopedReadConnection read_conn = AcquireReadConnection();
  sqlite3 *target_db = read_conn.get();
  std::unique_lock<std::mutex> fallback_lock;
  if (!target_db) {
    fallback_lock = std::unique_lock<std::mutex>(writer_mutex_);
    target_db = writer_db_;
  }
  return GetDocumentContentOnDb(target_db, doc_id, out_content);
}

bool StorageEngine::GetDocumentContentOnDb(sqlite3 *db, int64_t doc_id, std::string *out_content) {
  if (!out_content) {
    SetLastError("Output pointer is null");
    return false;
  }
  if (!db) {
    SetLastError("Database not open");
    return false;
  }

  const char *sql = "SELECT raw_size, zstd_body FROM doc_contents WHERE doc_id = ?1;";
  internal::SqliteStmtScope stmt;
  if (sqlite3_prepare_v2(db, sql, -1, stmt.address(), nullptr) != SQLITE_OK) {
    SetLastError(sqlite3_errmsg(db));
    return false;
  }

  sqlite3_bind_int64(stmt, 1, doc_id);

  if (sqlite3_step(stmt) != SQLITE_ROW) {
    SetLastError("Document content not found");
    return false;
  }

  const int64_t raw_size_i64 = sqlite3_column_int64(stmt, 0);
  const void *blob_data = sqlite3_column_blob(stmt, 1);
  int blob_bytes = sqlite3_column_bytes(stmt, 1);

  constexpr int64_t kMaxDecompressedDocBytes = 512LL * 1024LL * 1024LL;
  if (raw_size_i64 < 0 || raw_size_i64 > kMaxDecompressedDocBytes) {
    SetLastError("Document content size out of range: " + std::to_string(raw_size_i64));
    out_content->clear();
    return false;
  }

  if (!blob_data || blob_bytes <= 0 || raw_size_i64 == 0) {
    out_content->clear();
    return true;
  }

  const size_t raw_size = static_cast<size_t>(raw_size_i64);
  out_content->resize(raw_size);
  size_t decompressed_size = ZSTD_decompress(&(*out_content)[0], raw_size, blob_data, static_cast<size_t>(blob_bytes));

  if (ZSTD_isError(decompressed_size)) {
    SetLastError("Zstd decompression error: " + std::string(ZSTD_getErrorName(decompressed_size)));
    out_content->clear();
    return false;
  }

  if (decompressed_size != raw_size) {
    LOG_WARN("[StorageEngine] Decompressed size mismatch for doc {}: stored {}, actual {}", doc_id, raw_size,
             decompressed_size);
    out_content->resize(decompressed_size);
  }

  return true;
}

bool StorageEngine::DoGetFileMetadata(int64_t doc_id, uint64_t *out_file_size, int64_t *out_mtime,
                                      int *out_parse_stat) {
  ScopedReadConnection read_conn;
  std::unique_lock<std::mutex> fallback_lock;
  sqlite3 *target_db = AcquireReadTarget(&read_conn, &fallback_lock);
  if (!target_db) {
    return false;
  }

  const char *sql = "SELECT file_size, mtime, parse_stat FROM files WHERE doc_id = ?;";
  internal::SqliteStmtScope stmt;
  if (sqlite3_prepare_v2(target_db, sql, -1, stmt.address(), nullptr) != SQLITE_OK) {
    SetLastError(sqlite3_errmsg(target_db));
    return false;
  }

  sqlite3_bind_int64(stmt, 1, doc_id);
  bool found = false;
  if (sqlite3_step(stmt) == SQLITE_ROW) {
    if (out_file_size) {
      *out_file_size = static_cast<uint64_t>(sqlite3_column_int64(stmt, 0));
    }
    if (out_mtime) {
      *out_mtime = sqlite3_column_int64(stmt, 1);
    }
    if (out_parse_stat) {
      *out_parse_stat = sqlite3_column_int(stmt, 2);
    }
    found = true;
  }
  return found;
}

bool StorageEngine::DoForEachFileMetadata(FileMetaCallback callback) {
  if (!callback) return false;
  ScopedReadConnection read_conn;
  std::unique_lock<std::mutex> fallback_lock;
  sqlite3 *target_db = AcquireReadTarget(&read_conn, &fallback_lock);
  if (!target_db) {
    return false;
  }

  const char *sql =
      "SELECT doc_id, file_name, file_path, ext, file_size, mtime, parse_level, parse_stat, parent_id FROM files;";
  internal::SqliteStmtScope stmt;
  if (sqlite3_prepare_v2(target_db, sql, -1, stmt.address(), nullptr) != SQLITE_OK) {
    SetLastError(sqlite3_errmsg(target_db));
    return false;
  }

  FileMetaRecord r;
  while (sqlite3_step(stmt) == SQLITE_ROW) {
    r.doc_id = sqlite3_column_int64(stmt, 0);
    r.file_name = internal::SafeColumnText(stmt, 1);
    r.file_path = internal::SafeColumnText(stmt, 2);
    r.ext = internal::SafeColumnText(stmt, 3);
    r.file_size = static_cast<uint64_t>(sqlite3_column_int64(stmt, 4));
    r.mtime = sqlite3_column_int64(stmt, 5);
    r.parse_level = sqlite3_column_int(stmt, 6);
    r.parse_stat = sqlite3_column_int(stmt, 7);
    r.parent_id = sqlite3_column_int64(stmt, 8);
    callback(r);
  }
  return true;
}

std::vector<FileMetaRecord> StorageEngine::DoGetAllFilesMetadata() {
  std::vector<FileMetaRecord> results;
  DoForEachFileMetadata([&results](const FileMetaRecord &r) { results.push_back(r); });
  return results;
}

bool StorageEngine::DoGetDocumentParseInfo(int64_t doc_id, common::ParseStatus *out_status, std::string *out_reason) {
  if (out_status) *out_status = common::ParseStatus::kUnknown;
  if (out_reason) out_reason->clear();

  ScopedReadConnection read_conn;
  std::unique_lock<std::mutex> fallback_lock;
  sqlite3 *target_db = AcquireReadTarget(&read_conn, &fallback_lock);
  if (!target_db) {
    return false;
  }

  const char *sql =
      "SELECT f.parse_stat, COALESCE(p.reason, '') "
      "FROM files f "
      "LEFT JOIN parse_issues p ON p.doc_id = f.doc_id "
      "WHERE f.doc_id = ?1;";
  internal::SqliteStmtScope stmt;
  if (sqlite3_prepare_v2(target_db, sql, -1, stmt.address(), nullptr) != SQLITE_OK) {
    SetLastError(sqlite3_errmsg(target_db));
    return false;
  }

  sqlite3_bind_int64(stmt, 1, doc_id);
  if (sqlite3_step(stmt) != SQLITE_ROW) {
    return false;
  }

  if (out_status) {
    *out_status = common::ParseStatusFromInt(sqlite3_column_int(stmt, 0));
  }
  if (out_reason) {
    *out_reason = internal::SafeColumnText(stmt, 1);
  }
  return true;
}

common::ParseStatusSummary StorageEngine::DoGetParseStatusSummary() {
  common::ParseStatusSummary summary;
  ScopedReadConnection read_conn;
  std::unique_lock<std::mutex> fallback_lock;
  sqlite3 *target_db = AcquireReadTarget(&read_conn, &fallback_lock);
  if (!target_db) {
    return summary;
  }

  {
    internal::SqliteStmtScope stmt;
    if (sqlite3_prepare_v2(target_db, "SELECT COUNT(*) FROM files;", -1, stmt.address(), nullptr) == SQLITE_OK) {
      if (sqlite3_step(stmt) == SQLITE_ROW) {
        const int64_t total = sqlite3_column_int64(stmt, 0);
        summary.total_files = total > 0 ? static_cast<uint64_t>(total) : 0;
      }
    }
  }

  {
    internal::SqliteStmtScope stmt;
    if (sqlite3_prepare_v2(target_db, "SELECT status, COUNT(*) FROM parse_issues GROUP BY status;", -1, stmt.address(),
                           nullptr) == SQLITE_OK) {
      while (sqlite3_step(stmt) == SQLITE_ROW) {
        const auto st = common::ParseStatusFromInt(sqlite3_column_int(stmt, 0));
        const int64_t cnt_i64 = sqlite3_column_int64(stmt, 1);
        const uint64_t cnt = cnt_i64 > 0 ? static_cast<uint64_t>(cnt_i64) : 0;
        switch (st) {
          case common::ParseStatus::kEncrypted:
            summary.encrypted_count += cnt;
            break;
          case common::ParseStatus::kTimeout:
            summary.timeout_count += cnt;
            break;
          case common::ParseStatus::kCrashed:
            summary.crashed_count += cnt;
            break;
          case common::ParseStatus::kFailed:
            summary.failed_count += cnt;
            break;
          case common::ParseStatus::kPartialOcr:
            summary.partial_ocr_count += cnt;
            break;
          case common::ParseStatus::kEmptyContent:
            summary.empty_content_count += cnt;
            break;
          default:
            break;
        }
      }
    }
  }

  const uint64_t issues = summary.issue_count();
  summary.ok_count = (summary.total_files >= issues) ? (summary.total_files - issues) : 0;
  return summary;
}

std::vector<common::ParseIssueRecord> StorageEngine::DoGetParseIssues(std::optional<common::ParseStatus> filter_status,
                                                                      size_t limit, size_t offset) {
  std::vector<common::ParseIssueRecord> results;
  if (limit == 0) {
    return results;
  }
  ScopedReadConnection read_conn;
  std::unique_lock<std::mutex> fallback_lock;
  sqlite3 *target_db = AcquireReadTarget(&read_conn, &fallback_lock);
  if (!target_db) {
    return results;
  }

  const char *sql =
      filter_status.has_value()
          ? "SELECT p.doc_id, p.file_name, p.file_path, p.ext, p.file_size, p.mtime, p.status, p.reason, p.updated_at, "
            "COALESCE(ac.container_path, '') AS container_path "
            "FROM parse_issues p "
            "LEFT JOIN files f ON f.doc_id = p.doc_id "
            "LEFT JOIN archive_containers ac ON f.parent_id != 0 AND ac.container_id = f.parent_id "
            "WHERE p.status = ?1 ORDER BY p.updated_at DESC, p.file_path ASC LIMIT ?2 OFFSET ?3;"
          : "SELECT p.doc_id, p.file_name, p.file_path, p.ext, p.file_size, p.mtime, p.status, p.reason, p.updated_at, "
            "COALESCE(ac.container_path, '') AS container_path "
            "FROM parse_issues p "
            "LEFT JOIN files f ON f.doc_id = p.doc_id "
            "LEFT JOIN archive_containers ac ON f.parent_id != 0 AND ac.container_id = f.parent_id "
            "ORDER BY p.updated_at DESC, p.file_path ASC LIMIT ?1 OFFSET ?2;";

  internal::SqliteStmtScope stmt;
  if (sqlite3_prepare_v2(target_db, sql, -1, stmt.address(), nullptr) != SQLITE_OK) {
    SetLastError(sqlite3_errmsg(target_db));
    return results;
  }

  int bind_idx = 1;
  if (filter_status.has_value()) {
    sqlite3_bind_int(stmt, bind_idx++, static_cast<int>(*filter_status));
  }
  sqlite3_bind_int64(stmt, bind_idx++, static_cast<int64_t>(limit));
  sqlite3_bind_int64(stmt, bind_idx++, static_cast<int64_t>(offset));

  while (sqlite3_step(stmt) == SQLITE_ROW) {
    common::ParseIssueRecord rec;
    rec.doc_id = sqlite3_column_int64(stmt, 0);
    rec.file_name = internal::SafeColumnText(stmt, 1);
    rec.file_path = internal::SafeColumnText(stmt, 2);
    rec.ext = internal::SafeColumnText(stmt, 3);
    rec.file_size = static_cast<uint64_t>(sqlite3_column_int64(stmt, 4));
    rec.mtime = sqlite3_column_int64(stmt, 5);
    rec.status = common::ParseStatusFromInt(sqlite3_column_int(stmt, 6));
    rec.reason = internal::SafeColumnText(stmt, 7);
    rec.updated_at = sqlite3_column_int64(stmt, 8);
    rec.container_path = internal::SafeColumnText(stmt, 9);
    results.push_back(std::move(rec));
  }
  return results;
}

bool StorageEngine::DoGetArchiveContainerMeta(int64_t container_id, ArchiveContainerMeta *out_meta) {
  if (out_meta) {
    *out_meta = ArchiveContainerMeta{};
  }
  ScopedReadConnection read_conn;
  std::unique_lock<std::mutex> fallback_lock;
  sqlite3 *target_db = AcquireReadTarget(&read_conn, &fallback_lock);
  if (!target_db) {
    return false;
  }

  const char *sql =
      "SELECT container_id, container_path, file_size, mtime, status, item_count "
      "FROM archive_containers WHERE container_id = ?1;";
  internal::SqliteStmtScope stmt;
  if (sqlite3_prepare_v2(target_db, sql, -1, stmt.address(), nullptr) != SQLITE_OK) {
    SetLastError(sqlite3_errmsg(target_db));
    return false;
  }
  sqlite3_bind_int64(stmt, 1, container_id);
  if (sqlite3_step(stmt) != SQLITE_ROW) {
    return false;
  }
  if (out_meta) {
    out_meta->container_id = sqlite3_column_int64(stmt, 0);
    out_meta->container_path = internal::SafeColumnText(stmt, 1);
    out_meta->file_size = static_cast<uint64_t>(sqlite3_column_int64(stmt, 2));
    out_meta->mtime = sqlite3_column_int64(stmt, 3);
    out_meta->status = sqlite3_column_int(stmt, 4);
    out_meta->item_count = sqlite3_column_int(stmt, 5);
  }
  return true;
}

std::vector<int64_t> StorageEngine::DoGetArchiveChildDocIds(int64_t container_id) {
  std::vector<int64_t> ids;
  ScopedReadConnection read_conn;
  std::unique_lock<std::mutex> fallback_lock;
  sqlite3 *target_db = AcquireReadTarget(&read_conn, &fallback_lock);
  if (!target_db) {
    return ids;
  }

  internal::SqliteStmtScope stmt;
  if (sqlite3_prepare_v2(target_db, "SELECT doc_id FROM files WHERE parent_id = ?1;", -1, stmt.address(), nullptr) !=
      SQLITE_OK) {
    SetLastError(sqlite3_errmsg(target_db));
    return ids;
  }
  sqlite3_bind_int64(stmt, 1, container_id);
  while (sqlite3_step(stmt) == SQLITE_ROW) {
    ids.push_back(sqlite3_column_int64(stmt, 0));
  }
  return ids;
}

std::vector<ArchiveContainerMeta> StorageEngine::DoListArchiveContainers() {
  std::vector<ArchiveContainerMeta> list;
  ScopedReadConnection read_conn;
  std::unique_lock<std::mutex> fallback_lock;
  sqlite3 *target_db = AcquireReadTarget(&read_conn, &fallback_lock);
  if (!target_db) {
    return list;
  }

  const char *sql =
      "SELECT container_id, container_path, file_size, mtime, status, item_count FROM archive_containers;";
  internal::SqliteStmtScope stmt;
  if (sqlite3_prepare_v2(target_db, sql, -1, stmt.address(), nullptr) != SQLITE_OK) {
    SetLastError(sqlite3_errmsg(target_db));
    return list;
  }
  while (sqlite3_step(stmt) == SQLITE_ROW) {
    ArchiveContainerMeta m;
    m.container_id = sqlite3_column_int64(stmt, 0);
    m.container_path = internal::SafeColumnText(stmt, 1);
    m.file_size = static_cast<uint64_t>(sqlite3_column_int64(stmt, 2));
    m.mtime = sqlite3_column_int64(stmt, 3);
    m.status = sqlite3_column_int(stmt, 4);
    m.item_count = sqlite3_column_int(stmt, 5);
    list.push_back(std::move(m));
  }
  return list;
}

std::unordered_map<int64_t, std::string> StorageEngine::DoGetContainerPathsByDocIds(
    const std::vector<int64_t> &doc_ids) {
  std::unordered_map<int64_t, std::string> out;
  if (doc_ids.empty()) {
    return out;
  }
  ScopedReadConnection read_conn;
  std::unique_lock<std::mutex> fallback_lock;
  sqlite3 *target_db = AcquireReadTarget(&read_conn, &fallback_lock);
  if (!target_db) {
    return out;
  }

  constexpr size_t kBatchSize = 500;
  for (size_t offset = 0; offset < doc_ids.size(); offset += kBatchSize) {
    const size_t batch_len = std::min(kBatchSize, doc_ids.size() - offset);
    std::string sql =
        "SELECT f.doc_id, ac.container_path FROM files f "
        "JOIN archive_containers ac ON ac.container_id = f.parent_id "
        "WHERE f.parent_id != 0 AND f.doc_id IN (";
    for (size_t i = 0; i < batch_len; ++i) {
      if (i > 0) sql += ',';
      sql += '?';
    }
    sql += ");";

    internal::SqliteStmtScope stmt;
    if (sqlite3_prepare_v2(target_db, sql.c_str(), -1, stmt.address(), nullptr) != SQLITE_OK) {
      SetLastError(sqlite3_errmsg(target_db));
      return out;
    }
    for (size_t i = 0; i < batch_len; ++i) {
      sqlite3_bind_int64(stmt, static_cast<int>(i + 1), doc_ids[offset + i]);
    }
    while (sqlite3_step(stmt) == SQLITE_ROW) {
      int64_t id = sqlite3_column_int64(stmt, 0);
      std::string path = internal::SafeColumnText(stmt, 1);
      if (!path.empty()) {
        out.emplace(id, std::move(path));
      }
    }
  }
  return out;
}

}  // namespace storage
}  // namespace snowrevery
