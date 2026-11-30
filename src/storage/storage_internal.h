// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#ifndef SNOWREVERY_SRC_STORAGE_STORAGE_INTERNAL_H_
#define SNOWREVERY_SRC_STORAGE_STORAGE_INTERNAL_H_

#include <algorithm>
#include <sstream>
#include <string>
#include <string_view>

#include "sqlite3mc_amalgamation.h"
#include "utf8.h"

namespace snowrevery::storage::internal {

inline sqlite3_destructor_type SqliteTransient() noexcept {
  return SQLITE_TRANSIENT;  // NOLINT(performance-no-int-to-ptr)
}

/**
 * @brief Zero-overhead RAII guard for sqlite3_stmt* lifecycle management.
 * Guarantees sqlite3_finalize is called on all exit paths (normal, error, or exception).
 */
class SqliteStmtScope {
 public:
  explicit SqliteStmtScope(sqlite3_stmt *stmt = nullptr) : stmt_(stmt) {}
  ~SqliteStmtScope() { Reset(); }

  SqliteStmtScope(const SqliteStmtScope &) = delete;
  SqliteStmtScope &operator=(const SqliteStmtScope &) = delete;

  SqliteStmtScope(SqliteStmtScope &&other) noexcept : stmt_(other.stmt_) { other.stmt_ = nullptr; }
  SqliteStmtScope &operator=(SqliteStmtScope &&other) noexcept {
    if (this != &other) {
      Reset();
      stmt_ = other.stmt_;
      other.stmt_ = nullptr;
    }
    return *this;
  }

  void Reset(sqlite3_stmt *stmt = nullptr) {
    if (stmt_) {
      sqlite3_finalize(stmt_);
    }
    stmt_ = stmt;
  }

  sqlite3_stmt *get() const { return stmt_; }
  sqlite3_stmt **address() {
    Reset();
    return &stmt_;
  }
  [[maybe_unused]] sqlite3_stmt *release() {
    sqlite3_stmt *tmp = stmt_;
    stmt_ = nullptr;
    return tmp;
  }
  operator sqlite3_stmt *() const { return stmt_; }

 private:
  sqlite3_stmt *stmt_{nullptr};
};

inline std::string SafeColumnText(sqlite3_stmt *stmt, int col) {
  const auto *text = sqlite3_column_text(stmt, col);
  return text ? reinterpret_cast<const char *>(text) : "";
}

inline std::string SanitizeUtf8Bounded(const std::string &raw, size_t max_bytes) {
  if (raw.empty() || max_bytes == 0) {
    return {};
  }
  const size_t slice_len = std::min(raw.size(), max_bytes);
  const std::string_view slice(raw.data(), slice_len);
  if (utf8::is_valid(slice.begin(), slice.end())) {
    return std::string(slice);
  }
  std::string cleaned;
  cleaned.reserve(slice_len);
  utf8::replace_invalid(slice.begin(), slice.end(), std::back_inserter(cleaned), ' ');
  return cleaned;
}

/**
 * @brief Sanitize raw query into exact phrase tokens to recover from FTS5 syntax errors.
 * Wraps tokens in double-quotes and strips unescaped quotes so FTS5 treats them as literals.
 */
inline std::string BuildSanitizedFtsQuery(const std::string &raw_query) {
  std::istringstream iss(raw_query);
  std::string token;
  std::string sanitized;
  while (iss >> token) {
    std::string clean;
    for (const char c : token) {
      if (c != '"') {
        clean.push_back(c);
      }
    }
    if (clean.empty()) {
      continue;
    }
    if (!sanitized.empty()) {
      sanitized.push_back(' ');
    }
    sanitized.push_back('"');
    sanitized.append(clean);
    sanitized.push_back('"');
  }
  return sanitized;
}

inline std::string EscapeLikePattern(const std::string &input) {
  std::string out;
  out.reserve(input.size() * 2);
  for (const char c : input) {
    if (c == '%' || c == '_' || c == '^') {
      out.push_back('^');
    }
    out.push_back(c);
  }
  return out;
}

}  // namespace snowrevery::storage::internal

#endif  // SNOWREVERY_SRC_STORAGE_STORAGE_INTERNAL_H_
