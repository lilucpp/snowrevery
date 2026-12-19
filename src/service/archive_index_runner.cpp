// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#include "service/archive_index_runner.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "common/format_categories.h"
#include "common/logger.h"

namespace snowrevery::service {

namespace {

constexpr size_t kMaxArchiveLeafQueueBytes = 64ULL * 1024ULL * 1024ULL;
constexpr size_t kMinArchivePoolSize = 1;
constexpr size_t kMaxArchivePoolSize = 8;
constexpr size_t kMaxArchiveInFlightCap = 6;
constexpr uint32_t kDefaultArchiveLeafTimeoutMs = 60000;

struct ArchiveStreamOutcome {
  bool extract_ok = false;
  ArchiveExtractResult extract_res;
  int item_count = 0;
  bool aborted_by_cancel = false;
  bool saw_top_issue = false;
  common::ParseStatus top_status = common::ParseStatus::kOk;
  std::string top_reason;
};

class ArchiveLeafQueue {
 public:
  ArchiveLeafQueue(size_t max_in_flight, const std::atomic<bool> *cancel_scan, const std::atomic<bool> *bg_stopping)
      : max_in_flight_(max_in_flight), cancel_scan_(cancel_scan), bg_stopping_(bg_stopping) {}

  bool IsStopping() const {
    return (cancel_scan_ != nullptr && cancel_scan_->load(std::memory_order_acquire)) ||
           (bg_stopping_ != nullptr && bg_stopping_->load(std::memory_order_acquire));
  }

  bool Push(ArchiveStreamItem &&item) {
    const size_t item_bytes = item.raw_bytes.size();
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait(lock, [&]() {
      return closed_ ||
             (queue_.size() < max_in_flight_ &&
              (queue_.empty() || queued_bytes_ + item_bytes <= kMaxArchiveLeafQueueBytes)) ||
             IsStopping();
    });
    if (closed_ || IsStopping()) {
      return false;
    }
    queued_bytes_ += item_bytes;
    queue_.push_back(std::move(item));
    lock.unlock();
    cv_.notify_one();
    return true;
  }

  bool Pop(ArchiveStreamItem *out_item) {
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait(lock, [&]() { return closed_ || !queue_.empty(); });
    if (queue_.empty()) {
      return false;
    }
    *out_item = std::move(queue_.front());
    const size_t item_bytes = out_item->raw_bytes.size();
    queued_bytes_ = (queued_bytes_ >= item_bytes) ? (queued_bytes_ - item_bytes) : 0;
    queue_.pop_front();
    lock.unlock();
    cv_.notify_all();
    return true;
  }

  void Close() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      closed_ = true;
    }
    cv_.notify_all();
  }

 private:
  size_t max_in_flight_;
  const std::atomic<bool> *cancel_scan_;
  const std::atomic<bool> *bg_stopping_;
  std::mutex mutex_;
  std::condition_variable cv_;
  std::deque<ArchiveStreamItem> queue_;
  size_t queued_bytes_ = 0;
  bool closed_ = false;
};

void CleanupExistingChildren(const ArchiveRunnerContext &ctx, int64_t container_id, const std::string &container_path,
                             bool force_pause) {
  if (!ctx.storage_engine) {
    return;
  }
  if (!force_pause && ctx.storage_engine->GetArchiveChildDocIds(container_id).empty()) {
    return;
  }
  if (ctx.write_queue) {
    ctx.write_queue->Pause();
  }
  std::vector<int64_t> deleted_ids;
  ctx.storage_engine->DeleteArchiveContainer(container_id, &deleted_ids);
  if (ctx.name_index && !deleted_ids.empty()) {
    ctx.name_index->RemoveBatch(deleted_ids);
  }
  if (ctx.hooks.purge_failed_under) {
    ctx.hooks.purge_failed_under(container_path);
  }
  if (ctx.write_queue) {
    ctx.write_queue->Resume();
  }
}

