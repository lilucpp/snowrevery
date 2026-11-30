// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "common/app_paths.h"
#include "common/encoding_utils.h"
#include "common/logger.h"
#include "common/machine_key_provider.h"
#include "common/parse_status.h"
#include "common/system_env.h"
#include "service/index_config.h"
#include "service/index_pipeline.h"
#include "service/name_index.h"
#include "service/search_coordinator.h"
#include "service/worker_guard.h"
#include "storage/storage_engine.h"

#ifndef SNOWREVERY_VERSION
#define SNOWREVERY_VERSION "0.5.0"
#endif

namespace fs = std::filesystem;

namespace {

constexpr int kDefaultSearchLimit = 50;
constexpr int kDefaultPageSize = 4096;
constexpr size_t kCliSnippetMaxChars = 120;
constexpr size_t kCliIssueDefaultLimit = 20;
constexpr size_t kCliIssueVerboseLimit = 5000;
constexpr size_t kCliLogMaxBytes = 5ULL * 1024ULL * 1024ULL;
constexpr size_t kBytesPerMegabyte = 1024ULL * 1024ULL;
constexpr uint8_t kControlCharMax = 0x20;
constexpr int kHexPadWidth = 4;
constexpr double kPercentScale = 100.0;

enum class CliSearchMode : uint8_t {
  kFulltext = 0,
  kFilename = 1,
  kHybrid = 2,
};

struct CliSearchResult {
  int64_t doc_id = 0;
  std::string file_name;
  std::string file_path;
  std::string container_path;
  std::string ext;
  uint64_t file_size = 0;
  int64_t mtime = 0;
  double rank = 0.0;
  std::string snippet;
  bool has_body_snippet = false;
};

struct CliOptions {
  std::string command;
  std::string query;
  std::string index_path;
  std::string db_path;
  std::string config_path;
  std::string worker_bin;
  std::string db_key;
  std::string dict_dir;
  CliSearchMode search_mode = CliSearchMode::kFulltext;
  int limit = kDefaultSearchLimit;
  int offset = 0;
  std::string path_prefix;
  bool json_output = false;
  bool show_snippet = false;
  bool verbose = false;
};

void PrintUsage(const char *prog_name) {
  std::cerr << "Snowrevery Desktop Search Engine - Command Line Interface (v" << SNOWREVERY_VERSION << ")\n\n"
            << "Usage:\n"
            << "  " << prog_name << " <command> [options]\n\n"
            << "Commands:\n"
            << "  search <query>      Search indexed documents by keywords\n"
            << "  stats               Display storage and index statistics\n"
            << "  index [path]        Add directory (or single file) to shared config & index via worker sandbox\n"
            << "  help                Show this help message\n\n"
            << "Global Options:\n"
            << "  -d, --db <path>     Path to SQLite3MC encrypted database\n"
            << "  -c, --config <path> Path to config.json (default: shared with snowrevery-gui)\n"
            << "  -w, --worker <path> Path to snowrevery-worker binary\n"
            << "      --key <key>     Database encryption key (default: machine-bound DEK)\n"
            << "      --dict <path>   Path to Jieba dictionary directory\n"
            << "  -v, --verbose       Enable verbose diagnostic output to stderr\n"
            << "      --version       Show version information\n"
            << "  -h, --help          Show help message\n\n"
            << "Search Options:\n"
            << "  -m, --mode <mode>   Search mode: fts (default), filename, or hybrid\n"
            << "  -l, --limit <n>     Maximum number of results to return (default: 50)\n"
            << "  -o, --offset <n>    Pagination offset (default: 0)\n"
            << "  -p, --path <prefix> Filter results under a directory prefix\n"
            << "      --json          Output results in valid JSON format\n"
            << "      --snippet       Include extracted text snippets in results\n\n"
            << "Examples:\n"
            << "  " << prog_name << " search \"algorithm\" --limit 10\n"
            << "  " << prog_name << " search \"report\" --mode hybrid --json --snippet\n"
            << "  " << prog_name << " stats --json\n"
            << "  " << prog_name << " index /path/to/documents -v\n";
}

std::string EscapeJson(const std::string &input) {
  std::ostringstream ss;
  for (const char c : input) {
    switch (c) {
      case '"':
        ss << R"(\")";
        break;
      case '\\':
        ss << R"(\\)";
        break;
      case '\b':
        ss << R"(\b)";
        break;
      case '\f':
        ss << R"(\f)";
        break;
      case '\n':
        ss << R"(\n)";
        break;
      case '\r':
        ss << R"(\r)";
        break;
      case '\t':
        ss << R"(\t)";
        break;
      default:
        if (static_cast<unsigned char>(c) < kControlCharMax) {
          ss << R"(\u)" << std::hex << std::setw(kHexPadWidth) << std::setfill('0') << static_cast<int>(c);
        } else {
          ss << c;
        }
    }
  }
  return ss.str();
}

bool ParseSearchMode(const std::string &raw, CliSearchMode *out_mode) {
  std::string lower = raw;
  std::transform(lower.begin(), lower.end(), lower.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (lower == "fts" || lower == "fulltext") {
    *out_mode = CliSearchMode::kFulltext;
    return true;
  }
  if (lower == "filename" || lower == "name") {
    *out_mode = CliSearchMode::kFilename;
    return true;
  }
  if (lower == "hybrid") {
    *out_mode = CliSearchMode::kHybrid;
    return true;
  }
  return false;
}

bool ConsumeNextArg(int argc, char *argv[], int *index, std::string_view flag, std::string *out_value) {
  if (*index + 1 >= argc) {
    std::cerr << "[-] Error: Missing value for option '" << flag << "'.\n";
    return false;
  }
  *out_value = argv[++(*index)];
  return true;
}

bool ParseIntArg(const std::string &val, std::string_view flag, int min_val, int *out_num) {
  int n = 0;
  auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), n);
  if (ec != std::errc() || ptr != val.data() + val.size()) {
    std::cerr << "[-] Error: Invalid integer '" << val << "' for option '" << flag << "'.\n";
    return false;
  }
  if (n < min_val) {
    std::cerr << "[-] Error: Value for option '" << flag << "' must be >= " << min_val << ".\n";
    return false;
  }
  *out_num = n;
  return true;
}

