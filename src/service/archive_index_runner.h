// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#ifndef SNOWREVERY_SRC_SERVICE_ARCHIVE_INDEX_RUNNER_H_
#define SNOWREVERY_SRC_SERVICE_ARCHIVE_INDEX_RUNNER_H_

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

#include "common/parse_status.h"
#include "service/async_write_queue.h"
#include "service/index_config.h"
#include "service/name_index.h"
#include "service/worker_guard.h"
#include "storage/istorage_engine.h"

namespace snowrevery::service {

/**
 * @brief Host callbacks bridging ArchiveIndexRunner back to IndexOrchestrator state
 *        (persisted task finalization, stats counters, and failed-file cache).
 */
struct ArchiveRunnerHooks {
  std::function<int64_t(const std::string &path)> generate_doc_id;
  std::function<std::string(const std::string &path)> normalize_path;
  std::function<uint32_t(const std::string &ext)> compute_timeout_ms;
  std::function<void(const std::string &dir_path)> purge_failed_under;
  std::function<void(const std::string &norm_path)> clear_failed_file;
  std::function<void(const std::string &norm_path, uint64_t file_size, int64_t mtime, const std::string &reason)>
      record_failed_file;
  std::function<void(common::ParseStatus st)> record_container_issue_stats;
  std::function<void()> record_container_indexed_stats;
  std::function<void(int64_t doc_id, const std::string &file_path, const std::string &file_name, const std::string &ext,
                     uint64_t file_size, int64_t file_mtime, std::string content, int parse_stat,
                     std::string error_reason, int64_t parent_id, int parse_level)>
      persist_file;
  std::function<bool(int64_t doc_id, int64_t parent_id, int parse_level, const std::string &file_path,
                     const std::string &file_name, const std::string &ext, uint64_t file_size, int64_t file_mtime,
                     bool exec_ok, ParseTaskResult *res, double parse_cost_ms,
                     std::chrono::high_resolution_clock::time_point start_time)>
      finalize_leaf;
};

struct ArchiveRunnerContext {
  std::shared_ptr<IndexConfig> config;
  std::shared_ptr<WorkerGuard> worker_guard;
  std::shared_ptr<storage::IStorageEngine> storage_engine;
  std::shared_ptr<NameIndex> name_index;
  std::shared_ptr<AsyncWriteQueue> write_queue;
  const std::atomic<bool> *cancel_scan = nullptr;
  const std::atomic<bool> *bg_stopping = nullptr;
  const std::atomic<bool> *force_archive_rescan = nullptr;
  ArchiveRunnerHooks hooks;
};

struct ArchiveContainerRequest {
  std::string file_path;
  std::string filename;
  std::string ext;
  uint64_t file_size = 0;
  int64_t file_mtime = 0;
  bool force_reindex = false;
};

/**
 * @brief Encapsulates streaming archive extraction (1-slot Unpacker), bounded leaf
 *        backpressure queueing, worker-pool dispatch, and container lifecycle accounting.
 */
class ArchiveIndexRunner {
 public:
  ArchiveIndexRunner() = default;
  ~ArchiveIndexRunner() = default;

  ArchiveIndexRunner(const ArchiveIndexRunner &) = delete;
  ArchiveIndexRunner &operator=(const ArchiveIndexRunner &) = delete;

  bool IndexContainer(const ArchiveRunnerContext &ctx, const ArchiveContainerRequest &req);

 private:
  // Serializes archive container indexing so at most one archive uses the 1-slot Unpacker at a time.
  std::mutex process_mutex_;
};

}  // namespace snowrevery::service

#endif  // SNOWREVERY_SRC_SERVICE_ARCHIVE_INDEX_RUNNER_H_
