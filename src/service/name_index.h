#ifndef SNOWREVERY_SRC_SERVICE_NAME_INDEX_H_
#define SNOWREVERY_SRC_SERVICE_NAME_INDEX_H_

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace snowrevery {
namespace service {

struct NameRecord {
  int64_t doc_id = 0;
  std::string file_name;
  std::string file_path;
  std::string ext;
  uint64_t file_size = 0;
  int64_t mtime = 0;
};

struct NameMatchResult {
  int64_t doc_id = 0;
  std::string file_name;
  std::string file_path;
  std::string container_path;  // Populated at query time for archive child entries
  std::string ext;
  uint64_t file_size = 0;
  int64_t mtime = 0;
  double score = 0.0;
};

struct IndexedFileSummary {
  int64_t doc_id = 0;
  std::string file_path;
  std::string ext;
  uint64_t file_size = 0;
};

class NameIndex {
 public:
  NameIndex();
  ~NameIndex();

  // Disallow copy and assign
  NameIndex(const NameIndex &) = delete;
  NameIndex &operator=(const NameIndex &) = delete;

  /**
   * @brief Insert or update a file record in the in-memory filename index.
   */
  void Upsert(const NameRecord &record);

  /**
   * @brief Remove a file record by doc_id.
   */
  void Remove(int64_t doc_id);

  /**
   * @brief Remove a file record by file path.
   */
  void RemoveByPath(const std::string &file_path);

  /**
   * @brief Remove multiple file records by doc_ids in batch.
   */
  void RemoveBatch(const std::vector<int64_t> &doc_ids);

  /**
   * @brief Remove all file records matching a directory prefix.
   */
  void RemoveDirectoryPrefix(const std::string &dir_prefix);

  /**
   * @brief Retrieve metadata (file_size, mtime) for rapid in-memory incremental check.
   */
  bool GetMetadata(int64_t doc_id, uint64_t *out_file_size, int64_t *out_mtime) const;

  /**
   * @brief Instantaneous search by filename query with optional path scope filtering.
   *
   * @param query Search query keyword or pattern
   * @param limit Maximum results to return
   * @param offset Result pagination offset
   * @param path_prefix Optional path filter: only return hits located under this path
   * @param out_total_count Optional pointer to receive total number of matching documents
   * @return std::vector<NameMatchResult> Ranked results
   */
  std::vector<NameMatchResult> Search(const std::string &query, int limit = 50, int offset = 0,
                                      const std::string &path_prefix = "", int *out_total_count = nullptr) const;

  /**
   * @brief Get total number of indexed files in memory.
   */
  size_t size() const;

  /**
   * @brief Clear all records.
   */
  void Clear();

  /**
   * @brief Estimate live heap memory (in bytes) consumed by internal index structures.
   */
  size_t ApproximateMemoryUsage() const;

  /**
   * @brief Snapshot lightweight summaries of all active indexed files for rule pruning or reconciliation.
   */
  std::vector<IndexedFileSummary> SnapshotFileSummaries() const;

  /**
   * @brief Check whether the given path matches an indexed file or an indexed directory subtree.
   */
  bool ContainsPathOrPrefix(const std::string &path) const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace service
}  // namespace snowrevery

#endif  // SNOWREVERY_SRC_SERVICE_NAME_INDEX_H_