bool ParseCliArgs(int argc, char *argv[], CliOptions *opts, int *out_exit_code) {
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "-h" || arg == "--help" || (opts->command.empty() && arg == "help")) {
      PrintUsage(argv[0]);
      *out_exit_code = 0;
      return false;
    }
    if (arg == "--version") {
      std::cout << "snowrevery-cli " << SNOWREVERY_VERSION << '\n';
      *out_exit_code = 0;
      return false;
    }
    if (arg == "-v" || arg == "--verbose") {
      opts->verbose = true;
    } else if (arg == "--json") {
      opts->json_output = true;
    } else if (arg == "--snippet") {
      opts->show_snippet = true;
    } else if (arg == "-d" || arg == "--db") {
      if (!ConsumeNextArg(argc, argv, &i, arg, &opts->db_path)) return false;
    } else if (arg == "-c" || arg == "--config") {
      if (!ConsumeNextArg(argc, argv, &i, arg, &opts->config_path)) return false;
    } else if (arg == "-w" || arg == "--worker") {
      if (!ConsumeNextArg(argc, argv, &i, arg, &opts->worker_bin)) return false;
    } else if (arg == "--key") {
      if (!ConsumeNextArg(argc, argv, &i, arg, &opts->db_key)) return false;
    } else if (arg == "--dict") {
      if (!ConsumeNextArg(argc, argv, &i, arg, &opts->dict_dir)) return false;
    } else if (arg == "-m" || arg == "--mode") {
      std::string mode_val;
      if (!ConsumeNextArg(argc, argv, &i, arg, &mode_val)) return false;
      if (!ParseSearchMode(mode_val, &opts->search_mode)) {
        std::cerr << "[-] Error: Invalid search mode '" << mode_val << "' (expected fts, filename, or hybrid).\n";
        return false;
      }
    } else if (arg == "-l" || arg == "--limit") {
      std::string num_val;
      if (!ConsumeNextArg(argc, argv, &i, arg, &num_val) || !ParseIntArg(num_val, arg, 1, &opts->limit)) {
        return false;
      }
    } else if (arg == "-o" || arg == "--offset") {
      std::string num_val;
      if (!ConsumeNextArg(argc, argv, &i, arg, &num_val) || !ParseIntArg(num_val, arg, 0, &opts->offset)) {
        return false;
      }
    } else if (arg == "-p" || arg == "--path") {
      if (!ConsumeNextArg(argc, argv, &i, arg, &opts->path_prefix)) return false;
    } else if (!arg.empty() && arg[0] == '-') {
      std::cerr << "[-] Error: Unknown option '" << arg << "'. Run with --help for usage.\n";
      return false;
    } else if (opts->command.empty()) {
      opts->command = arg;
    } else if (opts->command == "search" && opts->query.empty()) {
      opts->query = arg;
    } else if (opts->command == "index" && opts->index_path.empty()) {
      opts->index_path = arg;
    } else {
      std::cerr << "[-] Error: Unexpected positional argument '" << arg << "'.\n";
      return false;
    }
  }

  if (opts->command.empty()) {
    PrintUsage(argv[0]);
    return false;
  }
  return true;
}

