// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#include <gtest/gtest.h>
#include <subprocess.h>

#include <array>
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "common/app_paths.h"
#include "common/encoding_utils.h"
#include "common/machine_key_provider.h"
#include "common/parse_status.h"
#include "nlohmann/json.hpp"
#include "service/worker_process_utils.h"
#include "storage/storage_engine.h"
#include "tests/test_helper.h"

namespace {

namespace fs = std::filesystem;

struct CliRunResult {
  int exit_code = -1;
  std::string stdout_text;
  std::string stderr_text;
};

class ScopedTempDir {
 public:
  explicit ScopedTempDir(const std::string &prefix) {
    const std::string name = prefix + "_" + std::to_string(snowrevery::test::GetProcessIdCompat());
    dir_ = snowrevery::test::GetTestTempPath(name);
    std::error_code ec;
    fs::remove_all(dir_, ec);
    fs::create_directories(dir_, ec);
  }

  ~ScopedTempDir() {
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }

  ScopedTempDir(const ScopedTempDir &) = delete;
  ScopedTempDir &operator=(const ScopedTempDir &) = delete;
  ScopedTempDir(ScopedTempDir &&) = delete;
  ScopedTempDir &operator=(ScopedTempDir &&) = delete;

  [[nodiscard]] const fs::path &path() const { return dir_; }

 private:
  fs::path dir_;
};

std::string DrainPipe(FILE *pipe_file) {
  if (pipe_file == nullptr) {
    return {};
  }
  std::string out;
  std::array<char, 4096> buf{};
  size_t n = 0;
  while ((n = std::fread(buf.data(), 1, buf.size(), pipe_file)) > 0) {
    out.append(buf.data(), n);
  }
  return out;
}

std::string FindCliBinary() {
  const fs::path exe_dir = snowrevery::common::AppPaths::ResolveExecutableDir();
#ifdef _WIN32
  const std::string cli_name = "snowrevery-cli.exe";
#else
  const std::string cli_name = "snowrevery-cli";
#endif
  if (!exe_dir.empty()) {
    const fs::path cand = exe_dir / cli_name;
    std::error_code ec;
    const bool found = fs::exists(cand, ec);
    if (!ec && found) {
      return snowrevery::common::EncodingUtils::PathToUtf8(cand);
    }
  }
  return {};
}

CliRunResult RunCliProcess(const std::vector<std::string> &args) {
  CliRunResult result;
  std::vector<const char *> argv = snowrevery::service::ToArgv(args);
  subprocess_s proc{};
  const int options = subprocess_option_inherit_environment | subprocess_option_no_window;
  if (subprocess_create(argv.data(), options, &proc) != 0) {
    return result;
  }
  result.stdout_text = DrainPipe(subprocess_stdout(&proc));
  result.stderr_text = DrainPipe(subprocess_stderr(&proc));
  int exit_code = -1;
  if (subprocess_join(&proc, &exit_code) == 0) {
    result.exit_code = exit_code;
  }
  subprocess_destroy(&proc);
  return result;
}

}  // namespace

TEST(AppPathsTest, ResolvesSharedLayoutAndValidatesDictDir) {
  const std::string app_dir = snowrevery::common::AppPaths::ResolveAppDataDir();
  EXPECT_FALSE(app_dir.empty());

  const std::string cfg_path = snowrevery::common::AppPaths::ResolveConfigPath(app_dir);
  const std::string db_path = snowrevery::common::AppPaths::ResolveDatabasePath(app_dir);
  EXPECT_NE(cfg_path.find("config.json"), std::string::npos);
  EXPECT_NE(db_path.find("snowrevery_index.db"), std::string::npos);

  const fs::path exe_dir = snowrevery::common::AppPaths::ResolveExecutableDir();
  EXPECT_FALSE(exe_dir.empty());

  const std::string dict_dir = snowrevery::test::FindDictDir();
  EXPECT_TRUE(snowrevery::common::AppPaths::IsValidDictDir(dict_dir));
  EXPECT_FALSE(snowrevery::common::AppPaths::IsValidDictDir(""));
  EXPECT_FALSE(snowrevery::common::AppPaths::IsValidDictDir("/nonexistent_snowrevery_dict_dir_xyz"));
}

