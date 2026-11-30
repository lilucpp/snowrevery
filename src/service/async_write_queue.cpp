// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#include "service/async_write_queue.h"

#include <algorithm>
#include <iostream>

#include "common/logger.h"

namespace snowrevery {
namespace service {

namespace {

inline size_t OpPayloadBytes(const WriteOp &op) {
  return op.content.size() + op.file_path.size() + op.file_name.size() + op.error_reason.size();
}

struct ScopedCounter {
  explicit ScopedCounter(size_t *counter) : counter_(counter) { ++(*counter_); }
  ~ScopedCounter() { --(*counter_); }
  ScopedCounter(const ScopedCounter &) = delete;
  ScopedCounter &operator=(const ScopedCounter &) = delete;
  ScopedCounter(ScopedCounter &&) = delete;
  ScopedCounter &operator=(ScopedCounter &&) = delete;
  size_t *counter_;
};

}  // namespace

AsyncWriteQueue::AsyncWriteQueue() = default;

AsyncWriteQueue::~AsyncWriteQueue() {
  Stop();
}

void AsyncWriteQueue::Start(std::shared_ptr<storage::IStorageEngine> storage_engine, size_t batch_size,
                            std::chrono::milliseconds batch_timeout, size_t max_queue_size, size_t max_queue_bytes) {
  Stop();

  {
    // Publish configuration under the lock so a concurrently running producer can never
    // observe a half-updated queue configuration.
    std::lock_guard<std::mutex> lock(mutex_);
    storage_engine_ = std::move(storage_engine);
    batch_size_ = (batch_size > 0) ? batch_size : 100;
    batch_timeout_ = batch_timeout;
    max_queue_size_ = (max_queue_size > 0) ? max_queue_size : 500;
    max_queue_bytes_ = max_queue_bytes;
    queued_bytes_ = 0;

    stop_requested_ = false;
    flush_waiters_ = 0;
    byte_pressure_waiters_ = 0;
    is_writing_batch_ = false;
    paused_ = false;
    running_ = true;
  }

  worker_thread_ = std::thread(&AsyncWriteQueue::WorkerLoop, this);
}

void AsyncWriteQueue::UpdateLimits(size_t batch_size, size_t max_queue_size, size_t max_queue_bytes) {
  std::lock_guard<std::mutex> lock(mutex_);
  batch_size_ = (batch_size > 0) ? batch_size : 100;
  max_queue_size_ = (max_queue_size > 0) ? max_queue_size : 500;
  max_queue_bytes_ = max_queue_bytes;
  cv_not_full_.notify_all();
  cv_not_empty_.notify_one();
}

void AsyncWriteQueue::Stop() {
  if (!running_.exchange(false)) {
    return;
  }

  {
    std::lock_guard<std::mutex> lock(mutex_);
    stop_requested_ = true;
    cv_not_empty_.notify_all();
    cv_not_full_.notify_all();
  }

  if (worker_thread_.joinable()) {
    worker_thread_.join();
  }
}

bool AsyncWriteQueue::Enqueue(WriteOp *op) {
  if (!op) {
    return false;
  }
  const size_t op_bytes = OpPayloadBytes(*op);
  std::unique_lock<std::mutex> lock(mutex_);
  auto can_accept = [this, op_bytes]() {
    if (stop_requested_) return true;
    if (paused_) return false;
    if (queue_.empty()) return true;
    if (queue_.size() >= max_queue_size_) return false;
    if (max_queue_bytes_ > 0 && queued_bytes_ + op_bytes > max_queue_bytes_) return false;
    return true;
  };
  while (!can_accept()) {
    const bool hit_byte_limit =
        !paused_ && !queue_.empty() && max_queue_bytes_ > 0 && queued_bytes_ + op_bytes > max_queue_bytes_;
    if (hit_byte_limit) {
      // Wake worker immediately so byte-limited producers do not wait up to batch_timeout_.
      ScopedCounter waiter(&byte_pressure_waiters_);
      cv_not_empty_.notify_one();
      cv_not_full_.wait(lock);
    } else {
      cv_not_full_.wait(lock);
    }
  }

  if (stop_requested_) {
    return false;
  }

  queued_bytes_ += op_bytes;
  queue_.push(std::move(*op));
  cv_not_empty_.notify_one();
  return true;
}

void AsyncWriteQueue::Flush() {
  std::unique_lock<std::mutex> lock(mutex_);
  ScopedCounter waiter_guard(&flush_waiters_);

  cv_not_empty_.notify_one();
  cv_drained_.wait(lock, [this]() { return (queue_.empty() && !is_writing_batch_) || stop_requested_; });
}

void AsyncWriteQueue::Pause() {
  std::unique_lock<std::mutex> lock(mutex_);
  if (!running_) {
    // Writer thread already stopped: nothing can be in flight and no drain is possible.
    return;
  }
  paused_ = true;
  // Wake the worker so it can start draining immediately instead of waiting for the batch timeout.
  cv_not_empty_.notify_one();
  // Wait until everything that was already accepted has been committed to disk.
  cv_drained_.wait(lock, [this]() { return queue_.empty() && !is_writing_batch_; });
}

void AsyncWriteQueue::Resume() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    paused_ = false;
  }
  cv_not_full_.notify_all();
  cv_not_empty_.notify_one();
}