std::shared_ptr<snowrevery::service::NameIndex> LoadNameIndexFromStorage(
    snowrevery::storage::IDocumentSearchReader &storage) {
  auto name_index = std::make_shared<snowrevery::service::NameIndex>();
  storage.ForEachFileMetadata([&name_index](const snowrevery::storage::FileMetaRecord &f) {
    snowrevery::service::NameRecord rec;
    rec.doc_id = f.doc_id;
    rec.file_name = f.file_name;
    rec.file_path = f.file_path;
    rec.ext = f.ext;
    rec.file_size = f.file_size;
    rec.mtime = f.mtime;
    name_index->Upsert(rec);
  });
  return name_index;
}

std::string CanonicalPathUtf8(const fs::path &raw) {
  std::error_code ec;
  const fs::path abs_path = fs::weakly_canonical(raw, ec);
  if (!ec) {
    return snowrevery::common::EncodingUtils::PathToUtf8(abs_path);
  }
  std::error_code abs_ec;
  const fs::path fallback = fs::absolute(raw, abs_ec);
  return snowrevery::common::EncodingUtils::PathToUtf8(abs_ec ? raw : fallback);
}

std::vector<CliSearchResult> ExecuteSearchMode(snowrevery::service::SearchCoordinator *coordinator, CliSearchMode mode,
                                               const std::string &query, int limit, int offset,
                                               const std::string &path_prefix, int *out_total_count) {
  std::vector<CliSearchResult> results;
  if (mode == CliSearchMode::kFulltext) {
    auto hits = coordinator->SearchFulltext(query, limit, offset, path_prefix, out_total_count);
    results.reserve(hits.size());
    for (auto &h : hits) {
      results.push_back({h.doc_id, std::move(h.file_name), std::move(h.file_path), std::move(h.container_path),
                         std::move(h.ext), h.file_size, h.mtime, h.rank, std::move(h.snippet), h.has_body_snippet});
    }
    return results;
  }
  if (mode == CliSearchMode::kFilename) {
    auto hits = coordinator->SearchFilename(query, limit, offset, path_prefix, out_total_count);
    results.reserve(hits.size());
    for (auto &h : hits) {
      results.push_back({h.doc_id, std::move(h.file_name), std::move(h.file_path), std::move(h.container_path),
                         std::move(h.ext), h.file_size, h.mtime, static_cast<double>(h.score), "", false});
    }
    return results;
  }

  auto hits = coordinator->SearchHybrid(query, limit, offset, path_prefix, out_total_count);
  results.reserve(hits.size());
  for (auto &h : hits) {
    results.push_back({h.doc_id, std::move(h.file_name), std::move(h.file_path), std::move(h.container_path),
                       std::move(h.ext), h.file_size, h.mtime, h.score, std::move(h.snippet), h.is_fulltext_match});
  }
  return results;
}

void PopulateMissingBodySnippets(const snowrevery::service::SearchCoordinator &coordinator, const std::string &query,
                                 std::vector<CliSearchResult> *results) {
  if (results == nullptr || results->empty()) {
    return;
  }
  std::vector<int64_t> missing_ids;
  for (const auto &r : *results) {
    if (!r.has_body_snippet) {
      missing_ids.push_back(r.doc_id);
    }
  }
  if (missing_ids.empty()) {
    return;
  }

  auto extra_snippets = coordinator.GenerateDocumentSnippets(missing_ids, query, kCliSnippetMaxChars);
  std::unordered_map<int64_t, std::string> by_id;
  for (auto &item : extra_snippets) {
    if (!item.snippet.empty()) {
      by_id[item.doc_id] = std::move(item.snippet);
    }
  }
  for (auto &r : *results) {
    if (!r.has_body_snippet) {
      auto it = by_id.find(r.doc_id);
      if (it != by_id.end()) {
        r.snippet = std::move(it->second);
        r.has_body_snippet = true;
      }
    }
  }
}

