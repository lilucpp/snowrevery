// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#ifndef SNOWREVERY_SRC_STORAGE_ISTORAGE_ENGINE_H_
#define SNOWREVERY_SRC_STORAGE_ISTORAGE_ENGINE_H_

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "common/resource_profile.h"
#include "storage/istorage_maintenance.h"
#include "storage/istorage_reader.h"
#include "storage/istorage_writer.h"

struct sqlite3;

namespace snowrevery {
namespace storage {

/**
 * @brief Abstract contract for the storage and retrieval engine.
 *
 * Decouples write transactions (IndexDocument, Delete, Vacuum) from concurrent
 * reader operations (Search, GetContent, GetMetadata) leveraging SQLite WAL mode.
 * Inherits from IDocumentSearchReader, IDocumentIndexWriter, and IStorageMaintenance
 * to fully honor the Interface Segregation Principle (ISP).
 */
class IStorageEngine : public IDocumentSearchReader, public IDocumentIndexWriter, public IStorageMaintenance {
 public:
  IStorageEngine() = default;
  ~IStorageEngine() override = default;

  IStorageEngine(const IStorageEngine &) = delete;
  IStorageEngine &operator=(const IStorageEngine &) = delete;
  IStorageEngine(IStorageEngine &&) = delete;
  IStorageEngine &operator=(IStorageEngine &&) = delete;

  /**
   * @brief Open or create encrypted SQLite database, initialize schemas, and configure connection pool.
   */
  bool Open(const std::string &db_path, const std::string &key, const std::string &dict_dir) {
    return DoOpen(db_path, key, dict_dir);
  }

  /**
   * @brief Close all connections and drain the reader connection pool.
   */
  void Close() { DoClose(); }

  /**
   * @brief Check whether database engine is open and active.
   */
  [[nodiscard]] bool is_open() const { return DoIsOpen(); }

  /**
   * @brief Begin an explicit write transaction (uses BEGIN IMMEDIATE to claim write lock instantly).
   */
  bool BeginTransaction() override { return DoBeginTransaction(); }

  /**
   * @brief Commit the current write transaction.
   */
  bool CommitTransaction() override { return DoCommitTransaction(); }

  /**
   * @brief Rollback the current write transaction.
   */
  bool RollbackTransaction() override { return DoRollbackTransaction(); }

  /**
   * @brief Check whether an explicit transaction is currently active.
   */
  [[nodiscard]] bool IsInTransaction() const override { return DoIsInTransaction(); }

  /**
   * @brief Get count of uncommitted indexed documents in current transaction.
   */
  [[nodiscard]] size_t GetUncommittedCount() const override { return DoGetUncommittedCount(); }

  /**
   * @brief Compact and merge FTS5 index segments.
   */
  bool OptimizeFtsIndex() override { return DoOptimizeFtsIndex(); }

  /**
   * @brief Toggle bulk mode for high-throughput batch operations.
   */
  bool SetBulkMode(bool enable) override { return DoSetBulkMode(enable); }

  /**
   * @brief Apply a resource tuning profile at startup or runtime.
   */
  void SetResourceProfile(common::ResourceProfile profile) override { DoSetResourceProfile(profile); }

  /**
   * @brief Checkpoint and truncate the WAL file back into the main database.
   */
  bool CheckpointWal() override { return DoCheckpointWal(); }

  /**
   * @brief Query current database page metrics, freelist count, and fragmentation ratio.
   */
  bool GetFragmentation(StorageFragmentation *out_frag) override { return DoGetFragmentation(out_frag); }

  /**
   * @brief Incrementally reclaim up to N free pages directly to the OS without full rewrite.
   */
  bool IncrementalVacuum(int pages = 500) override { return DoIncrementalVacuum(pages); }

  /**
   * @brief Rebuild and shrink entire database file to reclaim 100% free space.
   */
  bool Vacuum() override { return DoVacuum(); }

  /**
   * @brief Index or re-index a single document (Write channel) using structured entry.
   */
  bool IndexDocument(const DocumentIndexEntry &entry) override { return DoIndexDocument(entry); }

