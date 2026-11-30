// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#ifndef SNOWREVERY_SRC_STORAGE_ISTORAGE_WRITER_H_
#define SNOWREVERY_SRC_STORAGE_ISTORAGE_WRITER_H_

#include <cstdint>
#include <string>
#include <vector>

#include "common/parse_status.h"

namespace snowrevery {
namespace storage {

struct ArchiveContainerMeta;

struct DocumentIndexEntry {
  int64_t doc_id = 0;
  int64_t parent_id = 0;  // 0 for regular/container files; container_id for archive children
  std::string file_path;
  std::string file_name;
  std::string ext;
  uint64_t file_size = 0;
  int64_t mtime = 0;
  int parse_level = 0;
  std::string utf8_content;
  int parse_stat = static_cast<int>(common::ParseStatus::kOk);
  std::string error_reason;
};

/**
 * @brief Narrow role interface for document indexing and write operations (ISP / CQRS write channel).
 */
class IDocumentIndexWriter {
 public:
  virtual ~IDocumentIndexWriter() = default;

  virtual bool BeginTransaction() = 0;
  virtual bool CommitTransaction() = 0;
  virtual bool RollbackTransaction() = 0;
  [[nodiscard]] virtual bool IsInTransaction() const = 0;
  [[nodiscard]] virtual size_t GetUncommittedCount() const = 0;

  virtual bool IndexDocument(const DocumentIndexEntry &entry) = 0;
  virtual bool DeleteDocument(int64_t doc_id) = 0;
  virtual bool DeleteDocumentsBatch(const std::vector<int64_t> &doc_ids) = 0;
  virtual int64_t DeleteDirectory(const std::string &dir_path, std::vector<int64_t> *out_deleted_doc_ids = nullptr) = 0;
  virtual bool UpsertArchiveContainer(const ArchiveContainerMeta & /*meta*/) { return false; }
  virtual bool DeleteArchiveContainer(int64_t /*container_id*/,
                                      std::vector<int64_t> * /*out_deleted_doc_ids*/ = nullptr) {
    return false;
  }
  virtual bool ClearAll() = 0;
  virtual bool SetMetaValue(const std::string &key, const std::string &value) = 0;
};

}  // namespace storage
}  // namespace snowrevery

#endif  // SNOWREVERY_SRC_STORAGE_ISTORAGE_WRITER_H_