void RunLeafWorker(const ArchiveRunnerContext &ctx, int64_t container_id, int64_t container_mtime,
                   ArchiveLeafQueue *leaf_queue, std::atomic<int> *item_count) {
  ArchiveStreamItem item;
  while (leaf_queue->Pop(&item)) {
    const auto leaf_start = std::chrono::high_resolution_clock::now();
    const int64_t leaf_doc_id = ctx.hooks.generate_doc_id(item.virtual_path);
    const int64_t leaf_mtime = item.entry_mtime > 0 ? item.entry_mtime : container_mtime;
    auto bytes_ptr = std::make_shared<const std::string>(std::move(item.raw_bytes));
    const uint64_t leaf_size = item.entry_size > 0 ? item.entry_size : bytes_ptr->size();

    const uint32_t timeout_ms =
        ctx.hooks.compute_timeout_ms ? ctx.hooks.compute_timeout_ms(item.ext) : kDefaultArchiveLeafTimeoutMs;
    const ParseTask task{leaf_doc_id, item.virtual_path, item.ext, 1, timeout_ms, std::move(bytes_ptr)};
    ParseTaskResult res;
    const auto parse_start = std::chrono::high_resolution_clock::now();
    const bool ok = ctx.worker_guard->ExecuteTask(task, &res);
    const auto parse_end = std::chrono::high_resolution_clock::now();
    const double parse_cost_ms = std::chrono::duration<double, std::milli>(parse_end - parse_start).count();

    ctx.hooks.finalize_leaf(leaf_doc_id, container_id, /*parse_level=*/1, item.virtual_path, item.file_name, item.ext,
                            leaf_size, leaf_mtime, ok, &res, parse_cost_ms, leaf_start);
    item_count->fetch_add(1, std::memory_order_relaxed);
  }
}

bool HandleNonDataEvent(const ArchiveRunnerContext &ctx, int64_t container_id, const std::string &norm_archive_path,
                        int64_t container_mtime, const ArchiveStreamItem &item, std::mutex *issue_mutex,
                        ArchiveStreamOutcome *outcome, std::atomic<int> *item_count) {
  if (item.event == ArchiveStreamEvent::kSkippedTooLarge) {
    LOG_INFO("[IndexOrchestrator] Skipping oversized archive entry '{}' ({} bytes > max_file_size {} bytes): {}",
             item.virtual_path, item.entry_size, ctx.config->max_file_size(), item.message);
    return true;
  }

  const common::ParseStatus st =
      (item.event == ArchiveStreamEvent::kEncrypted) ? common::ParseStatus::kEncrypted : common::ParseStatus::kFailed;
  if (ctx.hooks.normalize_path(item.virtual_path) == norm_archive_path) {
    std::lock_guard<std::mutex> lock(*issue_mutex);
    outcome->saw_top_issue = true;
    outcome->top_status = st;
    outcome->top_reason = item.message;
    return true;
  }

  if (ctx.hooks.record_container_issue_stats) {
    ctx.hooks.record_container_issue_stats(st);
  }
  const int64_t child_id = ctx.hooks.generate_doc_id(item.virtual_path);
  const int64_t child_mtime = item.entry_mtime > 0 ? item.entry_mtime : container_mtime;
  ctx.hooks.persist_file(child_id, item.virtual_path, item.file_name, item.ext, item.entry_size, child_mtime, "",
                         static_cast<int>(st), item.message, container_id, /*parse_level=*/1);
  item_count->fetch_add(1, std::memory_order_relaxed);
  return true;
}

ArchiveExtractTask BuildExtractTask(const ArchiveRunnerContext &ctx, const std::string &file_path) {
  ArchiveExtractTask extract_task;
  extract_task.archive_path = file_path;
  extract_task.max_entry_bytes = ctx.config->max_file_size();
  extract_task.idle_heartbeat_timeout_ms = ctx.worker_guard->timeout_ms();
  for (const auto &supported_ext : ctx.config->GetSupportedExtensions()) {
    if (!common::IsSupportedArchiveExtension(supported_ext) || common::IsOptionalArchiveExtension(supported_ext)) {
      extract_task.enabled_exts.push_back(supported_ext);
    }
  }
  return extract_task;
}