  /**
   * @brief Backward-compatible overload for legacy multi-argument invocation.
   */
  bool IndexDocument(int64_t doc_id, const std::string &file_path, const std::string &file_name, const std::string &ext,
                     uint64_t file_size, int64_t mtime, int parse_level, const std::string &utf8_content,
                     int parse_stat = static_cast<int>(common::ParseStatus::kOk),
                     const std::string &error_reason = "") {
    DocumentIndexEntry entry;
    entry.doc_id = doc_id;
    entry.file_path = file_path;
    entry.file_name = file_name;
    entry.ext = ext;
    entry.file_size = file_size;
    entry.mtime = mtime;
    entry.parse_level = parse_level;
    entry.utf8_content = utf8_content;
    entry.parse_stat = parse_stat;
    entry.error_reason = error_reason;
    return DoIndexDocument(entry);
  }

  /**
   * @brief Delete document from metadata, content, and FTS5 index (Write channel).
   */
  bool DeleteDocument(int64_t doc_id) override { return DoDeleteDocument(doc_id); }

  /**
   * @brief Delete multiple documents from metadata, content, and FTS5 index in one batch transaction.
   */
  bool DeleteDocumentsBatch(const std::vector<int64_t> &doc_ids) override { return DoDeleteDocumentsBatch(doc_ids); }

  /**
   * @brief Persist a runtime metadata flag/value in the database (Write channel).
   */
  bool SetMetaValue(const std::string &key, const std::string &value) override { return DoSetMetaValue(key, value); }

  /**
   * @brief Query a persisted metadata value by key (Read channel).
   */
  bool GetMetaValue(const std::string &key, std::string *out_value) override { return DoGetMetaValue(key, out_value); }

  /**
   * @brief Cascade delete all files under a directory prefix (Write channel).
   */
  int64_t DeleteDirectory(const std::string &dir_path, std::vector<int64_t> *out_deleted_doc_ids = nullptr) override {
    return DoDeleteDirectory(dir_path, out_deleted_doc_ids);
  }

  bool UpsertArchiveContainer(const ArchiveContainerMeta &meta) override {
    return DoUpsertArchiveContainer(meta);
  }

  bool DeleteArchiveContainer(int64_t container_id, std::vector<int64_t> *out_deleted_doc_ids = nullptr) override {
    return DoDeleteArchiveContainer(container_id, out_deleted_doc_ids);
  }

  /**
   * @brief Clear all indexed files, contents, and FTS tables to prepare for rebuild (Write channel).
   */
  bool ClearAll() override { return DoClearAll(); }

  /**
   * @brief Perform full-text search against fts_docs (Read channel via ReaderConnectionPool).
   */
  std::vector<SearchResultItem> Search(const std::string &query, int limit = 50, int offset = 0,
                                       const std::string &path_prefix = "", int *out_total_count = nullptr) override {
    return DoSearch(query, limit, offset, path_prefix, out_total_count);
  }

  /**
   * @brief Decompress and fetch original UTF-8 content from doc_contents (Read channel).
   */
  bool GetDocumentContent(int64_t doc_id, std::string *out_content) override {
    return DoGetDocumentContent(doc_id, out_content);
  }

  /**
   * @brief Retrieve metadata for incremental check (Read channel).
   */
  bool GetFileMetadata(int64_t doc_id, uint64_t *out_file_size, int64_t *out_mtime,
                       int *out_parse_stat = nullptr) override {
    return DoGetFileMetadata(doc_id, out_file_size, out_mtime, out_parse_stat);
  }

  bool GetDocumentParseInfo(int64_t doc_id, common::ParseStatus *out_status, std::string *out_reason) override {
    return DoGetDocumentParseInfo(doc_id, out_status, out_reason);
  }

  /**
   * @brief Retrieve all indexed files metadata for rapid cold-restart (Read channel).
   */
  std::vector<FileMetaRecord> GetAllFilesMetadata() override { return DoGetAllFilesMetadata(); }