void EmitSearchJson(const std::string &query, int total_count, int offset, int limit,
                    const std::vector<CliSearchResult> &results, bool show_snippet) {
  std::cout << "{\n"
            << R"(  "query": ")" << EscapeJson(query) << "\",\n"
            << R"(  "total_count": )" << total_count << ",\n"
            << R"(  "offset": )" << offset << ",\n"
            << R"(  "limit": )" << limit << ",\n"
            << "  \"results\": [\n";

  for (size_t i = 0; i < results.size(); ++i) {
    const auto &r = results[i];
    std::cout << "    {\n"
              << R"(      "doc_id": )" << r.doc_id << ",\n"
              << R"(      "file_name": ")" << EscapeJson(r.file_name) << "\",\n"
              << R"(      "file_path": ")" << EscapeJson(r.file_path) << "\",\n";
    if (!r.container_path.empty()) {
      std::cout << R"(      "container_path": ")" << EscapeJson(r.container_path) << "\",\n";
    }
    std::cout << R"(      "ext": ")" << EscapeJson(r.ext) << "\",\n"
              << R"(      "file_size": )" << r.file_size << ",\n"
              << R"(      "mtime": )" << r.mtime << ",\n"
              << R"(      "rank": )" << r.rank;
    if (show_snippet) {
      std::cout << ",\n"
                << R"(      "snippet": ")" << EscapeJson(r.snippet) << "\"\n";
    } else {
      std::cout << '\n';
    }
    std::cout << "    }" << (i + 1 < results.size() ? "," : "") << '\n';
  }
  std::cout << "  ]\n}\n";
}

void EmitSearchText(const std::string &query, int total_count, int offset, const std::vector<CliSearchResult> &results,
                    bool show_snippet) {
  if (results.empty()) {
    std::cerr << "No matching documents found for: \"" << query << "\"\n";
    return;
  }

  std::cout << "Found " << total_count << " matches (showing " << results.size() << "):\n\n";
  for (size_t i = 0; i < results.size(); ++i) {
    const auto &r = results[i];
    std::cout << "[" << (static_cast<size_t>(std::max(0, offset)) + i + 1) << "] " << r.file_name << '\n'
              << "    Path: " << r.file_path << '\n';
    if (!r.container_path.empty()) {
      std::cout << "    Container: " << r.container_path << '\n';
    }
    std::cout << "    Size: " << r.file_size << " bytes | Score: " << r.rank << '\n';
    if (show_snippet && !r.snippet.empty()) {
      std::cout << "    Snippet: " << r.snippet << '\n';
    }
    std::cout << '\n';
  }
}

int HandleSearch(const std::shared_ptr<snowrevery::storage::StorageEngine> &storage, const CliOptions &opts) {
  if (opts.query.empty()) {
    std::cerr << "[-] Error: Search query cannot be empty.\n";
    return 2;
  }

  std::shared_ptr<snowrevery::service::NameIndex> name_index;
  if (opts.search_mode != CliSearchMode::kFulltext) {
    name_index = LoadNameIndexFromStorage(*storage);
  }
  snowrevery::service::SearchCoordinator coordinator(name_index, storage);

  int total_count = 0;
  auto results = ExecuteSearchMode(&coordinator, opts.search_mode, opts.query, opts.limit, opts.offset,
                                   opts.path_prefix, &total_count);
  if (opts.show_snippet) {
    PopulateMissingBodySnippets(coordinator, opts.query, &results);
  }

  if (opts.json_output) {
    EmitSearchJson(opts.query, total_count, opts.offset, opts.limit, results, opts.show_snippet);
  } else {
    EmitSearchText(opts.query, total_count, opts.offset, results, opts.show_snippet);
  }
  return results.empty() ? 1 : 0;
}