ArchiveStreamOutcome ProcessStreamWithPool(const ArchiveRunnerContext &ctx, int64_t container_id,
                                           const std::string &norm_archive_path, const ArchiveContainerRequest &req) {
  ArchiveStreamOutcome outcome;
  const ArchiveExtractTask extract_task = BuildExtractTask(ctx, req.file_path);

  const size_t pool_size =
      std::clamp<size_t>(ctx.worker_guard->worker_count(), kMinArchivePoolSize, kMaxArchivePoolSize);
  const size_t max_in_flight = std::min<size_t>(pool_size * 2, kMaxArchiveInFlightCap);
  ArchiveLeafQueue leaf_queue(max_in_flight, ctx.cancel_scan, ctx.bg_stopping);
  std::atomic<int> item_count{0};
  std::atomic<bool> aborted{false};
  std::mutex issue_mutex;

  std::once_flag start_pool_once;
  std::vector<std::thread> parse_threads;
  struct ScopedPoolJoinGuard {
    ArchiveLeafQueue *queue;
    std::vector<std::thread> *threads;
    ~ScopedPoolJoinGuard() {
      if (queue != nullptr) {
        queue->Close();
      }
      if (threads != nullptr) {
        for (auto &t : *threads) {
          if (t.joinable()) {
            t.join();
          }
        }
      }
    }
    ScopedPoolJoinGuard(const ScopedPoolJoinGuard &) = delete;
    ScopedPoolJoinGuard &operator=(const ScopedPoolJoinGuard &) = delete;
  };
  const ScopedPoolJoinGuard pool_guard{&leaf_queue, &parse_threads};

  auto ensure_pool_started = [&]() {
    std::call_once(start_pool_once, [&]() {
      parse_threads.reserve(pool_size);
      for (size_t i = 0; i < pool_size; ++i) {
        parse_threads.emplace_back(RunLeafWorker, std::cref(ctx), container_id, req.file_mtime, &leaf_queue,
                                   &item_count);
      }
    });
  };

  outcome.extract_ok = ctx.worker_guard->ExecuteArchiveStream(
      extract_task,
      [&](ArchiveStreamItem &&item) -> bool {
        if (leaf_queue.IsStopping()) {
          aborted.store(true, std::memory_order_release);
          return false;
        }
        if (item.event != ArchiveStreamEvent::kData) {
          return HandleNonDataEvent(ctx, container_id, norm_archive_path, req.file_mtime, item, &issue_mutex, &outcome,
                                    &item_count);
        }

        const uint64_t effective_size = item.entry_size > 0 ? item.entry_size : item.raw_bytes.size();
        if (effective_size > ctx.config->max_file_size() ||
            !ctx.config->ShouldIndex(item.virtual_path, item.ext, effective_size)) {
          return true;
        }

        ensure_pool_started();
        if (!leaf_queue.Push(std::move(item))) {
          aborted.store(true, std::memory_order_release);
          return false;
        }
        return true;
      },
      &outcome.extract_res);

  leaf_queue.Close();
  for (auto &t : parse_threads) {
    if (t.joinable()) {
      t.join();
    }
  }

  outcome.aborted_by_cancel = aborted.load(std::memory_order_acquire) || leaf_queue.IsStopping();
  outcome.item_count = item_count.load(std::memory_order_relaxed);
  return outcome;
}

void PersistContainerMeta(const ArchiveRunnerContext &ctx, int64_t container_id, const std::string &norm_archive_path,
                          const ArchiveContainerRequest &req, int item_count, common::ParseStatus status_to_save) {
  storage::ArchiveContainerMeta meta;
  meta.container_id = container_id;
  meta.container_path = norm_archive_path;
  meta.file_size = req.file_size;
  meta.mtime = req.file_mtime;
  meta.status = static_cast<int>(status_to_save);
  meta.item_count = item_count;

  if (ctx.write_queue && ctx.write_queue->is_running()) {
    WriteOp op;
    op.type = WriteOpType::kUpsertArchiveContainer;
    op.doc_id = meta.container_id;
    op.file_path = meta.container_path;
    op.file_size = meta.file_size;
    op.mtime = meta.mtime;
    op.parse_stat = meta.status;
    op.parse_level = meta.item_count;
    if (ctx.write_queue->Enqueue(&op)) {
      return;
    }
  }
  if (ctx.storage_engine) {
    ctx.storage_engine->UpsertArchiveContainer(meta);
  }
}

common::ParseStatus ResolveContainerStatus(const ArchiveStreamOutcome &outcome, std::string *out_err) {
  if (outcome.saw_top_issue) {
    *out_err = outcome.top_reason;
    return outcome.top_status;
  }
  *out_err = outcome.extract_res.error_message;
  if (outcome.extract_ok && outcome.extract_res.status == TaskStatus::kSuccess) {
    return common::ParseStatus::kOk;
  }
  switch (outcome.extract_res.status) {
    case TaskStatus::kEncrypted:
      return common::ParseStatus::kEncrypted;
    case TaskStatus::kTimeout:
      return common::ParseStatus::kTimeout;
    case TaskStatus::kCrashed:
      return common::ParseStatus::kCrashed;
    default:
      return common::ParseStatus::kFailed;
  }
}