  /**
   * @brief Stream all indexed files metadata for O(1) memory cold-restart (Read channel).
   */
  bool ForEachFileMetadata(FileMetaCallback callback) override { return DoForEachFileMetadata(std::move(callback)); }

  common::ParseStatusSummary GetParseStatusSummary() override { return DoGetParseStatusSummary(); }

  std::vector<common::ParseIssueRecord> GetParseIssues(
      std::optional<common::ParseStatus> filter_status = std::nullopt, size_t limit = 500, size_t offset = 0) override {
    return DoGetParseIssues(filter_status, limit, offset);
  }

  bool GetArchiveContainerMeta(int64_t container_id, ArchiveContainerMeta *out_meta) override {
    return DoGetArchiveContainerMeta(container_id, out_meta);
  }

  std::vector<int64_t> GetArchiveChildDocIds(int64_t container_id) override {
    return DoGetArchiveChildDocIds(container_id);
  }

  std::vector<ArchiveContainerMeta> ListArchiveContainers() override { return DoListArchiveContainers(); }

  std::unordered_map<int64_t, std::string> GetContainerPathsByDocIds(
      const std::vector<int64_t> &doc_ids) override {
    return DoGetContainerPathsByDocIds(doc_ids);
  }

  /**
   * @brief Acquire a dedicated read-only connection handle from the pool (Zero-lock read lease).
   */
  ScopedReadConnection AcquireReadConnection() override { return DoAcquireReadConnection(); }

  /**
   * @brief Atomically rekey the database to a new encryption key using SQLite3MC.
   *
   * @param new_key New encryption key to apply
   * @return true on success, false on failure (reverts to previous key)
   */
  bool Rekey(const std::string &new_key) { return DoRekey(new_key); }

  /**
   * @brief Get low-level error message from SQLite.
   */
  [[nodiscard]] std::string GetLastError() const { return DoGetLastError(); }

 protected:
  virtual bool DoOpen(const std::string &db_path, const std::string &key, const std::string &dict_dir) = 0;
  virtual void DoClose() = 0;
  [[nodiscard]] virtual bool DoIsOpen() const = 0;

  virtual bool DoBeginTransaction() = 0;
  virtual bool DoCommitTransaction() = 0;
  virtual bool DoRollbackTransaction() = 0;
  [[nodiscard]] virtual bool DoIsInTransaction() const = 0;
  [[nodiscard]] virtual size_t DoGetUncommittedCount() const = 0;

  virtual bool DoOptimizeFtsIndex() = 0;
  virtual bool DoSetBulkMode(bool enable) = 0;
  virtual void DoSetResourceProfile(common::ResourceProfile /*profile*/) {}
  virtual bool DoCheckpointWal() = 0;
  virtual bool DoGetFragmentation(StorageFragmentation *out_frag) = 0;
  virtual bool DoIncrementalVacuum(int pages) = 0;
  virtual bool DoVacuum() = 0;

  virtual bool DoIndexDocument(const DocumentIndexEntry &entry) = 0;
  virtual bool DoDeleteDocument(int64_t doc_id) = 0;
  virtual bool DoDeleteDocumentsBatch(const std::vector<int64_t> &doc_ids) {
    bool all_ok = true;
    for (int64_t id : doc_ids) {
      if (!DoDeleteDocument(id)) all_ok = false;
    }
    return all_ok;
  }
  virtual int64_t DoDeleteDirectory(const std::string &dir_path, std::vector<int64_t> *out_deleted_doc_ids) = 0;
  virtual bool DoUpsertArchiveContainer(const ArchiveContainerMeta & /*meta*/) { return false; }
  virtual bool DoDeleteArchiveContainer(int64_t /*container_id*/,
                                        std::vector<int64_t> * /*out_deleted_doc_ids*/) {
    return false;
  }
  virtual bool DoClearAll() = 0;
  virtual bool DoSetMetaValue(const std::string & /*key*/, const std::string & /*value*/) { return false; }
  virtual bool DoGetMetaValue(const std::string & /*key*/, std::string * /*out_value*/) { return false; }