void EmitStatsJson(int64_t total_docs, uint64_t total_indexed_bytes,
                   const snowrevery::common::ParseStatusSummary &parse_summary,
                   const snowrevery::storage::StorageFragmentation &frag, bool frag_ok,
                   const std::vector<snowrevery::common::ParseIssueRecord> &issues) {
  std::cout << "{\n"
            << R"(  "total_documents": )" << total_docs << ",\n"
            << R"(  "normal_documents": )" << parse_summary.ok_count << ",\n"
            << R"(  "encrypted_documents": )" << parse_summary.encrypted_count << ",\n"
            << R"(  "partial_ocr_documents": )" << parse_summary.partial_ocr_count << ",\n"
            << R"(  "empty_content_documents": )" << parse_summary.empty_content_count << ",\n"
            << R"(  "timeout_documents": )" << parse_summary.timeout_count << ",\n"
            << R"(  "crashed_documents": )" << parse_summary.crashed_count << ",\n"
            << R"(  "failed_documents": )" << parse_summary.failed_count << ",\n"
            << R"(  "total_indexed_bytes": )" << total_indexed_bytes << ",\n"
            << R"(  "db_page_size": )" << (frag_ok ? frag.page_size : kDefaultPageSize) << ",\n"
            << R"(  "db_total_pages": )" << (frag_ok ? frag.total_pages : 0) << ",\n"
            << R"(  "db_free_pages": )" << (frag_ok ? frag.free_pages : 0) << ",\n"
            << R"(  "db_total_bytes": )" << (frag_ok ? frag.total_bytes : 0) << ",\n"
            << R"(  "db_free_bytes": )" << (frag_ok ? frag.free_bytes : 0) << ",\n"
            << R"(  "db_fragmentation_ratio": )" << (frag_ok ? frag.frag_ratio : 0.0) << ",\n"
            << "  \"issues\": [\n";
  for (size_t i = 0; i < issues.size(); ++i) {
    const auto &item = issues[i];
    std::cout << "    {\n"
              << R"(      "status": ")" << snowrevery::common::ParseStatusToKey(item.status) << "\",\n"
              << R"(      "file_name": ")" << EscapeJson(item.file_name) << "\",\n"
              << R"(      "file_path": ")" << EscapeJson(item.file_path) << "\",\n"
              << R"(      "ext": ")" << EscapeJson(item.ext) << "\",\n"
              << R"(      "file_size": )" << item.file_size << ",\n"
              << R"(      "reason": ")" << EscapeJson(item.reason) << "\"\n"
              << "    }" << (i + 1 < issues.size() ? "," : "") << '\n';
  }
  std::cout << "  ]\n}\n";
}

void EmitStatsText(int64_t total_docs, uint64_t total_indexed_bytes,
                   const snowrevery::common::ParseStatusSummary &parse_summary,
                   const snowrevery::storage::StorageFragmentation &frag, bool frag_ok,
                   const std::vector<snowrevery::common::ParseIssueRecord> &issues, bool verbose) {
  std::cout << "========================================================\n"
            << "   Snowrevery Storage & Index Statistics\n"
            << "========================================================\n"
            << "Total Documents Indexed: " << total_docs << '\n'
            << "Normal Parsed:           " << parse_summary.ok_count << '\n'
            << "Encrypted (Skipped):     " << parse_summary.encrypted_count << '\n'
            << "Partial OCR:             " << parse_summary.partial_ocr_count << '\n'
            << "Empty Content:           " << parse_summary.empty_content_count << '\n'
            << "Failures (Total):        " << parse_summary.failure_count()
            << " (timeout: " << parse_summary.timeout_count << ", crashed: " << parse_summary.crashed_count
            << ", failed: " << parse_summary.failed_count << ")\n"
            << "Total Raw Data Size:     " << (total_indexed_bytes / kBytesPerMegabyte) << " MB ("
            << total_indexed_bytes << " bytes)\n";
  if (frag_ok) {
    std::cout << "Database File Size:      " << (frag.total_bytes / kBytesPerMegabyte) << " MB (" << frag.total_bytes
              << " bytes)\n"
              << "Database Free Space:     " << (frag.free_bytes / kBytesPerMegabyte) << " MB (" << frag.free_bytes
              << " bytes)\n"
              << "Fragmentation Ratio:     " << std::fixed << std::setprecision(2) << (frag.frag_ratio * kPercentScale)
              << " %\n";
  }
  if (!issues.empty()) {
    std::cout << "\nParse Issues (" << parse_summary.issue_count() << " total"
              << (issues.size() < parse_summary.issue_count() ? ", showing first " + std::to_string(issues.size()) : "")
              << "):\n";
    for (const auto &item : issues) {
      std::cout << "  [" << snowrevery::common::ParseStatusToKey(item.status) << "] " << item.file_path;
      if (!item.reason.empty()) {
        std::cout << "  -- " << item.reason;
      }
      std::cout << '\n';
    }
    if (!verbose && issues.size() < parse_summary.issue_count()) {
      std::cout << "  ... run with --verbose (-v) or --json to view all issues.\n";
    }
  }
}

