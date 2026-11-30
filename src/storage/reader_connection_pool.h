// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#ifndef SNOWREVERY_SRC_STORAGE_READER_CONNECTION_POOL_H_
#define SNOWREVERY_SRC_STORAGE_READER_CONNECTION_POOL_H_

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <queue>
#include <string>
#include <unordered_map>
#include <vector>

#include "storage/istorage_engine.h"

struct sqlite3;

namespace snowrevery {
namespace storage {

/**
 * @brief Thread-safe connection pool for SQLite read-only handles (WAL mode).
 *
 * Pre-populates and manages a pool of decrypted, FTS5-registered, query-only SQLite connections.
 * Provides zero-lock reader concurrency alongside single dedicated writer.
 */
class ReaderConnectionPool {
 public:
  ReaderConnectionPool() = default;
  ~ReaderConnectionPool();

  ReaderConnectionPool(const ReaderConnectionPool &) = delete;
  ReaderConnectionPool &operator=(const ReaderConnectionPool &) = delete;
  ReaderConnectionPool(ReaderConnectionPool &&) = delete;
  ReaderConnectionPool &operator=(ReaderConnectionPool &&) = delete;

  /**
   * @brief Initialize reader pool with pre-configured read-only connections.
   *
   * @param db_path Filesystem path to database
   * @param key Passphrase for SQLite3MultipleCiphers AES-128
   * @param dict_dir Path to Jieba dictionary for FTS5 tokenizer
   * @param pool_size Number of concurrent read handles (default 4)
   * @return true on success, false if opening or decryption fails
   */
  bool Init(const std::string &db_path, const std::string &key, const std::string &dict_dir, size_t pool_size = 2,
            int cache_kb = -4000, int64_t mmap_bytes = 0);

  /**
   * @brief Update cache and mmap pragmas on idle pooled reader connections.
   */
  void ConfigureTuning(int cache_kb, int64_t mmap_bytes);

  /**
   * @brief Close and finalize all pooled reader connections.
   */
  void Close();

  /**
   * @brief Release cached SQLite page memory on idle pooled reader connections.
   */
  void ShrinkMemory();

  /**
   * @brief Borrow an available read connection from the pool wrapped in RAII ScopedReadConnection.
   * Blocks if all connections are currently checked out.
   */
  ScopedReadConnection Acquire(uint32_t wait_timeout_ms = 5000);

  /**
   * @brief Return a borrowed read connection handle back to the pool.
   */
  void Release(sqlite3 *conn);

  /**
   * @brief Total number of reader connections managed by this pool.
   */
  [[nodiscard]] size_t capacity() const { return capacity_; }

  /**
   * @brief Current count of idle/available reader connections.
   */
  [[nodiscard]] size_t available_count() const;

  /**
   * @brief Get last initialization or runtime error.
   */
  [[nodiscard]] std::string GetLastError() const;

 private:
  sqlite3 *CreateReaderConnection();
  void ApplyConnectionPragmas(sqlite3 *conn) const;
  template <typename Fn>
  void ForEachIdleConnection(Fn &&fn);

  std::string db_path_;
  std::string key_;
  std::string dict_dir_;
  size_t capacity_ = 0;
  int cache_kb_ = -4000;
  int64_t mmap_bytes_ = 0;
  uint64_t tuning_epoch_ = 0;
  bool is_closed_ = false;

  mutable std::mutex mutex_;
  std::condition_variable cv_;
  std::condition_variable close_cv_;
  std::queue<sqlite3 *> available_connections_;
  std::vector<sqlite3 *> all_connections_;
  std::unordered_map<sqlite3 *, uint64_t> conn_epochs_;
  size_t in_use_count_ = 0;
  std::string last_error_;
};

}  // namespace storage
}  // namespace snowrevery

#endif  // SNOWREVERY_SRC_STORAGE_READER_CONNECTION_POOL_H_