  virtual std::vector<SearchResultItem> DoSearch(const std::string &query, int limit, int offset,
                                                 const std::string &path_prefix, int *out_total_count) = 0;
  virtual bool DoGetDocumentContent(int64_t doc_id, std::string *out_content) = 0;
  virtual bool DoGetFileMetadata(int64_t doc_id, uint64_t *out_file_size, int64_t *out_mtime, int *out_parse_stat) = 0;
  virtual bool DoGetDocumentParseInfo(int64_t doc_id, common::ParseStatus *out_status, std::string *out_reason) {
    int parse_stat = 0;
    if (!DoGetFileMetadata(doc_id, nullptr, nullptr, &parse_stat)) {
      if (out_status) *out_status = common::ParseStatus::kUnknown;
      if (out_reason) out_reason->clear();
      return false;
    }
    if (out_status) *out_status = common::ParseStatusFromInt(parse_stat);
    if (out_reason) out_reason->clear();
    return true;
  }
  virtual std::vector<FileMetaRecord> DoGetAllFilesMetadata() = 0;
  virtual bool DoForEachFileMetadata(FileMetaCallback callback) {
    if (!callback) return false;
    auto files = DoGetAllFilesMetadata();
    for (const auto &f : files) {
      callback(f);
    }
    return true;
  }
  virtual ScopedReadConnection DoAcquireReadConnection() = 0;
  virtual common::ParseStatusSummary DoGetParseStatusSummary() { return {}; }
  virtual std::vector<common::ParseIssueRecord> DoGetParseIssues(std::optional<common::ParseStatus> /*filter_status*/,
                                                                 size_t /*limit*/, size_t /*offset*/) {
    return {};
  }
  virtual bool DoGetArchiveContainerMeta(int64_t /*container_id*/, ArchiveContainerMeta * /*out_meta*/) {
    return false;
  }
  virtual std::vector<int64_t> DoGetArchiveChildDocIds(int64_t /*container_id*/) { return {}; }
  virtual std::vector<ArchiveContainerMeta> DoListArchiveContainers() { return {}; }
  virtual std::unordered_map<int64_t, std::string> DoGetContainerPathsByDocIds(
      const std::vector<int64_t> & /*doc_ids*/) {
    return {};
  }
  virtual bool DoRekey(const std::string &new_key) = 0;
  [[nodiscard]] virtual std::string DoGetLastError() const = 0;
};

/**
 * @brief RAII transaction guard for IStorageEngine.
 *
 * Enforces transaction safety following SQLiteCpp conventions:
 * - Begins transaction upon creation.
 * - If Commit() is not explicitly invoked before destruction, RollbackTransaction() is executed.
 */
class TransactionGuard {
 public:
  explicit TransactionGuard(IStorageEngine &engine) : engine_(engine), active_(false), committed_(false) {
    active_ = engine_.BeginTransaction();
  }

  ~TransactionGuard() {
    if (active_ && !committed_) {
      engine_.RollbackTransaction();
    }
  }

  TransactionGuard(const TransactionGuard &) = delete;
  TransactionGuard &operator=(const TransactionGuard &) = delete;
  TransactionGuard(TransactionGuard &&) = delete;
  TransactionGuard &operator=(TransactionGuard &&) = delete;

  [[nodiscard]] bool IsActive() const { return active_; }

  bool Commit() {
    if (active_ && !committed_) {
      committed_ = engine_.CommitTransaction();
      return committed_;
    }
    return false;
  }

  void Rollback() {
    if (active_ && !committed_) {
      engine_.RollbackTransaction();
      active_ = false;
    }
  }

 private:
  IStorageEngine &engine_;
  bool active_{false};
  bool committed_{false};
};

}  // namespace storage
}  // namespace snowrevery

#endif  // SNOWREVERY_SRC_STORAGE_ISTORAGE_ENGINE_H_