int HandleStats(snowrevery::storage::StorageEngine &storage, bool json_output, bool verbose) {
  snowrevery::storage::StorageFragmentation frag;
  const bool frag_ok = storage.GetFragmentation(&frag);

  int64_t total_docs = 0;
  uint64_t total_indexed_bytes = 0;
  storage.ForEachFileMetadata([&](const snowrevery::storage::FileMetaRecord &r) {
    total_docs++;
    total_indexed_bytes += r.file_size;
  });

  const snowrevery::common::ParseStatusSummary parse_summary = storage.GetParseStatusSummary();
  const size_t issue_limit = (json_output || verbose) ? kCliIssueVerboseLimit : kCliIssueDefaultLimit;
  const auto issues = storage.GetParseIssues(std::nullopt, issue_limit, 0);

  if (json_output) {
    EmitStatsJson(total_docs, total_indexed_bytes, parse_summary, frag, frag_ok, issues);
  } else {
    EmitStatsText(total_docs, total_indexed_bytes, parse_summary, frag, frag_ok, issues, verbose);
  }
  return 0;
}

std::shared_ptr<snowrevery::service::WorkerGuard> CreateCliWorkerGuard(
    const std::shared_ptr<snowrevery::service::IndexConfig> &config, const std::string &app_data_dir,
    const std::string &worker_bin, bool verbose) {
  auto worker_guard = std::make_shared<snowrevery::service::WorkerGuard>();
  snowrevery::service::WorkerLoggingOptions worker_opts;
  worker_opts.level = verbose ? "debug" : config->log_level();
  worker_opts.enable_console = verbose || config->log_console();
  worker_opts.enable_sync = verbose || config->log_sync();
  worker_opts.doctotext_logging = config->doctotext_logging();
  worker_opts.doctotext_log_path = config->doctotext_log_path();
  worker_opts.embedded_image_ocr = config->enable_embedded_image_ocr();
  worker_opts.parse_embedded_files = config->enable_embedded_files();
  worker_opts.worker_log_dir = app_data_dir + "/logs";
  worker_guard->SetLoggingOptions(worker_opts);
  if (!worker_guard->Init(worker_bin, config->worker_count(), snowrevery::service::WorkerGuard::kDefaultTimeoutMs)) {
    std::cerr << "[-] Warning: WorkerGuard could not pre-spawn '" << worker_bin << "', falling back to lazy spawn.\n";
  }
  return worker_guard;
}

int IndexConfiguredDirectories(const std::shared_ptr<snowrevery::service::IndexPipeline> &pipeline,
                               const snowrevery::service::IndexConfig &config, const std::string &config_path,
                               bool verbose) {
  const auto configured_dirs = config.GetIndexedDirectories();
  if (configured_dirs.empty()) {
    std::cerr << "[-] Error: No target path specified and no indexed directories configured in '" << config_path
              << "'.\n";
    return 2;
  }
  std::cout << "[+] Scanning configured directories (" << configured_dirs.size() << ")...\n";
  const size_t processed = pipeline->PerformInitialScan([verbose](size_t done, size_t total, const std::string &cur) {
    if (verbose) {
      std::cerr << "    [" << done << "/" << total << "] " << cur << '\n';
    }
  });
  pipeline->FlushWriteQueue();
  const auto stats = pipeline->GetStats();
  std::cout << "[+] Scan finished: evaluated=" << processed << ", indexed=" << stats.total_files_indexed
            << ", encrypted=" << stats.total_encrypted_files << ", failures=" << stats.total_parse_failures << '\n';
  return 0;
}