size_t AsyncWriteQueue::PendingCount() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return queue_.size();
}

void AsyncWriteQueue::WorkerLoop() {
  std::vector<WriteOp> batch;
  batch.reserve(batch_size_);
  auto last_commit_time = std::chrono::steady_clock::now();

  while (true) {
    {
      std::unique_lock<std::mutex> lock(mutex_);
      cv_not_empty_.wait_for(lock, std::chrono::milliseconds(50), [this, &last_commit_time]() {
        if (stop_requested_) return true;
        if ((flush_waiters_ > 0 || byte_pressure_waiters_ > 0 || paused_) && !queue_.empty()) return true;
        if (queue_.empty()) return false;
        if (queue_.size() >= batch_size_) return true;
        if (max_queue_bytes_ > 0 && queued_bytes_ >= max_queue_bytes_) return true;
        auto now = std::chrono::steady_clock::now();
        return (now - last_commit_time) >= batch_timeout_;
      });

      if (queue_.empty()) {
        if (stop_requested_) {
          break;
        }
        continue;
      }

      size_t batch_bytes = 0;
      while (!queue_.empty() && batch.size() < batch_size_) {
        const size_t op_bytes = OpPayloadBytes(queue_.front());
        if (!batch.empty() && max_queue_bytes_ > 0 && batch_bytes + op_bytes > max_queue_bytes_) {
          break;
        }
        queued_bytes_ = (queued_bytes_ >= op_bytes) ? (queued_bytes_ - op_bytes) : 0;
        batch_bytes += op_bytes;
        batch.push_back(std::move(queue_.front()));
        queue_.pop();
      }

      is_writing_batch_ = true;
      cv_not_full_.notify_all();
    }

    // Execute writes in StorageEngine within an outer transaction guarded by RAII
    if (!batch.empty() && storage_engine_) {
      ExecuteBatchTransaction(batch);
      last_commit_time = std::chrono::steady_clock::now();
      batch.clear();
    }

    {
      std::lock_guard<std::mutex> lock(mutex_);
      is_writing_batch_ = false;
      if (queue_.empty()) {
        cv_drained_.notify_all();
      }
    }
  }

  // Drain any remaining items upon shutdown
  std::vector<WriteOp> remaining;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    while (!queue_.empty()) {
      const size_t op_bytes = OpPayloadBytes(queue_.front());
      queued_bytes_ = (queued_bytes_ >= op_bytes) ? (queued_bytes_ - op_bytes) : 0;
      remaining.push_back(std::move(queue_.front()));
      queue_.pop();
    }
    is_writing_batch_ = !remaining.empty();
  }

  if (!remaining.empty() && storage_engine_) {
    ExecuteBatchTransaction(remaining);
  }

  {
    std::lock_guard<std::mutex> lock(mutex_);
    is_writing_batch_ = false;
    cv_drained_.notify_all();
  }
}

void AsyncWriteQueue::ExecuteBatchTransaction(const std::vector<WriteOp> &batch) {
  if (batch.empty() || !storage_engine_) {
    return;
  }

  auto execute_op = [this](const WriteOp &op) {
    if (op.type == WriteOpType::kIndex) {
      storage::DocumentIndexEntry entry;
      entry.doc_id = op.doc_id;
      entry.parent_id = op.parent_id;
      entry.file_path = op.file_path;
      entry.file_name = op.file_name;
      entry.ext = op.ext;
      entry.file_size = op.file_size;
      entry.mtime = op.mtime;
      entry.parse_level = op.parse_level;
      entry.utf8_content = op.content;
      entry.parse_stat = op.parse_stat;
      entry.error_reason = op.error_reason;
      return storage_engine_->IndexDocument(entry);
    }
    if (op.type == WriteOpType::kDelete) {
      return storage_engine_->DeleteDocument(op.doc_id);
    }
    if (op.type == WriteOpType::kUpsertArchiveContainer) {
      storage::ArchiveContainerMeta meta;
      meta.container_id = op.doc_id;
      meta.container_path = op.file_path;
      meta.file_size = op.file_size;
      meta.mtime = op.mtime;
      meta.status = op.parse_stat;
      meta.item_count = op.parse_level;
      return storage_engine_->UpsertArchiveContainer(meta);
    }
    return false;
  };

  storage::TransactionGuard tx(*storage_engine_);
  bool all_success = true;
  for (const auto &op : batch) {
    if (!execute_op(op)) {
      all_success = false;
    }
  }

  if (all_success) {
    tx.Commit();
  } else {
    LOG_WARN("[AsyncWriteQueue] Batch transaction failed (size={}), rolling back and replaying per-op", batch.size());
    tx.Rollback();
    for (const auto &op : batch) {
      storage::TransactionGuard single_tx(*storage_engine_);
      if (execute_op(op)) {
        single_tx.Commit();
      } else {
        single_tx.Rollback();
        LOG_ERROR("[AsyncWriteQueue] Isolated write operation failed for doc_id={} ('{}')", op.doc_id, op.file_path);
      }
    }
  }
}

}  // namespace service
}  // namespace snowrevery