bool RecordContainerOutcome(const ArchiveRunnerContext &ctx, int64_t container_id, const std::string &norm_archive_path,
                            const ArchiveContainerRequest &req, const ArchiveStreamOutcome &outcome) {
  if (outcome.aborted_by_cancel) {
    // Do not record kOk when aborted mid-archive; status kUnknown forces a full re-scan next time
    // while retaining the container row so SweepOfflineDeletedFiles does not prune already-flushed children.
    PersistContainerMeta(ctx, container_id, norm_archive_path, req, outcome.item_count, common::ParseStatus::kUnknown);
    return false;
  }

  std::string container_err;
  const common::ParseStatus container_stat = ResolveContainerStatus(outcome, &container_err);
  if (container_stat != common::ParseStatus::kOk) {
    if (ctx.hooks.record_container_issue_stats) {
      ctx.hooks.record_container_issue_stats(container_stat);
    }
    ctx.hooks.persist_file(container_id, req.file_path, req.filename, req.ext, req.file_size, req.file_mtime, "",
                           static_cast<int>(container_stat), container_err, /*parent_id=*/0, /*parse_level=*/0);
    if (ctx.hooks.record_failed_file) {
      ctx.hooks.record_failed_file(norm_archive_path, req.file_size, req.file_mtime, container_err);
    }
  } else {
    if (ctx.hooks.clear_failed_file) {
      ctx.hooks.clear_failed_file(norm_archive_path);
    }
    if (ctx.hooks.record_container_indexed_stats) {
      ctx.hooks.record_container_indexed_stats();
    }
  }

  PersistContainerMeta(ctx, container_id, norm_archive_path, req, outcome.item_count, container_stat);
  return container_stat == common::ParseStatus::kOk;
}

}  // namespace

bool ArchiveIndexRunner::IndexContainer(const ArchiveRunnerContext &ctx, const ArchiveContainerRequest &req) {
  if (!ctx.config || !ctx.worker_guard || !ctx.hooks.generate_doc_id || !ctx.hooks.normalize_path ||
      !ctx.hooks.persist_file || !ctx.hooks.finalize_leaf) {
    LOG_ERROR("[ArchiveIndexRunner] Invalid ArchiveRunnerContext preconditions for '{}'", req.file_path);
    return false;
  }
  std::lock_guard<std::mutex> archive_lock(process_mutex_);
  const std::string norm_archive_path = ctx.hooks.normalize_path(req.file_path);
  const int64_t container_id = ctx.hooks.generate_doc_id(req.file_path);
  const bool must_rescan = req.force_reindex || (ctx.force_archive_rescan != nullptr &&
                                                 ctx.force_archive_rescan->load(std::memory_order_acquire));

  storage::ArchiveContainerMeta existing_meta;
  const bool meta_found =
      ctx.storage_engine && ctx.storage_engine->GetArchiveContainerMeta(container_id, &existing_meta);
  if (!must_rescan && meta_found && existing_meta.file_size == req.file_size && existing_meta.mtime == req.file_mtime &&
      existing_meta.status == static_cast<int>(common::ParseStatus::kOk)) {
    if (ctx.name_index) {
      ctx.name_index->Upsert(
          NameRecord{container_id, req.filename, req.file_path, req.ext, req.file_size, req.file_mtime});
    }
    return true;
  }

  CleanupExistingChildren(ctx, container_id, req.file_path, meta_found);

  // Retain searchable filename-only record for the host archive container itself.
  ctx.hooks.persist_file(container_id, req.file_path, req.filename, req.ext, req.file_size, req.file_mtime, "",
                         static_cast<int>(common::ParseStatus::kOk), "", /*parent_id=*/0, /*parse_level=*/0);

  const ArchiveStreamOutcome outcome = ProcessStreamWithPool(ctx, container_id, norm_archive_path, req);
  return RecordContainerOutcome(ctx, container_id, norm_archive_path, req, outcome);
}

}  // namespace snowrevery::service