int IndexSingleDirectoryTarget(const std::shared_ptr<snowrevery::service::IndexPipeline> &pipeline,
                               const snowrevery::service::IndexConfig &config, const std::string &config_path,
                               const std::string &canonical_target) {
  std::cout << "[+] Adding & indexing directory (shared with snowrevery-gui): " << canonical_target << "...\n";
  if (!pipeline->AddAndScanDirectory(canonical_target, true)) {
    std::cerr << "[-] Error: Failed to index directory: " << canonical_target << '\n';
    return 1;
  }
  pipeline->FlushWriteQueue();
  if (!config.SaveToFile(config_path)) {
    std::cerr << "[-] Warning: Indexed files, but failed to persist config to '" << config_path << "'.\n";
  }
  const auto stats = pipeline->GetStats();
  std::cout << "[+] Indexed directory saved to '" << config_path << "'. indexed=" << stats.total_files_indexed
            << ", encrypted=" << stats.total_encrypted_files << ", failures=" << stats.total_parse_failures << '\n';
  return 0;
}

int IndexSingleFileTarget(const std::shared_ptr<snowrevery::service::IndexPipeline> &pipeline,
                          const std::string &canonical_target) {
  std::cout << "[+] Indexing single file via worker sandbox: " << canonical_target << "...\n";
  snowrevery::service::DebouncedEvent ev;
  ev.action = snowrevery::service::FileChangeAction::kAdd;
  ev.file_path = canonical_target;
  const bool ok = pipeline->HandleFileChange(ev);
  pipeline->FlushWriteQueue();
  if (!ok) {
    std::cerr << "[-] Skipped or failed to index file (check extension filters in config): " << canonical_target
              << '\n';
    return 1;
  }
  std::cout << "[+] Successfully indexed: " << canonical_target << '\n';
  return 0;
}

int HandleIndex(const std::shared_ptr<snowrevery::storage::StorageEngine> &storage,
                const std::shared_ptr<snowrevery::service::IndexConfig> &config, const std::string &config_path,
                const std::string &app_data_dir, const std::string &worker_bin, const std::string &target_path,
                bool verbose) {
  auto worker_guard = CreateCliWorkerGuard(config, app_data_dir, worker_bin, verbose);
  auto pipeline = std::make_shared<snowrevery::service::IndexPipeline>(config, worker_guard, storage);
  if (!pipeline->Init()) {
    std::cerr << "[-] Error: Failed to initialize IndexPipeline.\n";
    return 1;
  }

  if (target_path.empty()) {
    return IndexConfiguredDirectories(pipeline, *config, config_path, verbose);
  }

  const fs::path raw_fs = snowrevery::common::EncodingUtils::PathFromUtf8(target_path);
  std::error_code ec;
  const bool target_exists = fs::exists(raw_fs, ec);
  if (ec) {
    std::cerr << "[-] Error: Failed to inspect target path '" << target_path << "': " << ec.message() << '\n';
    return 1;
  }
  if (!target_exists) {
    std::cerr << "[-] Error: Target path does not exist: " << target_path << '\n';
    return 1;
  }

  const std::string canonical_target = CanonicalPathUtf8(raw_fs);
  const bool is_dir = fs::is_directory(raw_fs, ec);
  if (!ec && is_dir) {
    return IndexSingleDirectoryTarget(pipeline, *config, config_path, canonical_target);
  }
  const bool is_file = fs::is_regular_file(raw_fs, ec);
  if (!ec && is_file) {
    return IndexSingleFileTarget(pipeline, canonical_target);
  }

  std::cerr << "[-] Error: Unsupported file type: " << target_path << '\n';
  return 1;
}

void ResolveRuntimePaths(CliOptions *opts, std::string *out_app_data_dir) {
  *out_app_data_dir = snowrevery::common::AppPaths::ResolveAppDataDir();
  std::error_code ec_dir;
  fs::create_directories(snowrevery::common::EncodingUtils::PathFromUtf8(*out_app_data_dir), ec_dir);

  const bool custom_db = !opts->db_path.empty();
  if (!custom_db) {
    opts->db_path = snowrevery::common::AppPaths::ResolveDatabasePath(*out_app_data_dir);
  }
  if (opts->config_path.empty()) {
    if (custom_db) {
      const fs::path db_parent = snowrevery::common::EncodingUtils::PathFromUtf8(opts->db_path).parent_path();
      opts->config_path = snowrevery::common::AppPaths::ResolveConfigPath(
          db_parent.empty() ? *out_app_data_dir : snowrevery::common::EncodingUtils::PathToUtf8(db_parent));
    } else {
      opts->config_path = snowrevery::common::AppPaths::ResolveConfigPath(*out_app_data_dir);
    }
  }

  const fs::path db_parent = snowrevery::common::EncodingUtils::PathFromUtf8(opts->db_path).parent_path();
  if (!db_parent.empty()) {
    fs::create_directories(db_parent, ec_dir);
  }
  fs::create_directories(snowrevery::common::EncodingUtils::PathFromUtf8(*out_app_data_dir + "/logs"), ec_dir);
}

}  // namespace