TEST(AppPathsTest, ResolvesDefaultIndexedDirectoriesAndGuardsHomeFallback) {
  const ScopedTempDir tmp("snowrevery_default_dirs_test");
  const fs::path fake_home = tmp.path() / "home";
  const fs::path xdg_cfg = fake_home / ".config";
  const fs::path custom_docs = fake_home / "MyDocs";
  const fs::path downloads = fake_home / "Downloads";
  std::error_code ec;
  fs::create_directories(xdg_cfg, ec);
  fs::create_directories(custom_docs, ec);
  fs::create_directories(downloads, ec);
  ASSERT_FALSE(ec);

  // XDG_DESKTOP_DIR="$HOME/" simulates a minimal desktop fallback to $HOME and must be rejected.
  // Relative paths (like "src") must also be rejected even if they exist in CWD.
  {
    std::ofstream ofs(xdg_cfg / "user-dirs.dirs", std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(ofs.is_open());
    ofs << "# Test XDG config\n"
        << "XDG_DOCUMENTS_DIR=\"$HOME/MyDocs\"\n"
        << "XDG_DESKTOP_DIR=\"$HOME/\"\n"
        << "XDG_DOWNLOAD_DIR=\"$HOME/Downloads\"\n";
  }

  const std::string home_utf8 = snowrevery::common::EncodingUtils::PathToUtf8(fake_home);
  const std::string xdg_utf8 = snowrevery::common::EncodingUtils::PathToUtf8(xdg_cfg);
  const auto resolved =
      snowrevery::common::AppPaths::ResolvePosixDefaultIndexedDirectories(home_utf8, xdg_utf8, "", "src", "");

  ASSERT_EQ(resolved.size(), 2U);
  EXPECT_EQ(resolved[0], snowrevery::common::EncodingUtils::PathToUtf8(fs::weakly_canonical(custom_docs)));
  EXPECT_EQ(resolved[1], snowrevery::common::EncodingUtils::PathToUtf8(fs::weakly_canonical(downloads)));

  // Verify Chinese fallback names work when user-dirs.dirs is absent, and duplicates are avoided.
  const ScopedTempDir zh_tmp("snowrevery_default_dirs_zh_test");
  const fs::path zh_home = zh_tmp.path() / "home";
  const fs::path zh_docs = zh_home / snowrevery::common::EncodingUtils::PathFromUtf8("文档");
  const fs::path zh_desktop = zh_home / snowrevery::common::EncodingUtils::PathFromUtf8("桌面");
  const fs::path zh_dl = zh_home / snowrevery::common::EncodingUtils::PathFromUtf8("下载");
  fs::create_directories(zh_docs, ec);
  fs::create_directories(zh_desktop, ec);
  fs::create_directories(zh_dl, ec);
  ASSERT_FALSE(ec);

  const auto zh_resolved = snowrevery::common::AppPaths::ResolvePosixDefaultIndexedDirectories(
      snowrevery::common::EncodingUtils::PathToUtf8(zh_home),
      snowrevery::common::EncodingUtils::PathToUtf8(zh_home / ".config"));
  ASSERT_EQ(zh_resolved.size(), 3U);
  EXPECT_EQ(zh_resolved[0], snowrevery::common::EncodingUtils::PathToUtf8(fs::weakly_canonical(zh_docs)));
  EXPECT_EQ(zh_resolved[1], snowrevery::common::EncodingUtils::PathToUtf8(fs::weakly_canonical(zh_desktop)));
  EXPECT_EQ(zh_resolved[2], snowrevery::common::EncodingUtils::PathToUtf8(fs::weakly_canonical(zh_dl)));

  // Live host call should never return empty entries or nonexistent directories.
  for (const auto &d : snowrevery::common::AppPaths::ResolveDefaultIndexedDirectories()) {
    EXPECT_FALSE(d.empty());
    EXPECT_TRUE(fs::is_directory(snowrevery::common::EncodingUtils::PathFromUtf8(d)));
  }
}

TEST(StorageMigrationTest, OpenWithLegacyMigrationRekeysLegacyDatabase) {
  const ScopedTempDir tmp("snowrevery_legacy_rekey_test");
  const std::string db_path = snowrevery::common::EncodingUtils::PathToUtf8(tmp.path() / "legacy.db");
  const std::string dict_dir = snowrevery::test::FindDictDir();
  const std::string legacy_key = snowrevery::common::MachineKeyProvider::kDefaultLegacyKey;
  const std::string new_key = "test-machine-bound-key-0123456789abcdef";

  {
    snowrevery::storage::StorageEngine legacy_storage;
    ASSERT_TRUE(legacy_storage.Open(db_path, legacy_key, dict_dir));
    snowrevery::storage::DocumentIndexEntry entry;
    entry.doc_id = 4242;
    entry.file_name = "legacy_doc.txt";
    entry.file_path = snowrevery::common::EncodingUtils::PathToUtf8(tmp.path() / "legacy_doc.txt");
    entry.ext = "txt";
    entry.file_size = 32;
    entry.mtime = 1700000000;
    entry.parse_level = 1;
    entry.parse_stat = static_cast<int>(snowrevery::common::ParseStatus::kOk);
    entry.utf8_content = "legacy rekey migration sentinel";
    ASSERT_TRUE(legacy_storage.IndexDocument(entry));
    legacy_storage.Close();
  }

  {
    snowrevery::storage::StorageEngine migrated;
    ASSERT_TRUE(migrated.OpenWithLegacyMigration(db_path, new_key, legacy_key, dict_dir));
    std::string content;
    EXPECT_TRUE(migrated.GetDocumentContent(4242, &content));
    EXPECT_EQ(content, "legacy rekey migration sentinel");
    migrated.Close();
  }

  {
    snowrevery::storage::StorageEngine wrong_legacy_key;
    EXPECT_FALSE(wrong_legacy_key.Open(db_path, legacy_key, dict_dir));
    snowrevery::storage::StorageEngine reopen_primary;
    ASSERT_TRUE(reopen_primary.Open(db_path, new_key, dict_dir));
    reopen_primary.Close();
  }
}

TEST(CliIntegrationTest, IndexSearchModesSnippetsAndSharedConfig) {
  const std::string cli_bin = FindCliBinary();
  ASSERT_FALSE(cli_bin.empty());
  const std::string worker_bin = snowrevery::test::FindWorkerBin();
  const std::string dict_dir = snowrevery::test::FindDictDir();

  const ScopedTempDir tmp("snowrevery_cli_gtest");
  const fs::path docs_dir = tmp.path() / "docs";
  std::error_code ec;
  fs::create_directories(docs_dir, ec);
  ASSERT_FALSE(ec);

  constexpr int kDocCount = 12;
  for (int i = 1; i <= kDocCount; ++i) {
    const std::string idx = (i < 10 ? "0" : "") + std::to_string(i);
    const fs::path doc_path = docs_dir / ("cli_sentinel_token_doc_" + idx + ".txt");
    std::ofstream ofs(doc_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(ofs.is_open());
    ofs << "Synthetic document body with cli_sentinel_token for item " << idx << '\n';
  }

  const std::string db_path = snowrevery::common::EncodingUtils::PathToUtf8(tmp.path() / "cli.db");
  const std::string cfg_path = snowrevery::common::EncodingUtils::PathToUtf8(tmp.path() / "config.json");
  const std::string docs_utf8 = snowrevery::common::EncodingUtils::PathToUtf8(docs_dir);

  const CliRunResult index_res = RunCliProcess(
      {cli_bin, "--db", db_path, "--config", cfg_path, "--worker", worker_bin, "--dict", dict_dir, "index", docs_utf8});
  ASSERT_EQ(index_res.exit_code, 0) << index_res.stderr_text;

  // Verify shared config.json persisted the indexed directory
  {
    std::ifstream cfg_ifs(tmp.path() / "config.json");
    ASSERT_TRUE(cfg_ifs.is_open());
    const nlohmann::json cfg_json = nlohmann::json::parse(cfg_ifs);
    ASSERT_TRUE(cfg_json.contains("indexed_directories"));
    ASSERT_FALSE(cfg_json["indexed_directories"].empty());
  }

  // Verify FTS search with --snippet returns body snippets even beyond page slice 10
  const CliRunResult fts_res =
      RunCliProcess({cli_bin, "--db", db_path, "--config", cfg_path, "--dict", dict_dir, "search", "cli_sentinel_token",
                     "--mode", "fts", "--limit", "20", "--json", "--snippet"});
  ASSERT_EQ(fts_res.exit_code, 0) << fts_res.stderr_text;
  const nlohmann::json fts_json = nlohmann::json::parse(fts_res.stdout_text);
  EXPECT_EQ(fts_json.value("total_count", 0), kDocCount);
  ASSERT_EQ(fts_json["results"].size(), static_cast<size_t>(kDocCount));
  for (const auto &item : fts_json["results"]) {
    const std::string snippet = item.value("snippet", "");
    EXPECT_NE(snippet.find("<mark>cli_sentinel_token</mark>"), std::string::npos) << snippet;
    EXPECT_NE(snippet.find("for item"), std::string::npos) << snippet;
  }

  const CliRunResult name_res = RunCliProcess({cli_bin, "--db", db_path, "--config", cfg_path, "--dict", dict_dir,
                                               "search", "cli_sentinel_token_doc_12", "--mode", "filename", "--json"});
  ASSERT_EQ(name_res.exit_code, 0) << name_res.stderr_text;
  const nlohmann::json name_json = nlohmann::json::parse(name_res.stdout_text);
  EXPECT_GE(name_json["results"].size(), 1U);

  const CliRunResult hybrid_res =
      RunCliProcess({cli_bin, "--db", db_path, "--config", cfg_path, "--dict", dict_dir, "search", "cli_sentinel_token",
                     "--mode", "hybrid", "--limit", "5", "--json", "--snippet"});
  ASSERT_EQ(hybrid_res.exit_code, 0) << hybrid_res.stderr_text;
  const nlohmann::json hybrid_json = nlohmann::json::parse(hybrid_res.stdout_text);
  EXPECT_EQ(hybrid_json["results"].size(), 5U);

  const CliRunResult stats_res =
      RunCliProcess({cli_bin, "--db", db_path, "--config", cfg_path, "--dict", dict_dir, "stats", "--json"});
  ASSERT_EQ(stats_res.exit_code, 0) << stats_res.stderr_text;
  const nlohmann::json stats_json = nlohmann::json::parse(stats_res.stdout_text);
  EXPECT_EQ(stats_json.value("total_documents", 0), kDocCount);

  // Verify argument validation errors fail cleanly with exit code 2
  EXPECT_EQ(RunCliProcess({cli_bin, "search", "foo", "--unknown-flag"}).exit_code, 2);
  EXPECT_EQ(RunCliProcess({cli_bin, "search", "foo", "--limit", "0"}).exit_code, 2);
  EXPECT_EQ(RunCliProcess({cli_bin, "search", "foo", "--offset", "-1"}).exit_code, 2);
}