int main(int argc, char *argv[]) {
  if (argc < 2) {
    PrintUsage(argv[0]);
    return 2;
  }

  CliOptions opts;
  int parse_exit = 2;
  if (!ParseCliArgs(argc, argv, &opts, &parse_exit)) {
    return parse_exit;
  }

  std::string app_data_dir;
  ResolveRuntimePaths(&opts, &app_data_dir);

  // Initialize logger before any subsystem (e.g. SystemEnv) can trigger lazy stdout logging.
  const std::string log_path = app_data_dir + "/logs/snowrevery_cli.log";
  if (opts.verbose && !opts.json_output) {
    snowrevery::common::Logger::Init(log_path, kCliLogMaxBytes, 1, true, spdlog::level::debug);
  } else {
    snowrevery::common::Logger::Init(log_path, kCliLogMaxBytes, 1, false,
                                     opts.verbose ? spdlog::level::debug : spdlog::level::off);
  }

  snowrevery::common::SystemEnv::ConfigureAllocator(2);
  snowrevery::common::SystemEnv::OptimizeProcessFileLimits();

  auto config = std::make_shared<snowrevery::service::IndexConfig>();
  config->set_config_path(opts.config_path);
  config->LoadFromFile(opts.config_path);
  if (!opts.verbose || opts.json_output) {
    config->set_log_console(false);
  }
  if (config->doctotext_log_path().empty()) {
    config->set_doctotext_log_path(app_data_dir + "/logs/doctotext.log");
  }

  if (opts.dict_dir.empty()) {
    const std::string cfg_dict = config->dict_dir();
    opts.dict_dir = snowrevery::common::AppPaths::IsValidDictDir(cfg_dict)
                        ? cfg_dict
                        : snowrevery::common::AppPaths::FindDefaultDictDir();
  }
  config->set_dict_dir(opts.dict_dir);

  if (opts.worker_bin.empty()) {
    opts.worker_bin = snowrevery::common::AppPaths::FindDefaultWorkerBinary();
  }

  if (opts.db_key.empty()) {
    auto key_res = snowrevery::common::MachineKeyProvider::GetOrCreateDatabaseKey(app_data_dir);
    opts.db_key = key_res.success ? key_res.encryption_key : snowrevery::common::MachineKeyProvider::kDefaultLegacyKey;
  }

  if (opts.verbose) {
    std::cerr << "[+] AppData Dir: " << app_data_dir << '\n'
              << "[+] Config File: " << opts.config_path << '\n'
              << "[+] Database:    " << opts.db_path << '\n'
              << "[+] Dict Dir:    " << opts.dict_dir << '\n'
              << "[+] Worker Bin:  " << opts.worker_bin << '\n';
  }

  auto storage = std::make_shared<snowrevery::storage::StorageEngine>();
  storage->SetResourceProfile(config->resource_profile());
  if (!storage->OpenWithLegacyMigration(opts.db_path, opts.db_key,
                                        snowrevery::common::MachineKeyProvider::kDefaultLegacyKey, opts.dict_dir)) {
    std::cerr << "[-] Failed to open database at: " << opts.db_path << '\n'
              << "    Error: " << storage->GetLastError() << '\n';
    return 1;
  }

  int exit_code = 2;
  if (opts.command == "search") {
    exit_code = HandleSearch(storage, opts);
  } else if (opts.command == "stats") {
    exit_code = HandleStats(*storage, opts.json_output, opts.verbose);
  } else if (opts.command == "index") {
    exit_code =
        HandleIndex(storage, config, opts.config_path, app_data_dir, opts.worker_bin, opts.index_path, opts.verbose);
  } else {
    std::cerr << "[-] Unknown command: " << opts.command << "\n\n";
    PrintUsage(argv[0]);
    exit_code = 2;
  }

  storage->Close();
  return exit_code;
}
